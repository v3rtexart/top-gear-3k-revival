/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Achievements: watches the running game and notices what the player has done. Works on its own (a line on
 * screen, a list kept in saves\achievements.txt); when the game was started by RecompLauncher the same
 * events go there too, as Recomp Achievements (third_party/rl_achievements).
 *
 * Only the one-player championship counts, full or split screen. Game memory used:
 *   $03DC   mode: low nibble 0 full / 1 split / 2 VS, high nibble 1 = one player, bits 8-9 difficulty
 *   $0444   planet of the next race ($FF after the last one)      $03A8  prize place, 0 = 1st, negative = none
 *   $025B   damage          $025C  boosts left (bits 0-6)         $0392+i level fitted in workshop category i
 *   planets of a championship: $8A:CAC4 easy, $8A:CADE medium, $8A:CB01 hard, $FF ends
 *   star system of a planet: $84:A240
 * What must survive a save state (the races won so far, ...) is stored behind each save (savestate.c). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../emu/snes.h"
#include "../third_party/rl_achievements/include/rl_achievements.h"
#include "achieve.h"

extern int callstack_scan(u32 *targets, u32 *sites, int max);
extern int (*state_extra_save)(u8 *buf, int max);
extern void (*state_extra_load)(const u8 *buf, int n);

enum { A_FINISH, A_PODIUM, A_UPGRADE, A_WIN, A_NOBOOST, A_NODAMAGE, A_SYSTEM, A_HALF, A_FULLCAR, A_SWEEP, A_CHAMPION, A_RUTHLESS, A_EVERYRACE, A_PLANETS };
const AchDef ach_def[ACH_N] = {
    {"race_finished",  "First Flag",            "Finish a championship race", 5},
    {"podium",         "On the Podium",         "Finish a race in the top three", 5},
    {"first_upgrade",  "Spare Parts",           "Fit your first upgrade in the workshop", 5},
    {"race_won",       "Front Runner",          "Win a race", 10},
    {"win_no_boost",   "Engine Only",           "Win a race without using a boost", 10},
    {"win_no_damage",  "Not a Scratch",         "Win a race without taking damage", 25},
    {"system_done",    "Next Star System",      "Qualify for the second star system", 10},
    {"halfway",        "Halfway There",         "Get past the middle of a championship", 25},
    {"full_car",       "Nothing Left to Buy",   "Fit the best engine, tires, gearbox, armor and boost", 25},
    {"system_sweep",   "Clean Sweep",           "Win every race of one star system in one championship", 25},
    {"champion",       "Galactic Champion",     "Finish a championship from the first race to the last", 50},
    {"hard_ruthless",  "Ruthless",              "Finish the Hard championship with Ruthless rivals all the way", 50},
    {"every_race",     "First on Every Race",   "Win every race of one championship", 50},
    {"every_planet",   "First on Every Planet", "Win on all 47 planets, over as many championships as you like", 50},
};

typedef struct {
    char magic[4]; u8 size, known, begun, diff, min_rivals, last_system, in_race, after_race, boosted, damaged, planet, cheated;
    u8 won[8];
} Run;
static Run run;
static struct { u32 earned; u8 won[8]; } life;
static char file[600]; static double (*setting)(const char *); static void (*say)(const char *);
static int prev_nitro = -1, prev_damage = -1, casual_sent, loaded_now, fit0 = -1, titled;
int ach_hold;

static int w8(u32 a) { return S.wram[a & 0x1FFFF]; }
static int w16(u32 a) { return w8(a) | w8(a + 1) << 8; }
static int rom8(u32 a) { u32 o = ((a >> 16) & 0x7F) * 0x8000 + (a & 0x7FFF); return o < S.romsize ? S.rom[o] : 0xFF; }
static int has(const u8 *set, int i) { return set[i >> 3] >> (i & 7) & 1; }
static void add(u8 *set, int i) { set[i >> 3] |= 1 << (i & 7); }

static int stop(int d, int i) { static const u16 T[3] = {0xCAC4, 0xCADE, 0xCB01}; return rom8(0x8A0000 + T[d > 2 ? 2 : d] + i); }
static int stops(int d) { int n = 0; while (n < 48 && stop(d, n) != 0xFF) n++; return n; }
static int stop_of(int d, int planet) { for (int i = 0, n = stops(d); i < n; i++) if (stop(d, i) == planet) return i; return -1; }
static int system_of(int planet) { return planet < 48 ? rom8(0x84A240 + planet) : 255; }

/* ---- what the player keeps for good ---- */
static void keep(void) {
    if (!file[0]) return;
    char tmp[610]; snprintf(tmp, sizeof tmp, "%s.new", file);
    FILE *f = fopen(tmp, "w"); if (!f) return;
    fprintf(f, "Top Gear 3K Revival achievements 1\nearned=%08X\nplanets=", life.earned);
    for (int i = 0; i < 8; i++) fprintf(f, "%02X", life.won[i]);
    fprintf(f, "\n");
    if (fclose(f)) { remove(tmp); return; }
    remove(file); rename(tmp, file);
}
static void recall(void) {
    char l[128]; FILE *f = fopen(file, "r"); if (!f) return;
    while (fgets(l, sizeof l, f)) {
        if (!strncmp(l, "earned=", 7)) life.earned = (u32)strtoul(l + 7, NULL, 16) & ((1u << ACH_N) - 1);
        if (!strncmp(l, "planets=", 8)) for (int i = 0; i < 8; i++) { unsigned v; if (sscanf(l + 8 + i * 2, "%2x", &v) == 1) life.won[i] = (u8)v; }
    }
    fclose(f);
}
int ach_earned(int i) { return i >= 0 && i < ACH_N && (life.earned >> i & 1); }
int ach_planet_won(int p) { return p >= 0 && p < ACH_PLANETS && has(life.won, p); }
int ach_planets(void) { int n = 0; for (int i = 0; i < ACH_PLANETS; i++) n += has(life.won, i); return n; }
int ach_race_number(int *of) {
    int d = w16(0x3DC) >> 8 & 3, i = stop_of(d, w16(0x444)); if (of) *of = stops(d);
    return i + 1;
}

static void earn(int i) {
    if (run.cheated) return;
    rl_ach_event(ach_def[i].event);                  /* every time: one had as Casual can still become Ranked */
    if (life.earned >> i & 1) return;
    life.earned |= 1u << i; keep();
    if (say && !rl_ach_quiet_toasts()) { char m[80]; snprintf(m, sizeof m, "ACHIEVEMENT: %s", ach_def[i].title); say(m); }
}

/* ---- behind each save ---- */
static int extra_save(u8 *b, int max) { if (max < (int)sizeof run) return 0; memcpy(run.magic, "ACH1", 4); run.size = sizeof run; memcpy(b, &run, sizeof run); return sizeof run; }
static void new_run(void) { memset(&run, 0, sizeof run); run.known = 1; run.min_rivals = 3; run.last_system = 255; }
static void extra_load(const u8 *b, int n) {
    if (n >= (int)sizeof run && !memcmp(b, "ACH1", 4) && b[4] == sizeof run) memcpy(&run, b, sizeof run);
    else { new_run(); run.begun = 1; run.min_rivals = 0; }     /* saved by 0.9.1 or older: taken as played from the first race */
    prev_nitro = prev_damage = fit0 = -1; loaded_now = 1; titled = 0;
}

void ach_init(const char *dir, const char *version, double (*get)(const char *), void (*show)(const char *)) {
#ifdef _WIN32
    snprintf(file, sizeof file, "%s\\achievements.txt", dir);
#else
    snprintf(file, sizeof file, "%s/achievements.txt", dir);
#endif
    setting = get; say = show; new_run(); recall();
    state_extra_save = extra_save; state_extra_load = extra_load;
    rl_ach_set_info("top-gear-3k-revival", version);
    rl_ach_init("", NULL, NULL);
    for (int i = 0; i < ACH_N; i++) if (life.earned >> i & 1) rl_ach_event_earlier(ach_def[i].event);
}
void ach_loading(int slot) {                          /* going back to a save of one's own choice is Casual; CONTINUE is not */
    if (slot) rl_ach_casual("save_state"); else rl_ach_save_loaded();
}
void ach_cheated(void) {                              /* a cheat was used: nothing more to earn until the next championship */
    if (run.cheated) return;
    run.cheated = 1; rl_ach_casual("cheats");
    if (say) say("CHEATS: NO ACHIEVEMENTS IN THIS CHAMPIONSHIP");
}
int ach_is_cheated(void) { return run.cheated; }
void ach_idle(void) { rl_ach_frame(); }

static void race_done(void) {
    int place = (s16)w16(0x3A8), d = run.diff, p = run.planet, at = stop_of(d, p), n = stops(d);
    run.after_race = 0;
    if (place < 0 || at < 0 || run.cheated) return;                  /* not qualified: no place that counts */
    earn(A_FINISH);
    if (place <= 2) earn(A_PODIUM);
    if (place) return;
    earn(A_WIN);
    if (!run.boosted) earn(A_NOBOOST);
    if (!run.damaged) earn(A_NODAMAGE);
    add(run.won, p);
    int sweep = 1, all = 1;
    for (int i = 0; i < n; i++) { int q = stop(d, i); if (!has(run.won, q)) { all = 0; if (system_of(q) == system_of(p)) sweep = 0; } }
    if (sweep) earn(A_SWEEP);
    if (all) earn(A_EVERYRACE);
    if (p < ACH_PLANETS && !has(life.won, p)) {
        add(life.won, p); keep();
        if (say && life.earned >> A_WIN & 1) { char m[80]; snprintf(m, sizeof m, "PLANETS WON: %d OF %d", ach_planets(), ACH_PLANETS); say(m); }
    }
    if (ach_planets() == ACH_PLANETS) earn(A_PLANETS);
}

void ach_frame(void) {
    rl_ach_frame();
    if (ach_hold) return;
    u32 t[48], st[48]; int n = callstack_scan(t, st, 48), champ = 0, race = 0, result = 0, shop = 0, title = 0, ending = 0;
    for (int i = 0; i < n; i++) switch (t[i]) {
        case 0x808A8C: champ = 1; break;      case 0x828342: race = 1; break;     case 0x80E4E6: result = 1; break;
        case 0x808BC5: shop = 1; break;       case 0x80FC2A: title = 1; break;    case 0x80FC82: ending = 1; break;
    }
    if (title && !champ && !titled) { titled = 1; new_run(); }      /* back at the title: that championship is over */
    int mode = w16(0x3DC);
    if (!champ || (mode & 0xF0) != 0x10 || (mode & 15) > 1) { if (!champ) run.in_race = run.after_race = 0; fit0 = -1; return; }
    titled = 0;
    int d = mode >> 8 & 3, planet = w16(0x444);

    if (race) {
        if (!run.in_race) {
            if (run.after_race) race_done();
            int at = stop_of(d, planet), riv = setting ? (int)setting("rivals") : 1;
            if (at == 0) { int c = run.cheated; new_run(); run.begun = 1; run.cheated = (u8)c; }
            run.in_race = 1; run.boosted = run.damaged = 0; run.planet = (u8)planet; run.diff = (u8)d; run.last_system = (u8)system_of(planet);
            if (riv < run.min_rivals) run.min_rivals = (u8)(riv < 0 ? 0 : riv);
            if (!casual_sent && setting && (riv < 1 || setting("prize") > 1)) { casual_sent = 1; rl_ach_casual("easier_settings"); }
            static const char *const D[4] = {"Easy", "Medium", "Hard", "Hard"};
            char m[64]; snprintf(m, sizeof m, "%s championship, race %d of %d", D[d], at + 1, stops(d)); rl_ach_presence(m);
            prev_nitro = prev_damage = -1;
        }
        int nitro = w8(0x25C) & 0x7F, dmg = w8(0x25B);
        if (prev_nitro >= 0 && nitro < prev_nitro) run.boosted = 1;
        if (prev_damage >= 0 && dmg > prev_damage) run.damaged = 1;
        prev_nitro = nitro; prev_damage = dmg;
        return;
    }
    if (run.in_race) { run.in_race = 0; if (result) run.after_race = 1; else run.in_race = 1; }     /* the result screen follows a few frames later */
    if (run.after_race && !result) race_done();

    if (shop) {
        run.in_race = 0;
        int sum = 0, best = 1;
        for (int i = 1; i <= 5; i++) { int l = w8(0x392 + i) & 0x7F; sum += l; if (l < 5) best = 0; }
        if (fit0 >= 0 && sum > fit0) earn(A_UPGRADE);
        fit0 = sum;
        if (best) earn(A_FULLCAR);
        int at = stop_of(d, planet);
        if (run.begun && at > 0) {
            if (run.last_system < 12 && system_of(planet) > run.last_system) earn(A_SYSTEM);
            if (at * 2 >= stops(d)) earn(A_HALF);
        }
    } else fit0 = -1;
    if (ending && run.begun) {
        earn(A_CHAMPION);
        if (run.diff == 2 && run.min_rivals >= 3) earn(A_RUTHLESS);
        run.begun = 0;                                              /* once is enough */
    }
}
