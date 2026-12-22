/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Port features without the enhanced interface: see features.c */
#pragma once
#include <stdint.h>
void feat_init(const char *save_dir, const char *ini_path);
void feat_tweaks(void);                              /* rival speed and prize money, after the machine's reset */
double feat_get(const char *key);
void feat_set(const char *key, double v);            /* and writes tg3000.ini */
int feat_key(int i), feat_pad(int i, int second);
uint16_t feat_bit(int i);
void feat_save(int slot, const uint32_t *fb, int w), feat_load(int slot, void (*loop)(void)), feat_frame(const uint32_t *fb, int w);
void feat_say(const char *msg);                      /* shown in the window title for a moment */
const char *feat_message(void);
