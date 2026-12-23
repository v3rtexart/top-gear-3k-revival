/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef CHEATS_H
#define CHEATS_H
void cheat_frame(double (*get)(const char *key));   /* once per emulated frame */
int  cheat_do(const char *cmd);                     /* see cheats.c; 1 = done */
int  cheat_players(void);                           /* players whose championship can be cheated in now: 0, 1 or 2 */
int  rewind_frame(int allowed, int held, void (*loop)(void));   /* the last thing in a frame; does not return when it goes back */
int  cheat_race(void);                              /* 1 in a race */
int  rewind_on(void);
#endif
