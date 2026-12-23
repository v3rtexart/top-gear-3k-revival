/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Public build: the interface the Windows front end expects from the UI layer, with no
 * dependency on the (closed) shader UI. The open build links game_ui_stub.c, which runs the
 * game with its original Super Nintendo display. Rename this to game_ui.h in the public tree. */
#pragma once
#include <stdint.h>

enum { UI_UP, UI_DOWN, UI_LEFT, UI_RIGHT, UI_A, UI_B, UI_X, UI_Y, UI_L, UI_R, UI_START, UI_SELECT, UI_MENU, UI_NBTN };

typedef struct { uint8_t held[UI_NBTN]; int device; } GuiRaw;

typedef struct {
    void   (*poll)(GuiRaw *raw, uint16_t *snes_pad);
    void   (*swap)(void);
    void   (*wait_frame)(void);
    void   (*window_size)(int *w, int *h);
    void   (*apply)(const char *key);
    void   (*quit)(void);
    void   (*loop)(void);
    const char *save_dir;
    const char *ini_path;
    int    (*raw_held)(int device);
    int    (*mouse)(double *x, double *y);             /* pointer, 0..1 in the window; 1 = left button down, 0 up, -1 outside */
    int    (*start)(const char *what);                 /* for the enhanced interface's start window */
} GuiPlatform;

int      gui_init(const char *ui_root, void *(*getproc)(const char *), const GuiPlatform *pf);
uint16_t gui_frame(const uint32_t *fb, int w);
double   gui_get(const char *key);
void     gui_set(const char *key, double v);
const char *gui_gets(const char *key);
void     gui_sets(const char *key, const char *v);
void     gui_toast(const char *msg);
int      gui_launcher(void);
void     gui_slow(void);                             /* frames keep coming late */
int      gui_ok(void);
int      gui_save_slot(int n);
void     gui_load_slot(int n);
int      gui_key_code(int i);
int      gui_pad_code(int i, int second);
uint16_t gui_bind_bit(int i);
