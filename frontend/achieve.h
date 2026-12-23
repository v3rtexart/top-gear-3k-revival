/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Achievements (frontend/achieve.c). They read the game's memory only and never change the game. */
#pragma once
#include <stdint.h>
typedef struct { const char *event, *title, *text; int points; } AchDef;
enum { ACH_N = 14, ACH_PLANETS = 47 };
extern const AchDef ach_def[ACH_N];
/* get: a setting by name ("rivals", "prize"); say: shows one line to the player */
void ach_init(const char *save_dir, const char *version, double (*get)(const char *key), void (*say)(const char *line));
void ach_frame(void);                 /* once per emulated frame */
void ach_idle(void);                  /* now and then while the game is paused */
void ach_loading(int slot);           /* just before a save is loaded: 0 = the auto-save, 1..9 = the player's own */
void ach_cheated(void);              /* a cheat was used in the running championship */
int  ach_is_cheated(void);
extern int ach_hold;                  /* 1 while the machine runs something that is not the game (music player) */
int  ach_earned(int i);
int  ach_planets(void);               /* planets won at least once, 0..47 */
int  ach_planet_won(int planet);
int  ach_race_number(int *of);        /* race of the running championship, 1.., and how many it has; 0 = none */
