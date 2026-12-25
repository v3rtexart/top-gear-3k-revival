/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Levels: experience for a finished race, points to spend on the car. One-player championship with car stats (cartune.h). */
#ifndef PROGRESS_H
#define PROGRESS_H
enum { XP_PLACE, XP_CREDITS, XP_SECRETS, XP_TOPSPEED, XP_NITRO_USED, XP_NITRO_CLEAN, XP_NITRO_LEFT, XP_ROWS };
enum { PG_CARS = 32, PG_STATS = 8, PG_POINTS = 2 /* a level */, PG_LEVELS = 61 /* the last one: 120 points, enough for 25 everywhere */ };

void prog_init(void);
void prog_frame(int on);                               /* once a picture; on: car stats are in use */
int  prog_level(void);
int  prog_level_of(long xp);
long prog_xp_at(int level);                            /* what it takes to be there */
int  prog_free(int car);                               /* points not spent yet */
const int *prog_points(int car);
int  prog_spend(int car, int stat, int base);          /* one point; 0: none left, or that stat is full */
int  prog_race_number(void);                           /* races before this one in the championship, -1 unknown */
long prog_rival_xp(int races, int place);              /* what a computer driver has by then */
/* for the screen: level, xp, xp here, xp next, fresh (0 none, 1 after a race, 2 catching up), xp before, place, secrets, clean nitros,
   nitros left, crashes, pool, awarded, then the XP_ROWS; returns how many */
int  prog_report(double *out, int max);
void prog_seen(void);
/* the running race's counters, for rewind */
int  prog_race(void *b, int max, int set);
#endif
