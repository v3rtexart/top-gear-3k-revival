/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Translated Top Gear 3000 routines. Each mirrors the original exactly
 * (memory side effects, direct-page scratch, returned registers) so the
 * verifier can compare it call-by-call against the 65816 original. */
#include "port.h"

/* ------------------------------------------------------------------------
 * $82:FB70  Decompress
 * in : A = (dest_bank << 8) | src_bank, X = src address, Y = dest address
 * out: A = bytes written, X = src address after the terminator, Y = dest end
 * DP scratch: $00/$01 = 0, $02 = dest bank, $04 = address of terminator,
 *             $08 = 0 after any literal/long copy, $0A = dest end
 * Format: see tools/tg3k_decomp.py
 * ------------------------------------------------------------------------ */
static void Decompress_82FB70(void) {
    u8 src_bank = C.a & 0xFF, dst_bank = C.a >> 8;
    u16 y0 = C.y, y = C.y, x = C.x;
    #define SRC(i) (((u32)src_bank << 16) + (u16)(i))
    #define DST(i) (((u32)dst_bank << 16) + (u16)(i))
    dpw8(0x02, dst_bank);
    dpw16(0x00, 0x0000);
    for (;;) {
        dpw16(0x04, x);
        u8 c = rd8(SRC(x));
        if (c < 0x40) {
            x++;
            if (c == 0) break;
            for (int i = 0; i < c; i++) wr8(DST(y + i), rd8(SRC(x + i)));
            x += c; y += c;
            dpw16(0x08, 0);
        } else if (c < 0x50) {
            x++;
            u8 d1 = rd8(DST(y - 1));                 /* sequenced (bus reads have side effects) */
            u8 d = d1 - rd8(DST(y - 2));
            u8 v = rd8(DST(y - 1));
            for (int i = 0; i < (c & 0xF) + 3; i++) { v += d; wr8(DST(y), v); y++; }
        } else if (c < 0x60) {
            x++;
            u16 last = rd16(DST(y - 2)), d = last - rd16(DST(y - 4));
            for (int i = 0; i < (c & 0xF) + 2; i++) { last += d; wr16(DST(y), last); y += 2; }
        } else if (c < 0x70) {
            x++;
            u8 v = rd8(DST(y - 1));
            for (int i = 0; i < (c & 0xF) + 3; i++) { wr8(DST(y), v); y++; }
        } else if (c < 0x80) {
            x++;
            u16 w = rd16(DST(y - 2));
            for (int i = 0; i < (c & 0xF) + 2; i++) { wr16(DST(y), w); y += 2; }
        } else {
            u16 dist; int n;
            if (c < 0xC0)      { dist = (c & 0x3F) + 3; n = 3; x += 1; }
            else if (c < 0xE0) { dist = (((c & 3) << 8) | rd8(SRC(x + 1))) + 3; n = ((c >> 2) & 7) + 4; x += 2; }
            else               { dist = (((c & 0x1F) << 8) | rd8(SRC(x + 1))) + 3; n = rd8(SRC(x + 2)) + 5; x += 3; dpw16(0x08, 0); }
            u16 s = y - dist;
            for (int i = 0; i < n; i++) wr8(DST(y + i), rd8(DST(s + i)));
            y += n;
        }
    }
    dpw16(0x0A, y);
    /* A = y - y0 via (~y0) + y + 1 */
    u32 r = (u32)(u16)~y0 + y + 1;
    u16 res = (u16)r;
    C.p &= ~(P_C | P_V);
    if (r > 0xFFFF) C.p |= P_C;
    if (~((u16)~y0 ^ y) & ((u16)~y0 ^ res) & 0x8000) C.p |= P_V;
    set_nz16(res);
    C.a = res; C.x = x; C.y = y;
    C.p &= ~P_M;
    #undef SRC
    #undef DST
}

/* ------------------------------------------------------------------------
 * $83:86FB  ReadControllers (called once per frame from the NMI)
 * Pads 1..5 (with multitap on port 2). Per pad: held word and "new presses"
 * word, which accumulates until the game clears it:
 *   pad1 $0C/$0E   pad2 $10/$12   pad3 $14/$16   pad4 $18/$1A   pad5 $1C/$1E
 * A pad whose low nibble (signature) is non-zero is treated as absent and
 * replaced by $0001. Multitap serial data is gathered in $20/$22.
 * ------------------------------------------------------------------------ */
static void update_pad(u16 held_dp, u16 new_dp, u16 cur) {
    u16 prev = dp16(held_dp);
    dpw16(held_dp, cur);
    dpw16(new_dp, ((prev ^ cur) | dp16(new_dp)) & cur);
}

static void read_multitap_83887C1(void) {
    for (int i = 0; i < 8; i++) {
        u8 v = rd8(0x4017);
        dpw8(0x21, (dp8(0x21) << 1) | (v & 1));
        dpw8(0x23, (dp8(0x23) << 1) | ((v >> 1) & 1));
    }
    for (int i = 0; i < 8; i++) {
        u8 v = rd8(0x4017);
        dpw8(0x20, (dp8(0x20) << 1) | (v & 1));
        dpw8(0x22, (dp8(0x22) << 1) | ((v >> 1) & 1));
    }
    u8 v = rd8(0x4017) ^ 3;
    dpw8(0x20, dp8(0x20) | (v & 1));
    dpw8(0x22, dp8(0x22) | ((v >> 1) & 1));
}

static void ReadControllers_8386FB(void) {
    u16 hv;
    do { hv = rd16(0x4212); } while (hv & 1);          /* wait for auto-joypad read */
    u16 pad1 = rd16(0x4218);
    update_pad(0x0C, 0x0E, pad1);
    u8 present = (rd8(0x4016) & 1) ^ 1;
    dpw8(0x0C, dp8(0x0C) | present);
    wr8(0x4201, 0x80);
    wr8(0x4016, 0); wr8(0x4016, 1); wr8(0x4016, 0);
    read_multitap_83887C1();
    update_pad(0x10, 0x12, dp16(0x20));
    update_pad(0x14, 0x16, dp16(0x22));
    wr8(0x4201, 0x00);
    read_multitap_83887C1();
    wr8(0x4201, 0x80);
    update_pad(0x18, 0x1A, dp16(0x20));
    update_pad(0x1C, 0x1E, dp16(0x22));
    static const u16 pads[5] = {0x0C, 0x10, 0x14, 0x18, 0x1C};
    u16 a = 0;
    for (int i = 0; i < 5; i++) {
        a = dp16(pads[i]);
        if (a & 0x000F) { a = 1; dpw16(pads[i], 1); dpw16(pads[i] + 2, 1); }
    }
    /* registers as the original leaves them */
    C.a = a;
    C.x = dp16(0x22);
    C.p &= ~P_M;
    C.p = (C.p & ~P_V) | ((hv >> 8) & P_V);
    C.p &= ~P_C;
}


/* ======================================================================
 * Batch 2: hot leaf routines (from call profiling)
 * ====================================================================== */

/* $8A:A25D  Reserve one entry in the sprite list: Y = $8C, $8C += 2 */
static void SpriteAlloc_8AA25D(void) {
    u16 v = dp16(0x8C);
    C.y = v;
    dpw16(0x8C, v + 1);
    dpw16(0x8C, v + 2);
    set_nz16(v + 2);
}

/* $8A:A216  Emit two stacked sprite entries for object X into the
 * $0500/$0600/$0700/$0800 sprite lists, second one $4C*2 lower and
 * flipped (attr $B002 vs $3002); then advance the object's x by 8. */
static void SpritePair_8AA216(void) {
    SpriteAlloc_8AA25D();
    wr16(absy(0x0500), 0xFFFF);
    wr16(absy(0x0600), rd16(absx(0x0D60)));
    wr16(absy(0x0700), rd16(absx(0x0D68)));
    wr16(absy(0x0800), 0x3002);
    SpriteAlloc_8AA25D();
    wr16(absy(0x0500), 0xFFFF);
    wr16(absy(0x0600), rd16(absx(0x0D60)));
    u16 a = rd16(absx(0x0D68));
    clc(); a = adc16(a, dp16(0x4C));
    clc(); a = adc16(a, dp16(0x4C));
    wr16(absy(0x0700), a);
    wr16(absy(0x0800), 0xB002);
    clc(); a = adc16(rd16(absx(0x0D60)), 0x0008);
    wr16(absx(0x0D60), a);
    C.a = a;
}

/* $8A:B909  X = ($38 << 6) + ($36 << 1); $36 is doubled in place. A preserved. */
static void GridIndex_8AB909(void) {
    u16 a = dp16(0x38) << 6;
    u16 m = dp16(0x36);
    C.p = (C.p & ~P_C) | ((m >> 15) & 1);
    m <<= 1; dpw16(0x36, m);
    clc(); C.x = adc16(a, m);
    set_nz16(C.a);                      /* PLA restores A and sets N/Z */
}

/* $80:899F  Queue a byte (A & $FF, if non-zero) into the 8-entry ring at $1B30,X */
static void QueueByte_80899F(void) {
    u16 a = C.a & 0xFF;
    C.a = a;
    if (!a) { set_nz16(0); return; }
    wr8(absx(0x1B30), (u8)a);
    C.x = (C.x + 1) & 7;
    C.a = C.x;
    set_nz16(C.x);
}

/* $86:DFAE  Apply the pending volume/fade step ($03E0) to $045C, clamping
 * at $7F (fading up) or $00 (fading down); the step is cleared when clamped. */
static void FadeStep_86DFAE(void) {
    u16 v = rd16(dba(0x03E0));
    int down = v & 0x8000;
    u16 a = v << 1;
    clc();
    u8 r = adc8(a & 0xFF, rd8(dba(0x045C)));
    if (r & 0x80) {
        wr8(dba(0x03E0), 0); wr8(dba(0x03E1), 0);
        r = down ? 0x00 : 0x7F;
        set_nz8(r);
    }
    wr8(dba(0x045C), r);
    C.a = (a & 0xFF00) | r;
    C.p &= ~P_M;
}

/* $8A:A32B  Set the shade byte $0D23 of slot ($C599[$3C-10]) from object X's
 * flags $1516,X: bit7 -> $E0, bit6 clear -> $E7, else keep the top 3 bits and
 * OR in the next entry of the 32-step table $C5B7 (index $6E, advanced). */
static void SlotShade_8AA32B(void) {
    u16 y_saved = C.y;
    sec();
    u8 al = sbc8(dp8(0x3C), 0x0A);
    u16 y = al;
    al = rd8((((u32)C.db << 16) + 0xC599 + y) & 0xFFFFFF);
    y = al;
    u32 slot = (((u32)C.db << 16) + 0x0D23 + y) & 0xFFFFFF;
    u8 f = rd8(absx(0x1516));
    if (f & 0x80) al = 0xE0, wr8(slot, al);
    else if (!(f & 0x40)) al = 0xE7, wr8(slot, al);
    else {
        u8 t = rd8((((u32)C.db << 16) + 0xC5B7 + (dp8(0x6E) & 0x1F)) & 0xFFFFFF);
        u8 cur = rd8(slot) & 0xE0;
        wr8(slot, cur);
        al = t | cur;
        wr8(slot, al);
        dpw8(0x6E, dp8(0x6E) + 1);
    }
    C.a = al;
    C.y = y_saved;
    set_nz16(C.y);
    C.p &= ~P_M;
}

/* $8A:A37A  $3C += 3 */
static void Advance3_8AA37A(void) {
    u16 v = dp16(0x3C);
    dpw16(0x3C, v + 1); dpw16(0x3C, v + 2); dpw16(0x3C, v + 3);
    set_nz16(v + 3);
}

/* $8A:A4CF  Skip (flags>>2)&15 zero-terminated strings starting at A.
 * Quirk kept: on a terminator only the pointer's low byte is incremented. */
static void SkipStrings_8AA4CF(void) {
    dpw16(0x44, C.a);
    u16 n = (rd16(absx(0x1516)) & 0x3C) >> 2;
    if (n) {
        u16 y = 0;
        for (;;) {
            u16 p = dp16(0x44);
            u8 b = rd8((((u32)C.db << 16) + p + y) & 0xFFFFFF);
            if (b) { dpw16(0x44, p + 1); continue; }
            dpw8(0x44, (u8)(p + 1));
            if (--n == 0) break;
        }
    }
    C.a = dp16(0x44);
    C.p &= ~(P_C | P_M);
    set_nz16(C.x);                      /* PLX */
}

/* $8A:B700  $0D04 of slot ($3C-10) = 4 if $5A is odd, else 0 */
static void SlotBlink_8AB700(void) {
    sec();
    u16 slot = sbc16(dp16(0x3C), 0x000A);
    if (slot & 0x8000) {                /* original returns with Y still pushed */
        C.a = slot;
        push16(C.y);
        return;
    }
    u16 v = (dp16(0x5A) & 1) ? 4 : 0;
    wr16((((u32)C.db << 16) + 0x0D04 + slot) & 0xFFFFFF, v);
    C.a = v;
    set_nz16(C.y);                      /* PLY */
}

/* $81:8527  DSP-4: send X, $32-8, $16 then read (count, pairs...) into
 * $1574,Y until 0 or Y == $1A. Carry set if the list filled up. */
static void Dsp4ReadList_818527(void) {
    wr16(dba(0x8000), C.x);
    clc(); u16 a = adc16(0xFFF8, dp16(0x32));
    wr16(dba(0x8000), a);
    wr16(dba(0x8000), dp16(0x16));
    u16 st;
    do { st = rd16(dba(0xC000)); } while (!(st & 0x8000));
    a = rd16(dba(0x8000));
    while (a) {
        C.y += 2; a = rd16(dba(0x8000)); wr16(absy(0x1574), a);
        C.y += 2; a = rd16(dba(0x8000)); wr16(absy(0x1574), a);
        if (C.y == dp16(0x1A)) { cmp16(C.y, dp16(0x1A)); sec(); C.a = a; goto out; }
        do { st = rd16(dba(0xC000)); } while (!(st & 0x8000));
        a = rd16(dba(0x8000));
    }
    set_nz16(0); clc(); C.a = 0;
out:
    C.p = (C.p & ~P_V) | ((st >> 8) & P_V);
}

/* $85:CD78  Track lookup: DSP-4 multiply (A<<2 >> 8) * 10, + $98 -> $18,
 * then A = $85:[$84:[X+2] + (A & $3E)] */
static void TrackLookup_85CD78(void) {
    u16 in = C.a;
    C.y = in;
    wr16(0x308000, 0x0000);
    wr16(0x308000, ((u16)(in << 2)) >> 8);
    wr16(0x308000, 0x000A);
    u16 lo = rd16(0x308000);
    clc(); u16 a = adc16(lo, dp16(0x98));
    dpw16(0x18, a);
    C.x = a;
    rd16(0x308000);
    a = adc16(in & 0x3E, rd16(longx(0x840002)));
    C.x = a;
    C.a = rd16(longx(0x850000));
    set_nz16(C.a);
}

void port_register(void) {
    hook_register(0x82FB70, Decompress_82FB70, 1, "Decompress_82FB70", PMASK_ALL);
    hook_register(0x8386FB, ReadControllers_8386FB, 1, "ReadControllers_8386FB", PMASK_MODES);
    hook_register(0x8AA25D, SpriteAlloc_8AA25D, 0, "SpriteAlloc_8AA25D", PMASK_ALL);
    hook_register(0x8AA216, SpritePair_8AA216, 0, "SpritePair_8AA216", PMASK_ALL);
    hook_register(0x8AB909, GridIndex_8AB909, 0, "GridIndex_8AB909", PMASK_ALL);
    hook_register(0x80899F, QueueByte_80899F, 0, "QueueByte_80899F", PMASK_ALL);
    hook_register(0x86DFAE, FadeStep_86DFAE, 0, "FadeStep_86DFAE", PMASK_ALL);
    hook_register(0x8AA32B, SlotShade_8AA32B, 0, "SlotShade_8AA32B", PMASK_ALL);
    hook_register(0x8AA37A, Advance3_8AA37A, 0, "Advance3_8AA37A", PMASK_ALL);
    hook_register(0x8AA4CF, SkipStrings_8AA4CF, 0, "SkipStrings_8AA4CF", PMASK_ALL);
    hook_register(0x8AB700, SlotBlink_8AB700, 0, "SlotBlink_8AB700", PMASK_ALL);
    hook_register(0x818527, Dsp4ReadList_818527, 0, "Dsp4ReadList_818527", PMASK_ALL);
    hook_register(0x85CD78, TrackLookup_85CD78, 0, "TrackLookup_85CD78", PMASK_ALL);
}
