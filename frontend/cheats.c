/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Cheats for the championship (one or two players; VS has no damage, energy, credits or parts).
 *
 *   settings in tg3000.ini, 1 = on:  cheat_damage   no damage
 *                                    cheat_energy   energy stays full
 *                                    cheat_nitro    using a nitro does not cost one
 *   at once (cheat_do):              "credits P N"  player P (0, 1) gets N credits
 *                                    "part P C L"   fits level L (0 = the first) of workshop category C:
 *                                                   1 engine, 2 tires, 3 gearbox, 4 armor, 5 boost: L 0..5
 *                                                   6 jump, 7 attractor, 8 warp, 9 infra-red, 10 white out: 0 none, 1 fitted
 *                                    "best P"       the best of everything
 *                                    "nitro", "energy"  in a race, for every player: one nitro more (up to 10), a full cell
 *                                    cheat_keys = 1 also puts nitro, energy and rewind on keys (win32_main.c)
 *   rewind (one player only, championship or VS): a copy of the machine is taken every 3 frames of a race, kept as
 *   the difference to the one after it, for about a minute. While the key is held they are put back one by one.
 *   Like loading a save, it does not stop achievements, but they no longer count as Ranked.
 * Parts are read by the game at the start of a race. A championship in which a cheat was used earns no
 * achievements (ach_cheated); that is kept in its saves too.
 *
 * Game memory: $0258 energy (0..$28), $025B damage, $024E nitros (what $025C shows while
 *   nitro is the chosen item; the next bytes are the jump, attractor... that is left), second car + $B3;
 *   $038E credits (BCD, 4 bytes), $0392 + category: fitted level, second player + $2F */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../emu/snes.h"
#include "../third_party/rl_achievements/include/rl_achievements.h"
#include "achieve.h"
#include "cheats.h"

extern int callstack_scan(u32 *targets, u32 *sites, int max);
static int champ, in_race, peak[2] = {-1, -1};

static int players(void) { int m = S.wram[0x3DC]; return !champ || (m & 15) > 1 ? 0 : (m & 0xF0) == 0x30 ? 2 : 1; }
int cheat_players(void) { return players(); }
int cheat_race(void) { return in_race; }

static long credits(int p) { long v = 0; for (int i = 3; i >= 0; i--) { int b = S.wram[0x38E + p * 0x2F + i]; v = v * 100 + (b >> 4) * 10 + (b & 15); } return v; }

int cheat_do(const char *cmd) {
    int p = 0, a = 0, b = 0; char w[16] = "";
    if (!strcmp(cmd, "nitro") || !strcmp(cmd, "energy")) {
        if (!in_race || !players()) return 0;
        for (int i = 0; i < players(); i++) {
            u8 *c = S.wram + 0x200 + i * 0xB3;
            if (cmd[0] == 'e') c[0x58] = 0x28; else if (c[0x4E] < 10) c[0x4E]++;
        }
        ach_cheated();
        return 1;
    }
    if (sscanf(cmd, "%15s %d %d %d", w, &p, &a, &b) < 2 || p < 0 || p >= players()) return 0;
    u8 *inv = S.wram + 0x392 + p * 0x2F;
    if (!strcmp(w, "credits") && a > 0) {
        long v = credits(p), top = 999999;            /* the workshop shows six digits */
        if (v >= top) return 0;
        v = a > top - v ? top : v + a;
        for (int i = 0; i < 4; i++) { int d = (int)(v % 100); v /= 100; S.wram[0x38E + p * 0x2F + i] = (u8)((d / 10) << 4 | d % 10); }
    } else if (!strcmp(w, "part") && a >= 1 && a <= 10 && b >= 0 && b <= (a < 6 ? 5 : 1)) inv[a] = (u8)b;
    else if (!strcmp(w, "best")) for (int i = 1; i <= 10; i++) inv[i] = i < 6 ? 5 : 1;
    else return 0;
    ach_cheated();
    return 1;
}

void cheat_frame(double (*get)(const char *)) {
    if (ach_hold) return;                             /* the music player is on */
    u32 t[48], st[48]; int n = callstack_scan(t, st, 48), race = 0; champ = 0;
    for (int i = 0; i < n; i++) { if (t[i] == 0x808A8C) champ = 1; if (t[i] == 0x828342) race = 1; }
    in_race = race;
    int np = players(), nodmg = get("cheat_damage") > 0, energy = get("cheat_energy") > 0, nitro = get("cheat_nitro") > 0;
    if (!np || !race) { peak[0] = peak[1] = -1; return; }
    if (nodmg || energy || nitro) ach_cheated();
    for (int p = 0; p < np; p++) {
        u8 *c = S.wram + 0x200 + p * 0xB3;
        if (nodmg) c[0x5A] = c[0x5B] = 0;
        if (energy) c[0x58] = 0x28;
        int have = c[0x4E];
        if (have > peak[p]) peak[p] = have;
        if (nitro && have < peak[p]) c[0x4E] = (u8)peak[p];
        else if (!nitro) peak[p] = have;
    }
}

/* ---- rewind ---- */
extern size_t state_mem_size(void);
extern int state_request_mem(u8 *b, size_t n), state_load_mem(const u8 *b, size_t n, void (*loop)(void)), state_pending;
enum { STEPS = 1200, BYTES = 128 << 20 };            /* 1200 x 3 frames = a minute, about 100 KB each */
static u32 *now, *next, *work; static size_t words;  /* now: the newest copy; next: being taken */
enum { AUX = 32 }; extern int prog_race(void *b, int max, int set);      /* the race's experience counters go back too */
static u8 now_x[AUX], next_x[AUX];
static struct { u32 *d; size_t n; u8 x[AUX]; } old[STEPS]; static int first, count; static size_t held_bytes;
static int waiting, tick, on;

int  rewind_on(void) { return on; }
static void drop_first(void) { free(old[first].d); held_bytes -= old[first].n * 4; first = (first + 1) % STEPS; count--; }
static void forget(void) { while (count) drop_first(); waiting = tick = 0; if (now) now[0] = 0; words = 0; }

/* next became the newest: keep what turns it back into the one before (runs of: words to skip, words that differ, xor) */
static void push(void) {
    size_t o = 0, i = 0;
    while (i < words) {
        size_t s0 = i; while (i < words && now[i] == next[i]) i++;
        if (i == words) break;
        size_t a = i; while (i < words && now[i] != next[i]) i++;
        work[o++] = (u32)(a - s0); work[o++] = (u32)(i - a);
        for (size_t k = a; k < i; k++) work[o++] = now[k] ^ next[k];
    }
    while (count && (count == STEPS || held_bytes + o * 4 > BYTES)) drop_first();
    u32 *d = malloc(o * 4 + 4); if (!d) return;
    memcpy(d, work, o * 4);
    int at = (first + count) % STEPS; old[at].d = d; old[at].n = o; memcpy(old[at].x, now_x, AUX); count++; held_bytes += o * 4;
}
static void step_back(void) {
    if (!count) return;
    int at = (first + --count) % STEPS; size_t p = 0;
    for (size_t k = 0; k < old[at].n; ) { u32 skip = old[at].d[k++], n = old[at].d[k++]; p += skip; while (n--) now[p++] ^= old[at].d[k++]; }
    held_bytes -= old[at].n * 4; free(old[at].d); old[at].d = NULL; memcpy(now_x, old[at].x, AUX);
}

/* at the end of every frame, last of all. When held: goes a step back and does not return (the frame loop starts anew) */
int rewind_frame(int allowed, int held, void (*loop)(void)) {
    static u64 last; static int jumped;
    int m = S.wram[0x3DC], broken = S.frame != last + 1 && !jumped;      /* a save was loaded: the copies are of another race */
    last = S.frame; jumped = 0;
    if (broken || !allowed || ach_hold || !in_race || (m & 0xF0) != 0x10) { on = 0; if (count || waiting || words) { if (waiting && state_pending) return 0; forget(); } return 0; }
    if (!words) {                                     /* a race begins */
        size_t n = (state_mem_size() + 3) / 4;
        static size_t have; if (n > have) { free(now); free(next); free(work); now = malloc(n * 4); next = malloc(n * 4); work = malloc(n * 8 + 64); have = n; }
        if (!now || !next || !work) { have = 0; return 0; }
        words = n; waiting = 0; tick = 0; count = 0;
        if (state_request_mem((u8 *)next, words * 4)) { waiting = 1; prog_race(next_x, AUX, 0); } else words = 0;
        return 0;
    }
    if ((waiting == 1 || waiting == 2) && !state_pending) {                  /* a copy is ready */
        if (waiting == 2) push();
        u32 *t = now; now = next; next = t; memcpy(now_x, next_x, AUX); waiting = 3;
    }
    if (held && waiting == 3) {
        if (!on) { on = 1; rl_ach_casual("rewind"); }
        step_back(); tick = 0; jumped = 1; prog_race(now_x, AUX, 1);
        return state_load_mem((u8 *)now, words * 4, loop);
    }
    on = 0;
    if (waiting == 3 && ++tick >= 3 && state_request_mem((u8 *)next, words * 4)) { waiting = 2; tick = 0; prog_race(next_x, AUX, 0); }
    return 0;
}
