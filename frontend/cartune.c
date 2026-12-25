/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The player's car: stats that change how it drives (see cartune.h). Championship for one player only.
 *
 * Every logic step the game reads what the fitted parts are worth from its tables into RAM ($83:E2D7), then drives
 * with those values. rd_car_tune is called in between and changes them in RAM; the ROM and saved games stay as they are.
 *   $1EA8 engine force   $1EC0 less drag   $1EB4 nitro force   $1EB6 nitro time   $1EB8 slip (tires)   $1F30 damage per hit
 * Drag and engine force balance at the top speed: v^2 ~ (F - C) / C with F = force * gear / 256, C = drag of the gear.
 * rd_car_gear does the same for the gears ($1EA0).
 * Energy use and the drag beside the road are plain numbers in the code: rd_energy_use, rd_offroad_drag. */
#include <math.h>
#include "../emu/snes.h"
#include "cartune.h"
#include "progress.h"
extern void (*rd_car_tune)(void); extern u16 (*rd_car_gear)(u16); extern u16 rd_energy_use, rd_offroad_drag;
extern u16 (*rd_car_hit)(u16); extern u16 (*rd_rival_top)(int, u16), (*rd_rival_acc)(int, u16); extern void (*rd_rival_bump)(int, int);

static int now[CS_N] = {10, 10, 10, 10, 10, 10, 10, 10};
static double over = 1;                               /* how much more than the game's highest factor a hit counts */
/* one point is worth, in percent */
static const double SPEED = 1.0, ACCEL = 1.25, GRIP = 2.75, ARMOR = 4.5, NITRO = 3.0, ENERGY = 3.5, OFFROAD = 5.5, ABSORB = 2.5;
enum { TOP_DRAG = 1538, TOP_GEAR = 80 };              /* the highest gear, the same in every gearbox */

static u16 rd(int a) { return (u16)(S.wram[a] | S.wram[a + 1] << 8); }
static void wr(int a, double v) { int i = (int)(v + (v < 0 ? -.5 : .5)); if (i > 32767) i = 32767; S.wram[a] = (u8)i; S.wram[a + 1] = (u8)(i >> 8); }
static double pc(int stat, double each) { return 1 + (now[stat] - CS_PLAIN) * each / 100; }

/* the first parts (MK 1), and the highest gear of the six gearboxes */
static const int ENGINE1 = 8064, NITRO1 = 2048, NITRO_TIME1 = 420, RATIO[6] = {2439, 2710, 2816, 3072, 3152, 3395};
static double part(int now_, int first) { return first + (now_ - first) * pc(CS_ABSORB, ABSORB); }
/* a gear of the fitted gearbox: engine turns -> road speed. Called wherever the game takes a gear from its table */
static u16 gear(u16 a) {
    int g = S.wram[0x395] & 0x7F; if (g < 1 || g > 5) return a;
    double r = (double)RATIO[g] / RATIO[0]; return (u16)(a * (1 + (r - 1) * pc(CS_ABSORB, ABSORB)) / r + .5);
}
static void tune(void) {
    double f = part((s16)rd(0x1EA8), ENGINE1), d = TOP_DRAG - part((s16)rd(0x1EC0), 0), top = f * TOP_GEAR / 256, s = pc(CS_SPEED, SPEED);
    double k = (top - d) / d * s * s, f2 = f * pc(CS_ACCEL, ACCEL);
    if (k > 0) { wr(0x1EA8, f2); wr(0x1EC0, TOP_DRAG - f2 * TOP_GEAR / 256 / (1 + k)); }
    wr(0x1EB4, part(rd(0x1EB4), NITRO1) * pc(CS_NITRO, NITRO)); wr(0x1EB6, part(rd(0x1EB6), NITRO_TIME1) * pc(CS_NITRO, NITRO));
    wr(0x1EB8, rd(0x1EB8) * (2 - pc(CS_GRIP, GRIP)));
    double a = rd(0x1F30) * (2 - pc(CS_ARMOR, ARMOR)); over = a > 32767 ? a / 32767 : 1; wr(0x1F30, a);
}
/* the damage of one hit, before the game adds it: its own factor ends at 1, this is the rest of a heavier one */
static u16 hit(u16 d) { double v = d * over; return (u16)(v > 65535 ? 65535 : v); }
/* 179 MPH = 119.3 in $0210 with the first parts, measured; from there by engine, drag and the highest gear fitted */
double car_tune_top(void) {
    int g = S.wram[0x395] & 0x7F; if (g > 5) g = 5;
    double c = TOP_DRAG - (s16)rd(0x1EC0), f = (s16)rd(0x1EA8) * (double)TOP_GEAR / 256, first = ENGINE1 * (double)TOP_GEAR / 256;
    if (c < 100 || f <= c) return 0;
    return 119.3 * sqrt((f - c) / c / ((first - TOP_DRAG) / TOP_DRAG)) * (rd_car_gear ? gear((u16)RATIO[g]) : RATIO[g]) / RATIO[0];
}
int car_tune_get(int stat) { return stat >= 0 && stat < CS_N ? now[stat] : CS_PLAIN; }
void car_tune_set(const int base[CS_N], const int points[CS_N]) {
    int plain = 1;
    for (int i = 0; i < CS_N; i++) {
        int v = (base ? base[i] : CS_PLAIN) + (points ? points[i] : 0);
        now[i] = v < 1 ? 1 : v > CS_MAX ? CS_MAX : v; plain &= now[i] == CS_PLAIN;
    }
    if (plain) { rd_car_tune = 0; rd_car_gear = 0; rd_car_hit = 0; over = 1; rd_energy_use = 0x3000; rd_offroad_drag = 0x80; return; }
    rd_car_tune = tune; rd_car_gear = gear; rd_car_hit = hit;
    rd_energy_use = (u16)(0x3000 * (2 - pc(CS_ENERGY, ENERGY)) + .5); rd_offroad_drag = (u16)(0x80 * (2 - pc(CS_OFFROAD, OFFROAD)) + .5);
}

/* ---- the computer's cars ----
 * The original gives each of them a top speed ($FAD7) and an acceleration ($FAD9) when the race is set up, the same
 * way for all, and later tracks simply make them faster (table $85:9E2F.. is what is taken off, 96 on the first track,
 * about 20 on the last). They know no energy, damage, tires or nitro. So each stat changes what the game asks for at
 * the moment it asks: nothing is stored, and saved games, rewind and the race setup stay as they are. 10 = no change. */
enum { CARS_MAX = 32 }; static int cars[CARS_MAX][CS_N], ncars, my_car; static u32 set_no;
static int ram(int a) { return S.wram[a & 0x1FFFF]; }
static u16 rom(u32 a) { u32 o = ((a >> 16) & 0x7F) * 0x8000 + (a & 0x7FFF); return o + 1 < S.romsize ? (u16)(S.rom[o] | S.rom[o + 1] << 8) : 0; }
/* The computer's drivers level up as well: as many points as an average driver has by this race, the front of the grid a
 * little ahead. Each spends them by the character of his car - what it is good at first - and by a taste of his own.
 * Worked out from the race number, never stored. */
static const double EARNED = .45;                     /* an earned point does this much for them: they use every one all the time, a player does not */
static u32 mix(u32 h) { h = (h ^ h >> 15) * 2246822519u; h = (h ^ h >> 13) * 3266489917u; return h ^ h >> 16; }
static void grow(int *s, int points, u32 seed) {
    for (int k = 0; k < points; k++) {
        int w[CS_N], all = 0;
        for (int i = 0; i < CS_N; i++) { int b = s[i] - 3; w[i] = s[i] >= CS_MAX ? 0 : (b < 1 ? 1 : b * b) * (int)(50 + mix(seed * 31 + i) % 100); all += w[i]; }
        if (!all) return;
        int r = (int)(mix(seed * 7919 + k) % (u32)all), i = 0; while (r >= w[i]) r -= w[i++];
        s[i]++;
    }
}
static const double *who(int y) {
    static double v[20][CS_N]; static u32 of[20]; int s[CS_N];
    int i = y / 53 % 20, c = (my_car + 1 + (rd(0xFAD1 + y) >> 9 & 7)) % ncars, race = prog_race_number(); u32 key = 1 + (u32)(c * 64 + race + 1) + set_no * 65536u;
    if (of[i] != key) { of[i] = key; for (int k = 0; k < CS_N; k++) s[k] = cars[c][k]; grow(s, PG_POINTS * (prog_level_of(prog_rival_xp(race, i)) - 1), (u32)(i * 131 + c * 17 + 5));
        for (int k = 0; k < CS_N; k++) v[i][k] = cars[c][k] + (s[k] - cars[c][k]) * EARNED; }
    return v[i];
}
/* how hard the road bends where a car is, 0..1: from the track map ($7E:4F31, a point every 4096 units of the lap) */
static double bend(int y) {
    int n = rom(0x85A008 + (rd(0x47B) & 63) * 2) / 4; if (n < 8 || n > 400) return 0;
    double u = (ram(0xFAB5 + y) | ram(0xFAB6 + y) << 8 | ram(0xFAB7 + y) << 16) / 4096.0; int i = (int)u % n; double p[3][2];
    for (int k = 0; k < 3; k++) { int e = 0x4F31 + ((i + (k - 1) * 3 + n) % n) * 4; p[k][0] = S.wram[e]; p[k][1] = S.wram[e + 1]; }
    double ax = p[1][0] - p[0][0], ay = p[1][1] - p[0][1], bx = p[2][0] - p[1][0], by = p[2][1] - p[1][1];
    if (ax * ax + ay * ay < 1 || bx * bx + by * by < 1) return 0;
    double a = fabs(atan2(ax * by - ay * bx, ax * bx + ay * by)); a = (a - .35) / 1.0;      /* below 20 degrees it is a straight */
    return a < 0 ? 0 : a > 1 ? 1 : a;
}
/* its own choice: a nitro on a straight, more often and stronger the better its nitro is */
static double burst(int y, const double *c) {
    if (c[CS_NITRO] <= CS_PLAIN || (s8)ram(0xFAD3 + y) < 0 || bend(y) > 0) return 0;
    u32 at = (u32)(ram(0xFAB6 + y) | ram(0xFAB7 + y) << 8) >> 4, h = (at * 2654435761u) ^ (u32)(y * 40503 + ram(0xFAD3 + y) * 977); h = (h ^ h >> 15) * 2246822519u; h ^= h >> 13;
    return h % 100 < (u32)(c[CS_NITRO] - CS_PLAIN) * 5 ? 12 + (c[CS_NITRO] - CS_PLAIN) * 1.2 : 0;
}
static u16 rival_top(int y, u16 v) {
    const double *c = who(y); int d = ram(0x3DD) & 3, trk = rd(0x47B) & 63;
    int off = (s16)rom((d == 0 ? 0x859EEB : d == 1 ? 0x859E8D : 0x859E2F) + trk * 2);
    double t = v; if (off > 0 && off < 96) t += (96 - off) * (c[CS_ABSORB] - CS_PLAIN) * ABSORB / 100;      /* what the game adds for later tracks */
    /* speed counts on the straights, tires in the bends, and off-road where a car is pushed to the edge of a bend */
    double b = bend(y), k = ((c[CS_SPEED] - CS_PLAIN) * .7 * (1 - b) + b * ((c[CS_GRIP] - CS_PLAIN) * 1.8 + (c[CS_OFFROAD] - CS_PLAIN) * 1.2)) / 100;
    int laps = ram(0x1F06), lap = (s8)ram(0xFAD3 + y); if (laps > 0 && lap >= 0) { double done = (double)lap / laps; if (done > .3) k += (done - .3) * (c[CS_ENERGY] - CS_PLAIN) * .9 / 100; }
    t = t * (1 + k) + burst(y, c);
    double lo = v < 45 ? v : 45; return (u16)(t < lo ? lo : t);      /* the game cannot take a car that stands or backs up */
}
static u16 rival_acc(int y, u16 v) { const double *c = who(y); double a = v * (1 + (c[CS_ACCEL] - CS_PLAIN) * 2.3 / 100); if (burst(y, c) > 0) a *= 1.6; return (u16)(a > 32000 ? 32000 : a); }       /* the chip multiplies with a sign: above 32767 a car would go backwards */
/* two of them touch and the original swaps their speeds: the one that was slowed down loses less with good armor */
static void rival_bump(int x, int y) {
    double vx = rd(0xFACB + x), vy = rd(0xFACB + y); int hit_ = vx < vy ? x : y; double lost = fabs(vx - vy);
    if (!hit_) return; const double *c = who(hit_); double v = rd(0xFACB + hit_) + lost * (c[CS_ARMOR] - CS_PLAIN) * 5 / 100; if (v < 1) v = 1;
    S.wram[0xFACB + hit_] = (u8)(int)v; S.wram[0xFACC + hit_] = (u8)((int)v >> 8);
}
void car_tune_rivals(const int (*base)[CS_N], int n, int mine) {
    int on = base && n > 7; if (n > CARS_MAX) n = CARS_MAX;
    if (on) { set_no++; ncars = n; my_car = mine; for (int c = 0; c < n; c++) for (int i = 0; i < CS_N; i++) { int v = base[c][i]; cars[c][i] = v < 1 ? 1 : v > CS_MAX ? CS_MAX : v; } }
    rd_rival_top = on ? rival_top : 0; rd_rival_acc = on ? rival_acc : 0; rd_rival_bump = on ? rival_bump : 0;
}
