/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Open build of Top Gear 3K Revival: the game with its original Super Nintendo display.
 *
 * The enhanced interface (shader menus, redrawn scenery, themes, modern HUD) is a separate, closed
 * component that ships only in the official release download. This stub stands in for it. Everything
 * that is not interface - widescreen, save states, auto-save, settings, remapping, game tweaks - is
 * open and lives in features.c. */
#include <windows.h>
#include <stdint.h>
#include <string.h>

int gui_key_code(int i) { (void)i; return -1; }                  /* controls: features.c */
int gui_pad_code(int i, int second) { (void)i; (void)second; return -1; }
uint16_t gui_bind_bit(int i) { (void)i; return 0; }

int gui_init(const char *ui_root, void *(*getproc)(const char *), const void *pf) { (void)ui_root; (void)getproc; (void)pf; return 0; }
int gui_launcher(void) { return 0; }                             /* the start window belongs to the enhanced interface */
void gui_slow(void) {}
int gui_ok(void) { return 0; }
const int gui_is_stub = 1;
uint16_t gui_frame(const uint32_t *fb, int w) { (void)fb; (void)w; return 0; }

double gui_get(const char *key) {
    if (!strcmp(key, "scale")) return 3;
    if (!strcmp(key, "volume")) return 1;
    return 0;                               /* wide, fullscreen, hud, scenery, ... off by default */
}
void gui_set(const char *key, double v) { (void)key; (void)v; }
const char *gui_gets(const char *key) { (void)key; return ""; }
void gui_sets(const char *key, const char *v) { (void)key; (void)v; }
void gui_toast(const char *msg) { (void)msg; }
int gui_save_slot(int n) { (void)n; return 0; }
void gui_load_slot(int n) { (void)n; }
int ui_read_pixels(uint32_t *px, int w, int h) { (void)px; (void)w; (void)h; return 0; }
