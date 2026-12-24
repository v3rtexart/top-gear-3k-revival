/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <time.h>
/* Scanline PPU renderer: BG modes 0/1/3/7 + sprites, priorities, brightness.
   Uses per-line register snapshots so HDMA effects show up. */
#include "snes.h"
#include <string.h>
#include <stdlib.h>

static const u8 *R;   /* current line regs */
static u16 *OFS;

static u8 VR[0x10000];          /* VRAM as of the line being drawn (see vram_journal in snes.h) */
static u16 vram16(u32 waddr) { waddr &= 0x7FFF; return VR[waddr * 2] | (VR[waddr * 2 + 1] << 8); }

static int tile_pixel(u32 charbase_w, int tile, int bpp, int x, int y) {
    u32 base = (charbase_w + tile * 4 * bpp) & 0x7FFF;
    int c = 0, s = 7 - x;
    for (int pl = 0; pl < bpp; pl += 2) {
        u16 w = vram16(base + y + pl * 4);
        c |= ((w >> s) & 1) << pl;
        c |= ((w >> (8 + s)) & 1) << (pl + 1);
    }
    return c;
}

/* returns color index into CGRAM (0 = transparent) and priority via *pri */
static int bg_pixel(int bg, int bpp, int x, int line, int *pri, int palbase) {
    u8 sc = R[0x07 + bg];
    u32 mapbase = (sc & 0xFC) << 8;
    int big = (R[0x05] >> (4 + bg)) & 1, tsz = big ? 16 : 8;
    u32 charbase = ((R[0x0B + (bg >> 1)] >> ((bg & 1) * 4)) & 0xF) << 12;
    int px = (x + OFS[bg * 2]) & 0x3FF, py = (line + OFS[bg * 2 + 1]) & 0x3FF;
    int tx = px / tsz, ty = py / tsz;
    int mw = (sc & 1) ? 64 : 32, mh = (sc & 2) ? 64 : 32;
    tx &= mw - 1; ty &= mh - 1;
    u32 m = mapbase;
    if (tx >= 32) { m += 0x400; tx -= 32; }
    if (ty >= 32) { m += (mw == 64) ? 0x800 : 0x400; ty -= 32; }
    u16 e = vram16(m + ty * 32 + tx);
    int tile = e & 0x3FF, pal = (e >> 10) & 7, hf = e & 0x4000, vf = e & 0x8000;
    *pri = (e >> 13) & 1;
    int fx = px % tsz, fy = py % tsz;
    if (hf) fx = tsz - 1 - fx;
    if (vf) fy = tsz - 1 - fy;
    if (big) { tile += (fx >> 3) + ((fy >> 3) << 4); fx &= 7; fy &= 7; }
    int ci = tile_pixel(charbase, tile & 0x3FF, bpp, fx, fy);
    if (!ci) return 0;
    if (bpp == 8) return ci;
    return palbase + pal * (1 << bpp) + ci;
}

static int m7_pixel(int x, int line) {
    s16 *m = S.linem7[line];
    int a = m[0], b = m[1], cc = m[2], d = m[3];
    int cx = ((s16)((u16)m[4] << 3)) >> 3, cy = ((s16)((u16)m[5] << 3)) >> 3;   /* 13-bit sign extend (no shift of a negative value) */
    int hofs = ((s16)(OFS[0] << 6)) >> 6, vofs = ((s16)(OFS[1] << 6)) >> 6;
    int sx = x, sy = line;
    int X = ((a * (sx + hofs - cx)) + (b * (sy + vofs - cy))) / 256 + cx;
    int Y = ((cc * (sx + hofs - cx)) + (d * (sy + vofs - cy))) / 256 + cy;
    if ((R[0x1A] & 0xC0) == 0x80 && (X < 0 || X >= 1024 || Y < 0 || Y >= 1024)) return 0;
    X &= 1023; Y &= 1023;
    int tile = VR[((Y >> 3) * 128 + (X >> 3)) * 2];
    return VR[(tile * 64 + (Y & 7) * 8 + (X & 7)) * 2 + 1];
}

static const int objsz[8][2][2] = {
    {{8,8},{16,16}},{{8,8},{32,32}},{{8,8},{64,64}},{{16,16},{32,32}},
    {{16,16},{64,64}},{{32,32},{64,64}},{{16,32},{32,64}},{{16,32},{32,32}}};

static const u8 *OAM;
u8 ppu_obj_skip[128]; void (*ppu_before)(int ext);
#define MAXEXT 128
#define MAXW (256 + 2 * MAXEXT)
int ppu_obj_wide;    /* the game has been patched to place sprites in the side areas (9-bit X 256.. = right side) */
/* col/pri are indexed by x + ext, for x in [-ext, 256 + ext) */
extern int ppu_obj_rect_mode, ppu_obj_rect_n, ppu_obj_rects[8][4], ppu_obj_rect_maxidx;
/* VS in widescreen: two views side by side (each 120 + ext wide, 16 between them), every one with its own road
   layer (BG1 left, BG2 right) and its own sprites (dsp4.c tells them apart by x) */
static int vs_wide;
extern int dsp4_vs_ext; int dsp4_vs_shift(int e);
static int vs_gx(int i, int ext) {      /* picture column -> the game's own column */
    int vw = 120 + ext, h = ext / 2;
    return i < vw ? i - h : i < vw + 16 ? 120 + i - vw : 136 + i - vw - 16 - h;
}
static void sprites_line(int line, int *col, int *pri, int ext) {
    u8 obsel = R[0x01];
    u32 base = (obsel & 7) << 13, gap = (((obsel >> 3) & 3) + 1) << 12;
    int W = 256 + 2 * ext;
    for (int x = 0; x < W; x++) { col[x] = 0; pri[x] = -1; }
    for (int i = 127; i >= 0; i--) {
        if (ppu_obj_skip[i]) continue;
        const u8 *o = &OAM[i * 4];
        u8 hi = (OAM[0x200 + i / 4] >> ((i & 3) * 2)) & 3;
        int raw = o[0] | ((hi & 1) << 8), sx = raw >= 256 ? raw - 512 : raw;
        if (ppu_obj_wide && ext && raw >= 256 && raw < 256 + ext) sx = raw;    /* right side area */
        int xoff = ext, xmin = -ext, xmax = 256 + ext;
        if (vs_wide) {
            int e = (ext + 1) / 2, h = ext / 2, vw = 120 + ext;
            if (raw > 120 + e && raw <= 256 + e + dsp4_vs_shift(e)) { sx = raw - dsp4_vs_shift(e); xoff = vw + 16 + h - 136; xmin = 136 - h; xmax = xmin + vw; }
            else { sx = raw >= 256 ? raw - 512 : raw; xoff = h; xmin = -h; xmax = xmin + vw; }
        }
        int sy = o[1], tile = o[2] | ((o[3] & 1) << 8), attr = o[3];
        int w = objsz[obsel >> 5][hi >> 1][0], h = objsz[obsel >> 5][hi >> 1][1];
        if (ppu_obj_rect_mode) {      /* HUD sprites: the first few OAM entries lying wholly inside a rect */
            int in = 0;
            if (i < ppu_obj_rect_maxidx) for (int k = 0; k < ppu_obj_rect_n && !in; k++) { const int *r = ppu_obj_rects[k];
                in = sx >= r[0] && sx + w <= r[0] + r[2] && sy >= r[1] && sy + h <= r[1] + r[3]; }
            if (in == (ppu_obj_rect_mode == 1)) continue;
        }
        int ry = (line - sy) & 0xFF;
        if (ry >= h) continue;
        if (attr & 0x80) ry = h - 1 - ry;
        for (int x = 0; x < w; x++) {
            int X = sx + x; if (X < xmin || X >= xmax) continue;
            int rx = (attr & 0x40) ? w - 1 - x : x;
            int t = tile;
            int tt = ((t & 0xF0) + ((ry >> 3) << 4)) & 0xF0;
            tt |= ((t & 0x0F) + (rx >> 3)) & 0x0F;
            tt |= t & 0x100;
            u32 cb = base + ((tt & 0x100) ? gap : 0);
            int ci = tile_pixel(cb, tt & 0xFF, 4, rx & 7, ry & 7);
            if (!ci) continue;
            col[X + xoff] = 128 + ((attr >> 1) & 7) * 16 + ci;
            pri[X + xoff] = (attr >> 4) & 3;
        }
    }
}

static u32 rgb15(int r, int g, int b, int bright) {
    r = r * bright / 15; g = g * bright / 15; b = b * bright / 15;
    return 0xFF000000 | ((b * 255 / 31) << 16) | ((g * 255 / 31) << 8) | (r * 255 / 31);
}

/* window mask for one layer (0-3 BG, 4 OBJ, 5 colour window) at every x */
static void window_line(int layer, u8 *mask) {
    u8 sel = layer < 4 ? R[0x23 + (layer >> 1)] >> ((layer & 1) * 4) : R[0x25] >> ((layer - 4) * 4);
    int logic = layer < 4 ? (R[0x2A] >> (layer * 2)) & 3 : (R[0x2B] >> ((layer - 4) * 2)) & 3;
    int e1 = sel & 2, i1 = sel & 1, e2 = sel & 8, i2 = sel & 4;
    int l1 = R[0x26], r1 = R[0x27], l2 = R[0x28], r2 = R[0x29];
    for (int x = 0; x < 256; x++) {
        int w1 = (x >= l1 && x <= r1) ^ (i1 != 0), w2 = (x >= l2 && x <= r2) ^ (i2 != 0), m;
        if (e1 && e2) m = logic == 0 ? (w1 | w2) : logic == 1 ? (w1 & w2) : logic == 2 ? (w1 ^ w2) : !(w1 ^ w2);
        else if (e1) m = w1; else if (e2) m = w2; else m = 0;
        mask[x] = m;
    }
}

/* layer ids: 0-3 BG1-4, 4 OBJ, 5 backdrop */
typedef struct { int ci, z, layer; } Px;

/* ext > 0: widescreen. The picture is 256 + 2*ext wide; screen column x runs from -ext to
   255 + ext. BG layers simply continue (their maps are wider than the screen), windows and
   colour math outside the original 256 columns use the nearest edge column. */
int ppu_ext_override = -1;   /* >= 0: force this ext for the current frame (pillarbox screens) */
/* front-end overrides (the shader UI replaces parts of the game's own display):
   ppu_hide_layers: TM/TS bits to switch off (bit 2 = BG3: the race HUD)
   ppu_obj_rects:   OAM entries below ppu_obj_rect_maxidx lying wholly inside these rects (SNES px:
                    x, y, w, h) are hidden (mode 1) or the only ones kept (mode 2). Per pixel was
                    wrong: tall roadside objects and cars crossing the map area lost pieces.
   ppu_transparent: pixels that would show the backdrop come out with alpha 0 */
int ppu_hide_layers, ppu_obj_rect_mode, ppu_obj_rect_n, ppu_transparent;
int ppu_alpha_index;   /* with ppu_transparent: alpha = CGRAM index of the visible pixel (1..255), 0 = nothing */
int ppu_obj_rects[8][4];
int ppu_obj_rect_maxidx = 4;   /* the race HUD's map sprites are OAM 0 (player marker) and 1 (start line) */
#define CAND(L, Z, CI) if ((en & (1 << (L))) && !((wm & (1 << (L))) && win[L][wx]) && (CI) && (Z) > best.z) { best.ci = (CI); best.z = (Z); best.layer = (L); }

/* Layer captures, made during the normal frame render instead of extra full renders:
   ppu_cap[k] (W x 224) receives the picture made of only the layers in ppu_cap_mask[k]
   (bit 0-3 BG1-4, bit 4 OBJ), transparent where nothing of them shows (alpha = CGRAM index,
   0 = empty). ppu_cap_hudobj[k] = 1 uses the HUD sprite set (ppu_obj_rects kept, mode 2)
   instead of the picture's. Layers hidden from the picture (ppu_hide_layers) still capture. */
#define NCAP 8
u32 *ppu_cap[NCAP]; int ppu_cap_mask[NCAP], ppu_cap_hudobj[NCAP];
int ppu_cap_w; u64 ppu_cap_frame = ~0ull;   /* width and emulated frame of the last capture (first render of a frame only) */
typedef struct {
    int mode, nbg, bg3top, tmw, tsw, cgwsel, cgadsub, fr, fg, fb, bright;
    const u8 *CG;
} LineCtx;
static u32 compose_px(const LineCtx *L, int i, int wx, int tm, int ts, int (*bgc)[MAXW], int (*bgp)[MAXW],
                      const int *scol, const int *spri, u8 win[6][256], int transparent, int alpha_index) {
    Px scr[2];
    for (int s = 0; s < 2; s++) {
        int en = s ? ts : tm, wm = s ? L->tsw : L->tmw;
        Px best = { 0, -1, 5 };
        if (L->mode == 7) { CAND(0, 4, bgc[0][i]); }
        else {
            CAND(0, bgp[0][i] ? 20 : 14, bgc[0][i]);
            CAND(1, bgp[1][i] ? 18 : 12, bgc[1][i]);
            if (L->nbg > 2) { CAND(2, bgp[2][i] ? (L->bg3top ? 26 : 8) : 4, bgc[2][i]); }
            if (L->nbg > 3) { CAND(3, bgp[3][i] ? 7 : 2, bgc[3][i]); }
        }
        if (spri[i] >= 0) { static const int sz[4] = { 6, 10, 16, 22 }; CAND(4, sz[spri[i]], scol[i]); }
        scr[s] = best;
    }
    const u8 *CG = L->CG;
    Px m = scr[0];
    u16 c = CG[m.ci * 2] | (CG[m.ci * 2 + 1] << 8);
    int r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;
    int cw = win[5][wx], cgwsel = L->cgwsel, cgadsub = L->cgadsub;
    int clip = (cgwsel >> 6) & 3, prevent = (cgwsel >> 4) & 3;
    int black = clip == 3 || (clip == 2 && cw) || (clip == 1 && !cw);
    int mathok = !(prevent == 3 || (prevent == 1 && !cw) || (prevent == 2 && cw));
    if (black) r = g = b = 0;
    int lay_en = m.layer == 4 ? ((cgadsub & 0x10) && scol[i] >= 192) : (cgadsub >> m.layer) & 1;
    if (mathok && lay_en) {
        int ar = L->fr, ag = L->fg, ab = L->fb, half = (cgadsub & 0x40) && !black;
        if (cgwsel & 2) {
            if (scr[1].layer != 5) { u16 sc = CG[scr[1].ci * 2] | (CG[scr[1].ci * 2 + 1] << 8); ar = sc & 31; ag = (sc >> 5) & 31; ab = (sc >> 10) & 31; }
            else half = 0;
        }
        if (cgadsub & 0x80) { r -= ar; g -= ag; b -= ab; if (r < 0) r = 0; if (g < 0) g = 0; if (b < 0) b = 0; if (half) { r >>= 1; g >>= 1; b >>= 1; } }
        else { r += ar; g += ag; b += ab; if (half) { r >>= 1; g >>= 1; b >>= 1; } if (r > 31) r = 31; if (g > 31) g = 31; if (b > 31) b = 31; }
    }
    u32 o = rgb15(r, g, b, L->bright);
    if (transparent && m.layer == 5) return 0;
    if (alpha_index) o = (o & 0xFFFFFF) | ((u32)(m.ci ? m.ci : 1) << 24);
    return o;
}

/* main-screen pick only (no colour math): the layer and colour index on top among 'en' */
static inline u32 pick_px(const LineCtx *L, int i, int wx, int en, int (*bgc)[MAXW], int (*bgp)[MAXW],
                          const int *scol, const int *spri, u8 win[6][256]) {
    int wm = L->tmw; Px best = { 0, -1, 5 };
    if (L->mode == 7) { CAND(0, 4, bgc[0][i]); }
    else {
        CAND(0, bgp[0][i] ? 20 : 14, bgc[0][i]);
        CAND(1, bgp[1][i] ? 18 : 12, bgc[1][i]);
        if (L->nbg > 2) { CAND(2, bgp[2][i] ? (L->bg3top ? 26 : 8) : 4, bgc[2][i]); }
        if (L->nbg > 3) { CAND(3, bgp[3][i] ? 7 : 2, bgc[3][i]); }
    }
    if (spri[i] >= 0) { static const int sz[4] = { 6, 10, 16, 22 }; CAND(4, sz[spri[i]], scol[i]); }
    if (best.layer == 5) return 0;
    u16 c = L->CG[best.ci * 2] | (L->CG[best.ci * 2 + 1] << 8);
    return (rgb15(c & 31, (c >> 5) & 31, (c >> 10) & 31, L->bright) & 0xFFFFFF) | ((u32)best.ci << 24);
}
int ppu_cap_full[NCAP], ppu_cap_rect[NCAP][4];   /* full colour (with colour math) only inside rect x0,y0,x1,y1 (SNES px) */
static void ppu_render_frame_wp(u32 *fb, int ext);
static void ppu_render_frame_w_(u32 *fb, int ext) {
    /* ppu_before (optional) may mark sprites in ppu_obj_skip that the front end draws itself. Only for the
       picture (the first render of a frame): save thumbnails and helper renders keep every sprite. */
    int mark = ppu_before && S.frame != ppu_cap_frame;
    if (mark) ppu_before(ext);
    ppu_render_frame_wp(fb, ext);
    if (mark) memset(ppu_obj_skip, 0, sizeof ppu_obj_skip);
}
void ppu_render_frame_w(u32 *fb, int ext) {       /* PERF=1: average time of the picture render */
    static int perf = -1; if (perf < 0) perf = getenv("PERF") != NULL;
    if (!perf) { ppu_render_frame_w_(fb, ext); return; }
    struct timespec a, b; clock_gettime(CLOCK_MONOTONIC, &a);
    int first = S.frame != ppu_cap_frame;
    ppu_render_frame_w_(fb, ext);
    clock_gettime(CLOCK_MONOTONIC, &b);
    static double t; static int n;
    if (first) { t += (b.tv_sec - a.tv_sec) * 1e3 + (b.tv_nsec - a.tv_nsec) / 1e6; if (++n % 300 == 0) { fprintf(stderr, "perf: picture render %.2f ms\n", t / 300); t = 0; } }
}
static void ppu_render_frame_wp(u32 *fb, int ext) {
    static int scol[MAXW], spri[MAXW];
    static int bgc[4][MAXW], bgp[4][MAXW];
    u8 win[6][256];
    if (ext > MAXEXT) ext = MAXEXT;
    if (ext < 0) ext = 0;            /* bgc[2][ext], col[X + ext] etc. index with ext */
    int W = 256 + 2 * ext;
    /* the side areas show the game only while it draws one full-width 3D view (the DSP-4
       widened it in the last couple of frames); every other screen gets black side bars */
    extern u64 dsp4_wide_frame, dsp4_split_frame;
    int active = ext && dsp4_wide_frame != ~0ull && S.frame - dsp4_wide_frame <= 8 &&
                 (dsp4_split_frame == ~0ull || dsp4_split_frame < dsp4_wide_frame);
    ppu_obj_wide = active;
    vs_wide = ext && dsp4_vs_ext == ext && (S.wram[1] | S.wram[2] << 8 | S.wram[3] << 16) == 0x839721;
    memcpy(VR, vram_frame_start, sizeof VR);
    int jn = 0;
    /* captures only on the frame's first render (the picture); thumbnails and helper renders skip them */
    u32 *cap_save[NCAP]; int capping = 0;
    for (int k = 0; k < NCAP; k++) { cap_save[k] = ppu_cap[k]; capping |= ppu_cap[k] != 0; }
    if (capping && S.frame == ppu_cap_frame) for (int k = 0; k < NCAP; k++) ppu_cap[k] = 0;
    else if (capping) { ppu_cap_frame = S.frame; ppu_cap_w = W; }
    for (int line = 0; line < 224; line++) {
        while (jn < vram_journal_n && vram_journal[jn].line <= line) { VR[vram_journal[jn].a] = vram_journal[jn].v; jn++; }
        int ln = line + 1 < 240 ? line + 1 : line;
        R = S.linereg[ln];
        OFS = S.linebgofs[ln];
        int bright = R[0x00] & 0xF, forced = R[0x00] & 0x80;
        u32 *out = fb + line * W;
        if (forced) { for (int x = 0; x < W; x++) out[x] = ppu_transparent ? 0 : 0xFF000000;
            for (int k = 0; k < NCAP; k++) if (ppu_cap[k]) memset(ppu_cap[k] + line * W, 0, W * 4);
            continue; }
        int mode = R[0x05] & 7, tm = R[0x2C], ts = R[0x2D], tmw = R[0x2E], tsw = R[0x2F];
        int cgwsel = R[0x30], cgadsub = R[0x31];
        int fr = R[0xF0], fg = R[0xF1], fbl = R[0xF2];
        int y = line + 1;
        OAM = S.lineoam[line];
        const u8 *CG = S.linecgram[ln];
        sprites_line(y, scol, spri, ext);
        { static int lo = -2; if (lo == -2) lo = getenv("LAYER_ONLY") ? (int)strtol(getenv("LAYER_ONLY"), 0, 16) : -1; if (lo >= 0) { tm &= lo; ts &= lo; } }
        int tm_all = tm, ts_all = ts, capused = 0, caphud = 0;
        int capline[NCAP];
        for (int k = 0; k < NCAP; k++) { capline[k] = ppu_cap[k] && (!ppu_cap_full[k] || (line >= ppu_cap_rect[k][1] && line < ppu_cap_rect[k][3]));
            if (capline[k]) { capused |= ppu_cap_mask[k] & (tm_all | ts_all); caphud |= ppu_cap_hudobj[k]; }
            else if (ppu_cap[k]) memset(ppu_cap[k] + line * W, 0, W * 4); }
        static int scol2[MAXW], spri2[MAXW];
        if (caphud) { int sm = ppu_obj_rect_mode; ppu_obj_rect_mode = ppu_obj_rect_n ? 2 : 0; sprites_line(y, scol2, spri2, ext);
            if (!ppu_obj_rect_n) for (int x = 0; x < W; x++) spri2[x] = -1; ppu_obj_rect_mode = sm; }
        tm &= ~ppu_hide_layers; ts &= ~ppu_hide_layers;
        int used = tm | ts | capused;
        int bpp[4] = { mode == 0 ? 2 : mode == 3 ? 8 : 4, mode == 0 ? 2 : 4, 2, 2 };
        int nbg = mode == 0 ? 4 : mode == 1 ? 3 : mode == 7 ? 1 : 2;
        for (int b = 0; b < 4; b++) {
            if (b >= nbg || !(used & (1 << b))) { memset(bgc[b], 0, sizeof bgc[b]); continue; }
            for (int i = 0; i < W; i++) {
                int p = 0, x = vs_wide ? vs_gx(i, ext) : i - ext;
                bgc[b][i] = mode == 7 ? m7_pixel(x, y) : bg_pixel(b, bpp[b], x, y, &p, mode == 0 ? b * 32 : 0);
                bgp[b][i] = p;
            }
        }
        if (vs_wide && mode == 1) {
            int vw = 120 + ext, h = ext / 2;
            for (int side = 0; side < 2; side++) {
                int a = side ? vw + 16 : 0, b = a + vw, l = a + h, r = l + 119, lay = side;      /* l..r: what the game shows */
                for (int i = a; i < b; i++) {
                    bgc[!lay][i] = 0;                                        /* the other view's road */
                    if (i <= l || i >= r) bgc[2][i] = 0;                     /* its numbers, and the frame's edge */
                }
                /* past the ends of the road picture the ground goes on, as above */
                #define GROUND_CI(c) ((c) >= 32 + 16 * lay && (c) < 48 + 16 * lay)
                for (int i = l - 1; i >= a; i--) if (!bgc[lay][i] && GROUND_CI(bgc[lay][i + 1])) { bgc[lay][i] = bgc[lay][i + 1]; bgp[lay][i] = bgp[lay][i + 1]; }
                for (int i = r + 1; i < b; i++) if (!bgc[lay][i] && GROUND_CI(bgc[lay][i - 1])) { bgc[lay][i] = bgc[lay][i - 1]; bgp[lay][i] = bgp[lay][i - 1]; }
                #undef GROUND_CI
            }
        }
        if (active && mode == 1) {
            /* race: BG3 is the HUD (a 256-px map that would repeat): centre only */
            for (int i = 0; i < ext; i++) { bgc[2][i] = 0; bgc[2][W - 1 - i] = 0; }
            bgc[2][ext] = bgc[2][ext + 255] = 0;      /* the HUD's 1-px frame at the old screen edges */
            /* BG1 holds only the strip of road texture under the 256 visible columns; past its
               ends the ground continues (always grass): carry each row's last texel outward.
               Only the ground's own palette (32-47): above the horizon some planets keep part of
               their backdrop art on BG1 as well, and an island at the edge of the screen was
               drawn out into stripes all the way across the side area. */
            #define GROUND_CI(c) ((c) >= 32 && (c) < 48)
            for (int i = ext - 1; i >= 0; i--) if (!bgc[0][i] && GROUND_CI(bgc[0][i + 1])) { bgc[0][i] = bgc[0][i + 1]; bgp[0][i] = bgp[0][i + 1]; }
            for (int i = 256 + ext; i < W; i++) if (!bgc[0][i] && GROUND_CI(bgc[0][i - 1])) { bgc[0][i] = bgc[0][i - 1]; bgp[0][i] = bgp[0][i - 1]; }
            #undef GROUND_CI
            /* BG2 (mountains) continues only on rows where it reaches the screen edge; elsewhere
               its map holds leftovers beyond the visible area */
            if (!bgc[1][ext]) for (int i = 0; i < ext; i++) bgc[1][i] = 0;
            if (!bgc[1][ext + 255]) for (int i = 256 + ext; i < W; i++) bgc[1][i] = 0;
        }
        for (int l = 0; l < 6; l++) window_line(l, win[l]);
        int bg3top = (mode == 1) && (R[0x05] & 8);
        LineCtx LC = { mode, nbg, bg3top, tmw, tsw, cgwsel, cgadsub, fr, fg, fbl, bright, CG };
        for (int i = 0; i < W; i++) {
            /* windows outside the 256 columns: take them from a few columns inside, because the
               game uses windows to hide the outermost screen columns themselves */
            int x = i - ext, wx = x < 0 ? (active ? 8 : 0) : x > 255 ? (active ? 247 : 255) : x;
            if (vs_wide) { x = vs_gx(i, ext); int right = i >= 120 + ext + 16;
                wx = i < 120 + ext ? (x < 1 ? 8 : x > 118 ? 111 : x) : right ? (x < 137 ? 144 : x > 254 ? 247 : x) : x; }
            if (active && (x == 0 || x == 255)) wx = x ? 254 : 1;      /* the game masks the edge columns too */
            { static int dx = -999, dy; if (dx == -999) { dx = -998; const char *e = getenv("PIXDBG"); if (e) sscanf(e, "%d,%d", &dx, &dy); }
              if (x == dx && line == dy) { fprintf(stderr, "[pix] f %d x %d y %d: bg1 %d (%04X) bg2 %d bg3 %d obj %d | tm %02X tmw %02X cgw %02X cga %02X fixed %d,%d,%d\n",
                  (int)S.frame, x, line, bgc[0][i], CG[bgc[0][i] * 2] | CG[bgc[0][i] * 2 + 1] << 8, bgc[1][i], bgc[2][i], scol[i], tm, tmw, cgwsel, cgadsub, fr, fg, fbl);
                  for (int yy = 100; yy < 224; yy += 8) fprintf(stderr, " L%d:%04X", yy, S.linecgram[yy][bgc[0][i] * 2] | S.linecgram[yy][bgc[0][i] * 2 + 1] << 8); fprintf(stderr, "\n"); } }
            out[i] = compose_px(&LC, i, wx, tm, ts, bgc, bgp, scol, spri, win, ppu_transparent, ppu_alpha_index);
            for (int k = 0; k < NCAP; k++) if (capline[k]) {
                int mk = ppu_cap_mask[k];
                const int *sc = ppu_cap_hudobj[k] ? scol2 : scol, *sp = ppu_cap_hudobj[k] ? spri2 : spri;
                u32 o = 0;
                if (!ppu_cap_full[k]) o = pick_px(&LC, i, wx, tm_all & mk, bgc, bgp, sc, sp, win);
                else if (x >= ppu_cap_rect[k][0] && x < ppu_cap_rect[k][2]) o = compose_px(&LC, i, wx, tm_all & mk, ts_all & mk, bgc, bgp, sc, sp, win, 1, 1);
                ppu_cap[k][line * W + i] = o;
            }
        }
        if (ext && !active && !vs_wide) for (int i = 0; i < ext; i++) out[i] = out[W - 1 - i] = ppu_transparent ? 0 : 0xFF000000;   /* side bars */
        if (ext && !active && !vs_wide) for (int k = 0; k < NCAP; k++) if (ppu_cap[k]) for (int i = 0; i < ext; i++) ppu_cap[k][line * W + i] = ppu_cap[k][line * W + W - 1 - i] = 0;
        if (vs_wide && !ppu_transparent) for (int side = 0; side < 2; side++) {      /* the same border rows, per view */
            int vw = 120 + ext, a = side ? vw + 16 : 0, l = a + ext / 2, blank = 1;
            for (int i = l + 1; i < l + 119 && blank; i++) if ((out[i] & 0xFFFFFF) != 0) blank = 0;
            if (blank) for (int i = a; i < a + vw; i++) out[i] = 0xFF000000;
        }
        if (ext && active && !ppu_transparent) {        /* rows the game blanks (top and bottom border) stay black full width */
            int blank = 1; for (int i = ext + 1; i < ext + 255 && blank; i++) if ((out[i] & 0xFFFFFF) != 0) blank = 0;
            if (blank) for (int i = 0; i < W; i++) out[i] = 0xFF000000;
        }
    }
    for (int k = 0; k < NCAP; k++) ppu_cap[k] = cap_save[k];
}

void ppu_render_frame(u32 *fb) { ppu_render_frame_w(fb, 0); }
