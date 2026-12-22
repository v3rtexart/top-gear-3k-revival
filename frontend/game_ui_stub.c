/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Open build of Top Gear 3K Revival: the game with its original Super Nintendo display.
 *
 * The enhanced interface (shader menus, redrawn scenery, save-state screens, themes) is a
 * separate, closed component that ships only in the official release download. This stub stands
 * in for it so the open source builds and plays: gui_init() returns 0, the front end takes its
 * GDI path, and the game draws exactly as the cartridge did. Controls use the standard layout
 * below; change them with KEY=... / PAD=... lines in tg3000.ini if you like. Save progress with
 * the in-game PASSWORD; the release build adds save states on top. */
#include <windows.h>
#include <stdint.h>

/* SNES pad bit per button, order: B Y Select Start Up Down Left Right A X L R */
static const uint16_t BIT[12] = {0x8000, 0x4000, 0x2000, 0x1000, 0x0800, 0x0400, 0x0200, 0x0100, 0x0080, 0x0040, 0x0020, 0x0010};
/* default keyboard: arrows = d-pad, Z = B, X = A, A = Y, S = X, Q = L, W = R, Enter = Start, Right Shift = Select */
static const int KEY[12] = {'Z', 'A', VK_RSHIFT, VK_RETURN, VK_UP, VK_DOWN, VK_LEFT, VK_RIGHT, 'X', 'S', 'Q', 'W'};
/* default gamepad (XInput bit; 16 = LT, 17 = RT): Xbox A->B, X->Y, Back->Select, Start, d-pad, B->A, Y->X, LB/LT->L, RB/RT->R */
static const int PAD1[12] = {12, 14, 5, 4, 0, 1, 2, 3, 13, 15, 8, 9};
static const int PAD2[12] = {-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 16, 17};

int gui_key_code(int i) { return (i >= 0 && i < 12) ? KEY[i] : -1; }
int gui_pad_code(int i, int second) { return (i >= 0 && i < 12) ? (second ? PAD2[i] : PAD1[i]) : -1; }
uint16_t gui_bind_bit(int i) { return (i >= 0 && i < 12) ? BIT[i] : 0; }

int gui_init(const char *ui_root, void *(*getproc)(const char *), const void *pf) { (void)ui_root; (void)getproc; (void)pf; return 0; }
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
