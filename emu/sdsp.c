/* SPDX-License-Identifier: GPL-3.0-or-later */
/* S-DSP: the SNES sound chip's synthesis half (the SPC700 in apu.c drives it).
 * Written for this project from the publicly documented behaviour of the chip:
 * 8 voices, BRR sample decoding, pitch + pitch modulation, 4-point
 * interpolation, ADSR/GAIN envelopes with the standard rate tables, noise,
 * echo with an 8-tap FIR filter, main/echo volume, 32 kHz stereo output.
 * Sample-accurate (one output per 32 SPC cycles), not cycle-accurate.
 */
#include "snes.h"
#include <math.h>

typedef struct {
    u16 addr, loop_addr;        /* current BRR block, loop point */
    u8 header;                  /* current block header */
    s16 blk[16], prev[3];       /* decoded current block + last 3 samples of the previous one */
    u32 pos;                    /* 4.12 fixed point index into blk */
    int env, mode;              /* envelope (0..0x7FF), mode */
    int kon_delay;
    int out;                    /* last output (for PMON / OUTX), pre-volume */
} Voice;
enum { ATTACK, DECAY, SUSTAIN, RELEASE };

typedef struct {
    u8 r[128];
    Voice v[8];
    u8 kon_pending, endx;
    int counter;
    u16 noise;
    u16 echo_pos;
    s16 fir_l[8], fir_r[8]; int fir_i;
} Dsp;

static Dsp D;
static u8 *A;                   /* ARAM */

/* output ring (interleaved stereo) */
#define RING 65536
static s16 ring[RING * 2];
static u32 ring_w, ring_r;

static s16 gauss[4][256];       /* interpolation weights per fraction, sum = 2048 */

static const int rate_period[32] = {0, 2048, 1536, 1280, 1024, 768, 640, 512, 384, 320, 256, 192, 160, 128, 96, 80,
                                    64, 48, 40, 32, 24, 20, 16, 12, 10, 8, 6, 5, 4, 3, 2, 1};
static const int rate_offset[32] = {0, 0, 1040, 536, 0, 1040, 536, 0, 1040, 536, 0, 1040, 536, 0, 1040, 536,
                                    0, 1040, 536, 0, 1040, 536, 0, 1040, 536, 0, 1040, 536, 0, 1040, 0, 0};

static int rate_hit(int rate) {
    if (!rate) return 0;
    return ((D.counter + rate_offset[rate]) % rate_period[rate]) == 0;
}

static int clamp16(int v) { return v < -32768 ? -32768 : v > 32767 ? 32767 : v; }

void sdsp_reset(u8 *aram) {
    A = aram;
    memset(&D, 0, sizeof D);
    D.r[0x6C] = 0xE0;           /* FLG: soft reset, mute, echo write off */
    D.noise = 0x4000;
    /* bell-shaped 4-tap interpolation kernel (smooth, unity gain) */
    for (int f = 0; f < 256; f++) {
        double x = 1.0 + f / 256.0, w[4], sum = 0;
        for (int k = 0; k < 4; k++) { double d = x - k; w[k] = exp(-(d * d) / (2 * 0.62 * 0.62)); sum += w[k]; }
        int acc = 0;
        for (int k = 0; k < 4; k++) { gauss[k][f] = (s16)(w[k] / sum * 2048 + 0.5); acc += gauss[k][f]; }
        gauss[1][f] += 2048 - acc;
    }
}

static void decode_block(Voice *v) {
    u8 h = A[v->addr];
    v->header = h;
    int shift = h >> 4, filter = (h >> 2) & 3;
    int p1 = v->prev[2], p2 = v->prev[1];      /* stored values are doubled (15-bit << 1) */
    for (int i = 0; i < 16; i++) {
        u8 b = A[(u16)(v->addr + 1 + (i >> 1))];
        int n = (i & 1) ? (b & 0xF) : (b >> 4);
        n = (n ^ 8) - 8;                                   /* sign-extend nibble */
        int s = shift <= 12 ? (n * (1 << shift)) >> 1 : (n < 0 ? -2048 : 0);   /* n * 2^shift: n can be negative */
        int h2 = p2 >> 1;
        switch (filter) {           /* coefficients 15/16; 61/32,-15/16; 115/64,-13/16 on the real (halved) scale */
        case 1: s += (p1 >> 1) + ((-p1) >> 5); break;
        case 2: s += p1 - h2 + (h2 >> 4) + ((p1 * -3) >> 6); break;
        case 3: s += p1 - h2 + ((p1 * -13) >> 7) + ((h2 * 3) >> 4); break;
        }
        s = clamp16(s);
        s = (s16)(u16)((unsigned)s << 1);                   /* 15-bit wrap like hardware */
        v->blk[i] = (s16)s;
        p2 = p1; p1 = (s16)s;
    }
}

static int sample_at(Voice *v, int k) { return k < 0 ? v->prev[3 + k] : v->blk[k]; }

static void key_on(int i) {
    Voice *v = &D.v[i];
    u16 dir = D.r[0x5D] << 8, src = dir + D.r[i * 16 + 4] * 4;
    v->addr = A[src] | (A[(u16)(src + 1)] << 8);
    v->loop_addr = A[(u16)(src + 2)] | (A[(u16)(src + 3)] << 8);
    v->prev[0] = v->prev[1] = v->prev[2] = 0;
    v->pos = 0; v->env = 0; v->mode = ATTACK; v->kon_delay = 5; v->out = 0;
    decode_block(v);
    D.endx &= ~(1 << i);
}

static void next_block(Voice *v, int i) {
    v->prev[0] = v->blk[13]; v->prev[1] = v->blk[14]; v->prev[2] = v->blk[15];
    if (v->header & 1) {                     /* end flag */
        D.endx |= 1 << i;
        v->addr = v->loop_addr;
        if (!(v->header & 2)) { v->mode = RELEASE; v->env = 0; }
    } else v->addr += 9;
    decode_block(v);
}

static void envelope(Voice *v, int i) {
    if (v->mode == RELEASE) { v->env -= 8; if (v->env < 0) v->env = 0; return; }
    u8 a1 = D.r[i * 16 + 5], a2 = D.r[i * 16 + 6], g = D.r[i * 16 + 7];
    int env = v->env;
    if (a1 & 0x80) {
        if (v->mode == ATTACK) {
            int rate = ((a1 & 0x0F) << 1) + 1;
            if (rate_hit(rate)) env += rate == 31 ? 1024 : 32;
            if (env > 0x7FF) { env = 0x7FF; v->mode = DECAY; }
        } else if (v->mode == DECAY) {
            int rate = (((a1 >> 4) & 7) << 1) + 16;
            if (rate_hit(rate)) env -= ((env - 1) >> 8) + 1;
            if ((env >> 8) <= (a2 >> 5)) v->mode = SUSTAIN;
        } else {
            if (rate_hit(a2 & 0x1F)) env -= ((env - 1) >> 8) + 1;
        }
    } else if (!(g & 0x80)) {
        env = (g & 0x7F) << 4;
    } else if (rate_hit(g & 0x1F)) {
        switch ((g >> 5) & 3) {
        case 0: env -= 32; break;
        case 1: env -= ((env - 1) >> 8) + 1; break;
        case 2: env += 32; break;
        case 3: env += env < 0x600 ? 32 : 8; break;
        }
    }
    if (env < 0) env = 0;
    if (env > 0x7FF) env = 0x7FF;
    v->env = env;
}

void sdsp_sample(void) {
    if (--D.counter < 0) D.counter = 0x77FF;
    u8 flg = D.r[0x6C];
    if (flg & 0x80) { for (int i = 0; i < 8; i++) { D.v[i].mode = RELEASE; D.v[i].env = 0; } }
    /* key on / key off */
    if (D.kon_pending) {
        for (int i = 0; i < 8; i++) if (D.kon_pending & (1 << i)) key_on(i);
        D.kon_pending = 0;
    }
    u8 kof = D.r[0x5C];
    for (int i = 0; i < 8; i++) if ((kof & (1 << i)) && D.v[i].kon_delay == 0) D.v[i].mode = RELEASE;
    /* noise */
    if (rate_hit(flg & 0x1F)) {
        int fb = ((D.noise << 13) ^ (D.noise << 14)) & 0x4000;
        D.noise = fb | (D.noise >> 1);
    }
    int main_l = 0, main_r = 0, echo_l = 0, echo_r = 0;
    u8 pmon = D.r[0x2D], non = D.r[0x3D], eon = D.r[0x4D];
    for (int i = 0; i < 8; i++) {
        Voice *v = &D.v[i];
        u8 *r = &D.r[i * 16];
        if (v->kon_delay) { v->kon_delay--; v->out = 0; r[8] = 0; r[9] = 0; continue; }
        /* sample */
        u32 f = (v->pos >> 4) & 0xFF;
        int n = v->pos >> 12;
        int s;
        if (non & (1 << i)) s = (s16)(D.noise << 1);
        else {
            s = (gauss[0][f] * sample_at(v, n - 3) + gauss[1][f] * sample_at(v, n - 2) +
                 gauss[2][f] * sample_at(v, n - 1) + gauss[3][f] * sample_at(v, n)) >> 11;
            s = clamp16(s) & ~1;
        }
        envelope(v, i);
        int out = (s * v->env) >> 11;
        v->out = out;
        r[8] = v->env >> 4;
        r[9] = (u8)(out >> 7);
        int l = (out * (s8)r[0]) >> 7, rr = (out * (s8)r[1]) >> 7;
        main_l = clamp16(main_l + l); main_r = clamp16(main_r + rr);
        if (eon & (1 << i)) { echo_l = clamp16(echo_l + l); echo_r = clamp16(echo_r + rr); }
        /* advance */
        int pitch = (r[2] | (r[3] << 8)) & 0x3FFF;
        if (i > 0 && (pmon & (1 << i))) pitch += ((D.v[i - 1].out >> 5) * pitch) >> 10;
        if (pitch < 0) pitch = 0;
        if (pitch > 0x3FFF) pitch = 0x3FFF;
        v->pos += pitch;
        while ((v->pos >> 12) >= 16) { v->pos -= 16 << 12; next_block(v, i); }
    }
    /* echo */
    u16 base = D.r[0x6D] << 8;
    int len = D.r[0x7D] & 0x0F ? (D.r[0x7D] & 0x0F) * 0x800 : 4;
    u16 ea = base + D.echo_pos;
    s16 in_l = (s16)(A[ea] | (A[(u16)(ea + 1)] << 8)) >> 1;
    s16 in_r = (s16)(A[(u16)(ea + 2)] | (A[(u16)(ea + 3)] << 8)) >> 1;
    D.fir_i = (D.fir_i + 1) & 7;
    D.fir_l[D.fir_i] = in_l; D.fir_r[D.fir_i] = in_r;
    int fl = 0, fr = 0;
    for (int k = 0; k < 8; k++) {
        int c = (s8)D.r[k * 16 + 0x0F];
        int idx = (D.fir_i + 1 + k) & 7;                    /* FIR0 applies to the oldest sample */
        fl += (D.fir_l[idx] * c) >> 6; fr += (D.fir_r[idx] * c) >> 6;
    }
    fl = clamp16(fl) & ~1; fr = clamp16(fr) & ~1;
    if (!(flg & 0x20)) {
        int wl = clamp16(echo_l + ((fl * (s8)D.r[0x0D]) >> 7)) & ~1;
        int wr = clamp16(echo_r + ((fr * (s8)D.r[0x0D]) >> 7)) & ~1;
        A[ea] = wl & 0xFF; A[(u16)(ea + 1)] = (wl >> 8) & 0xFF;
        A[(u16)(ea + 2)] = wr & 0xFF; A[(u16)(ea + 3)] = (wr >> 8) & 0xFF;
    }
    D.echo_pos += 4;
    if (D.echo_pos >= len) D.echo_pos = 0;
    int ol = clamp16(((main_l * (s8)D.r[0x0C]) >> 7) + ((fl * (s8)D.r[0x2C]) >> 7));
    int or_ = clamp16(((main_r * (s8)D.r[0x1C]) >> 7) + ((fr * (s8)D.r[0x3C]) >> 7));
    if (flg & 0x40) ol = or_ = 0;
    ring[(ring_w % RING) * 2] = (s16)ol;
    ring[(ring_w % RING) * 2 + 1] = (s16)or_;
    ring_w++;
    if (ring_w - ring_r > RING) ring_r = ring_w - RING;
}

u8 sdsp_read(u8 a) {
    a &= 0x7F;
    if (a == 0x7C) return D.endx;
    return D.r[a];
}

void sdsp_write(u8 a, u8 v) {
    if (a >= 0x80) return;
    D.r[a] = v;
    if (a == 0x4C) D.kon_pending |= v;
    if (a == 0x7C) D.endx = 0;
}

/* frontend: pull up to max stereo frames */
int sdsp_take(s16 *dst, int max) {
    int n = 0;
    while (n < max && ring_r != ring_w) {
        dst[n * 2] = ring[(ring_r % RING) * 2];
        dst[n * 2 + 1] = ring[(ring_r % RING) * 2 + 1];
        ring_r++; n++;
    }
    return n;
}
int sdsp_available(void) { return (int)(ring_w - ring_r); }
void sdsp_discard(void) { ring_r = ring_w; }

void sdsp_state_regions(void (*reg)(void *, size_t)) { reg(&D, sizeof D); }

void sdsp_debug(void) {
    fprintf(stderr, "DSP MVOL %d/%d EVOL %d/%d FLG %02X EON %02X NON %02X PMON %02X DIR %02X ESA %02X EDL %02X EFB %d KOF %02X ENDX %02X\n",
            (s8)D.r[0x0C], (s8)D.r[0x1C], (s8)D.r[0x2C], (s8)D.r[0x3C], D.r[0x6C], D.r[0x4D], D.r[0x3D], D.r[0x2D], D.r[0x5D], D.r[0x6D], D.r[0x7D], (s8)D.r[0x0D], D.r[0x5C], D.endx);
    for (int i = 0; i < 8; i++) {
        u8 *r = &D.r[i * 16]; Voice *v = &D.v[i];
        fprintf(stderr, " v%d vol %4d/%4d pitch %04X src %02X adsr %02X%02X gain %02X | addr %04X hdr %02X env %03X mode %d out %6d blk0 %6d\n",
                i, (s8)r[0], (s8)r[1], r[2] | (r[3] << 8), r[4], r[5], r[6], r[7], v->addr, v->header, v->env, v->mode, v->out, v->blk[0]);
    }
    fprintf(stderr, " FIR:"); for (int k = 0; k < 8; k++) fprintf(stderr, " %d", (s8)D.r[k * 16 + 15]); fprintf(stderr, "\n");
}
