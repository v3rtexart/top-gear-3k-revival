/* Top Gear 3K Revival (PC port of Top Gear 3000) - Windows front end.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Runs the game as readable C (port/src; the public build, or --readable) or as exact generated C
 * (tools/recomp.py; developer builds only, it cannot be distributed) on top of the
 * project's PPU renderer, DSP-4, SPC700 and S-DSP implementations, and draws it with
 * OpenGL 3.3 together with the shader UI (ui/: pause menu, save slots, settings, themes).
 * If OpenGL is not available it falls back to plain GDI output without the menus.
 *
 * usage: tg3k-revival.exe [--readable] [--wide] [path-to-rom.sfc]
 *        --selftest N out.bmp    run N frames, write the last one, exit
 *        --playtest N log.txt    the automatic player plays N frames headless and writes a report
 *        --playtest-ui N log.txt the same with the window and the redrawn screens, unthrottled
 *
 * Build options: TG_PUBLIC      no generated C, readable C always; only the right ROM is accepted
 *                TG_EMBED_ROM   the ROM is inside the exe (personal builds: never share one)
 *
 * The ROM: a file given on the command line, else any .sfc/.smc in rom\ or next to the exe that is
 * the right version, else the player is asked for it once and it is copied to rom\.
 *
 * Keys:  arrows = D-pad   Z = B   X = A   A = Y   S = X   Q = L   W = R
 *        Enter = Start    Right Shift = Select
 *        Esc = menu (pause, save/load slots, settings)   Tab (hold) = fast forward
 *        1-9 = pick slot   F5 = quick save   F9 = quick load   F7 = widescreen   F11 / Alt+Enter = fullscreen
 *        In menus: arrows move, Enter/X confirm, Esc/Backspace/Z back.
 * Gamepad (XInput / Xbox layout, SNES positions): A = B, B = A, X = Y, Y = X,
 *        LB/LT = L, RB/RT = R, Start = Start, Back = Select, D-pad or left stick.
 *        Menu: Back + Start together, or click the right stick. In menus A confirms, B goes back.
 * Settings live in tg3000.ini next to the exe, save states in saves\; when that folder cannot be
 * written (Program Files), both go to %APPDATA%\TopGear3KRevival.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#include <xinput.h>
#include <shellapi.h>
#include <commdlg.h>
#include <stdio.h>
#include <wchar.h>
#include "../emu/snes.h"
#include "game_ui.h"
#include "features.h"
#include "achieve.h"
#include "cheats.h"
#include "../third_party/rl_achievements/include/rl_achievements.h"
#define TG_VERSION "0.11.0"

extern int sdsp_take(s16 *dst, int max);
extern int ui_read_pixels(u32 *px, int w, int h);
extern const int gui_is_stub;        /* 1 in the open build (game_ui_stub.c): original display, no shader UI */
extern void sdsp_discard(void);

extern void (*frame_end_cb)(u64);
extern void apu_reset(void);
extern void hooks_init(void);
extern int hooks_in_sandbox(void);
extern void dsp4_reset(void);
extern void run_frame(void);
extern void state_request_save(const char *path, const u32 *thumb);
extern int state_load(const char *path, void (*loop)(void));

/* the CPU core calls this before every interpreted instruction (profiling hook in the dev runner) */
void trace_exec(u32 pc, Cpu *c) { (void)pc; (void)c; }

#ifdef TG_EMBED_UI
static char ui_tmp_dir[MAX_PATH * 2];
static void ui_tmp_cleanup(void) { extern void ui_unpack_cleanup(const char *); if (ui_tmp_dir[0]) ui_unpack_cleanup(ui_tmp_dir); }
#endif
#define APP "Top Gear 3K Revival"
static HWND hwnd; static HDC hdc;
static int scale = 3;
#define WIDE_EXT 71                 /* 256 + 2*71 = 398 x 224: 16:9 with square pixels */
static int ext_cur;                 /* side width now in use (0 = 4:3) */
#define FW (256 + 2 * ext_cur)      /* frame width */
static u32 fb[512 * 224];
static u32 bgra[512 * 224];
extern void ppu_render_frame_w(u32 *fb, int ext);
extern int dsp4_wide_ext;
static BITMAPINFO bmi;
static LARGE_INTEGER freq, next_frame;
static int paused, muted, use_gl, fullscreen;
static int in_launcher;                  /* the start window keeps its own size: display settings count when the game starts */
static float volume = 1.0f;
static WINDOWPLACEMENT prev_place = {sizeof prev_place};

/* ---------------- audio: waveOut stream, 32 kHz stereo ---------------- */
#define NBUF 12
#define BUF_FRAMES 1024
static HWAVEOUT wo;
#include "uisfx.h"
extern void apu_idle(int cyc);
static WAVEHDR hdr[NBUF];
static s16 abuf[NBUF][BUF_FRAMES * 2];
static int audio_ok;

static void audio_init(void) {
    if (audio_ok) return;
    WAVEFORMATEX wf = {0};
    wf.wFormatTag = WAVE_FORMAT_PCM; wf.nChannels = 2; wf.nSamplesPerSec = 32000;
    wf.wBitsPerSample = 16; wf.nBlockAlign = 4; wf.nAvgBytesPerSec = 32000 * 4;
    if (waveOutOpen(&wo, WAVE_MAPPER, &wf, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) return;
    for (int i = 0; i < NBUF; i++) { hdr[i].dwFlags = WHDR_DONE; }
    audio_ok = 1;
}

static int queued(void) { int q = 0; for (int i = 0; i < NBUF; i++) if (!(hdr[i].dwFlags & WHDR_DONE)) q++; return q; }

static void audio_pump(int discard) {
    if (!audio_ok || discard || muted || volume <= 0.001f) { sdsp_discard(); return; }
    for (;;) {
        if (queued() >= 4) { sdsp_discard(); return; }           /* cap latency (~130 ms) */
        int i; for (i = 0; i < NBUF; i++) if (hdr[i].dwFlags & WHDR_DONE) break;
        if (i == NBUF) return;
        int n = sdsp_take(abuf[i], BUF_FRAMES);
        if (n == 0) return;
        uisfx_mix(abuf[i], n);
        if (volume < 0.999f || volume > 1.001f) for (int k = 0; k < n * 2; k++) {        /* saturate: a volume above 1 (hand-edited ini) must not wrap */
            float v = abuf[i][k] * volume; abuf[i][k] = (s16)(v > 32767.0f ? 32767 : v < -32768.0f ? -32768 : v); }
        if (hdr[i].dwFlags & WHDR_PREPARED) waveOutUnprepareHeader(wo, &hdr[i], sizeof hdr[i]);
        hdr[i].lpData = (LPSTR)abuf[i]; hdr[i].dwBufferLength = n * 4; hdr[i].dwFlags = 0;
        waveOutPrepareHeader(wo, &hdr[i], sizeof hdr[i]);
        waveOutWrite(wo, &hdr[i], sizeof hdr[i]);
        if (n < BUF_FRAMES) return;
    }
}

/* a menu holds the game: its music alone goes on (uisfx_menu 2), or silence with the menu's own sounds in it */
static void audio_menu(void) {
    if (!audio_ok || muted || volume <= 0.001f || (uisfx_menu != 2 && !uisfx_active())) { sdsp_discard(); return; }
    while (queued() < 4) {
        if (uisfx_menu == 2) { apu_idle(!uisfx_kept); uisfx_kept = 1; audio_pump(0); if (!queued()) return; continue; }
        int i; for (i = 0; i < NBUF; i++) if (hdr[i].dwFlags & WHDR_DONE) break;
        if (i == NBUF) return;
        memset(abuf[i], 0, 533 * 4); uisfx_mix(abuf[i], 533);
        for (int k = 0; k < 533 * 2; k++) abuf[i][k] = (s16)(abuf[i][k] * (volume > 1 ? 1 : volume));
        if (hdr[i].dwFlags & WHDR_PREPARED) waveOutUnprepareHeader(wo, &hdr[i], sizeof hdr[i]);
        hdr[i].lpData = (LPSTR)abuf[i]; hdr[i].dwBufferLength = 533 * 4; hdr[i].dwFlags = 0;
        waveOutPrepareHeader(wo, &hdr[i], sizeof hdr[i]); waveOutWrite(wo, &hdr[i], sizeof hdr[i]);
    }
}

/* ---------------- gamepad: XInput, loaded at runtime ---------------- */
typedef DWORD (WINAPI *XInputGetState_t)(DWORD, XINPUT_STATE *);
static XInputGetState_t xget;
static int pad_rx, pad_ry;                                               /* the first pad's right stick: the cheat keys */
static WORD pad_buttons; static int pad_used; static unsigned pad_ext;   /* the first pad, for the menus. pad_ext: buttons + triggers as bits 16, 17 */
extern int pads_present;                                                 /* emu/bus.c: which controllers the game sees */
static u16 pad_snes[4]; static int pad_count;                            /* the connected pads, in order */
static void pad_init(void) {
    const char *dlls[] = {"xinput1_4.dll", "xinput1_3.dll", "xinput9_1_0.dll"};
    for (int i = 0; i < 3 && !xget; i++) { HMODULE h = LoadLibraryA(dlls[i]); if (h) xget = (XInputGetState_t)GetProcAddress(h, "XInputGetState"); }
}
static void read_gamepads(void) {
    static int on[4]; static DWORD next_try[4]; static WORD last_w[4];
    pad_buttons = 0; pad_ext = 0; pad_count = 0; pad_rx = pad_ry = 0;
    if (!xget) return;
    for (int p = 0; p < 4; p++) {
        XINPUT_STATE st;
        if (!on[p] && next_try[p] && (LONG)(GetTickCount() - next_try[p]) < 0) continue;     /* asking an empty slot is slow: once a second */
        if (xget(p, &st) != ERROR_SUCCESS) { on[p] = 0; next_try[p] = (GetTickCount() + 1000 + p * 90) | 1; continue; }
        on[p] = 1;
        WORD w = st.Gamepad.wButtons; u16 b = 0;
        if (st.Gamepad.sThumbLY > 16000) w |= XINPUT_GAMEPAD_DPAD_UP;
        if (st.Gamepad.sThumbLY < -16000) w |= XINPUT_GAMEPAD_DPAD_DOWN;
        if (st.Gamepad.sThumbLX < -16000) w |= XINPUT_GAMEPAD_DPAD_LEFT;
        if (st.Gamepad.sThumbLX > 16000) w |= XINPUT_GAMEPAD_DPAD_RIGHT;
        if (w != last_w[p]) pad_used = 1;
        last_w[p] = w;
        unsigned ext = w | (st.Gamepad.bLeftTrigger > 100 ? 1u << 16 : 0) | (st.Gamepad.bRightTrigger > 100 ? 1u << 17 : 0);
        for (int i = 0; i < 12; i++) {       /* pad -> SNES pad, by the bindings */
            int c1 = use_gl ? gui_pad_code(i, 0) : feat_pad(i, 0), c2 = use_gl ? gui_pad_code(i, 1) : feat_pad(i, 1);
            if ((c1 >= 0 && c1 < 18 && (ext >> c1 & 1)) || (c2 >= 0 && c2 < 18 && (ext >> c2 & 1))) b |= feat_bit(i);   /* codes come from the ini */
        }
        if (!pad_count) { pad_buttons = w; pad_ext = ext; pad_rx = st.Gamepad.sThumbRX; pad_ry = st.Gamepad.sThumbRY; }
        pad_snes[pad_count++] = b;
    }
}
/* Who plays with what. Setting "players": 0 = the keyboard and the first gamepad are player 1, every further
   gamepad is the next player; 1 = the keyboard alone is player 1 and the first gamepad is player 2.
   Returns player 1's buttons; players 2 to 4 go straight to the game's controller port. */
static u16 read_pad(void);
static u16 read_players(void) {
    read_gamepads();
    int keys_only = (use_gl ? gui_get("players") : feat_get("players")) > 0, first = keys_only ? 0 : 1, mask = 1;
    u16 p1 = read_pad();
    if (!keys_only && pad_count) p1 |= pad_snes[0];
    for (int p = 1; p < 4; p++) {
        int g = first + p - 1; S.joy_input[p] = g < pad_count ? pad_snes[g] : 0;
        if (g < pad_count) mask |= 1 << p;
    }
    pads_present = mask;
    return p1;
}
static long playtest_frames; static char playtest_log[MAX_PATH]; static int playtest_ui;
static long selftest_frames; static char selftest_out[MAX_PATH];

static void write_bmp(const char *path) {
    FILE *f = fopen(path, "wb"); if (!f) return;
    BITMAPFILEHEADER fh = {0}; BITMAPINFOHEADER ih = {0};
    fh.bfType = 0x4D42; fh.bfOffBits = sizeof fh + sizeof ih; fh.bfSize = fh.bfOffBits + FW * 224 * 4;
    ih.biSize = sizeof ih; ih.biWidth = FW; ih.biHeight = -224; ih.biPlanes = 1; ih.biBitCount = 32;
    for (int i = 0; i < FW * 224; i++) { u32 p = fb[i]; bgra[i] = ((p & 0xFF) << 16) | (p & 0xFF00) | ((p >> 16) & 0xFF); }
    fwrite(&fh, sizeof fh, 1, f); fwrite(&ih, sizeof ih, 1, f); fwrite(bgra, 4, FW * 224, f); fclose(f);
}

static int wide_on_fwd(void);
#define WSTYLE (WS_OVERLAPPEDWINDOW)
/* ---------------- display scaling: the window is drawn in the screen's own pixels (real 4K on a 4K screen), and its
   size follows Windows' scaling setting so it looks as big as before. Loaded at run time: old Windows lacks these. */
static UINT (WINAPI *dpi_of)(HWND);
static BOOL (WINAPI *adjust_dpi)(LPRECT, DWORD, BOOL, DWORD, UINT);
static void dpi_init(void) {
    HMODULE u = GetModuleHandleA("user32.dll");
    BOOL (WINAPI *ctx)(HANDLE) = (BOOL (WINAPI *)(HANDLE))GetProcAddress(u, "SetProcessDpiAwarenessContext");
    if (!ctx || !ctx((HANDLE)-4)) return;                  /* per monitor, version 2 (Windows 10 1703); else as before: Windows enlarges */
    dpi_of = (UINT (WINAPI *)(HWND))GetProcAddress(u, "GetDpiForWindow");
    adjust_dpi = (BOOL (WINAPI *)(LPRECT, DWORD, BOOL, DWORD, UINT))GetProcAddress(u, "AdjustWindowRectExForDpi");
}
static int dpi_now(void) { UINT d = dpi_of && hwnd ? dpi_of(hwnd) : 96; return d < 96 ? 96 : (int)d; }
static void resize_window(void) {
    if (fullscreen) return;
    int dpi = dpi_now(); double sc = scale * dpi / 96.0;
    RECT r = {0, 0, (LONG)((wide_on_fwd() ? 398 : 256) * sc), (LONG)(224 * sc)};
    if (use_gl) { r.right = (LONG)(224 * sc * (wide_on_fwd() ? 16.0 / 9.0 : 4.0 / 3.0)); }
    if (adjust_dpi) adjust_dpi(&r, WSTYLE, FALSE, 0, dpi); else AdjustWindowRect(&r, WSTYLE, FALSE);
    int ww = r.right - r.left, wh = r.bottom - r.top;
    /* never larger than the desktop: a window taller than the work area hides its bottom under the taskbar */
    MONITORINFO mi = {sizeof mi}; RECT wr;
    if (GetMonitorInfo(MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY), &mi) && GetWindowRect(hwnd, &wr)) {
        int mw = mi.rcWork.right - mi.rcWork.left, mh = mi.rcWork.bottom - mi.rcWork.top;
        if (ww > mw) ww = mw;
        if (wh > mh) wh = mh;
        int x = wr.left, y = wr.top;
        if (x + ww > mi.rcWork.right) x = mi.rcWork.right - ww;
        if (y + wh > mi.rcWork.bottom) y = mi.rcWork.bottom - wh;
        if (x < mi.rcWork.left) x = mi.rcWork.left;
        if (y < mi.rcWork.top) y = mi.rcWork.top;
        if (IsZoomed(hwnd)) return;                 /* maximised: leave it alone */
        SetWindowPos(hwnd, NULL, x, y, ww, wh, SWP_NOZORDER);
        return;
    }
    SetWindowPos(hwnd, NULL, 0, 0, ww, wh, SWP_NOMOVE | SWP_NOZORDER);
}
static void set_fullscreen(int on) {
    if (on == fullscreen) return;
    DWORD style = GetWindowLong(hwnd, GWL_STYLE);
    if (on) {
        MONITORINFO mi = {sizeof mi};
        if (GetWindowPlacement(hwnd, &prev_place) && GetMonitorInfo(MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY), &mi)) {
            SetWindowLong(hwnd, GWL_STYLE, style & ~WS_OVERLAPPEDWINDOW);
            SetWindowPos(hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                         mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        }
    } else {
        SetWindowLong(hwnd, GWL_STYLE, style | WS_OVERLAPPEDWINDOW);
        SetWindowPlacement(hwnd, &prev_place);
        SetWindowPos(hwnd, NULL, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    }
    fullscreen = on;
}

/* ---------------- OpenGL 3.3 core context (WGL) ---------------- */
typedef HGLRC (WINAPI *wglCreateContextAttribsARB_t)(HDC, HGLRC, const int *);
typedef BOOL (WINAPI *wglSwapIntervalEXT_t)(int);
static HMODULE gl_dll;
static void *gl_getproc(const char *name) {
    void *p = (void *)wglGetProcAddress(name);
    if (!p || p == (void *)1 || p == (void *)2 || p == (void *)3 || p == (void *)-1) p = (void *)GetProcAddress(gl_dll, name);
    return p;
}
static int gl_init(void) {
    gl_dll = LoadLibraryA("opengl32.dll"); if (!gl_dll) return 0;
    hdc = GetDC(hwnd);
    PIXELFORMATDESCRIPTOR pfd = {sizeof pfd, 1, PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER, PFD_TYPE_RGBA, 32};
    pfd.cAlphaBits = 8; pfd.iLayerType = PFD_MAIN_PLANE;
    int pf = ChoosePixelFormat(hdc, &pfd);
    if (!pf || !SetPixelFormat(hdc, pf, &pfd)) return 0;
    HGLRC tmp = wglCreateContext(hdc); if (!tmp) return 0;
    wglMakeCurrent(hdc, tmp);
    wglCreateContextAttribsARB_t cca = (wglCreateContextAttribsARB_t)wglGetProcAddress("wglCreateContextAttribsARB");
    if (!cca) { wglMakeCurrent(NULL, NULL); wglDeleteContext(tmp); return 0; }
    const int attr[] = {0x2091, 3, 0x2092, 3, 0x9126, 0x00000001, 0};   /* major 3, minor 3, core profile */
    HGLRC rc = cca(hdc, NULL, attr);
    wglMakeCurrent(NULL, NULL); wglDeleteContext(tmp);
    if (!rc || !wglMakeCurrent(hdc, rc)) return 0;
    wglSwapIntervalEXT_t si = (wglSwapIntervalEXT_t)wglGetProcAddress("wglSwapIntervalEXT");
    if (si) si(0);                      /* frame pacing is done with the performance counter */
    return 1;
}

/* ---------------- GDI fallback output ---------------- */
static void present_gdi(void) {
    bmi.bmiHeader.biWidth = FW;
    for (int i = 0; i < FW * 224; i++) {
        u32 p = fb[i];   /* renderer: 0xAABBGGRR -> DIB: 0x00RRGGBB */
        bgra[i] = ((p & 0xFF) << 16) | (p & 0xFF00) | ((p >> 16) & 0xFF);
    }
    RECT cr; GetClientRect(hwnd, &cr);
    HDC dc = GetDC(hwnd);
    /* the largest picture of the right shape, centred; black around it */
    int w = cr.right, h = cr.bottom, pw = w, ph = h;
    if ((long long)w * 224 > (long long)h * FW) pw = (int)((long long)h * FW / 224); else ph = (int)((long long)w * 224 / FW);
    if (wide_on_fwd() && w - pw < w / 100) pw = w;     /* the side width is a whole number of columns: no hairline bars */
    int px = (w - pw) / 2, py = (h - ph) / 2;
    if (px) { PatBlt(dc, 0, 0, px, h, BLACKNESS); PatBlt(dc, px + pw, 0, w - px - pw, h, BLACKNESS); }
    if (py) { PatBlt(dc, 0, 0, w, py, BLACKNESS); PatBlt(dc, 0, py + ph, w, h - py - ph, BLACKNESS); }
    StretchDIBits(dc, px, py, pw, ph, 0, 0, FW, 224, bgra, &bmi, DIB_RGB_COLORS, SRCCOPY);
    ReleaseDC(hwnd, dc);
}

/* ---------------- keyboard ---------------- */
static volatile int key_menu_edge;
static int down(int vk) { return (GetAsyncKeyState(vk) & 0x8000) && GetForegroundWindow() == hwnd; }
static int slot = 1;
static char ini_path[MAX_PATH], save_dir[MAX_PATH];
/* Widescreen follows the window: the side width is whatever fills the client area at full height
 * (16:9 -> 71, wider windows and monitors get more, up to the renderer's 128 = 512 x 224). */
static int wide_on;
static int wide_ext_now(void) {
    if (!wide_on) return 0;
    if (!hwnd || (!use_gl && (selftest_frames || playtest_frames))) return WIDE_EXT;
    RECT r; GetClientRect(hwnd, &r);
    if (r.right < 16 || r.bottom < 16) return ext_cur ? ext_cur : WIDE_EXT;       /* minimised */
    int e = (int)((224.0 * r.right / r.bottom - 256.0) / 2.0 + 0.999);
    return e < 0 ? 0 : e > 128 ? 128 : e;
}
static int wide_on_fwd(void) { return wide_on; }
static void set_wide(int on) { wide_on = on; ext_cur = wide_ext_now(); dsp4_wide_ext = ext_cur; }
static int quick_load = 0, quick_save = 0;

static LRESULT CALLBACK wndproc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CLOSE: case WM_DESTROY: ExitProcess(0); return 0;
    case WM_SYSKEYDOWN:
        if (wp == VK_RETURN && (lp & (1 << 29))) { if (use_gl) gui_set("fullscreen", !fullscreen); else { set_fullscreen(!fullscreen); feat_set("fullscreen", fullscreen); } return 0; }
        break;
    case WM_KEYDOWN: {
        int rep = (lp >> 30) & 1;
        if (!use_gl && wp == VK_ESCAPE) ExitProcess(0);
        if (wp == VK_F11 && !rep) { if (use_gl) gui_set("fullscreen", !fullscreen); else { set_fullscreen(!fullscreen); feat_set("fullscreen", fullscreen); } }
        if (wp == VK_F7 && !rep) { if (use_gl) { gui_set("wide", wide_on ? 0 : 1); gui_toast(wide_on ? "WIDESCREEN ON" : "WIDESCREEN OFF"); } else { set_wide(!wide_on); resize_window(); feat_set("wide", wide_on); feat_say(wide_on ? "Widescreen on" : "Widescreen off"); } }
        if (wp == 'P' && !use_gl && !rep) { paused = !paused; feat_say(paused ? "Paused" : "Running"); }
        if (wp == 'M' && !rep) { muted = !muted; if (use_gl) gui_toast(muted ? "SOUND OFF" : "SOUND ON"); else feat_say(muted ? "Sound off" : "Sound on"); }
        if (!use_gl && !rep) {                          /* original display: messages go to the window title */
            char m[48];
            if ((wp >= '1' && wp <= '9') || (wp >= VK_NUMPAD1 && wp <= VK_NUMPAD9)) { slot = (int)(wp & 15); snprintf(m, sizeof m, "Slot %d", slot); feat_say(m); }
            if (wp == VK_F5) quick_save = slot;
            if (wp == VK_F9) quick_load = slot;
            if (wp == VK_F8) quick_load = -1;           /* the auto-save */
            if (wp >= VK_F1 && wp <= VK_F4) { scale = (int)(wp - VK_F1) + 1; feat_set("scale", scale); resize_window(); }
        }
        if (!use_gl && (wp == VK_OEM_MINUS || wp == VK_SUBTRACT || wp == VK_OEM_PLUS || wp == VK_ADD)) {
            char m[48]; volume += wp == VK_OEM_MINUS || wp == VK_SUBTRACT ? -0.1f : 0.1f;
            if (volume < 0.05f) volume = 0;
            if (volume > 1) volume = 1;
            feat_set("volume", volume); snprintf(m, sizeof m, "Volume %d%%", (int)(volume * 100 + 0.5f)); feat_say(m);
        }
        if (use_gl && !rep) {
            char m[48];
            if (wp >= '1' && wp <= '9') { slot = (int)(wp - '0'); snprintf(m, sizeof m, "SLOT %d SELECTED", slot); gui_toast(m); }
            if (wp >= VK_NUMPAD1 && wp <= VK_NUMPAD9) { slot = (int)(wp - VK_NUMPAD0); snprintf(m, sizeof m, "SLOT %d SELECTED", slot); gui_toast(m); }
            if (wp == VK_F5) gui_save_slot(slot);
            if (wp == VK_F9) quick_load = slot;
        }
        return 0; }
    case WM_SYSCOMMAND:
        if ((wp & 0xFFF0) == SC_KEYMENU) return 0;      /* Alt or F10 (bindable keys): no system-menu mode, it would freeze the game */
        break;
    case WM_SIZE: return 0;
    case 0x02E0: {                                          /* WM_DPICHANGED: moved to a screen with another scaling */
        const RECT *n = (const RECT *)lp; if (!fullscreen) SetWindowPos(h, NULL, n->left, n->top, n->right - n->left, n->bottom - n->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0; }
    case WM_PAINT: { PAINTSTRUCT ps; BeginPaint(h, &ps); EndPaint(h, &ps); if (!use_gl) present_gdi(); return 0; }
    }
    return DefWindowProcA(h, msg, wp, lp);
}

static void pump(void) {
    MSG m;
    while (PeekMessageA(&m, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageA(&m); }
}

static u16 read_pad(void) {          /* keyboard -> SNES pad, by the bindings (Settings > Controls) */
    u16 b = 0;
    for (int i = 0; i < 12; i++) { int vk = use_gl ? gui_key_code(i) : feat_key(i); if (vk > 0 && down(vk)) b |= feat_bit(i); }
    return b;
}
/* for the Controls screen: something held right now, or -1 */
static int pf_raw(int device) {
    if (device == 0) {
        for (int vk = 8; vk < 255; vk++) {
            if (vk == VK_ESCAPE || vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU || vk == VK_LWIN || vk == VK_RWIN) continue;
            if (down(vk)) return vk;
        }
        return -1;
    }
    for (int b = 0; b < 18; b++) if (pad_ext & (1u << b)) return b;
    return -1;
}

/* ---------------- platform callbacks for the UI ---------------- */
static int last_device;
static void pf_poll(GuiRaw *r, uint16_t *pad) {
    pump();
    u16 k = read_pad();
    *pad = read_players();
    memset(r, 0, sizeof *r);
    WORD w = pad_buttons;
    int any_key = k || down(VK_ESCAPE) || down(VK_BACK);
    if (any_key) last_device = 0;
    if (pad_used) { last_device = 1; pad_used = 0; }
    r->device = last_device;
    r->held[UI_UP]     = down(VK_UP) || (w & XINPUT_GAMEPAD_DPAD_UP);
    r->held[UI_DOWN]   = down(VK_DOWN) || (w & XINPUT_GAMEPAD_DPAD_DOWN);
    r->held[UI_LEFT]   = down(VK_LEFT) || (w & XINPUT_GAMEPAD_DPAD_LEFT);
    r->held[UI_RIGHT]  = down(VK_RIGHT) || (w & XINPUT_GAMEPAD_DPAD_RIGHT);
    r->held[UI_A]      = down(VK_RETURN) || down('X') || down(VK_SPACE) || (w & XINPUT_GAMEPAD_A);
    r->held[UI_B]      = down(VK_ESCAPE) || down(VK_BACK) || down('Z') || (w & XINPUT_GAMEPAD_B);
    r->held[UI_X]      = down('S') || (w & XINPUT_GAMEPAD_X);
    r->held[UI_Y]      = down('A') || (w & XINPUT_GAMEPAD_Y);
    r->held[UI_L]      = down('Q') || (w & XINPUT_GAMEPAD_LEFT_SHOULDER);
    r->held[UI_R]      = down('W') || (w & XINPUT_GAMEPAD_RIGHT_SHOULDER);
    r->held[UI_START]  = (w & XINPUT_GAMEPAD_START) != 0;
    r->held[UI_SELECT] = down(VK_RSHIFT) || (w & XINPUT_GAMEPAD_BACK);
    r->held[UI_MENU]   = down(VK_ESCAPE) || ((w & XINPUT_GAMEPAD_BACK) && (w & XINPUT_GAMEPAD_START)) || (w & XINPUT_GAMEPAD_RIGHT_THUMB);
}
static void pf_swap(void) { SwapBuffers(hdc); }
static void pf_wait(void) {
    ach_idle();
    LARGE_INTEGER now; QueryPerformanceCounter(&now);
    long long period = (long long)(freq.QuadPart / 60.0988);
    if (next_frame.QuadPart == 0 || now.QuadPart - next_frame.QuadPart > period * 4) next_frame = now;
    next_frame.QuadPart += period;
    { static int late, n; if (now.QuadPart > next_frame.QuadPart) late++;              /* half of the last 3 seconds late: too much to draw */
      if (++n >= 180) { if (late > n / 2 && use_gl && !in_launcher) gui_slow(); n = late = 0; } }
    for (;;) {
        QueryPerformanceCounter(&now);
        long long left = next_frame.QuadPart - now.QuadPart;
        if (left <= 0) break;
        long ms = (long)(left * 1000 / freq.QuadPart);
        if (ms > 1) Sleep((DWORD)(ms - 1));
    }
    if (uisfx_menu) audio_menu(); else audio_pump(1);
}
static void pf_size(int *w, int *h) { RECT r; GetClientRect(hwnd, &r); *w = r.right > 0 ? r.right : 1; *h = r.bottom > 0 ? r.bottom : 1; }
static void pf_apply(const char *k) {
    if (in_launcher && strcmp(k, "volume")) return;
    if (!strcmp(k, "wide")) { set_wide(gui_get("wide") > 0); resize_window(); }
    else if (!strcmp(k, "scale")) { scale = (int)gui_get("scale"); if (scale < 1) scale = 1; if (scale > 8) scale = 8; resize_window(); }
    else if (!strcmp(k, "fullscreen")) set_fullscreen(gui_get("fullscreen") > 0);
    else if (!strcmp(k, "volume")) volume = (float)gui_get("volume");
}
static void pf_quit(void) { rl_ach_shutdown(); ExitProcess(0); }
static double ach_setting(const char *k) { return use_gl ? gui_get(k) : feat_get(k); }
static void ach_line(const char *m) { if (use_gl) gui_toast(m); else feat_say(m); }
static int pf_mouse(double *x, double *y) {
    POINT p; RECT r; GetClientRect(hwnd, &r);
    if (!GetCursorPos(&p) || WindowFromPoint(p) != hwnd || !ScreenToClient(hwnd, &p) || r.right < 1 || r.bottom < 1
        || p.x < 0 || p.y < 0 || p.x >= r.right || p.y >= r.bottom) return -1;
    *x = (double)p.x / r.right; *y = (double)p.y / r.bottom;
    return GetForegroundWindow() == hwnd && (GetAsyncKeyState(GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON) & 0x8000) ? 1 : 0;
}
static int pf_start(const char *what);
static void win_loop(void) { for (;;) run_frame(); }

/* setting cheat_keys: N (right stick up) a nitro more, E (down) full energy, R held (left) rewind. A letter that
   is one of the game's buttons stays that. Returns 1 while rewind is held. */
static int cheat_key(int vk) {
    for (int i = 0; i < 12; i++) if ((use_gl ? gui_key_code(i) : feat_key(i)) == vk) return 0;
    return down(vk);
}
static int cheat_keys(void) {
    static int was_n = 1, was_e = 1;
    if (ach_setting("cheat_keys") <= 0) { was_n = was_e = 1; return 0; }
    int away = abs(pad_rx) > abs(pad_ry), n = cheat_key('N') || (!away && pad_ry > 20000), e = cheat_key('E') || (!away && pad_ry < -20000);
    if (n && !was_n) cheat_do("nitro");
    if (e && !was_e) cheat_do("energy");
    was_n = n; was_e = e;
    return cheat_key('R') || (away && pad_rx < -20000);
}

/* called by the machine at the end of every emulated frame */
static long test_save_at = -1; static char test_save_path[MAX_PATH], test_load_path[MAX_PATH];
static int save_wait;
static void on_frame(u64 fr) {
    if (hooks_in_sandbox()) return;
    if (test_load_path[0]) { char p[MAX_PATH]; strcpy(p, test_load_path); test_load_path[0] = 0;
        if (!state_load(p, win_loop)) { fprintf(stderr, "load failed: %s\n", p); ExitProcess(2); } }
    if ((long)fr == test_save_at) state_request_save(test_save_path, NULL);
    if (!selftest_frames) { cheat_frame(ach_setting); ach_frame(); }
    if (playtest_frames) {               /* --playtest: the automatic player, unthrottled */
        extern void playtest_open(const char *); extern u16 playtest_pad(u64); extern int playtest_watch(u64), playtest_report(u64);
        static int opened; if (!opened) { opened = 1; playtest_open(playtest_log); }
        u16 pad = playtest_pad(fr); int bad = playtest_watch(fr);
        if (use_gl) {
            ppu_render_frame_w(fb, ext_cur); pad |= gui_frame(fb, FW);
            if (fr % 1500 == 1000 && fr < 90000) {               /* a look now and then: shotNNNNN.bmp next to the log's saves */
                int w, h; pf_size(&w, &h); u32 *px = malloc((size_t)w * h * 4);
                char pth[MAX_PATH * 2]; snprintf(pth, sizeof pth, "%s\\..\\shot%05d.bmp", save_dir, (int)fr);
                FILE *f = px ? fopen(pth, "wb") : NULL;
                if (f) {
                    ui_read_pixels(px, w, h);
                    BITMAPFILEHEADER bf = {0x4D42, 54 + (DWORD)w * h * 4, 0, 0, 54}; BITMAPINFOHEADER bi = {40, w, -h, 1, 32, 0, 0, 0, 0, 0, 0};
                    for (int i = 0; i < w * h; i++) px[i] = ((px[i] & 0xFF) << 16) | (px[i] & 0xFF00) | ((px[i] >> 16) & 0xFF);
                    fwrite(&bf, 14, 1, f); fwrite(&bi, 40, 1, f); fwrite(px, 4, (size_t)w * h, f); fclose(f);
                }
                free(px);
            }
        }
        if (!use_gl) { if (fr % 30 == 0) ppu_render_frame_w(fb, ext_cur); feat_frame(fb, FW); }       /* the auto-save gets played too */
        static s16 drop[2048]; while (sdsp_take(drop, 1024) > 0) {}
        S.joy_input[0] = pad;
        if (bad || (long)fr + 1 >= playtest_frames) ExitProcess(playtest_report(fr) ? 3 : 0);
        return;
    }
    if (selftest_frames) {               /* --selftest N out.bmp: run N frames unthrottled, save last frame */
        if ((long)fr + 1 < selftest_frames) return;
        ppu_render_frame_w(fb, ext_cur); write_bmp(selftest_out); ExitProcess(0);
    }
    if (wide_on) { int e = wide_ext_now(); if (e != ext_cur) { ext_cur = e; dsp4_wide_ext = e; } }   /* window resized */
    ppu_render_frame_w(fb, ext_cur);
    int ff = down(VK_TAB);
    audio_pump(ff || rewind_on());
    if (use_gl) {
        if (quick_load) { int n = quick_load; quick_load = 0; gui_load_slot(n); }
        S.joy_input[0] = gui_frame(fb, FW);
        if (!ff) pf_wait();
        int back = cheat_keys();
        if (rewind_on()) pf_wait();
        rewind_frame(ach_setting("cheat_keys") > 0, back, win_loop);        /* does not return when it goes back */
        return;
    }
    present_gdi();
    feat_frame(fb, FW);
    do {
        pump();
        static char shown[128]; char want[128]; const char *m = feat_message();
        snprintf(want, sizeof want, m ? APP " - %s" : APP, m);
        if (strcmp(shown, want)) { strcpy(shown, want); SetWindowTextA(hwnd, want); }
        if (quick_save) { int n = quick_save; quick_save = 0; feat_save(n, fb, FW); }
        if (quick_load) { int n = quick_load; quick_load = 0; paused = 0; next_frame.QuadPart = 0; feat_load(n < 0 ? 0 : n, win_loop); }
        S.joy_input[0] = read_players();
        if (ff && !paused) break;
        if (paused) { Sleep(15); next_frame.QuadPart = 0; } else pf_wait();
    } while (paused);
    int back = cheat_keys();
    if (rewind_on()) pf_wait();
    rewind_frame(ach_setting("cheat_keys") > 0, back, win_loop);
}

static int is_us(const u8 *p, size_t n) {
    if (n != 0x100000) return 0;
    u32 h = 0; for (size_t i = 0; i < n; i++) h = h * 31 + p[i];
    return h == 0x5A439F3F;
}
extern u8 *zip_find_rom(const u8 *z, size_t n, int (*ok)(const u8 *, size_t), size_t *size, int *why);     /* zip_rom.c */
static int rom_file_kind;                                /* the last file: 0 a plain one, 1 a zip without a ROM, 2 a zip we cannot read, 3 another archive */
static int load_rom_file(FILE *f) {
    rom_file_kind = 0;
    if (!f) return 0;
    u8 m[4] = {0}; size_t mg = fread(m, 1, 4, f);
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    if (mg == 4 && !memcmp(m, "PK\3\4", 4)) {               /* zipped: the right ROM anywhere inside */
        u8 *z = n > 0 && n <= 0x8000000 ? malloc(n) : NULL; size_t got = z ? fread(z, 1, n, f) : 0, rn = 0; fclose(f);
        rom_file_kind = 2;
        u8 *r = z && got == (size_t)n ? zip_find_rom(z, n, is_us, &rn, &rom_file_kind) : NULL;
        free(z); if (!r) return 0;
        free(S.rom); S.rom = r; S.romsize = (u32)rn; return 1;
    }
    if (mg == 4 && (!memcmp(m, "7z\xBC\xAF", 4) || !memcmp(m, "Rar!", 4))) { rom_file_kind = 3; fclose(f); return 0; }
    if (n % 1024 == 512) { fseek(f, 512, SEEK_SET); n -= 512; }   /* copier header */
    if (n < 0x8000 || n > 0x800000) { fclose(f); return 0; }        /* empty, a folder, or no SNES ROM at all */
    free(S.rom); S.rom = malloc(n); S.romsize = (u32)n;
    size_t got = S.rom ? fread(S.rom, 1, n, f) : 0; fclose(f);
    return got == (size_t)n;
}
static int load_rom(const char *path) { return load_rom_file(fopen(path, "rb")); }
static int load_rom_w(const wchar_t *path) { return load_rom_file(_wfopen(path, L"rb")); }
/* The port is the US release's code translated to C: another version, a hack or a bad dump runs that
   C against the wrong data. 1 MB and a checksum over every byte. */
static u32 rom_byte_sum(void) { u32 s = 0; for (u32 i = 0; i < S.romsize; i++) s += S.rom[i]; return s & 0xFFFF; }
static int rom_is_us(void) { return S.rom && is_us(S.rom, S.romsize); }

#ifdef TG_EMBED_ROM
extern const u8 tg_embedded_rom[], tg_embedded_rom_end[];         /* build/rom_embed.S */
static int load_embedded_rom(void) {
    size_t n = (size_t)(tg_embedded_rom_end - tg_embedded_rom);
    free(S.rom); S.rom = malloc(n); S.romsize = (u32)n;           /* a copy: the tuning options patch it */
    if (S.rom) memcpy(S.rom, tg_embedded_rom, n);
    return S.rom != NULL;
}
#endif

/* the first file in a folder that is the right ROM, whatever its name */
static int find_rom_in(const char *dir) {
    static const char *const ext[] = {"sfc", "smc", "swc", "fig", "bin", "zip"};
    for (int e = 0; e < 6; e++) {
        char pat[MAX_PATH * 2]; snprintf(pat, sizeof pat, "%s\\*.%s", dir, ext[e]);
        wchar_t wpat[MAX_PATH * 2]; MultiByteToWideChar(CP_ACP, 0, pat, -1, wpat, MAX_PATH * 2);
        wchar_t wdir[MAX_PATH * 2]; MultiByteToWideChar(CP_ACP, 0, dir, -1, wdir, MAX_PATH * 2);
        WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW(wpat, &fd); if (h == INVALID_HANDLE_VALUE) continue;
        do {
            if (fd.nFileSizeHigh || (e == 5 ? fd.nFileSizeLow > 0x2000000 : fd.nFileSizeLow != 0x100000 && fd.nFileSizeLow != 0x100200)) continue;
            wchar_t wp[MAX_PATH * 4]; _snwprintf(wp, MAX_PATH * 4 - 1, L"%ls\\%ls", wdir, fd.cFileName); wp[MAX_PATH * 4 - 1] = 0;
            if (load_rom_w(wp) && rom_is_us()) { FindClose(h); return 1; }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    return 0;
}

/* a copy of the loaded ROM in dir\rom, so the player is asked only once */
static void keep_rom(const char *dir) {
    char p[MAX_PATH * 2]; snprintf(p, sizeof p, "%s\\rom", dir); CreateDirectoryA(p, NULL);
    snprintf(p, sizeof p, "%s\\rom\\Top Gear 3000 (USA).sfc", dir);
    if (GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES) return;
    FILE *f = fopen(p, "wb"); if (f) { size_t w = fwrite(S.rom, 1, S.romsize, f); if (fclose(f) || w != S.romsize) remove(p); }
}

/* first run: ask for the ROM, check it and keep a copy */
static int pick_rom(const char *dir, int intro) {        /* intro: explain first (the start window has done that already) */
    const char *msg = APP " does not include the game: it needs your own copy of Top Gear 3000 (USA) for the "
                      "Super Nintendo, as a ROM file (.sfc, .smc, or a .zip with it inside).\n\nPress OK to choose the file. "
                      "It is checked and copied to the rom folder, so you are only asked once.";
    for (;;) {
        if (intro && MessageBoxA(hwnd, msg, APP, MB_ICONINFORMATION | MB_OKCANCEL) != IDOK) return 0;
        intro = 1;
        wchar_t file[MAX_PATH * 4] = L"";
        OPENFILENAMEW o = {0}; o.lStructSize = sizeof o; o.hwndOwner = hwnd; o.lpstrFile = file; o.nMaxFile = MAX_PATH * 4;
        o.lpstrFilter = L"SNES ROM (*.sfc, *.smc, *.swc, *.fig, *.zip)\0*.sfc;*.smc;*.swc;*.fig;*.zip\0All files\0*.*\0";
        o.lpstrTitle = L"Choose your Top Gear 3000 (USA) ROM"; o.Flags = OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR | OFN_HIDEREADONLY;
        if (!GetOpenFileNameW(&o)) return 0;
        int loaded = load_rom_w(file);
        if (loaded && rom_is_us()) {
            keep_rom(dir);
            return 1;
        }
        static char no[700];
        snprintf(no, sizeof no, "That file is not the right ROM.\n\nNeeded: Top Gear 3000 (USA), 1024 KB, SHA-1\n058aadf1ee719cb9e0c7333e665797f990a6381d\n\n"
                 "The European and Japanese versions, hacks and bad dumps do not work.%s\n\nPress OK to choose another file.",
                 rom_file_kind == 1 ? "\n\nThis zip has no SNES ROM in it." :
                 rom_file_kind == 2 ? "\n\nThis zip could not be read (password or unusual packing). Unzip it and choose the ROM itself." :
                 rom_file_kind == 3 ? "\n\nThis is a 7z or RAR archive. Unpack it and choose the ROM itself (zip files work as they are)." :
                 loaded && S.romsize == 0x100000 ? "\n\nThis one has the right size, but other contents." : "");
        msg = no;
    }
}

static int ask_for_rom(const char *dir) { return pick_rom(dir, 1); }

/* what the start window asks for (see GuiPlatform.start) */
static int rom_ready; static char rom_dir[MAX_PATH];
extern int shortcut_exists(void), shortcut_on_desktop(void);
static int pf_start(const char *what) {
#ifdef TG_EMBED_ROM
    if (!strcmp(what, "rom")) return 2;
#endif
    if (!strcmp(what, "rom")) return rom_ready;
    if (!strcmp(what, "choose_rom")) { if (pick_rom(rom_dir, 0)) rom_ready = 1; next_frame.QuadPart = 0; return rom_ready; }
    if (!strcmp(what, "shortcut")) return shortcut_exists();
    if (!strcmp(what, "make_shortcut")) return shortcut_on_desktop();
    return 0;
}

/* can files be made in this folder? */
static int dir_writable(const char *dir) {
    char p[MAX_PATH * 2]; snprintf(p, sizeof p, "%s\\write_test.tmp", dir);
    FILE *f = fopen(p, "wb"); if (!f) return 0;
    fclose(f); remove(p); return 1;
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmdline, int show) {
    (void)prev;
    dpi_init();
    char path[MAX_PATH * 2], exe[MAX_PATH], ui_root[MAX_PATH];
#ifdef TG_PUBLIC
    int readable = 1;
#else
    int readable = 0;
#endif
    int want_wide = 0, no_gl = 0;
    while (cmdline && *cmdline == ' ') cmdline++;
    for (;;) {                                   /* switches; test switches: --save-at F file, --load file, --selftest N out.bmp */
        if (!strncmp(cmdline, "--save-at ", 10)) { int k = 0; sscanf(cmdline + 10, "%ld %259s%n", &test_save_at, test_save_path, &k); cmdline += 10 + k; }
        else if (!strncmp(cmdline, "--load ", 7)) { int k = 0; sscanf(cmdline + 7, "%259s%n", test_load_path, &k); cmdline += 7 + k; }
        else if (!strncmp(cmdline, "--readable", 10)) { readable = 1; cmdline += 10; }
        else if (!strncmp(cmdline, "--wide", 6)) { want_wide = 1; cmdline += 6; }
        else if (!strncmp(cmdline, "--gdi", 5)) { no_gl = 1; cmdline += 5; }
        else break;
        while (*cmdline == ' ') cmdline++;
    }
    if (cmdline && !strncmp(cmdline, "--selftest ", 11)) {
        sscanf(cmdline + 11, "%ld %259s", &selftest_frames, selftest_out);
        cmdline = "";
    } else if (cmdline && !strncmp(cmdline, "--playtest", 10)) {
        int k = !strncmp(cmdline, "--playtest-ui ", 14) ? 14 : 11;
        playtest_ui = k == 14; sscanf(cmdline + k, "%ld %259s", &playtest_frames, playtest_log);
        cmdline = "";
    }
    int quiet = selftest_frames || playtest_frames;
    GetModuleFileNameA(NULL, exe, MAX_PATH); { char *sl = strrchr(exe, '\\'); if (sl) *sl = 0; }
    /* The same folder through the wide API: a name the ANSI code page cannot spell (another script)
       comes back from the A functions with '?' in it, and a very long one gets cut. Then the ROM is
       opened by its wide name and everything else (ui, ini, saves) relative to the exe's folder. */
    wchar_t wexe[MAX_PATH * 2]; int exe_lossy = 0;
    { DWORD wn = GetModuleFileNameW(NULL, wexe, MAX_PATH * 2);
      if (wn > 0 && wn < MAX_PATH * 2) {
          wchar_t *ws = wcsrchr(wexe, L'\\'); if (ws) *ws = 0;
          char tmp[MAX_PATH]; BOOL lossy = FALSE;
          if (!WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, wexe, -1, tmp, sizeof tmp, NULL, &lossy) || lossy || strlen(tmp) > MAX_PATH - 40) exe_lossy = 1;
      } }
    int rom_ok = 0;
    if (cmdline && *cmdline) {
        snprintf(path, sizeof path, "%s", cmdline);
        if (path[0] == '"') { memmove(path, path + 1, strlen(path)); char *q = strchr(path, '"'); if (q) *q = 0; }
        rom_ok = load_rom(path);
        if (!rom_ok) {          /* the ANSI command line loses characters outside the code page: the wide one */
            int ac = 0; wchar_t **av = CommandLineToArgvW(GetCommandLineW(), &ac);
            if (av) {
                int i = 1;
                while (i < ac && av[i][0] == L'-' && av[i][1] == L'-') i += !wcscmp(av[i], L"--save-at") ? 3 : !wcscmp(av[i], L"--load") ? 2 : 1;
                if (i < ac) {
                    wchar_t wp[MAX_PATH * 4]; wp[0] = 0;
                    for (int k = i; k < ac; k++) { if (k > i) wcsncat(wp, L" ", MAX_PATH * 4 - 1 - wcslen(wp)); wcsncat(wp, av[k], MAX_PATH * 4 - 1 - wcslen(wp)); }
                    rom_ok = load_rom_w(wp);
                }
                LocalFree(av);
            }
        }
    }
    if (exe_lossy && SetCurrentDirectoryW(wexe)) strcpy(exe, ".");
    /* settings, saves and the ROM copy: next to the exe, or in the user's folder when that is read-only */
    char data[MAX_PATH]; snprintf(data, sizeof data, "%s", exe);
    if (!dir_writable(exe)) {
        const char *ad = getenv("APPDATA");
        if (ad && strlen(ad) < MAX_PATH - 40) { snprintf(data, sizeof data, "%s\\TopGear3KRevival", ad); CreateDirectoryA(data, NULL); }
    }
    if (playtest_frames) {                       /* never touches the player's saves and settings */
        const char *t = getenv("TEMP"); snprintf(data, sizeof data, "%.200s\\tg3k_playtest", t ? t : "."); CreateDirectoryA(data, NULL);
        char old[MAX_PATH * 2]; snprintf(old, sizeof old, "%s\\saves\\auto.sav", data); remove(old); snprintf(old, sizeof old, "%s\\tg3000.ini", data); remove(old);
    }
    snprintf(save_dir, sizeof save_dir, "%s\\saves", data); snprintf(ini_path, sizeof ini_path, "%s\\tg3000.ini", data);
    snprintf(ui_root, sizeof ui_root, "%s\\ui", exe);
#ifdef TG_EMBED_UI
    /* the modern UI is packed inside the exe: unpack it to a temp folder and load from there, so the
       download carries no loose UI files. A loose ui\ next to the exe still wins if present (dev). */
    if (!selftest_frames && GetFileAttributesA(ui_root) == INVALID_FILE_ATTRIBUTES) {
        extern int ui_unpack(const char *); extern void ui_unpack_sweep(const char *);
        const char *tmp = getenv("TEMP"); if (!tmp) tmp = getenv("TMP"); if (!tmp) tmp = ".";
        ui_unpack_sweep(tmp);                     /* clear any folders left by a previous abrupt exit */
        snprintf(ui_tmp_dir, sizeof ui_tmp_dir, "%s\\tg3k_ui_%lu", tmp, (unsigned long)GetCurrentProcessId());
        if (ui_unpack(ui_tmp_dir)) { snprintf(ui_root, sizeof ui_root, "%s", ui_tmp_dir); atexit(ui_tmp_cleanup); }
        else ui_tmp_dir[0] = 0;
    }
#endif
    int given = cmdline && *cmdline;
    int can_launch = !given && !no_gl && !gui_is_stub && !quiet, rom_later = 0;
#ifdef TG_EMBED_ROM
    if (!rom_ok) { rom_ok = load_embedded_rom(); given = 0; }
#else
    if (!rom_ok || !rom_is_us()) {
        int had = rom_ok;
        const char *const dirs[] = {"%s\\rom", "%s", "%s\\..\\rom"};
        int found = 0;
        if (!given) {
            for (int i = 0; i < 3 && !found; i++) { char d[MAX_PATH * 2]; snprintf(d, sizeof d, dirs[i], exe); found = find_rom_in(d); }
            if (!found && strcmp(data, exe)) { char d[MAX_PATH * 2]; snprintf(d, sizeof d, "%s\\rom", data); found = find_rom_in(d); }
        }
        if (found) rom_ok = 1;
        else if (quiet) { fprintf(stderr, "no usable Top Gear 3000 (USA) ROM found\n"); return 1; }
#ifdef TG_PUBLIC
        else if (can_launch) { (void)had; rom_later = 1; rom_ok = 0; }           /* the start window asks for it */
        else { (void)had; if (!ask_for_rom(data)) return 1; rom_ok = 1; }
#else
        else if (!had) { if (!ask_for_rom(data)) return 1; rom_ok = 1; }      /* a developer build may run another ROM given by hand */
#endif
    }
#endif
    if (!rom_later && (!rom_ok || (given && !rom_is_us()))) {
        char msg[1200];
        snprintf(msg, sizeof msg, "This file is not the Top Gear 3000 (USA) ROM this port was made from:\n%s\n\n"
                 "This file: %u KB, checksum %04X. Other versions, hacks and bad dumps will not run correctly and may crash.\n\nRun it anyway?",
                 path, (unsigned)(S.romsize / 1024), (unsigned)rom_byte_sum());
        if (!rom_ok || MessageBoxA(NULL, msg, APP, MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2) != IDYES) return 1;
    }

#if defined(TG_PUBLIC) && !defined(TG_EMBED_ROM)
    if (!quiet && given && rom_is_us()) keep_rom(data);      /* started by a launcher: a shortcut straight to the exe then works too */
#endif
#if defined(TG_PUBLIC) || defined(TG_EMBED_ROM)
    if (!quiet && !given && !can_launch) { extern void shortcut_offer(const char *); shortcut_offer(data); }
#endif

    WNDCLASSA wc = {0};
    wc.style = CS_OWNDC; wc.lpfnWndProc = wndproc; wc.hInstance = inst; wc.lpszClassName = "TG3000";
    wc.hCursor = LoadCursor(NULL, IDC_ARROW); wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    wc.hIcon = LoadIconA(inst, MAKEINTRESOURCEA(1)); if (!wc.hIcon) wc.hIcon = LoadIcon(NULL, IDI_APPLICATION);
    RegisterClassA(&wc);
    hwnd = CreateWindowA("TG3000", APP, WSTYLE,
                         CW_USEDEFAULT, CW_USEDEFAULT, 1024, 768, NULL, NULL, inst, NULL);
    bmi.bmiHeader.biSize = sizeof bmi.bmiHeader;
    bmi.bmiHeader.biWidth = 256; bmi.bmiHeader.biHeight = -224;
    bmi.bmiHeader.biPlanes = 1; bmi.bmiHeader.biBitCount = 32; bmi.bmiHeader.biCompression = BI_RGB;
    timeBeginPeriod(1);
    QueryPerformanceFrequency(&freq);

    if (!gui_is_stub && !selftest_frames && (!playtest_frames || playtest_ui) && !no_gl && gl_init()) {
        GuiPlatform pf = {pf_poll, pf_swap, pf_wait, pf_size, pf_apply, pf_quit, win_loop, save_dir, ini_path, pf_raw, pf_mouse, pf_start};
        use_gl = gui_init(ui_root, gl_getproc, &pf);
        if (!use_gl && !quiet && !gui_is_stub) MessageBoxA(hwnd, "The shader UI could not start (ui folder missing or OpenGL 3.3 unavailable).\nRunning without menus.", APP, MB_ICONWARNING);
    }
    if (!selftest_frames) { extern void prog_init(void); ach_init(save_dir, TG_VERSION, ach_setting, ach_line); prog_init(); }
    if (can_launch && !use_gl) { extern void shortcut_offer(const char *); shortcut_offer(data); }
    if (rom_later && !use_gl) { if (!ask_for_rom(data)) return 1; rom_later = 0; }
    /* the start window: look, display, game options, ROM. Skipped when a launcher passed the ROM or the
       player switched it off (Shift held while starting brings it back) */
    if (use_gl && can_launch && (rom_later || gui_get("launcher") > 0 || (GetAsyncKeyState(VK_SHIFT) & 0x8000))) {
        rom_ready = !rom_later; snprintf(rom_dir, sizeof rom_dir, "%s", data);
        in_launcher = 1; pad_init(); wide_on = 1; scale = 3; resize_window(); ShowWindow(hwnd, show); SetForegroundWindow(hwnd);
        audio_init();                            /* the start window has sounds too */
        gui_launcher();
        in_launcher = 0; next_frame.QuadPart = 0;
        if (!rom_ready) { if (!ask_for_rom(data)) return 1; }        /* only if the start window itself failed */
    }
    if (use_gl) {
        scale = (int)gui_get("scale"); if (scale < 1) scale = 3;
        volume = (float)gui_get("volume");
        set_wide(want_wide || gui_get("wide") > 0);
        if (want_wide) gui_set("wide", 1);
    } else {
        if (!selftest_frames) {                  /* no enhanced interface: the port's own settings (features.c) */
            feat_init(save_dir, ini_path);
            scale = (int)feat_get("scale"); if (scale < 1 || scale > 8) scale = 3;
            volume = (float)feat_get("volume"); if (!(volume >= 0 && volume <= 1)) volume = 1;
        }
        set_wide(want_wide || (!selftest_frames && feat_get("wide") > 0));
    }
    resize_window();
    set_wide(wide_on);                           /* the side width follows the window's final size */
    if (!quiet) ShowWindow(hwnd, show); else if (playtest_ui) ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    if ((use_gl ? gui_get("fullscreen") : feat_get("fullscreen")) > 0) set_fullscreen(1);
    if (!quiet) { audio_init(); pad_init(); }

    /* default: generated C in charge (cycle-exact with the original).
       --readable: the readable translations (port/src) run everything - boot, both
       game threads (one fiber each) and the interrupt handlers - with no interpreter */
    _putenv("HOOKS=on");
    _putenv("HAND=0");
    if (readable) { _putenv("RD=1"); _putenv("GEN=0"); }
    for (int i = 0; i < 0x20000; i++) S.wram[i] = 0x55;
    apu_reset(); dsp4_reset(); cpu_reset(&C);
    if (!use_gl && !selftest_frames) feat_tweaks();
    frame_end_cb = on_frame;
    hooks_init();
    if (use_gl) gui_toast("ESC: MENU");
    win_loop();
}
