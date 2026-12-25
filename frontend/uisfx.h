/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Small menu sounds, made here (square waves), 32 kHz stereo like the game's own sound. */
#ifndef UISFX_H
#define UISFX_H
#include <stdint.h>
void uisfx_play(const char *name);                    /* move tick ok back open close err row count level */
int  uisfx_active(void);
void uisfx_mix(int16_t *stereo, int frames);           /* adds what is sounding */
extern int uisfx_menu;                                 /* while a menu holds the game: 1 = the game is silent, 2 = its music plays on, 0 = no menu */
extern int uisfx_kept;                                 /* the music is already playing on in this menu */
#endif
