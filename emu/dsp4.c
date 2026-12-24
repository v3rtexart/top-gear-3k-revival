/* dsp4.c - the DSP-4 math coprocessor of Top Gear 3000, as the SNES CPU sees it.
 *
 * Top Gear 3K Revival. Copyright the Top Gear 3K Revival contributors.
 * SPDX-License-Identifier: GPL-3.0-or-later
 * This program is free software: you can redistribute it and/or modify it under the terms of
 * the GNU General Public License as published by the Free Software Foundation, either
 * version 3 of the License, or (at your option) any later version.
 *
 * Written from the behaviour specification in the project's clean-room process (the
 * DSP-4 behaviour specification, SPEC.md, and its test material). No other emulator's
 * DSP-4 code was consulted.
 *
 * Structure
 *   The chip is a word-driven state machine. Bytes from the data port pair up into words;
 *   while a command runs, its words are collected into `inbuf` until the current group
 *   (`need` words) is complete, then the handler for the current (command, phase) runs,
 *   appends its reply and chooses the next group. Everything that links one word to the
 *   next lives in one plain struct (`K`): no pointers, so a save state can copy it raw and
 *   a command in progress resumes exactly after a load (in the middle of a block, a colour
 *   exchange, a part list, with half a word latched or with an unread reply).
 *
 *   Not chip state (not saved, not reset): the widescreen extension and frame stamps, the
 *   drop counters, the per-command counts and the log.
 */
#include "snes.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- project interface (not chip state) ---------------------------------------------- */
FILE *dsp4_log;
int dsp4_wide_ext;
u64 dsp4_wide_frame = ~0ull, dsp4_split_frame = ~0ull;
u64 dsp4_sprite_drops, dsp4_row_drops;
static u64 op_uses[0x12];

/* ---- chip state ------------------------------------------------------------------------ */
#define AREA 512
#define IDLE (-1)
#define RESYNC_FRAMES 60

enum {                       /* phases of a running command */
    PH_PARAMS,               /* fixed parameter words */
    PH_HEAD,                 /* road / 08: first word of the next block */
    PH_BODY,                 /* road / 08: rest of the block */
    PH_SPLICE,               /* road 01/0F: the three words after 8001 */
    PH_TINTX,                /* road 0F/10: one colour exchange pair */
    PH_REC,                  /* 09: record words a, b */
    PH_CAR,                  /* 09: car words f, Ya, Yb, Xa, Xb, dc, E */
    PH_CAR2,                 /* 09: car words F, G */
    PH_SCEN,                 /* 09: scenery words X, -, E, F, G */
    PH_TAG,                  /* 09: part word T */
    PH_OFS,                  /* 09: part words dy, dx */
    PH_JUNK                  /* 09: the two offset words after a tag that is not one (see spr_tag) */
};

typedef struct {
    /* port */
    u32 rlen, rpos;          /* reply bytes produced / consumed */
    u32 lo_valid, lo_val;    /* latched low byte of an incoming word */
    /* command progress */
    s32 op, phase, need, have;
    s32 xchg_left;           /* 0F/10: colour exchanges still to come for the pending segment */
    s32 head;                /* road/08 block: first word; 09: part tag T */
    u32 resync, resync_frame;   /* recovery after a legacy save-state load (dsp4_reset_legacy) */
    /* sprite budget */
    s32 placed, band_base;
    s32 band[32];
    /* road projection (01 0D 0F 07 10) */
    u32 zpos, xpos, zvel, xvel, xbias;    /* 16.16, wrapping */
    s32 zacc, xacc, fork, fork_step;
    s32 scale, tint, lineptr, top, ref, basev, persp, centre, drawn, lastl;
    s32 prevv, prevh;
    s32 pend_n, pend_v, pend_h;           /* segment waiting for its colour exchanges */
    /* 08 edge windows */
    s32 emax[4], emin[4], ebase[4];
    s32 eptr[2], etop[2], ex[2], ey[2], ed[2];
    /* 09 sprite projection */
    s32 vp[7], vleft, vright, ground;
    s32 large, kind;                       /* current list (1 = 16x16), record kind (0 scenery, 1 car) */
    s32 sl, sd, sx, se, sf, sg;            /* scenery record L, d, X, E, F, G */
    s32 cx, cy, cdc, cf, cg;               /* car: car_x, Yl, dc, F, G */
    u16 inbuf[48];
    u8 sizes[128];
    u8 area[AREA];
} Chip;

static Chip K;

static s32 lo16(s32 v) { return (s16)(u16)v; }
static s32 mul15(s32 a, s32 b) { return (a * b) >> 15; }     /* s16 x s16 fits in 32 bits */
static s32 wrap32(u32 v) { return (s32)v; }

/* ---- log ------------------------------------------------------------------------------- */
static int log_level(void) {        /* 0 = off, 1 = commands, 2 = bytes */
    static int cached = -1;
    if (!dsp4_log) return 0;
    if (cached < 0) { const char *e = getenv("DSP4LOG"); cached = !e ? 0 : atoi(e) >= 2 ? 2 : 1; }
    return cached;
}

/* ---- reply ----------------------------------------------------------------------------- */
static void put8(u8 b) {
    if (K.rpos >= K.rlen) { K.rpos = 0; K.rlen = 0; }
    if (K.rlen < AREA) K.area[K.rlen] = b;
    K.rlen++;
}
static void put16(s32 w) { put8((u8)w); put8((u8)((u32)w >> 8)); }

/* ---- sprite budget --------------------------------------------------------------------- */
static int ext_now(void) { int e = dsp4_wide_ext; return e < 0 ? 0 : e > 128 ? 128 : e; }

/* VS, widened: two views side by side, each e pixels wider at both sides. Their sprites would overlap in the
   picture memory's 9-bit x, so the right view's are moved up by dsp4_vs_shift(e): below 121 + e = left view,
   above = right view. Undone in ppu.c. At the greatest width the outermost 8 pixels are given up to make room. */
int dsp4_vs_ext;                 /* the extension the last VS sprite list was made for */
static int vs_now(void) { return ext_now() > 0 && (S.wram[1] | S.wram[2] << 8 | S.wram[3] << 16) == 0x839721; }
static int vs_e(void) { return (ext_now() + 1) / 2; }
static int vs_trim(int e) { return e > 60 ? (2 * e - 120 > 8 ? 8 : 2 * e - 120) : 0; }
int dsp4_vs_shift(int e) { return 2 * e - vs_trim(e); }

static int place(s32 x, s32 y, int large) {
    int full = K.placed >= 128;
    if (full) dsp4_sprite_drops++;
    if (y >= 0 && (y & 0x1FF) >= 235) return 0;
    s32 units = large ? 2 : 1;
    s32 r0 = (y >> 3) & 31, r1 = (r0 + 1) & 31;
    s32 limit = K.band_base * (256 + 2 * ext_now()) / 256;
    if (K.band[r0] + units > limit || (large && K.band[r1] + units > limit)) { dsp4_row_drops++; return 0; }
    if (full) return 0;
    K.band[r0] += units;
    if (large) K.band[r1] += units;
    K.sizes[K.placed] = (u8)(((u16)x > 255 ? 1 : 0) | (large ? 2 : 0));
    K.placed++;
    return 1;
}

static void set_bands(s32 base) { K.band_base = base; memset(K.band, 0, sizeof K.band); }

/* ---- small commands -------------------------------------------------------------------- */
static void op_mul(void) {
    s32 p = (s32)(s16)K.inbuf[0] * (s16)K.inbuf[1];
    put16(p); put16(p >> 16);
}
static void op_unpack(void) {
    static const int sh[4] = { 8, 12, 0, 4 };
    for (int i = 0; i < 4; i++) {
        s32 n = (K.inbuf[1] >> sh[i]) & 15;
        if (n >= 8) n -= 16;
        put16(n * 0x30);
    }
}
static void op_pack(void) {
    u32 r = 0;
    for (int i = 0; i < 4; i++) r |= (u32)((((s32)(s16)K.inbuf[i] * 1364) >> 16) & 15) << (4 * i);
    put16((s32)r);
}
static void op_small_sprite(void) {
    s32 x = (s16)K.inbuf[0], y = (s16)K.inbuf[1];
    if (x >= 128 && vs_now()) x += dsp4_vs_shift(vs_e());
    if (place(x, y, 0)) { put16(1); put16(((y & 0xFF) << 8) | (x & 0xFF)); put16(K.inbuf[2]); }
    else put16(0);
}
static void op_size_table(void) {
    for (int i = 0; i < 32; i++)
        put8((u8)(K.sizes[4 * i] | K.sizes[4 * i + 1] << 2 | K.sizes[4 * i + 2] << 4 | K.sizes[4 * i + 3] << 6));
}

/* ---- road projection ------------------------------------------------------------------- */
static int road_has_tint_x(void) { return K.op == 0x0F || K.op == 0x10; }

static void await_head(void) { K.phase = PH_HEAD; K.need = 1; }

static void road_lines(s32 n, s32 v, s32 h) {
    s32 r = 0x8000 / (n < 63 ? n : 63);
    u32 sv = ((u32)v - (u32)K.prevv) * (u32)r << 1;
    u32 sh = (u32)(lo16(h - K.prevh) * r) << 1;
    u32 av = ((u32)K.prevv << 16) + 0x8000u;
    u32 ah = ((u32)K.prevh << 16) + 0x8000u;
    for (s32 i = 0; i < n; i++) {
        put16(K.lineptr);
        put16((wrap32(av) >> 16) + K.tint);
        put16(wrap32(ah) >> 16);
        K.lineptr = (u16)(K.lineptr - 4);
        av += sv; ah += sh;
    }
}

static void road_close(s32 n, s32 v, s32 h) {
    if (n > 0) road_lines(n, v, h);
    K.prevv = v; K.prevh = h;
    await_head();
}

/* the screen-line count of a segment at line l (and the drawn-limit update) */
static s32 road_count(s32 l) {
    s32 n;
    if (l < K.top) {
        n = K.lastl - K.top;
        if (n < 0) n = 0;
        K.drawn = K.top;
    } else if (l < K.drawn) {
        n = (K.op == 0x01 || K.op == 0x0F) ? lo16(K.drawn - l) : lo16(K.lastl - l);
        K.drawn = l;
    } else n = 0;
    return n;
}

static void road_finish(s32 n, s32 l, s32 v, s32 h) {
    K.lastl = l;
    if (road_has_tint_x() && n != 0) {
        K.pend_n = n; K.pend_v = v; K.pend_h = h;
        K.xchg_left = 4;
        K.phase = PH_TINTX; K.need = 2;
        return;
    }
    road_close(n, v, h);
}

static s32 road_vert(s32 l) { return K.basev + (K.ref - l) - K.persp + mul15(K.persp, K.scale); }

/* one segment of 01 / 0D / 0F at the current positions */
static void road_seg_course(void) {
    s32 d = K.scale;
    s32 o0 = lo16(wrap32(K.xpos + K.xbias) >> 16);
    s32 fork_term = 0;
    if (K.op == 0x01) fork_term = mul15(K.fork, d);
    else if (K.op == 0x0D) fork_term = mul15(lo16(K.fork + K.fork_step), d);
    s32 o1 = lo16(mul15(o0, d) + fork_term);
    s32 o2 = lo16(wrap32(K.zpos) >> 16);
    s32 l = lo16(mul15(o2, d));
    s32 v = road_vert(l);
    s32 h = lo16(K.centre + o1);
    put16(o0); put16(o1); put16(o2); put16(l);
    s32 n = road_count(l);
    put16(n);
    road_finish(n, l, v, h);
}

/* one segment of 07 / 10 from a precomputed block */
static void road_seg_block(const u16 *b, int first) {
    s32 d = (s16)b[0];
    if (K.op == 0x07 || first) K.tint = (s16)b[5];
    K.scale = d;
    s32 o1 = lo16((s16)b[3] + mul15((s16)b[4], d));
    s32 l = lo16((s16)b[1] + mul15((s16)b[2], d));
    s32 v = road_vert(l);
    s32 h = lo16(K.centre + o1);
    put16(o1); put16(l);
    s32 n = road_count(l);
    put16(n);
    road_finish(n, l, v, h);
}

static void road_common(const u16 *p) {       /* words P2..P5, P8..P10 shared by all five */
    K.drawn = K.ref = (s16)p[2];
    K.top = (s16)p[3];
    K.basev = lo16(p[4] - p[5]);
    K.centre = (s16)p[8];
    K.lineptr = p[9];
    K.persp = (s16)p[10];
    K.prevv = K.basev;
}

static void road_start(void) {
    const u16 *p = K.inbuf + (road_has_tint_x() ? 1 : 0);
    road_common(p);
    if (K.op == 0x07 || K.op == 0x10) {
        K.lastl = (s16)p[1];
        K.prevh = lo16(p[8] + (s16)p[7]);
        road_seg_block(p + 11, 1);
        return;
    }
    K.zpos = (u32)p[1] << 16 | p[0];
    K.lastl = (s16)p[1];
    K.xpos = (u32)p[7] << 16 | p[6];
    K.zvel = (u32)p[12] << 16 | p[11];
    K.xvel = (u32)p[14] << 16 | p[13];
    K.scale = (s16)p[15];
    if (K.op == 0x0D) {
        K.xbias = (u32)((s32)(s16)p[17] * 256);
        K.zacc = (s16)p[18]; K.xacc = (s16)p[19]; K.tint = (s16)p[20];
    } else {
        K.xbias = (u32)p[18] << 16 | p[17];
        K.zacc = (s16)p[19]; K.xacc = (s16)p[20]; K.tint = (s16)p[21];
        K.fork = 0; K.fork_step = 0;
    }
    K.prevh = lo16(K.centre + (wrap32(K.xpos) >> 16));
    road_seg_course();
}

static void road_head(void) {
    u16 a = K.inbuf[0];
    if (a == 0x8000) { K.op = IDLE; return; }
    if (a == 0x8001 && (K.op == 0x01 || K.op == 0x0F)) { K.phase = PH_SPLICE; K.need = 3; return; }
    K.head = a;
    K.phase = PH_BODY;
    K.need = (K.op == 0x07 || K.op == 0x10) ? 5 : 3;
}

static void road_body(void) {
    if (K.op == 0x07 || K.op == 0x10) {
        u16 b[6] = { (u16)K.head, K.inbuf[0], K.inbuf[1], K.inbuf[2], K.inbuf[3], K.inbuf[4] };
        road_seg_block(b, 0);
        return;
    }
    K.zvel += (u32)(K.zacc * 256); K.zpos += K.zvel;
    K.xvel += (u32)(K.xacc * 256); K.xpos += K.xvel;
    if (K.op == 0x01 || K.op == 0x0F) K.fork = lo16(K.fork + K.fork_step);
    K.scale = (s16)K.head;
    K.zacc = (s16)K.inbuf[0]; K.xacc = (s16)K.inbuf[1]; K.tint = (s16)K.inbuf[2];
    road_seg_course();
}

static void road_splice(void) {
    s32 dd = (s16)K.inbuf[0], a = (s16)K.inbuf[1];
    K.fork = a;
    K.fork_step = (s16)K.inbuf[2];
    K.prevh = lo16(K.prevh + mul15(a, dd));
    await_head();
}

static void road_tint_exchange(void) {
    s32 f = (s16)K.inbuf[0], col = K.inbuf[1], out = 0;
    for (int c = 0; c < 3; c++) out |= ((((col >> (5 * c)) & 31) * f >> 15) & 31) << (5 * c);
    put16(out);
    if (--K.xchg_left > 0) { K.need = 2; return; }
    road_close(K.pend_n, K.pend_v, K.pend_h);
}

/* ---- 08: road edge windows ------------------------------------------------------------- */
static s32 edge_clamp(int k, s32 v) {
    if (v < K.emin[k]) v = K.emin[k];
    if (v > K.emax[k]) v = K.emax[k];
    return v & 0xFF;
}

static void edges_start(void) {
    const u16 *p = K.inbuf;
    for (int k = 0; k < 4; k++) {
        K.emax[k] = (s16)p[k]; K.emin[k] = (s16)p[4 + k]; K.ebase[k] = (s16)p[16 + k];
    }
    K.eptr[0] = p[20]; K.eptr[1] = p[22];
    K.etop[0] = (s16)p[28]; K.etop[1] = (s16)p[30];
    K.ed[0] = K.ed[1] = (s16)p[36];
    K.ex[0] = (s16)p[37]; K.ey[0] = (s16)p[38];
    K.ex[1] = (s16)p[39]; K.ey[1] = (s16)p[40];
    put16(edge_clamp(0, lo16(K.ebase[0] - K.ex[0] + (s16)p[41])) |
          edge_clamp(1, lo16(K.ebase[1] - K.ex[0] + (s16)p[42])) << 8);
    await_head();
}

static void edges_head(void) {
    if (K.inbuf[0] == 0x8000) { put16(0); K.op = IDLE; return; }
    K.head = K.inbuf[0];
    K.phase = PH_BODY; K.need = 8;
}

static void edges_body(void) {
    s32 d = (s16)K.head;
    s32 xn[2] = { (s16)K.inbuf[0], (s16)K.inbuf[2] };
    s32 yn[2] = { (s16)K.inbuf[1], (s16)K.inbuf[3] };
    s32 w[4] = { (s16)K.inbuf[4], (s16)K.inbuf[5], (s16)K.inbuf[6], (s16)K.inbuf[7] };
    s32 nx[2];
    for (int j = 0; j < 2; j++) {
        int src = j;
        if (j == 0 && (K.inbuf[5] == 0x3FFF || K.inbuf[4] == 0xC001)) src = 1;
        s32 l = yn[j];
        if (l < K.etop[j]) { K.ey[j] = l; put16(0); nx[j] = xn[j]; continue; }
        s32 n = lo16(K.ey[j] - l);
        if (n <= 0) { put16(0); nx[j] = xn[j]; continue; }
        put16(n);
        s32 r = 0x8000 / (n < 63 ? n : 63);
        u32 step[2], acc[2];
        for (int e = 0; e < 2; e++) {
            int k = 2 * j + e;
            u32 s = (u32)K.ebase[k] - (u32)K.ex[src] + (u32)mul15(w[k], K.ed[src]);
            u32 en = (u32)K.ebase[k] - (u32)xn[src] + (u32)mul15(w[k], d);
            step[e] = (en - s) * (u32)r << 1;
            acc[e] = s << 16;
        }
        for (s32 i = 0; i < n; i++) {
            acc[0] += step[0]; acc[1] += step[1];
            put16(K.eptr[j]);
            put16(edge_clamp(2 * j, lo16(wrap32(acc[0]) >> 16)) | edge_clamp(2 * j + 1, lo16(wrap32(acc[1]) >> 16)) << 8);
            K.eptr[j] = (u16)(K.eptr[j] - 4);
        }
        K.ey[j] = l; K.ed[j] = d; nx[j] = xn[src];
    }
    K.ex[0] = nx[0]; K.ex[1] = nx[1];
    await_head();
}

/* The cars of the last few sprite lists, with their exact place and size and the parts made for them. Only read by a
   front end that wants to draw them itself; nothing here changes what the game gets. */
Dsp4Cars dsp4_cars[DSP4_CAR_LISTS]; int dsp4_cars_at;
static Dsp4Car *car_now;
static void cars_new_list(void) { dsp4_cars_at = (dsp4_cars_at + 1) % DSP4_CAR_LISTS; dsp4_cars[dsp4_cars_at].n = 0; dsp4_cars[dsp4_cars_at].frame = S.frame; car_now = NULL; }
static void car_begin(void) {
    Dsp4Cars *l = &dsp4_cars[dsp4_cars_at]; car_now = NULL;
    if (l->n >= DSP4_CARS) return;
    Dsp4Car *c = car_now = &l->c[l->n++]; memset(c, 0, sizeof *c);
    c->x = (s16)lo16(K.vp[0] + mul15(K.cx, K.cdc)); c->y = (s16)lo16(K.vp[1] + mul15(K.cy, K.cdc) + K.cf); c->scale = (s16)K.cdc; c->attr = (u16)K.cg;
    s32 gl = lo16(K.ground); c->ground = (s16)(gl <= K.vp[6] ? gl : 0x7FFF); c->left = 999; c->right = -999;
}
static void car_extent(s32 dx, s32 size) { if (!car_now) return; if (dx < car_now->left) car_now->left = (s16)dx; if (dx + size > car_now->right) car_now->right = (s16)(dx + size); }
static void car_part(s32 x, s32 y, u16 t) {
    if (!car_now || car_now->n >= DSP4_CAR_PARTS) return;
    int i = car_now->n++; car_now->px[i] = (u8)x; car_now->py[i] = (u8)y; car_now->tag[i] = t;
}

/* ---- 09: sprite projection ------------------------------------------------------------- */
#define GROUND_NONE 0x10000

static void spr_await_record(void) { K.phase = PH_REC; K.need = 2; }
static void spr_await_tag(void) { K.phase = PH_TAG; K.need = 1; }

static void spr_start(void) {
    for (int i = 0; i < 7; i++) K.vp[i] = (s16)K.inbuf[i];
    K.ground = GROUND_NONE;
    int ext = ext_now();
    int full = K.vp[3] == 0 && K.vp[4] == 0x100;
    if (ext > 0) {
        if (full) dsp4_wide_frame = S.frame; else dsp4_split_frame = S.frame;
    }
    if (ext > 0 && full) { K.vleft = -ext; K.vright = 256 + ext; }
    else if (vs_now()) { int e = vs_e(); dsp4_vs_ext = ext; K.vleft = K.vp[3] - e + vs_trim(e); K.vright = K.vp[4] + e; }
    else { K.vleft = K.vp[3]; K.vright = K.vp[4]; }
    spr_await_record();
}

static void spr_record(void) {
    s32 a = (s16)K.inbuf[0];
    u16 b = K.inbuf[1];
    if (a <= 255) { s32 g = K.vp[1] + a; if (g < K.ground) K.ground = g; }
    if (b == 0x8000) { K.op = IDLE; return; }
    if (b == 0x0000) { spr_await_record(); return; }
    if (b == 0x9000) { K.kind = 1; K.phase = PH_CAR; K.need = 7; return; }
    K.kind = 0; K.sl = a; K.sd = (s16)b;
    K.phase = PH_SCEN; K.need = 5;
}

static void spr_lists_begin(void) { if (K.kind) car_begin(); else car_now = NULL; K.large = 1; spr_await_tag(); }

static void spr_car(void) {
    int64_t f = K.inbuf[0];
    int64_t ya = (s16)K.inbuf[1], yb = (s16)K.inbuf[2], xa = (s16)K.inbuf[3], xb = (s16)K.inbuf[4];
    /* floor division by 65536 of a signed 64-bit product: an arithmetic shift; done with a
       bias so no negative value is shifted */
    const int64_t bias = (int64_t)1 << 40;
    s32 xl = lo16((s32)(xb + (((xa - xb) * f + bias * 65536) >> 16) - bias));
    s32 yl = lo16((s32)(ya - (((ya - yb) * (65536 - f) + bias * 65536) >> 16) + bias));
    K.cdc = (s16)K.inbuf[5];
    K.cy = yl;
    K.cx = lo16((s16)K.inbuf[6] - xl);
    put16(K.cx);
    K.phase = PH_CAR2; K.need = 2;
}

static void spr_car2(void) { K.cf = (s16)K.inbuf[0]; K.cg = K.inbuf[1]; spr_lists_begin(); }

static void spr_scenery(void) {
    K.sx = (s16)K.inbuf[0]; K.se = (s16)K.inbuf[2]; K.sf = (s16)K.inbuf[3]; K.sg = K.inbuf[4];
    spr_lists_begin();
}

static int tag_ok(u16 t) {
    switch (t >> 8) { case 0x20: case 0x2E: case 0x40: case 0x60: case 0xA0: case 0xC0: case 0xE0: return 1; }
    return 0;
}

static void spr_tag(void) {
    u16 t = K.inbuf[0];
    if (t == 0x0000) {
        if (K.large) { K.large = 0; spr_await_tag(); }
        else spr_await_record();
        return;
    }
    if (t == 0x8000) { K.op = IDLE; return; }
    /* Not a tag. The game sends one when a car sits just behind the start line as a split-screen view passes it:
       its picture number comes out negative and points at unrelated ROM. The game then sends the two offset words
       and waits for an answer, so the part is taken and answered with "nothing drawn". */
    if (!tag_ok(t)) { K.phase = PH_JUNK; K.need = 2; return; }
    K.head = t;
    K.phase = PH_OFS; K.need = 2;
}

static void part_end(void) { if (K.placed >= 128) dsp4_sprite_drops++; }

static void spr_part(void) {
    s32 dy = (s16)K.inbuf[0], dx = (s16)K.inbuf[1];
    s32 size = K.large ? 16 : 8;
    s32 x, y, attr;
    const s32 *h = K.vp;
    if (K.kind == 0) {
        x = lo16(h[0] - K.sx + mul15(K.se, K.sd) + dx);
        y = lo16(h[1] + K.sl + dy + mul15(K.sf, K.sd));
        attr = K.sg;
    } else {
        x = lo16(h[0] + mul15(K.cx, K.cdc) + dx);
        y = lo16(h[1] + mul15(K.cy, K.cdc) + K.cf + dy);
        attr = K.cg;
        car_extent(dx, size);
    }
    s32 gl = lo16(K.ground);
    spr_await_tag();
    if (x < K.vleft - size + 1 || x > K.vright) goto reject;
    if (h[3] >= 128 && vs_now()) x += dsp4_vs_shift(vs_e());
    if (y > (gl <= h[6] ? gl : h[6])) goto reject;
    if (gl <= h[6] && y > gl - size) {
        if (gl < h[5] - size + 1) goto reject;
        if (place(x, gl, K.large)) { put16(1); put16(((gl & 0xFF) << 8) | (x & 0xFF)); put16(0xEE); }
        else { put16(0); part_end(); part_end(); return; }
    }
    if (y < h[5] - size + 1) goto reject;
    if (place(x, y, K.large)) { put16(1); put16(((y & 0xFF) << 8) | (x & 0xFF)); put16(attr + K.head); if (K.kind) car_part(x, y, (u16)(attr + K.head)); }
    put16(0);
    part_end();
    return;
reject:
    put16(0);
    part_end();
}

/* ---- dispatch -------------------------------------------------------------------------- */
static void begin(u16 w) {
    if (log_level()) fprintf(dsp4_log, "%llu CMD %04X\n", (unsigned long long)S.frame, w);
    s32 need;
    switch (w) {
    case 0x00: need = 2; break;
    case 0x01: need = 22; break;
    case 0x07: need = 17; break;
    case 0x08: need = 45; break;
    case 0x09: need = 7; break;
    case 0x0A: case 0x0B: need = 3; break;
    case 0x0D: need = 21; break;
    case 0x0F: need = 23; break;
    case 0x10: need = 18; break;
    case 0x11: need = 4; break;
    case 0x03: op_uses[w]++; set_bands(33); return;
    case 0x0E: op_uses[w]++; set_bands(16); return;
    case 0x05: op_uses[w]++; K.placed = 0; memset(K.sizes, 0, sizeof K.sizes); cars_new_list(); return;
    case 0x06: op_uses[w]++; op_size_table(); return;
    default: return;                          /* unknown: consumed and ignored */
    }
    op_uses[w]++;
    K.op = w; K.phase = PH_PARAMS; K.need = need; K.have = 0;
}

static void run_group(void) {
    switch (K.phase) {
    case PH_PARAMS:
        switch (K.op) {
        case 0x00: op_mul(); K.op = IDLE; break;
        case 0x0A: op_unpack(); K.op = IDLE; break;
        case 0x0B: op_small_sprite(); K.op = IDLE; break;
        case 0x11: op_pack(); K.op = IDLE; break;
        case 0x08: edges_start(); break;
        case 0x09: spr_start(); break;
        default: road_start(); break;          /* 01 07 0D 0F 10 */
        }
        break;
    case PH_HEAD:   if (K.op == 0x08) edges_head(); else road_head(); break;
    case PH_BODY:   if (K.op == 0x08) edges_body(); else road_body(); break;
    case PH_SPLICE: road_splice(); break;
    case PH_TINTX:  road_tint_exchange(); break;
    case PH_REC:    spr_record(); break;
    case PH_CAR:    spr_car(); break;
    case PH_CAR2:   spr_car2(); break;
    case PH_SCEN:   spr_scenery(); break;
    case PH_TAG:    spr_tag(); break;
    case PH_OFS:    spr_part(); break;
    case PH_JUNK:   put16(0); spr_await_tag(); break;
    default:        K.op = IDLE; break;        /* cannot happen with a consistent state */
    }
}

static void take_word(u16 w) {
    if (K.op == IDLE) { begin(w); return; }
    if (K.have < 0 || K.have >= (s32)(sizeof K.inbuf / sizeof K.inbuf[0])) K.have = 0;   /* damaged state guard */
    K.inbuf[K.have++] = w;
    if (K.have < K.need) return;
    K.have = 0;
    run_group();
}

/* ---- ports ----------------------------------------------------------------------------- */
u8 dsp4_read(u16 off) {
    if (off >= 0xC000) return 0x80;
    int lv = log_level();
    if (K.resync && (u32)S.frame - K.resync_frame > RESYNC_FRAMES) K.resync = 0;
    if (K.rlen == 0) {
        if (K.resync) {
            /* the game expected a reply: chip and game disagree about where the current
               command stands. Drop the command and the half word, so the game's next
               write starts a new command, and answer 00 (no sprite / no lines / end). */
            K.op = IDLE; K.have = 0; K.lo_valid = 0;
            K.resync_frame = (u32)S.frame;
            if (lv >= 2) fprintf(dsp4_log, "%llu r 00 (resync)\n", (unsigned long long)S.frame);
            return 0x00;
        }
        if (lv >= 2) fprintf(dsp4_log, "%llu r FF (empty)\n", (unsigned long long)S.frame);
        return 0xFF;
    }
    u8 b = K.area[K.rpos % AREA];
    K.rpos++;
    if (K.rpos == K.rlen) { K.rpos = 0; K.rlen = 0; }
    if (lv >= 2) fprintf(dsp4_log, "%llu r %02X\n", (unsigned long long)S.frame, b);
    return b;
}

void dsp4_write(u16 off, u8 v) {
    if (off >= 0xC000) return;
    int lv = log_level();
    if (K.rpos < K.rlen) {
        K.rpos++;
        if (lv >= 2) fprintf(dsp4_log, "%llu w %02X (swallowed)\n", (unsigned long long)S.frame, v);
        return;
    }
    if (lv >= 2) fprintf(dsp4_log, "%llu w %02X\n", (unsigned long long)S.frame, v);
    if (!K.lo_valid) { K.lo_valid = 1; K.lo_val = v; return; }
    K.lo_valid = 0;
    take_word((u16)(K.lo_val | (u32)v << 8));
}

void dsp4_reset(void) {
    memset(&K, 0, sizeof K);
    K.op = IDLE;
    K.band_base = 33;
}

/* Reset for a save state written by an older build whose DSP-4 state cannot be read (see
   savestate.c). Such a state may have been taken while the game was half way through a
   command, with a low byte latched or parameters still to come; a plain reset would then
   pair the game's bytes one off and the game would read empty replies from then on. So the
   chip also enters a recovery mode: while it lasts, a read that finds no reply (which the
   game never does in normal play once it has booted) drops the current command and the
   latched byte and returns 00. The game's next write then starts a fresh command, aligned
   with the game. The mode ends after RESYNC_FRAMES frames without such a read, and a
   normal reset clears it. */
void dsp4_reset_legacy(void) {
    dsp4_reset();
    K.resync = 1;
    K.resync_frame = (u32)S.frame;
}

void dsp4_state_regions(void (*reg)(void *, size_t)) { reg(&K, sizeof K); }

void dsp4_stats(void) {
    fprintf(stderr, "DSP4 commands:");
    for (int c = 0; c < 0x12; c++)
        if (op_uses[c]) fprintf(stderr, " %02X=%llu", c, (unsigned long long)op_uses[c]);
    fprintf(stderr, "\n");
}
