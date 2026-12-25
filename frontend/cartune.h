/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
/* How the player's car drives, in eight stats from 1 to CS_MAX. CS_PLAIN = exactly the original game's car.
 * What a car is (base) and the points given to it later (points) are kept apart and added up; the parts from the
 * workshop work on top of that; CS_ABSORB = how much of what engine, gearbox and boost upgrades add is really used. */
enum { CS_SPEED, CS_ACCEL, CS_GRIP, CS_ARMOR, CS_NITRO, CS_ENERGY, CS_OFFROAD, CS_ABSORB, CS_N };
enum { CS_PLAIN = 10, CS_MAX = 25 };
void car_tune_set(const int base[CS_N], const int points[CS_N]);      /* NULL, NULL: the original car */
/* the computer's cars: base = what all n cars are like, mine = the player's car (from 0). NULL: as in the original.
 * Colour team t (0..6) drives car (mine + 1 + t) % n, never the player's (scene.lua draws them by the same rule) */
void car_tune_rivals(const int (*base)[CS_N], int n, int mine);
double car_tune_top(void);                             /* the player's top speed on a flat road without nitro, as in $0210 */
int  car_tune_get(int stat);                                          /* what counts: base + points, 1..CS_MAX */
