/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Features that belong to the port itself, not to any interface: settings that are remembered, key and
 * pad remapping, save states, the auto-save, and two game tweaks. Used whenever the game runs with its
 * original display (the open build always, the release with --gdi). Same tg3000.ini and the same save
 * files as the enhanced build, so a player can move between the two; keys this file does not know are
 * kept as they are. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "../emu/snes.h"
#include "features.h"
#include "achieve.h"

extern void state_request_save(const char *path, const u32 *thumb);
extern int state_load(const char *path, void (*loop)(void));
extern int state_peek(const char *path, u64 *frame, u32 *thumb);
extern int state_pending, state_last_result;
extern int (*state_romsum_alt)(u32 sum);
extern int callstack_scan(u32 *targets, u32 *sites, int max);

static char ini[MAX_PATH], saves[MAX_PATH];
static char msg[80]; static DWORD msg_until;
void feat_say(const char *m) { snprintf(msg, sizeof msg, "%s", m); msg_until = GetTickCount() + 2500; }
const char *feat_message(void) { return msg[0] && (LONG)(GetTickCount() - msg_until) < 0 ? msg : NULL; }

/* ---- settings: "key=value" lines ---- */
#define NSET 48
static struct { char key[32], val[200]; } set[NSET]; static int nset;
static int find(const char *k) { for (int i = 0; i < nset; i++) if (!strcmp(set[i].key, k)) return i; return -1; }
static void put(const char *k, const char *v) {
    int i = find(k); if (i < 0) { if (nset >= NSET) return; i = nset++; snprintf(set[i].key, sizeof set[i].key, "%s", k); }
    snprintf(set[i].val, sizeof set[i].val, "%s", v);
}
static void store(void) {
    FILE *f = fopen(ini, "w"); if (!f) return;
    for (int i = 0; i < nset; i++) fprintf(f, "%s=%s\n", set[i].key, set[i].val);
    fclose(f);
}
static char *trim(char *s) {
    while (*s == ' ' || *s == '\t') s++;
    for (size_t n = strlen(s); n && strchr(" \t\r\n", s[n - 1]); ) s[--n] = 0;
    return s;
}
double feat_get(const char *k) { int i = find(k); return i < 0 ? 0 : atof(set[i].val); }
void feat_set(const char *k, double v) { char b[32]; snprintf(b, sizeof b, "%g", v); put(k, b); store(); }

/* ---- controls. Order: B Y Select Start Up Down Left Right A X L R. "keys" are Windows virtual-key
   codes, "pad" and "pad2" XInput button numbers (16 = LT, 17 = RT, -1 = none) ---- */
static const uint16_t BIT_OF[12] = {0x8000, 0x4000, 0x2000, 0x1000, 0x0800, 0x0400, 0x0200, 0x0100, 0x0080, 0x0040, 0x0020, 0x0010};
static int binds[3][12] = {{'Z', 'A', VK_RSHIFT, VK_RETURN, VK_UP, VK_DOWN, VK_LEFT, VK_RIGHT, 'X', 'S', 'Q', 'W'},
                          {12, 14, 5, 4, 0, 1, 2, 3, 13, 15, 8, 9}, {-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 16, 17}};
static const char *const BIND_NAME[3] = {"keys", "pad", "pad2"};
static void bind_read(int w) {                       /* a list that is not exactly 12 numbers is ignored */
    int i = find(BIND_NAME[w]), n = 0, t[12]; if (i < 0) return;
    for (char *p = set[i].val, *e; n < 12; p = *e == ',' ? e + 1 : e) { long v = strtol(p, &e, 10); if (e == p) break; t[n++] = (int)v; }
    if (n == 12) memcpy(binds[w], t, sizeof t);
}
int feat_key(int i) { return i >= 0 && i < 12 ? binds[0][i] : -1; }
int feat_pad(int i, int second) { return i >= 0 && i < 12 ? binds[second ? 2 : 1][i] : -1; }
uint16_t feat_bit(int i) { return i >= 0 && i < 12 ? BIT_OF[i] : 0; }

/* ---- game tweaks, made in the loaded ROM image only ----
   rivals 0..3: the 20 rival top speeds at $85:9DDF, -12 / 0 / +8 / +16
   prize  0..3: the 10 prizes and 5 bonuses at $84:A2B3 (4-byte BCD), 50 / 100 / 150 / 200 % */
#define SPEED_AT (5 * 0x8000 + 0x1DDF)
#define PRIZE_AT (4 * 0x8000 + 0x22B3)
static u8 speed0[40], prize0[60]; static u32 sums[16];
static void tweak(u8 *rom, int r, int p) {
    static const int DELTA[4] = {-12, 0, 8, 16}, PCT[4] = {50, 100, 150, 200};
    for (int i = 0; i < 40; i += 2) { int v = (speed0[i] | speed0[i + 1] << 8) + DELTA[r]; rom[SPEED_AT + i] = (u8)v; rom[SPEED_AT + i + 1] = (u8)(v >> 8); }
    for (int i = 0; i < 60; i += 4) {
        long v = 0; for (int b = 3; b >= 0; b--) v = v * 100 + (prize0[i + b] >> 4) * 10 + (prize0[i + b] & 15);
        v = v * PCT[p] / 100;
        for (int b = 0; b < 4; b++, v /= 100) rom[PRIZE_AT + i + b] = (u8)((v % 100 / 10) << 4 | v % 10);
    }
}
/* saves made by early versions carry the checksum of a tweaked ROM */
static int old_sum(u32 want) {
    if (!sums[0]) {
        u8 *c = malloc(S.romsize); if (!c) return 0; memcpy(c, S.rom, S.romsize);
        for (int k = 0; k < 16; k++) { tweak(c, k / 4, k % 4); u32 s = 0; for (u32 i = 0; i < S.romsize; i++) s = s * 31 + c[i]; sums[k] = s; }
        free(c);
    }
    for (int k = 0; k < 16; k++) if (sums[k] == want) return 1;
    return 0;
}

/* call once, with the ROM loaded and after the machine's reset (which takes the ROM's checksum) */
void feat_init(const char *save_dir, const char *ini_path) {
    static const char *const def[][2] = {{"wide", "0"}, {"scale", "3"}, {"fullscreen", "0"}, {"volume", "1"}, {"autosave", "1"}, {"rivals", "1"}, {"prize", "1"}, {"players", "0"}, {"cheat_damage", "0"}, {"cheat_energy", "0"}, {"cheat_nitro", "0"}, {"cheat_keys", "0"}};
    snprintf(ini, sizeof ini, "%s", ini_path); snprintf(saves, sizeof saves, "%s", save_dir);
    for (size_t i = 0; i < sizeof def / sizeof *def; i++) put(def[i][0], def[i][1]);
    FILE *f = fopen(ini, "r"); char l[300]; int had = f != NULL, first = 1;
    while (f && fgets(l, sizeof l, f)) {
        char *s = l; if (first && !strncmp(s, "\xEF\xBB\xBF", 3)) s += 3;
        first = 0;
        char *e = strchr(s, '='); if (!e) continue;
        *e = 0; s = trim(s); if (*s && !strchr(";#[", *s)) put(s, trim(e + 1));
    }
    if (f) fclose(f);
    for (int w = 0; w < 3; w++) {
        bind_read(w); char b[128]; int o = 0;
        for (int i = 0; i < 12; i++) o += snprintf(b + o, sizeof b - o, i ? ",%d" : "%d", binds[w][i]);
        put(BIND_NAME[w], b);
    }
    if (!had) store();                               /* so there is a file to edit */
}
void feat_tweaks(void) {
    if (S.romsize < 0x100000) return;
    memcpy(speed0, S.rom + SPEED_AT, 40); memcpy(prize0, S.rom + PRIZE_AT, 60); state_romsum_alt = old_sum;
    int r = (int)feat_get("rivals"), p = (int)feat_get("prize");
    if (r < 0 || r > 3) r = 1;
    if (p < 0 || p > 3) p = 1;
    if (r != 1 || p != 1) tweak(S.rom, r, p);
}

/* ---- save states: slot 0 is the auto-save, 1..9 the player's ---- */
static int saving = -1, just_loaded;
static void slot_file(char *o, size_t n, int s) { if (s) snprintf(o, n, "%s\\slot%d.sav", saves, s); else snprintf(o, n, "%s\\auto.sav", saves); }
void feat_save(int slot, const u32 *fb, int w) {
    static u32 thumb[256 * 224]; char p[MAX_PATH * 2];
    if (state_pending || saving >= 0) return;
    CreateDirectoryA(saves, NULL); slot_file(p, sizeof p, slot);
    for (int y = 0; y < 224; y++) memcpy(thumb + y * 256, fb + y * w + (w - 256) / 2, 256 * 4);
    state_request_save(p, thumb); saving = slot;     /* written at the next safe point */
}
void feat_load(int slot, void (*loop)(void)) {       /* does not return when it loads */
    char p[MAX_PATH * 2], m[80]; slot_file(p, sizeof p, slot);
    if (!state_peek(p, NULL, NULL)) { snprintf(m, sizeof m, slot ? "Slot %d is empty" : "No auto-save yet", slot); feat_say(m); return; }
    snprintf(m, sizeof m, slot ? "Loaded slot %d" : "Loaded the auto-save", slot); feat_say(m);
    just_loaded = 1; saving = -1; ach_loading(slot);
    if (!state_load(p, loop)) { just_loaded = 0; feat_say("Loading failed"); }
}
/* once per frame: reports a finished save; auto-saves on each arrival at the workshop in a one-player championship */
void feat_frame(const u32 *fb, int w) {
    if (saving >= 0 && !state_pending) {
        char m[80]; int s = saving; saving = -1;
        if (state_last_result != 1) feat_say("Saving failed");
        else { snprintf(m, sizeof m, s ? "Saved in slot %d" : "Progress saved", s); feat_say(m); }
    }
    static int here;                                 /* frames in the workshop; -1 = done for this visit */
    u32 t[48], st[48]; int n = callstack_scan(t, st, 48), shop = 0, open = 0;
    for (int i = 0; i < n; i++) { if (t[i] == 0x808BC5) shop = 1; if (t[i] == 0x808EB4) open = 1; }
    if (just_loaded) { just_loaded = 0; here = shop ? -1 : 0; }
    if (!shop) { here = 0; return; }
    if (here < 0 || open || (S.wram[0x3DC] & 15) > 1 || (S.wram[0x3DC] & 0xF0) > 0x10) return;
    if (++here > 45 && (S.ppureg[0] & 0x8F) == 0x0F && saving < 0) { here = -1; if (feat_get("autosave") > 0) feat_save(0, fb, w); }
}
