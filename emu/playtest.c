/* playtest.c - the automatic player and its referee (PLAYTEST=1 in the Linux runners,
 * --playtest N FILE in the Windows build).
 *
 * The bot starts a one-player championship from power-on, leaves the menus, buys upgrades in the
 * workshop, drives every race and starts over when it is knocked out. The referee writes a log of
 * every screen and race, and fails the run when the game stops moving. Reads game memory only.
 *
 * Top Gear 3K Revival. SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "snes.h"

int callstack_scan(u32 *targets, u32 *sites, int max);

enum { SC_NONE, SC_SPLASH, SC_STORY, SC_TITLE, SC_SETUP, SC_BRIEF, SC_GARAGE, SC_RACE, SC_RESULT, SC_LEAGUE, SC_TRAVEL, SC_PASSWORD, SC_N };
static const char *const sc_name[SC_N] = {"-", "splash", "story", "title", "setup", "briefing", "workshop", "race", "result", "league", "travel", "password"};
static const struct { u32 pc; int sc; } routines[] = {
    {0x80FC20, SC_SPLASH}, {0x80EE56, SC_STORY}, {0x80FC2A, SC_TITLE}, {0x80BEC6, SC_SETUP}, {0x80BE32, SC_SETUP}, {0x80D823, SC_BRIEF},
    {0x808BC5, SC_GARAGE}, {0x828342, SC_RACE}, {0x80E4E6, SC_RESULT}, {0x80FBDC, SC_LEAGUE}, {0x80FBA5, SC_TRAVEL}, {0x80FC25, SC_PASSWORD}};

static u32 w8(u32 a) { return S.wram[a & 0x1FFFF]; }
static u32 w16(u32 a) { return w8(a) | w8(a + 1) << 8; }
static u32 rom8at(u32 a) { u32 o = ((a >> 16) & 0x7F) * 0x8000 + (a & 0x7FFF); return o < S.romsize ? S.rom[o] : 0; }
static u32 rom16at(u32 a) { return rom8at(a) | rom8at(a + 1) << 8; }
static u32 bcd(u32 v) { return (v >> 4) * 10 + (v & 15); }
static u32 credits(void) { return bcd(w8(0x390)) * 10000 + bcd(w8(0x38F)) * 100 + bcd(w8(0x38E)); }

/* price of level lv of workshop category cat (part records at $81:A892, 16 bytes each) */
static u32 price(int cat, int lv) {
    u32 rec = 0x81A892 + rom16at(0x81A892 + cat * 2) + 16 * lv, p = 0x81A892 + rom16at(rec + 9) - 4;
    return bcd(rom8at(p + 2)) * 10000 + bcd(rom8at(p + 1)) * 100 + bcd(rom8at(p));
}

/* The title's menus are data in bank $8A: word spacing, $FFFF, 8-byte entries {string, handler,
   slot, flags}, 0 ends; bit 0 of $1516+slot = the cursor. Top menu $CBA7, a sub-menu's address is
   in $0162. Wanted: CHAMPIONSHIP, then the second row of the modes menu (1 PLAYER FULL), and the
   last row (EXIT) of anything smaller. */
static u16 title_pad(int in_sub) {
    u32 p = 0x8A0000 + (in_sub ? w16(0x162) : 0xCBA7) + 4; int n = 0, cur = -1;
    for (; n < 16 && rom16at(p); n++, p += 8) if (w16(0x1516 + rom16at(p + 4)) & 1) cur = n;
    int want = !in_sub ? 0 : n >= 5 ? 1 : n - 1;
    return cur < 0 ? 0 : cur < want ? 0x0400 : cur > want ? 0x0800 : 0x8000;
}

static int title_sub;
static int screen_now(int *in_cat, int *setup_sub) {
    u32 tg[48], st[48]; int n = callstack_scan(tg, st, 48), sc = SC_NONE;
    *in_cat = *setup_sub = title_sub = 0;
    for (int i = 0; i < n; i++) {
        for (size_t k = 0; k < sizeof routines / sizeof *routines; k++) if (tg[i] == routines[k].pc) sc = routines[k].sc;
        if (tg[i] == 0x808EB4) *in_cat = 1;
        if (tg[i] == 0x80C4F9) *setup_sub = 1;
        if (tg[i] == 0x8AB659) title_sub = 1;
    }
    return sc;
}

/* the part to buy next: the cheapest one level up that the credits cover; engine first on a tie */
static int shopping(void) {
    int best = -1; u32 bp = 0, have = credits();
    for (int i = 1; i <= 5; i++) {
        int offered = (int)w8(0x36E + i), fitted = (int)(w8(0x392 + i) & 0x7F);
        if (!offered || fitted + 1 >= offered) continue;
        u32 p = price(i, fitted + 1);
        if (p <= have && (best < 0 || p < bp)) { best = i; bp = p; }
    }
    return best;
}

static struct {
    FILE *log; int sc, races, finished, buys, stuck, last_lap, seen[SC_N]; u8 planets[64];
    u64 since, moved; u32 prog; int give_up; u32 fit; int pos, slowest;
} T;

u16 playtest_pad(u64 fr) {
    int in_cat, sub, sc = screen_now(&in_cat, &sub);
    if (sc == SC_RACE) {
        s16 x = (s16)w16(0x202);
        u16 b = 0x0040 | (x > 10 ? 0x0200 : x < -10 ? 0x0100 : 0);
        if ((w8(0x25C) & 0x7F) && x > -24 && x < 24 && fr % 500 < 4) b |= 0x0080;      /* a nitro now and then */
        return b;
    }
    int ph = (int)(fr % 40);
    if (ph >= 6) return 0;
    if (sc == SC_GARAGE) {
        static int want = -1; static u64 since;
        if (!in_cat) {
            want = shopping(); since = fr;
            int target = want >= 0 && T.give_up < 6 ? want : (int)w8(0x1F0), cur = (int)w8(0x148);
            return cur < target ? 0x0400 : cur > target ? 0x0800 : 0x8000;
        }
        int fitted = want >= 0 ? (int)(w8(0x392 + want) & 0x7F) : 0, lv = (int)w8(0x14C);
        if (want < 0 || fr - since > 1200) { T.give_up++; return 0x0200; }
        if (shopping() != want) return 0x0200;                          /* bought, or cannot any more: step out */
        return lv < fitted + 1 ? 0x0100 : lv > fitted + 1 ? 0x0200 : 0x8000;
    }
    if (sc == SC_TITLE) return title_pad(title_sub);
    if (sc == SC_SETUP) return sub ? 0x8000 : w8(0x148) < 3 ? 0x0400 : 0x8000;
    return 0x8000;
}

/* PLAYTEST_EASY=n: the rivals' top speeds (20 words at $85:9DDF, what the RIVAL SPEED option changes)
   lowered by n, so that the bot can win its way to the end of the championship */
static void easy_rivals(void) {
    const char *e = getenv("PLAYTEST_EASY"); int n = e ? atoi(e) : 0; if (!n) return;
    if (n > 40) n = 40;                  /* the slowest rival can be 45 at worst; below 0 a bump hands the player a negative speed and the race order sort never ends */
    for (int i = 0; i < 20; i++) { u32 a = 0x859DDF + i * 2, o = ((a >> 16) & 0x7F) * 0x8000 + (a & 0x7FFF); int v = (int)rom16at(a) - n; S.rom[o] = (u8)v; S.rom[o + 1] = (u8)(v >> 8); }
}

void playtest_open(const char *path) {
    easy_rivals(); T.log = path ? fopen(path, "w") : stderr; if (!T.log) T.log = stderr; }

/* once per frame; returns 0 while all is well, 1 when the game is stuck */
int playtest_watch(u64 fr) {
    int in_cat, sub, sc = screen_now(&in_cat, &sub);
    if (!T.log) playtest_open(NULL);
    u32 prog = w8(0xFAB5) | w8(0xFAB6) << 8 | w8(0xFAB7) << 16, fit = 0;
    for (int i = 1; i <= 5; i++) fit = fit * 8 + (w8(0x392 + i) & 7);
    if (sc && sc != T.sc) {
        if (T.sc == SC_RACE) {
            fprintf(T.log, "f%-7llu race %d over: lap %d of %u, position %d, damage %u, %llu s\n", (unsigned long long)fr, T.races, T.last_lap + 1, w8(0x1F06), T.pos, w8(0x25B), (unsigned long long)(fr - T.since) / 60);
            if (T.last_lap + 1 >= (int)w8(0x1F06)) T.finished++;
        }
        if (sc == SC_RACE) { T.races++; T.planets[w8(0x444) & 63] = 1; T.last_lap = -1; }
        if (sc == SC_GARAGE) T.give_up = 0;
        fprintf(T.log, "f%-7llu %s: system %u planet %u credits %u\n", (unsigned long long)fr, sc_name[sc], w8(0x368), w8(0x444), credits()); fflush(T.log);
        T.sc = sc; T.seen[sc]++; T.since = T.moved = fr; T.prog = prog; T.fit = fit;
    }
    if (T.sc == SC_GARAGE && fit != T.fit) { T.fit = fit; T.buys++; fprintf(T.log, "f%-7llu bought a part, %u credits left\n", (unsigned long long)fr, credits()); }
    if (sc == SC_RACE) { int l = (s8)w8(0x235); if (l > T.last_lap && l < 100) T.last_lap = l; T.pos = (int)w8(0x142); if (prog != T.prog) { T.prog = prog; T.moved = fr; } }
    if (sc == SC_RACE) for (int c = 0x35; c <= 0x3EF; c += 0x35) { int v = (s16)w16(0xFACB + c); if (v < T.slowest) { T.slowest = v; if (v < 0) fprintf(T.log, "f%-7llu rival %d at a negative speed: %d\n", (unsigned long long)fr, c / 0x35, v); } }
    if (sc == SC_RACE) { }
    else if (sc == SC_NONE || in_cat || sub) { /* loading and fades: timed from the last known screen */ }
    u64 idle = fr - (T.sc == SC_RACE ? T.moved : T.since);
    if (idle > 7200) {
        if (!T.stuck) fprintf(T.log, "f%-7llu STUCK on %s for %llu s\n", (unsigned long long)fr, sc_name[T.sc], (unsigned long long)idle / 60);
        fflush(T.log); T.stuck = 1; return 1;
    }
    return 0;
}

int playtest_report(u64 fr) {
    int np = 0; for (int i = 0; i < 64; i++) np += T.planets[i];
    if (!T.log) return 0;
    fprintf(T.log, "RESULT %s: %llu frames (%llu min of play), %d races on %d planets, %d run to the last lap, %d parts bought; screens:",
            T.stuck ? "FAIL" : "PASS", (unsigned long long)fr, (unsigned long long)fr / 3600, T.races, np, T.finished, T.buys);
    for (int i = 1; i < SC_N; i++) fprintf(T.log, " %s %d", sc_name[i], T.seen[i]);
    fprintf(T.log, "\n"); fflush(T.log);
    return T.stuck;
}
