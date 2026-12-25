/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Levels (see progress.h). Rules by Rami: experience is given at the race result and nowhere else.
 *   place, credits won, secret bonuses, top speed reached (once a race), nitro used (once), each nitro without a crash
 *   within 4 seconds, each nitro still there at the finish (worth the most of the three) = the pool.
 *   Every crash, against a car or anything beside the road, takes 5% of what is left of the pool. */
#include <string.h>
#include <math.h>
#include "../emu/snes.h"
#include "cartune.h"
#include "progress.h"
extern int callstack_scan(u32 *t, u32 *s, int max);
extern void (*rd_crash)(void);
extern int (*state_extra_save)(u8 *, int); extern void (*state_extra_load)(const u8 *, int);

static const u8 PLACE_XP[20] = {100, 82, 68, 57, 48, 41, 35, 30, 26, 22, 8, 8, 8, 8, 8, 5, 5, 5, 5, 5};
enum { SECRET_XP = 25, TOP_XP = 20, USED_XP = 5, CLEAN_XP = 5, CLEAN_MAX = 5, LEFT_XP = 10, CREDITS_PER_XP = 4000,
       CLEAN_FRAMES = 240, CRASH_GAP = 90, AVERAGE = 125 };

typedef struct { u8 on, planet, done, top, used, clean, left, crashes; short burning, gap, nitro; } Race;
typedef struct {
    char magic[4]; u16 size; u8 begun, fresh; int xp, before, row[XP_ROWS], pool, won; u8 place, secrets, clean, left, crashes, pad[3];
    Race r; u8 pts[PG_CARS][PG_STATS];
} Prog;
static Prog p; static int old_run, shop_t, res_t, ready;

static int w8(u32 a) { return S.wram[a & 0x1FFFF]; }
static int w16(u32 a) { return w8(a) | w8(a + 1) << 8; }
static int rom8(u32 a) { u32 o = ((a >> 16) & 0x7F) * 0x8000 + (a & 0x7FFF); return o < S.romsize ? S.rom[o] : 0xFF; }
static long bcd(u32 a) { long v = 0; for (int i = 3; i >= 0; i--) { int b = rom8(a + i); v = v * 100 + (b >> 4) * 10 + (b & 15); } return v; }

/* the championship's list of planets, as in achieve.c */
int prog_race_number(void) {
    static const u16 T[3] = {0xCAC4, 0xCADE, 0xCB01}; int d = w8(0x3DD) & 3, planet = w8(0x444);
    for (int i = 0; i < 48; i++) { int q = rom8(0x8A0000 + T[d > 2 ? 2 : d] + i); if (q == 0xFF) break; if (q == planet) return i; }
    return -1;
}

long prog_xp_at(int l) { long m = l - 1; return 60 * m + 3 * m * (m - 1); }      /* 60, 66, 72 ... for the next level */
int prog_level_of(long xp) { int l = 1; while (l < PG_LEVELS && xp >= prog_xp_at(l + 1)) l++; return l; }
int prog_level(void) { return prog_level_of(p.xp); }
int prog_free(int c) { if (c < 0 || c >= PG_CARS) return 0; int n = PG_POINTS * (prog_level() - 1); for (int i = 0; i < PG_STATS; i++) n -= p.pts[c][i]; return n > 0 ? n : 0; }
const int *prog_points(int c) { static int v[PG_STATS]; for (int i = 0; i < PG_STATS; i++) v[i] = c >= 0 && c < PG_CARS ? p.pts[c][i] : 0; return v; }
int prog_spend(int c, int s, int base) {
    if (c < 0 || c >= PG_CARS || s < 0 || s >= PG_STATS || prog_free(c) < 1 || base + p.pts[c][s] >= CS_MAX) return 0;
    p.pts[c][s]++; return 1;
}
long prog_rival_xp(int races, int place) { return races <= 0 ? 0 : (long)races * (AVERAGE + 27 - 3 * place); }
void prog_seen(void) { p.fresh = 0; }

static void reset(void) { memset(&p, 0, sizeof p); }
static void crash(void) {
    if (!p.r.on || p.r.done) return;
    if (!p.r.gap && p.r.crashes < 255) p.r.crashes++;
    p.r.gap = CRASH_GAP; p.r.burning = 0;              /* one long scrape is one crash */
}

static void race_tick(void) {
    Race *r = &p.r; int n = w8(0x25C) & 0x7F, lap = (s8)w8(0xFAD3), laps = w8(0x1F06);
    if (r->gap) r->gap--;
    if (r->nitro >= 0 && n < r->nitro && !r->done) { if (r->burning && r->clean < 255) r->clean++; r->used = 1; r->burning = CLEAN_FRAMES; }
    if (r->burning && !--r->burning && r->clean < 255) r->clean++;
    r->nitro = (short)n; if (!r->done) r->left = (u8)n;
    if (!r->done && lap >= 0) { double top = car_tune_top(); if (top > 0 && w16(0x210) + w8(0x20F) / 256.0 >= top * .97) r->top = 1; }
    if (laps > 0 && lap >= laps) { if (!r->done && r->burning) { r->burning = 0; r->clean++; } r->done = 1; }
}

static void award(void) {
    int place = (s16)w16(0x3A8); Race *r = &p.r; r->on = 0;
    if (place < 0 || place > 19) return;                /* not qualified: the championship is over */
    int sec = 0; long cr = place < 10 ? bcd(0x84A2B3 + place * 4) : 0;
    for (int i = 0; i < 5; i++) if (w8(0x3AB) >> i & 1) { sec++; cr += bcd(0x84A2DB + i * 4); }
    int clean = r->clean > CLEAN_MAX ? CLEAN_MAX : r->clean;
    p.row[XP_PLACE] = PLACE_XP[place]; p.row[XP_CREDITS] = (int)(cr / CREDITS_PER_XP); p.row[XP_SECRETS] = sec * SECRET_XP;
    p.row[XP_TOPSPEED] = r->top * TOP_XP; p.row[XP_NITRO_USED] = r->used * USED_XP; p.row[XP_NITRO_CLEAN] = clean * CLEAN_XP; p.row[XP_NITRO_LEFT] = r->left * LEFT_XP;
    p.pool = 0; for (int i = 0; i < XP_ROWS; i++) p.pool += p.row[i];
    p.won = (int)(p.pool * pow(.95, r->crashes) + .5);
    p.place = (u8)place; p.secrets = (u8)sec; p.clean = (u8)clean; p.left = r->left; p.crashes = r->crashes;
    p.before = p.xp; p.xp += p.won; p.fresh = 1;
}

/* a password, or a save from before there were levels: as far as an average driver would be */
static void catch_up(void) {
    int at = prog_race_number(); p.begun = 1; old_run = 0;
    if (at > 0 && p.xp == 0) { p.before = 0; p.xp = p.won = at * AVERAGE; p.fresh = 2; }
}

void prog_frame(int on) {
    static u64 last; static int titled; if (S.frame == last) return; last = S.frame;
    u32 t[48], st[48]; int n = callstack_scan(t, st, 48), champ = 0, race = 0, result = 0, shop = 0, title = 0, mode = w16(0x3DC);
    for (int i = 0; i < n; i++) switch (t[i]) {
        case 0x808A8C: champ = 1; break;  case 0x828342: race = 1; break;  case 0x80E4E6: result = 1; break;
        case 0x808BC5: shop = 1; break;   case 0x80FC2A: title = 1; break;
    }
    if (title && !champ) { if (!titled) { titled = 1; reset(); } }
    if (!champ || (mode & 0xF0) != 0x10 || (mode & 15) > 1) { if (!champ) p.r.on = 0; shop_t = res_t = 0; return; }
    titled = 0;
    shop_t = shop ? shop_t + 1 : 0;
    if (!p.begun && (shop_t > 30 || race || (old_run && n))) catch_up();
    if (race) {
        if (!p.r.on || p.r.planet != (u8)w8(0x444)) {
            if (prog_race_number() == 0 && !p.r.on) { reset(); p.begun = 1; }        /* a new championship */
            memset(&p.r, 0, sizeof p.r); p.r.on = 1; p.r.planet = (u8)w8(0x444); p.r.nitro = -1;
        }
        race_tick(); res_t = 0;
    } else if (result && p.r.on) { if (++res_t == 4) { if (on) award(); else p.r.on = 0; } }      /* 4: the game has worked out the place */
}

int prog_report(double *o, int max) {
    int l = prog_level(), n = 0; if (max < 13 + XP_ROWS) return 0;
    o[n++] = l; o[n++] = p.xp; o[n++] = prog_xp_at(l); o[n++] = l < PG_LEVELS ? prog_xp_at(l + 1) : prog_xp_at(l); o[n++] = p.fresh; o[n++] = p.before;
    o[n++] = p.place + 1; o[n++] = p.secrets; o[n++] = p.clean; o[n++] = p.left; o[n++] = p.crashes; o[n++] = p.pool; o[n++] = p.won;
    for (int i = 0; i < XP_ROWS; i++) o[n++] = p.row[i];
    return n;
}
int prog_race(void *b, int max, int set) {
    if (max < (int)sizeof p.r) return 0;
    if (set) memcpy(&p.r, b, sizeof p.r); else memcpy(b, &p.r, sizeof p.r);
    return sizeof p.r;
}

/* ---- in every save, behind what achieve.c keeps there ---- */
static int (*first_save)(u8 *, int); static void (*first_load)(const u8 *, int);
static int extra_save(u8 *b, int max) {
    int n = first_save ? first_save(b, max) : 0; if (max - n < (int)sizeof p) return n;
    memcpy(p.magic, "XPL1", 4); p.size = sizeof p; memcpy(b + n, &p, sizeof p); return n + (int)sizeof p;
}
static void extra_load(const u8 *b, int n) {
    int at = n - (int)sizeof p, mine = at >= 0 && !memcmp(b + at, "XPL1", 4);
    if (first_load) first_load(b, mine ? at : n);
    if (mine) memcpy(&p, b + at, sizeof p); else { reset(); old_run = 1; }
    shop_t = res_t = 0;
}
void prog_init(void) {
    if (ready && state_extra_save == extra_save) return;
    ready = 1; first_save = state_extra_save; first_load = state_extra_load; state_extra_save = extra_save; state_extra_load = extra_load; rd_crash = crash;
}
