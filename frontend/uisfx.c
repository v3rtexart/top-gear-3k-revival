/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "uisfx.h"
#include <string.h>
int uisfx_menu, uisfx_kept;
typedef struct { short hz, ms; } Note;
typedef struct { const char *name; int vol, duty, soft; Note n[6]; } Sound;       /* duty in 1/16; soft: gives way to any other sound of the moment */
static const Sound SOUNDS[] = {
    {"move",  1900, 4, 0, {{880, 28}}},
    {"tick",  2000, 8, 0, {{1175, 16}, {1568, 26}}},
    {"ok",    2400, 8, 0, {{784, 40}, {1175, 90}}},
    {"back",  2100, 8, 0, {{659, 36}, {440, 70}}},
    {"open",  1700, 4, 1, {{523, 28}, {659, 28}, {784, 28}, {1047, 60}}},
    {"close", 1500, 4, 1, {{784, 28}, {523, 50}}},
    {"err",   2300, 8, 0, {{147, 70}, {0, 25}, {147, 90}}},
    {"row",   1500, 4, 1, {{988, 34}}},
    {"count", 1000, 2, 1, {{1760, 14}}},
    {"level", 3000, 8, 0, {{523, 85}, {659, 85}, {784, 85}, {1047, 130}, {784, 70}, {1047, 420}}},
};
enum { RATE = 32000, VOICES = 4 };
static struct { const Sound *s; int note, left, len; unsigned ph; int age; } v[VOICES];

static void note(int i) {
    while (v[i].note < 6 && !v[i].s->n[v[i].note].ms) v[i].note = 6;
    if (v[i].note >= 6) { v[i].s = 0; return; }
    v[i].len = v[i].left = v[i].s->n[v[i].note].ms * RATE / 1000; v[i].ph = 0;
}
void uisfx_play(const char *name) {
    const Sound *s = 0; int slot = 0;
    for (unsigned i = 0; i < sizeof SOUNDS / sizeof *SOUNDS; i++) if (!strcmp(name, SOUNDS[i].name)) s = &SOUNDS[i];
    if (!s) return;
    for (int i = 0; i < VOICES; i++) if (v[i].s && v[i].age < RATE / 12) {
        if (s->soft || v[i].s == s) return;            /* "ok" and the window it opens are one sound */
        if (v[i].s->soft) v[i].s = 0;
    }
    for (int i = 0; i < VOICES; i++) { if (!v[i].s) { slot = i; break; } if (v[i].age > v[slot].age) slot = i; }
    v[slot].s = s; v[slot].note = 0; v[slot].age = 0; note(slot);
}
int uisfx_active(void) { for (int i = 0; i < VOICES; i++) if (v[i].s) return 1; return 0; }
void uisfx_mix(int16_t *b, int frames) {
    for (int i = 0; i < VOICES; i++) for (int k = 0; k < frames && v[i].s; k++) {
        int hz = v[i].s->n[v[i].note].hz, done = v[i].len - v[i].left, a = v[i].s->vol;
        if (done < 32) a = a * done / 32;              /* no clicks */
        a = (int)((long long)a * (v[i].left + v[i].len / 4) / (v[i].len + v[i].len / 4)); if (v[i].left < 64) a = a * v[i].left / 64;
        int x = hz ? ((v[i].ph >> 28) < (unsigned)v[i].s->duty ? a : -a) : 0;
        v[i].ph += (unsigned)((unsigned long long)hz * 4294967296ull / RATE); v[i].age++;
        for (int c = 0; c < 2; c++) { int o = b[k * 2 + c] + x; b[k * 2 + c] = (int16_t)(o > 32767 ? 32767 : o < -32768 ? -32768 : o); }
        if (--v[i].left <= 0) { v[i].note++; note(i); }
    }
}
