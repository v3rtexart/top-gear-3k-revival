/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SPC700 sound CPU + timers + port I/O. The boot-ROM upload protocol is
   handled in C (no Nintendo IPL ROM needed). The S-DSP (synthesis) is in sdsp.c. */
#include "snes.h"
u8 sdsp_read(u8 a); void sdsp_write(u8 a, u8 v); void sdsp_sample(void); void sdsp_reset(u8 *aram);
void sdsp_state_regions(void (*reg)(void *, size_t));
static u64 dsp_next = 32;      /* SPC cycle of the next 32 kHz output sample */

static u8 aram[0x10000];
static u8 dspreg[128], dspaddr;
static u8 a, x, y, sp, psw; static u16 pc;
static int running, sleeping;
static u64 spc_cycles;
static u8 ctrl, tgt[3], cnt[3], stage[3]; static int tsub[3];
static u8 cpu_to_spc[4];
/* IPL HLE */
static int ipl_state; static u16 ipl_addr; static u8 ipl_idx;

#define PC_ 0x01
#define PZ 0x02
#define PI 0x04
#define PH 0x08
#define PB 0x10
#define PP 0x20
#define PV 0x40
#define PN 0x80

static void timers_tick(int cyc) {
    static const int div[3] = {128, 128, 16};
    for (int t = 0; t < 3; t++) {
        tsub[t] += cyc;
        while (tsub[t] >= div[t]) {
            tsub[t] -= div[t];
            if (!(ctrl & (1 << t))) continue;
            stage[t]++;
            if (stage[t] == tgt[t]) { stage[t] = 0; cnt[t] = (cnt[t] + 1) & 15; }
        }
    }
}

static u8 rd(u16 ad) {
    spc_cycles++;
    if (ad >= 0xF0 && ad <= 0xFF) {
        switch (ad) {
        case 0xF2: return dspaddr;
        case 0xF3: return sdsp_read(dspaddr);
        case 0xF4: case 0xF5: case 0xF6: case 0xF7: return cpu_to_spc[ad - 0xF4];
        case 0xFD: case 0xFE: case 0xFF: { u8 v = cnt[ad - 0xFD]; cnt[ad - 0xFD] = 0; return v; }
        default: return aram[ad];
        }
    }
    return aram[ad];
}
static void wr(u16 ad, u8 v) {
    spc_cycles++;
    if (ad >= 0xF0 && ad <= 0xFF) {
        switch (ad) {
        case 0xF1:
            for (int t = 0; t < 3; t++) if ((v & (1 << t)) && !(ctrl & (1 << t))) { stage[t] = 0; cnt[t] = 0; }
            if (v & 0x10) cpu_to_spc[0] = cpu_to_spc[1] = 0;
            if (v & 0x20) cpu_to_spc[2] = cpu_to_spc[3] = 0;
            ctrl = v; break;
        case 0xF2: dspaddr = v; break;
        case 0xF3: if (dspaddr < 0x80) { dspreg[dspaddr] = v; sdsp_write(dspaddr, v); } break;
        case 0xF4: case 0xF5: case 0xF6: case 0xF7: S.apu_out[ad - 0xF4] = v; break;
        case 0xFA: case 0xFB: case 0xFC: tgt[ad - 0xFA] = v; break;
        }
        aram[ad] = v; /* RAM underneath is written too */
        return;
    }
    aram[ad] = v;
}
static u8 fetch(void) { return rd(pc++); }
static u16 fetch16(void) { u16 l = fetch(); return l | (fetch() << 8); }
static u16 dp(u8 o) { return ((psw & PP) ? 0x100 : 0) | o; }
static u16 rd16dp(u8 o) { u16 lo = rd(dp(o)); return lo | (rd(dp((u8)(o + 1))) << 8); }   /* sequenced: rd has side effects */
static u16 rd16abs(u16 ad) { u16 lo = rd(ad); return lo | (rd((u16)(ad + 1)) << 8); }
static void push(u8 v) { wr(0x100 | sp--, v); }
static u8 pop(void) { return rd(0x100 | ++sp); }
static void nz(u8 v) { psw = (psw & ~(PN | PZ)) | (v & 0x80) | (v ? 0 : PZ); }

static u8 adc(u8 l, u8 r) {
    int res = l + r + (psw & PC_);
    psw &= ~(PV | PH | PC_);
    if (~(l ^ r) & (l ^ res) & 0x80) psw |= PV;
    if (((l & 0xF) + (r & 0xF) + ((psw & PC_) ? 1 : 0)) > 0xF) {} /* placeholder; recomputed below */
    if (((l ^ r ^ res) & 0x10)) psw |= PH;
    if (res > 0xFF) psw |= PC_;
    nz(res); return res;
}
static u8 sbc(u8 l, u8 r) { return adc(l, ~r); }
static void cmp(u8 l, u8 r) { int t = l - r; psw = (psw & ~PC_) | (t >= 0 ? PC_ : 0); nz(t); }
static u8 or_(u8 l, u8 r) { nz(l | r); return l | r; }
static u8 and_(u8 l, u8 r) { nz(l & r); return l & r; }
static u8 eor(u8 l, u8 r) { nz(l ^ r); return l ^ r; }
static u8 asl(u8 v) { psw = (psw & ~PC_) | (v >> 7); v <<= 1; nz(v); return v; }
static u8 lsr(u8 v) { psw = (psw & ~PC_) | (v & 1); v >>= 1; nz(v); return v; }
static u8 rol(u8 v) { u8 c = psw & PC_; psw = (psw & ~PC_) | (v >> 7); v = (v << 1) | c; nz(v); return v; }
static u8 ror(u8 v) { u8 c = psw & PC_; psw = (psw & ~PC_) | (v & 1); v = (v >> 1) | (c << 7); nz(v); return v; }
static u8 inc(u8 v) { v++; nz(v); return v; }
static u8 dec(u8 v) { v--; nz(v); return v; }
static void br(int cond) { s8 o = (s8)fetch(); if (cond) { pc += o; spc_cycles += 2; } }

typedef u8 (*alu2)(u8, u8);
static u8 do_alu(int k, u8 l, u8 r) {
    switch (k) { case 0: return or_(l, r); case 1: return and_(l, r); case 2: return eor(l, r);
    case 3: cmp(l, r); return l; case 4: return adc(l, r); case 5: return sbc(l, r); }
    return l;
}

/* addressing helpers for the 8 standard ALU columns */
static u16 ea_absx(void) { return fetch16() + x; }
static u16 ea_absy(void) { return fetch16() + y; }
static u16 ea_dpix(void) { u8 o = fetch(); return rd16dp((u8)(o + x)); }
static u16 ea_dpiy(void) { u8 o = fetch(); return rd16dp(o) + y; }

static long tracen = -1;
static void step(void) {
    if (tracen < 0) tracen = getenv("SPCTRACE") ? atol(getenv("SPCTRACE")) : 0;
    if (tracen > 0) { tracen--; fprintf(stderr, "spc %04X op=%02X %02X %02X a=%02X x=%02X y=%02X sp=%02X psw=%02X\n", pc, aram[pc], aram[(u16)(pc+1)], aram[(u16)(pc+2)], a, x, y, sp, psw); }
    u8 op = fetch(); spc_cycles++;
    int row = op >> 4, col = op & 0xF;
    /* ALU block: rows 0-B even/odd columns 4-9 for OR AND EOR CMP ADC SBC */
    if (col >= 4 && col <= 9 && row <= 0xB) {
        int k = row >> 1;  /* 0 OR 1 AND 2 EOR 3 CMP 4 ADC 5 SBC */
        if (!(row & 1)) {
            switch (col) {
            case 4: a = do_alu(k, a, rd(dp(fetch()))); return;
            case 5: a = do_alu(k, a, rd(fetch16())); return;
            case 6: a = do_alu(k, a, rd(dp(x))); return;
            case 7: a = do_alu(k, a, rd(ea_dpix())); return;
            case 8: a = do_alu(k, a, fetch()); return;
            case 9: { u8 s = rd(dp(fetch())); u16 d = dp(fetch()); u8 r = do_alu(k, rd(d), s); if (k != 3) wr(d, r); } return;
            }
        } else {
            switch (col) {
            case 4: a = do_alu(k, a, rd(dp((u8)(fetch() + x)))); return;
            case 5: a = do_alu(k, a, rd(ea_absx())); return;
            case 6: a = do_alu(k, a, rd(ea_absy())); return;
            case 7: a = do_alu(k, a, rd(ea_dpiy())); return;
            case 8: { u8 imm = fetch(); u16 d = dp(fetch()); u8 r = do_alu(k, rd(d), imm); if (k != 3) wr(d, r); } return;
            case 9: { u8 s = rd(dp(y)); u16 d = dp(x); u8 r = do_alu(k, rd(d), s); if (k != 3) wr(d, r); } return;
            }
        }
    }
    if (col == 1) { /* TCALL n */
        u16 v = 0xFFDE - row * 2; push(pc >> 8); push(pc & 0xFF); pc = rd16abs(v); return;
    }
    if (col == 2) { u16 d = dp(fetch()); u8 v = rd(d); int b = row >> 1; if (row & 1) v &= ~(1 << b); else v |= 1 << b; wr(d, v); return; }
    if (col == 3) { u8 v = rd(dp(fetch())); int b = row >> 1; int set = (v >> b) & 1; br((row & 1) ? !set : set); return; }

    switch (op) {
    case 0x00: break;
    case 0x0B: { u16 d = dp(fetch()); wr(d, asl(rd(d))); } break;
    case 0x0C: { u16 d = fetch16(); wr(d, asl(rd(d))); } break;
    case 0x1B: { u16 d = dp((u8)(fetch() + x)); wr(d, asl(rd(d))); } break;
    case 0x1C: a = asl(a); break;
    case 0x2B: { u16 d = dp(fetch()); wr(d, rol(rd(d))); } break;
    case 0x2C: { u16 d = fetch16(); wr(d, rol(rd(d))); } break;
    case 0x3B: { u16 d = dp((u8)(fetch() + x)); wr(d, rol(rd(d))); } break;
    case 0x3C: a = rol(a); break;
    case 0x4B: { u16 d = dp(fetch()); wr(d, lsr(rd(d))); } break;
    case 0x4C: { u16 d = fetch16(); wr(d, lsr(rd(d))); } break;
    case 0x5B: { u16 d = dp((u8)(fetch() + x)); wr(d, lsr(rd(d))); } break;
    case 0x5C: a = lsr(a); break;
    case 0x6B: { u16 d = dp(fetch()); wr(d, ror(rd(d))); } break;
    case 0x6C: { u16 d = fetch16(); wr(d, ror(rd(d))); } break;
    case 0x7B: { u16 d = dp((u8)(fetch() + x)); wr(d, ror(rd(d))); } break;
    case 0x7C: a = ror(a); break;
    case 0x8B: { u16 d = dp(fetch()); wr(d, dec(rd(d))); } break;
    case 0x8C: { u16 d = fetch16(); wr(d, dec(rd(d))); } break;
    case 0x9B: { u16 d = dp((u8)(fetch() + x)); wr(d, dec(rd(d))); } break;
    case 0x9C: a = dec(a); break;
    case 0xAB: { u16 d = dp(fetch()); wr(d, inc(rd(d))); } break;
    case 0xAC: { u16 d = fetch16(); wr(d, inc(rd(d))); } break;
    case 0xBB: { u16 d = dp((u8)(fetch() + x)); wr(d, inc(rd(d))); } break;
    case 0xBC: a = inc(a); break;
    case 0x1D: x = dec(x); break; case 0x3D: x = inc(x); break;
    case 0xDC: y = dec(y); break; case 0xFC: y = inc(y); break;
    case 0x0D: push(psw); break; case 0x2D: push(a); break; case 0x4D: push(x); break; case 0x6D: push(y); break;
    case 0x8E: psw = pop(); break; case 0xAE: a = pop(); break; case 0xCE: x = pop(); break; case 0xEE: y = pop(); break;
    case 0x0E: { u16 d = fetch16(); u8 v = rd(d); nz(a - v); wr(d, v | a); } break;
    case 0x4E: { u16 d = fetch16(); u8 v = rd(d); nz(a - v); wr(d, v & ~a); } break;
    case 0x0F: push(pc >> 8); push(pc & 0xFF); push(psw); psw = (psw | PB) & ~PI; pc = rd16abs(0xFFDE); break;
    case 0x10: br(!(psw & PN)); break; case 0x30: br(psw & PN); break;
    case 0x50: br(!(psw & PV)); break; case 0x70: br(psw & PV); break;
    case 0x90: br(!(psw & PC_)); break; case 0xB0: br(psw & PC_); break;
    case 0xD0: br(!(psw & PZ)); break; case 0xF0: br(psw & PZ); break;
    case 0x2F: br(1); break;
    case 0x1A: { u8 o = fetch(); u16 v = rd16dp(o) - 1; wr(dp(o), v & 0xFF); wr(dp((u8)(o + 1)), v >> 8); psw = (psw & ~(PN | PZ)) | ((v >> 8) & 0x80) | (v ? 0 : PZ); } break;
    case 0x3A: { u8 o = fetch(); u16 v = rd16dp(o) + 1; wr(dp(o), v & 0xFF); wr(dp((u8)(o + 1)), v >> 8); psw = (psw & ~(PN | PZ)) | ((v >> 8) & 0x80) | (v ? 0 : PZ); } break;
    case 0x1E: cmp(x, rd(fetch16())); break;
    case 0x3E: cmp(x, rd(dp(fetch()))); break;
    case 0xC8: cmp(x, fetch()); break;
    case 0x5E: cmp(y, rd(fetch16())); break;
    case 0x7E: cmp(y, rd(dp(fetch()))); break;
    case 0xAD: cmp(y, fetch()); break;
    case 0x1F: { u16 ad = fetch16() + x; pc = rd16abs(ad); } break;
    case 0x5F: pc = fetch16(); break;
    case 0x3F: { u16 t = fetch16(); push(pc >> 8); push(pc & 0xFF); pc = t; } break;
    case 0x4F: { u8 t = fetch(); push(pc >> 8); push(pc & 0xFF); pc = 0xFF00 | t; } break;
    case 0x6F: { u8 l = pop(); pc = l | (pop() << 8); } break;
    case 0x7F: { psw = pop(); u8 l = pop(); pc = l | (pop() << 8); } break;
    case 0x20: psw &= ~PP; break; case 0x40: psw |= PP; break;
    case 0x60: psw &= ~PC_; break; case 0x80: psw |= PC_; break;
    case 0xA0: psw |= PI; break; case 0xC0: psw &= ~PI; break;
    case 0xE0: psw &= ~(PV | PH); break;
    case 0xED: psw ^= PC_; break;
    case 0x2E: { u8 v = rd(dp(fetch())); br(a != v); } break;
    case 0xDE: { u8 v = rd(dp((u8)(fetch() + x))); br(a != v); } break;
    case 0x6E: { u16 d = dp(fetch()); u8 v = rd(d) - 1; wr(d, v); br(v != 0); } break;
    case 0xFE: y--; br(y != 0); break;
    case 0x5A: { u16 v = rd16dp(fetch()); int t = ((y << 8) | a) - v; psw = (psw & ~PC_) | (t >= 0 ? PC_ : 0); psw = (psw & ~(PN | PZ)) | ((t >> 8) & 0x80) | ((t & 0xFFFF) ? 0 : PZ); } break;
    case 0x7A: case 0x9A: {
        u16 v = rd16dp(fetch()), ya = (y << 8) | a; u32 r;
        if (op == 0x9A) v = ~v;
        int cin = (op == 0x9A);
        r = ya + v + cin;
        psw &= ~(PV | PH | PC_ | PN | PZ);
        if (~(ya ^ v) & (ya ^ r) & 0x8000) psw |= PV;
        if (((ya & 0xFFF) + (v & 0xFFF) + cin) > 0xFFF) psw |= PH;
        if (r > 0xFFFF) psw |= PC_;
        r &= 0xFFFF; if (r & 0x8000) psw |= PN; if (!r) psw |= PZ;
        y = r >> 8; a = r & 0xFF;
    } break;
    case 0xBA: { u8 o = fetch(); a = rd(dp(o)); y = rd(dp((u8)(o + 1))); psw = (psw & ~(PN | PZ)) | (y & 0x80) | ((a | y) ? 0 : PZ); } break;
    case 0xDA: { u8 o = fetch(); wr(dp(o), a); wr(dp((u8)(o + 1)), y); } break;
    case 0xCF: { u16 r = y * a; y = r >> 8; a = r & 0xFF; nz(y); } break;
    case 0x9E: {
        u16 ya = (y << 8) | a;
        psw &= ~(PV | PH);
        if ((y & 15) >= (x & 15)) psw |= PH;
        if (y >= x) psw |= PV;
        if (y < (x << 1)) { a = ya / x; y = ya % x; }
        else { a = 255 - (ya - (x << 9)) / (256 - x); y = x + (ya - (x << 9)) % (256 - x); }
        nz(a);
    } break;
    case 0x9F: a = (a >> 4) | (a << 4); nz(a); break;
    case 0xDF: if ((psw & PC_) || a > 0x99) { a += 0x60; psw |= PC_; } if ((psw & PH) || (a & 15) > 9) a += 6; nz(a); break;
    case 0xBE: if (!(psw & PC_) || a > 0x99) { a -= 0x60; psw &= ~PC_; } if (!(psw & PH) || (a & 15) > 9) a -= 6; nz(a); break;
    /* bit ops on mem.bit */
    case 0x0A: case 0x2A: case 0x4A: case 0x6A: case 0x8A: case 0xAA: case 0xCA: case 0xEA: {
        u16 w = fetch16(), ad = w & 0x1FFF; int b = w >> 13; int bit = (rd(ad) >> b) & 1; int c = psw & PC_;
        switch (op) {
        case 0x0A: c |= bit; break; case 0x2A: c |= !bit; break;
        case 0x4A: c &= bit; break; case 0x6A: c &= !bit; break;
        case 0x8A: c ^= bit; break; case 0xAA: c = bit; break;
        case 0xCA: { u8 v = rd(ad); v = (v & ~(1 << b)) | ((psw & PC_) << b); wr(ad, v); } break;
        case 0xEA: { u8 v = rd(ad); wr(ad, v ^ (1 << b)); } break;
        }
        if (op != 0xCA && op != 0xEA) psw = (psw & ~PC_) | (c ? PC_ : 0);
    } break;
    /* moves */
    case 0x8D: y = fetch(); nz(y); break;
    case 0x8F: { u8 imm = fetch(); u16 d = dp(fetch()); rd(d); wr(d, imm); } break;
    case 0x5D: x = a; nz(x); break; case 0x7D: a = x; nz(a); break;
    case 0xDD: a = y; nz(a); break; case 0xFD: y = a; nz(y); break;
    case 0x9D: x = sp; nz(x); break; case 0xBD: sp = x; break;
    case 0xAF: wr(dp(x), a); x++; break;
    case 0xBF: a = rd(dp(x)); x++; nz(a); break;
    case 0xC4: wr(dp(fetch()), a); break;
    case 0xC5: wr(fetch16(), a); break;
    case 0xC6: wr(dp(x), a); break;
    case 0xC7: wr(ea_dpix(), a); break;
    case 0xC9: wr(fetch16(), x); break;
    case 0xCB: wr(dp(fetch()), y); break;
    case 0xCC: wr(fetch16(), y); break;
    case 0xCD: x = fetch(); nz(x); break;
    case 0xD4: wr(dp((u8)(fetch() + x)), a); break;
    case 0xD5: wr(ea_absx(), a); break;
    case 0xD6: wr(ea_absy(), a); break;
    case 0xD7: wr(ea_dpiy(), a); break;
    case 0xD8: wr(dp(fetch()), x); break;
    case 0xD9: wr(dp((u8)(fetch() + y)), x); break;
    case 0xDB: wr(dp((u8)(fetch() + x)), y); break;
    case 0xE4: a = rd(dp(fetch())); nz(a); break;
    case 0xE5: a = rd(fetch16()); nz(a); break;
    case 0xE6: a = rd(dp(x)); nz(a); break;
    case 0xE7: a = rd(ea_dpix()); nz(a); break;
    case 0xE8: a = fetch(); nz(a); break;
    case 0xE9: x = rd(fetch16()); nz(x); break;
    case 0xEB: y = rd(dp(fetch())); nz(y); break;
    case 0xEC: y = rd(fetch16()); nz(y); break;
    case 0xF4: a = rd(dp((u8)(fetch() + x))); nz(a); break;
    case 0xF5: a = rd(ea_absx()); nz(a); break;
    case 0xF6: a = rd(ea_absy()); nz(a); break;
    case 0xF7: a = rd(ea_dpiy()); nz(a); break;
    case 0xF8: x = rd(dp(fetch())); nz(x); break;
    case 0xF9: x = rd(dp((u8)(fetch() + y))); nz(x); break;
    case 0xFA: { u8 s = rd(dp(fetch())); wr(dp(fetch()), s); } break;
    case 0xFB: y = rd(dp((u8)(fetch() + x))); nz(y); break;
    case 0xEF: case 0xFF: sleeping = 1; break;
    default: fprintf(stderr, "SPC unhandled %02X at %04X\n", op, pc - 1); exit(1);
    }
}

/* ---- IPL upload protocol (HLE) ---- */
static void ipl_port0_write(u8 v) {
    if (ipl_state == 0) {
        if (v == 0xCC) {
            ipl_addr = cpu_to_spc[2] | (cpu_to_spc[3] << 8);
            S.apu_out[0] = v;
            if (cpu_to_spc[1] == 0) { pc = ipl_addr; running = 1; ipl_state = 2; sp = 0xEF; psw = 0; a = x = y = 0; }
            else { ipl_state = 1; ipl_idx = 0; }
        }
        return;
    }
    if (ipl_state == 1) {
        if (v == ipl_idx) {
            aram[ipl_addr++] = cpu_to_spc[1];
            S.apu_out[0] = v; ipl_idx++;
        } else if ((s8)(v - ipl_idx) > 0) {
            ipl_addr = cpu_to_spc[2] | (cpu_to_spc[3] << 8);
            S.apu_out[0] = v;
            if (cpu_to_spc[1] == 0) { pc = ipl_addr; running = 1; ipl_state = 2; sp = 0xEF; psw = 0; a = x = y = 0;
                if (getenv("SPCLOG")) fprintf(stderr, "SPC jump %04X\n", pc); }
            else { ipl_idx = 0; if (getenv("SPCLOG")) fprintf(stderr, "SPC block %04X\n", ipl_addr); }
        }
    }
}

static u64 target_from_cpu(void) { return (u64)((double)C.cycles * 1024000.0 / 21477272.0); }

static int ipl_pending;
void apu_cpu_reading(void) { if (!running && ipl_pending) { ipl_pending = 0; ipl_port0_write(cpu_to_spc[0]); } }
void apu_sync(void) {
    u64 t = target_from_cpu();
    while (spc_cycles < t) {
        u64 before = spc_cycles;
        if (running && !sleeping) step(); else spc_cycles = t;
        timers_tick((int)(spc_cycles - before));
        while (spc_cycles >= dsp_next) { sdsp_sample(); dsp_next += 32; }
    }
}

/* The sound chip alone, with the rest of the machine standing still (a menu is open): the music goes on.
   Its clock is put back afterwards, so for the game no time has passed. */
static void spc_run(u64 t) {
    while (spc_cycles < t) {
        u64 before = spc_cycles;
        if (running && !sleeping) step(); else spc_cycles = t;
        timers_tick((int)(spc_cycles - before));
        while (spc_cycles >= dsp_next) { sdsp_sample(); dsp_next += 32; }
    }
}
/* wait as the game does until the sound program raises or drops bit 7 of port 0; gives up after 20 ms */
static int spc_wait(int up) { for (int i = 0; i < 2000; i++) { if ((S.apu_out[0] >> 7) == up) return 1; spc_run(spc_cycles + 10); } return 0; }
/* The sound program plays one step and then waits for the game's word, which comes with every picture (SoundSendCommands,
   $86:DFFB). This is that word without any new effect; what the game had ready stays for later. */
static void spc_word(int vol) {
    const u8 *w = S.wram; u8 *in = cpu_to_spc;
    if (!running || !(w[0x46E] & 0x80) || S.apu_out[1] != 0x77) return;
    in[1] = (u8)vol; in[2] = w[0x45D]; in[3] = 0xFF; in[0] = w[0x45B] | 0x80;      if (!spc_wait(1)) goto out;
    in[1] = w[0x461]; in[2] = w[0x45E]; in[3] = w[0x460]; in[0] = w[0x462] & 0x7F;  if (!spc_wait(0)) goto out;
    in[1] = w[0x464]; in[2] = w[0x467]; in[3] = w[0x466]; in[0] = 0x80;             if (!spc_wait(1)) goto out;
    in[1] = w[0x469]; in[2] = w[0x46C]; in[3] = w[0x46B]; in[0] = 0;                spc_wait(0);
out:;
}
/* one picture's time; first: the menu has just opened. A volume the game was fading comes up to full */
void apu_idle(int first) {
    static int vol; u64 t0 = spc_cycles;
    if (first) vol = S.wram[0x45C] & 0x7F;
    vol = vol + 3 > 0x7F ? 0x7F : vol + 3;
    spc_word(vol); if (spc_cycles < t0 + 533 * 32) spc_run(t0 + 533 * 32);
    u64 d = spc_cycles - t0; spc_cycles -= d; dsp_next -= d;
}

void apu_reset(void) {
    memset(aram, 0, sizeof aram); S.apu_out[0] = 0xAA; S.apu_out[1] = 0xBB; S.apu_out[2] = S.apu_out[3] = 0;
    ipl_state = 0; running = 0; spc_cycles = 0; ctrl = 0x80;
    dsp_next = 32; sdsp_reset(aram);
}
void apu_cpu_wrote(int port, u8 v) {
    apu_sync();
    cpu_to_spc[port] = v;
    if (!running && port == 0) ipl_pending = 1;
}
u8 *apu_ram(void) { return aram; }
u8 *apu_dsp(void) { return dspreg; }
void apu_debug(void) {
    fprintf(stderr, "SPC running=%d sleeping=%d pc=%04X a=%02X x=%02X y=%02X sp=%02X psw=%02X cyc=%llu ipl=%d ports_out=%02X %02X %02X %02X in=%02X %02X %02X %02X\n",
        running, sleeping, pc, a, x, y, sp, psw, (unsigned long long)spc_cycles, ipl_state,
        S.apu_out[0], S.apu_out[1], S.apu_out[2], S.apu_out[3], cpu_to_spc[0], cpu_to_spc[1], cpu_to_spc[2], cpu_to_spc[3]);
}

void apu_state_regions(void (*reg)(void *, size_t)) {
    reg(aram, sizeof aram); reg(dspreg, sizeof dspreg); reg(&dspaddr, 1); reg(&dsp_next, sizeof dsp_next);
    sdsp_state_regions(reg);
    reg(&a, 1); reg(&x, 1); reg(&y, 1); reg(&sp, 1); reg(&psw, 1); reg(&pc, sizeof pc);
    reg(&running, sizeof running); reg(&sleeping, sizeof sleeping); reg(&spc_cycles, sizeof spc_cycles);
    reg(&ctrl, 1); reg(tgt, sizeof tgt); reg(cnt, sizeof cnt); reg(stage, sizeof stage); reg(tsub, sizeof tsub);
    reg(cpu_to_spc, sizeof cpu_to_spc); reg(&ipl_state, sizeof ipl_state); reg(&ipl_addr, sizeof ipl_addr);
    reg(&ipl_idx, 1); reg(&ipl_pending, sizeof ipl_pending);
}

u8 *apu_cpu_ports(void) { return cpu_to_spc; }
