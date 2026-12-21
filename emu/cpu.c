/* SPDX-License-Identifier: GPL-3.0-or-later */
/* 65816 CPU core — written for the Top Gear 3000 port harness. */
#include "snes.h"

static Cpu *c;
u8 cpu_last_op;
static const u8 io_cycles[256] = {
    1,1,1,1,1,0,1,0,1,0,1,1,1,0,1,0,
    0,0,0,2,1,1,2,0,1,0,1,1,1,0,2,0,
    1,1,1,1,0,0,1,0,2,0,1,2,0,0,1,0,
    0,0,0,2,1,1,2,0,1,0,1,1,0,0,2,0,
    2,1,0,1,2,0,1,0,1,0,1,1,0,0,1,0,
    0,0,0,2,2,1,2,0,1,0,1,1,0,0,2,0,
    3,1,1,1,0,0,1,0,2,0,1,2,0,0,1,0,
    0,0,0,2,1,1,2,0,1,0,2,1,1,0,2,0,
    0,1,0,1,0,0,0,0,1,0,1,1,0,0,0,0,
    0,1,0,2,1,1,1,0,1,1,1,1,0,1,1,0,
    0,1,0,1,0,0,0,0,1,0,1,2,0,0,0,0,
    0,0,0,2,1,1,1,0,1,0,1,1,0,0,0,0,
    0,1,1,1,0,0,1,0,1,0,1,2,0,0,1,0,
    0,0,0,2,0,1,2,0,1,0,1,2,0,0,2,0,
    0,1,1,1,0,0,1,0,1,0,1,2,0,0,1,0,
    0,0,0,2,0,1,2,0,1,0,2,1,1,0,2,0
};

#define FC 0x01
#define FZ 0x02
#define FI 0x04
#define FD 0x08
#define FX 0x10
#define FM 0x20
#define FV 0x40
#define FN 0x80
#define MF (c->p & FM)
#define XF (c->p & FX)

static inline u8 rd(u32 a) { return bus_read(a & 0xFFFFFF); }
static inline void wr(u32 a, u8 v) { bus_write(a & 0xFFFFFF, v); }
/* Multi-byte reads are split into statements: the order of the operands of '|' is unspecified
   in C, and bus reads have side effects (DSP-4 output FIFO, $2139/$213A/$2180 auto-increment,
   RDNMI/TIMEUP clear-on-read, the cycle clock). Low byte first, as the 65816 does. */
static inline u16 rd16(u32 a) { u16 lo = rd(a); return lo | (rd(a + 1) << 8); }
static inline void wr16(u32 a, u16 v) { wr(a, v & 0xFF); wr(a + 1, v >> 8); }
static inline u16 rd16b0(u16 a) { u16 lo = rd(a); return lo | (rd((u16)(a + 1)) << 8); }
static inline u32 rd24b0(u16 a) { u32 lo = rd(a); lo |= rd((u16)(a + 1)) << 8; return lo | ((u32)rd((u16)(a + 2)) << 16); }

u8 bus_in_fetch;
static inline u8 fetch(void) { bus_in_fetch = 1; u8 v = rd((c->pb << 16) | c->pc); bus_in_fetch = 0; c->pc++; return v; }
static inline u16 fetch16(void) { u16 lo = fetch(); return lo | (fetch() << 8); }
static inline u32 fetch24(void) { u32 lo = fetch16(); return lo | (fetch() << 16); }

static inline void push8(u8 v) { wr(c->s, v); c->s = c->e ? (0x100 | ((c->s - 1) & 0xFF)) : (u16)(c->s - 1); }
static inline u8 pull8(void) { c->s = c->e ? (0x100 | ((c->s + 1) & 0xFF)) : (u16)(c->s + 1); return rd(c->s); }
static inline void push16(u16 v) { push8(v >> 8); push8(v & 0xFF); }
static inline u16 pull16(void) { u16 lo = pull8(); return lo | (pull8() << 8); }

static inline void setnz8(u8 v) { c->p = (c->p & ~(FN | FZ)) | (v & 0x80) | (v ? 0 : FZ); }
static inline void setnz16(u16 v) { c->p = (c->p & ~(FN | FZ)) | ((v >> 8) & 0x80) | (v ? 0 : FZ); }

static void fix_x(void) {
    if (c->e) c->p |= FM | FX;
    if (XF) { c->x &= 0xFF; c->y &= 0xFF; }
    if (c->e) c->s = 0x100 | (c->s & 0xFF);
}

/* ---- addressing: return 24-bit effective address ---- */
static u32 a_dp(void) { return (u16)(c->d + fetch()); }
static u32 a_dpx(void) { return (u16)(c->d + fetch() + c->x); }
static u32 a_dpy(void) { return (u16)(c->d + fetch() + c->y); }
static u32 a_dpi(void) { return (c->db << 16) | rd16b0((u16)(c->d + fetch())); }
static u32 a_dpil(void) { return rd24b0((u16)(c->d + fetch())); }
static u32 a_dpix(void) { return (c->db << 16) | rd16b0((u16)(c->d + fetch() + c->x)); }
static u32 a_dpiy(void) { return (((c->db << 16) | rd16b0((u16)(c->d + fetch()))) + c->y) & 0xFFFFFF; }
static u32 a_dpily(void) { return (rd24b0((u16)(c->d + fetch())) + c->y) & 0xFFFFFF; }
static u32 a_abs(void) { return (c->db << 16) | fetch16(); }
static u32 a_absx(void) { return (((c->db << 16) | fetch16()) + c->x) & 0xFFFFFF; }
static u32 a_absy(void) { return (((c->db << 16) | fetch16()) + c->y) & 0xFFFFFF; }
static u32 a_long(void) { return fetch24(); }
static u32 a_longx(void) { return (fetch24() + c->x) & 0xFFFFFF; }
static u32 a_sr(void) { return (u16)(c->s + fetch()); }
static u32 a_sriy(void) { return (((c->db << 16) | rd16b0((u16)(c->s + fetch()))) + c->y) & 0xFFFFFF; }

/* ---- ALU ---- */
static void op_adc(u16 v) {
    if (MF) {
        u32 a = c->a & 0xFF, r;
        if (c->p & FD) {
            r = (a & 0xF) + (v & 0xF) + (c->p & FC); if (r > 9) r += 6;
            r = (a & 0xF0) + (v & 0xF0) + (r > 0xF ? 0x10 : 0) + (r & 0xF);
        } else r = a + (v & 0xFF) + (c->p & FC);
        c->p &= ~(FV | FC);
        if (~(a ^ v) & (a ^ r) & 0x80) c->p |= FV;
        if ((c->p & FD) && r > 0x9F) r += 0x60;
        if (r > 0xFF) c->p |= FC;
        c->a = (c->a & 0xFF00) | (r & 0xFF); setnz8(r);
    } else {
        u32 a = c->a, r;
        if (c->p & FD) {
            r = (a & 0xF) + (v & 0xF) + (c->p & FC); if (r > 9) r += 6;
            r = (a & 0xF0) + (v & 0xF0) + (r > 0xF ? 0x10 : 0) + (r & 0xF); if (r > 0x9F) r += 0x60;
            r = (a & 0xF00) + (v & 0xF00) + (r > 0xFF ? 0x100 : 0) + (r & 0xFF); if (r > 0x9FF) r += 0x600;
            r = (a & 0xF000) + (v & 0xF000) + (r > 0xFFF ? 0x1000 : 0) + (r & 0xFFF);
        } else r = a + v + (c->p & FC);
        c->p &= ~(FV | FC);
        if (~(a ^ v) & (a ^ r) & 0x8000) c->p |= FV;
        if ((c->p & FD) && r > 0x9FFF) r += 0x6000;
        if (r > 0xFFFF) c->p |= FC;
        c->a = r & 0xFFFF; setnz16(c->a);
    }
}
static void op_sbc(u16 v) {
    if (!(c->p & FD)) { op_adc(MF ? (~v & 0xFF) : (u16)~v); return; }
    if (MF) {
        int a = c->a & 0xFF, b = v & 0xFF, cy = c->p & FC;
        int r = (a & 0xF) - (b & 0xF) - !cy; int lo = r; if (lo < 0) r -= 6;
        r = (a & 0xF0) - (b & 0xF0) + (lo < 0 ? ((r & 0xF) - 0x10) : (r & 0xF));
        int bin = a - b - !cy;
        c->p &= ~(FV | FC);
        if ((a ^ b) & (a ^ bin) & 0x80) c->p |= FV;
        if (r < 0) r -= 0x60; else c->p |= FC;
        c->a = (c->a & 0xFF00) | (r & 0xFF); setnz8(r);
    } else {
        int a = c->a, b = v, cy = c->p & FC, r, t;
        r = (a & 0xF) - (b & 0xF) - !cy; if (r < 0) r = ((r - 6) & 0xF) - 0x10;
        t = (a & 0xF0) - (b & 0xF0) + r; if (t < 0) t = ((t - 0x60) & 0xF0) - 0x100 + (t & 0xF) ; r = t;
        t = (a & 0xF00) - (b & 0xF00) + r; if (t < 0) t = ((t - 0x600) & 0xF00) - 0x1000 + (t & 0xFF); r = t;
        t = (a & 0xF000) - (b & 0xF000) + r; r = t;
        int bin = a - b - !cy;
        c->p &= ~(FV | FC);
        if ((a ^ b) & (a ^ bin) & 0x8000) c->p |= FV;
        if (r < 0) r -= 0x6000; else c->p |= FC;
        c->a = r & 0xFFFF; setnz16(c->a);
    }
}
static void cmp(u16 reg, u16 v, int small) {
    if (small) { int r = (reg & 0xFF) - (v & 0xFF); c->p = (c->p & ~FC) | (r >= 0 ? FC : 0); setnz8(r); }
    else { int r = reg - v; c->p = (c->p & ~FC) | (r >= 0 ? FC : 0); setnz16(r); }
}

/* load operand of size m or x from ea */
static u16 ldm(u32 ea) { return MF ? rd(ea) : rd16(ea); }
static u16 ldx(u32 ea) { return XF ? rd(ea) : rd16(ea); }
static void stm(u32 ea, u16 v) { if (MF) wr(ea, v); else wr16(ea, v); }
static void stx_(u32 ea, u16 v) { if (XF) wr(ea, v); else wr16(ea, v); }
static u16 immm(void) { return MF ? fetch() : fetch16(); }
static u16 immx(void) { return XF ? fetch() : fetch16(); }

static void lda(u16 v) { if (MF) { c->a = (c->a & 0xFF00) | (v & 0xFF); setnz8(v); } else { c->a = v; setnz16(v); } }
static void ora(u16 v) { lda(MF ? ((c->a | v) & 0xFF) : (c->a | v)); }
static void and_(u16 v) { lda(MF ? ((c->a & v) & 0xFF) : (c->a & v)); }
static void eor(u16 v) { lda(MF ? ((c->a ^ v) & 0xFF) : (c->a ^ v)); }
static void bit(u16 v, int imm) {
    if (MF) { if (!imm) c->p = (c->p & ~(FN | FV)) | (v & 0xC0); c->p = (c->p & ~FZ) | (((c->a & v) & 0xFF) ? 0 : FZ); }
    else { if (!imm) c->p = (c->p & ~(FN | FV)) | ((v >> 8) & 0xC0); c->p = (c->p & ~FZ) | ((c->a & v) ? 0 : FZ); }
}
static void ldxr(u16 *r, u16 v) { *r = v; if (XF) setnz8(v); else setnz16(v); }

/* read-modify-write */
typedef u16 (*rmwfn)(u16);
static u16 f_asl(u16 v) { if (MF) { c->p = (c->p & ~FC) | (v >> 7 & 1); v = (v << 1) & 0xFF; setnz8(v); } else { c->p = (c->p & ~FC) | (v >> 15); v <<= 1; setnz16(v); } return v; }
static u16 f_lsr(u16 v) { c->p = (c->p & ~FC) | (v & 1); v >>= 1; if (MF) setnz8(v); else setnz16(v); return v; }
static u16 f_rol(u16 v) { u16 cy = c->p & FC; if (MF) { c->p = (c->p & ~FC) | (v >> 7 & 1); v = ((v << 1) | cy) & 0xFF; setnz8(v); } else { c->p = (c->p & ~FC) | (v >> 15); v = (v << 1) | cy; setnz16(v); } return v; }
static u16 f_ror(u16 v) { u16 cy = c->p & FC; c->p = (c->p & ~FC) | (v & 1); if (MF) { v = (v >> 1) | (cy << 7); setnz8(v); } else { v = (v >> 1) | (cy << 15); setnz16(v); } return v; }
static u16 f_inc(u16 v) { v++; if (MF) { v &= 0xFF; setnz8(v); } else setnz16(v); return v; }
static u16 f_dec(u16 v) { v--; if (MF) { v &= 0xFF; setnz8(v); } else setnz16(v); return v; }
static void rmw(u32 ea, rmwfn f) { stm(ea, f(ldm(ea))); }
static void rmwa(rmwfn f) { if (MF) c->a = (c->a & 0xFF00) | f(c->a & 0xFF); else c->a = f(c->a); }
static void tsb(u32 ea) { u16 v = ldm(ea); bit(v, 1); stm(ea, v | c->a); }
static void trb(u32 ea) { u16 v = ldm(ea); bit(v, 1); stm(ea, v & ~c->a); }

static void branch(int cond) { s8 d = (s8)fetch(); if (cond) { c->pc += d; c->cycles += 6; } }

static void interrupt(u16 vec_native, u16 vec_emu) {
    if (!c->e) push8(c->pb);
    push16(c->pc); push8(c->e ? (c->p & ~0x10) : c->p);
    c->p = (c->p | FI) & ~FD; c->pb = 0;
    c->pc = rd16(c->e ? vec_emu : vec_native);
}
void cpu_nmi(void) { cpu_last_op = 0; c->wai = 0; interrupt(0xFFEA, 0xFFFA); }
void cpu_irq(void) { cpu_last_op = 0; c->wai = 0; if (!(c->p & FI)) interrupt(0xFFEE, 0xFFFE); }

void cpu_reset(Cpu *cpu) {
    { extern void state_rom_loaded(void); state_rom_loaded(); }   /* power-on: save states checksum the ROM as loaded, before front-end patches */
    c = cpu; memset(c, 0, sizeof *c);
    c->e = 1; c->p = FM | FX | FI; c->s = 0x1FF; c->pc = rd16(0xFFFC);
}

#define ALU(op, base) \
  case base+0x01: op(ldm(a_dpix())); break; case base+0x03: op(ldm(a_sr())); break; \
  case base+0x05: op(ldm(a_dp())); break; case base+0x07: op(ldm(a_dpil())); break; \
  case base+0x09: op(immm()); break; case base+0x0D: op(ldm(a_abs())); break; \
  case base+0x0F: op(ldm(a_long())); break; case base+0x11: op(ldm(a_dpiy())); break; \
  case base+0x12: op(ldm(a_dpi())); break; case base+0x13: op(ldm(a_sriy())); break; \
  case base+0x15: op(ldm(a_dpx())); break; case base+0x17: op(ldm(a_dpily())); break; \
  case base+0x19: op(ldm(a_absy())); break; case base+0x1D: op(ldm(a_absx())); break; \
  case base+0x1F: op(ldm(a_longx())); break;

static void cmpa(u16 v) { cmp(c->a, v, MF); }

int cpu_step(void) {
    if (c->wai) { c->cycles += 8; return 0; }
    if (c->stp) { c->cycles += 8; return 0; }
    u32 pcfull = (c->pb << 16) | c->pc;
    trace_exec(pcfull, c);
    u8 op = fetch();
    cpu_last_op = op;
    c->cycles += 6 * io_cycles[op];
    switch (op) {
    ALU(ora, 0x00) ALU(and_, 0x20) ALU(eor, 0x40) ALU(op_adc, 0x60)
    ALU(lda, 0xA0) ALU(cmpa, 0xC0) ALU(op_sbc, 0xE0)
    /* STA */
    case 0x81: stm(a_dpix(), c->a); break; case 0x83: stm(a_sr(), c->a); break;
    case 0x85: stm(a_dp(), c->a); break; case 0x87: stm(a_dpil(), c->a); break;
    case 0x8D: stm(a_abs(), c->a); break; case 0x8F: stm(a_long(), c->a); break;
    case 0x91: stm(a_dpiy(), c->a); break; case 0x92: stm(a_dpi(), c->a); break;
    case 0x93: stm(a_sriy(), c->a); break; case 0x95: stm(a_dpx(), c->a); break;
    case 0x97: stm(a_dpily(), c->a); break; case 0x99: stm(a_absy(), c->a); break;
    case 0x9D: stm(a_absx(), c->a); break; case 0x9F: stm(a_longx(), c->a); break;
    case 0x89: bit(immm(), 1); break;
    case 0x24: bit(ldm(a_dp()), 0); break; case 0x2C: bit(ldm(a_abs()), 0); break;
    case 0x34: bit(ldm(a_dpx()), 0); break; case 0x3C: bit(ldm(a_absx()), 0); break;
    /* shifts / inc / dec */
    case 0x06: rmw(a_dp(), f_asl); break; case 0x0E: rmw(a_abs(), f_asl); break;
    case 0x16: rmw(a_dpx(), f_asl); break; case 0x1E: rmw(a_absx(), f_asl); break; case 0x0A: rmwa(f_asl); break;
    case 0x46: rmw(a_dp(), f_lsr); break; case 0x4E: rmw(a_abs(), f_lsr); break;
    case 0x56: rmw(a_dpx(), f_lsr); break; case 0x5E: rmw(a_absx(), f_lsr); break; case 0x4A: rmwa(f_lsr); break;
    case 0x26: rmw(a_dp(), f_rol); break; case 0x2E: rmw(a_abs(), f_rol); break;
    case 0x36: rmw(a_dpx(), f_rol); break; case 0x3E: rmw(a_absx(), f_rol); break; case 0x2A: rmwa(f_rol); break;
    case 0x66: rmw(a_dp(), f_ror); break; case 0x6E: rmw(a_abs(), f_ror); break;
    case 0x76: rmw(a_dpx(), f_ror); break; case 0x7E: rmw(a_absx(), f_ror); break; case 0x6A: rmwa(f_ror); break;
    case 0xE6: rmw(a_dp(), f_inc); break; case 0xEE: rmw(a_abs(), f_inc); break;
    case 0xF6: rmw(a_dpx(), f_inc); break; case 0xFE: rmw(a_absx(), f_inc); break; case 0x1A: rmwa(f_inc); break;
    case 0xC6: rmw(a_dp(), f_dec); break; case 0xCE: rmw(a_abs(), f_dec); break;
    case 0xD6: rmw(a_dpx(), f_dec); break; case 0xDE: rmw(a_absx(), f_dec); break; case 0x3A: rmwa(f_dec); break;
    case 0x04: tsb(a_dp()); break; case 0x0C: tsb(a_abs()); break;
    case 0x14: trb(a_dp()); break; case 0x1C: trb(a_abs()); break;
    /* index loads/stores/compares */
    case 0xA2: ldxr(&c->x, immx()); break; case 0xA6: ldxr(&c->x, ldx(a_dp())); break;
    case 0xAE: ldxr(&c->x, ldx(a_abs())); break; case 0xB6: ldxr(&c->x, ldx(a_dpy())); break;
    case 0xBE: ldxr(&c->x, ldx(a_absy())); break;
    case 0xA0: ldxr(&c->y, immx()); break; case 0xA4: ldxr(&c->y, ldx(a_dp())); break;
    case 0xAC: ldxr(&c->y, ldx(a_abs())); break; case 0xB4: ldxr(&c->y, ldx(a_dpx())); break;
    case 0xBC: ldxr(&c->y, ldx(a_absx())); break;
    case 0x86: stx_(a_dp(), c->x); break; case 0x8E: stx_(a_abs(), c->x); break; case 0x96: stx_(a_dpy(), c->x); break;
    case 0x84: stx_(a_dp(), c->y); break; case 0x8C: stx_(a_abs(), c->y); break; case 0x94: stx_(a_dpx(), c->y); break;
    case 0x64: stm(a_dp(), 0); break; case 0x74: stm(a_dpx(), 0); break;
    case 0x9C: stm(a_abs(), 0); break; case 0x9E: stm(a_absx(), 0); break;
    case 0xE0: cmp(c->x, immx(), XF); break; case 0xE4: cmp(c->x, ldx(a_dp()), XF); break; case 0xEC: cmp(c->x, ldx(a_abs()), XF); break;
    case 0xC0: cmp(c->y, immx(), XF); break; case 0xC4: cmp(c->y, ldx(a_dp()), XF); break; case 0xCC: cmp(c->y, ldx(a_abs()), XF); break;
    case 0xE8: ldxr(&c->x, XF ? ((c->x + 1) & 0xFF) : (u16)(c->x + 1)); break;
    case 0xC8: ldxr(&c->y, XF ? ((c->y + 1) & 0xFF) : (u16)(c->y + 1)); break;
    case 0xCA: ldxr(&c->x, XF ? ((c->x - 1) & 0xFF) : (u16)(c->x - 1)); break;
    case 0x88: ldxr(&c->y, XF ? ((c->y - 1) & 0xFF) : (u16)(c->y - 1)); break;
    /* transfers */
    case 0xAA: ldxr(&c->x, XF ? (c->a & 0xFF) : c->a); break;
    case 0xA8: ldxr(&c->y, XF ? (c->a & 0xFF) : c->a); break;
    case 0x8A: lda(MF ? (c->x & 0xFF) : c->x); break;
    case 0x98: lda(MF ? (c->y & 0xFF) : c->y); break;
    case 0x9B: ldxr(&c->y, c->x); break; case 0xBB: ldxr(&c->x, c->y); break;
    case 0xBA: ldxr(&c->x, XF ? (c->s & 0xFF) : c->s); break;
    case 0x9A: c->s = c->e ? (0x100 | (c->x & 0xFF)) : c->x; break;
    case 0x5B: c->d = c->a; setnz16(c->d); break; case 0x7B: c->a = c->d; setnz16(c->a); break;
    case 0x1B: c->s = c->e ? (0x100 | (c->a & 0xFF)) : c->a; break; case 0x3B: c->a = c->s; setnz16(c->a); break;
    case 0xEB: c->a = (c->a >> 8) | (c->a << 8); setnz8(c->a & 0xFF); break;
    case 0xFB: { int oc = c->p & FC; c->p = (c->p & ~FC) | c->e; c->e = oc; if (c->e) { c->p |= FM | FX; } fix_x(); } break;
    /* flags */
    case 0x18: c->p &= ~FC; break; case 0x38: c->p |= FC; break;
    case 0x58: c->p &= ~FI; break; case 0x78: c->p |= FI; break;
    case 0xD8: c->p &= ~FD; break; case 0xF8: c->p |= FD; break; case 0xB8: c->p &= ~FV; break;
    case 0xC2: c->p &= ~fetch(); fix_x(); break;
    case 0xE2: c->p |= fetch(); fix_x(); break;
    /* stack */
    case 0x48: if (MF) push8(c->a); else push16(c->a); break;
    case 0x68: if (MF) { lda(pull8()); } else lda(pull16()); break;
    case 0xDA: if (XF) push8(c->x); else push16(c->x); break;
    case 0xFA: ldxr(&c->x, XF ? pull8() : pull16()); break;
    case 0x5A: if (XF) push8(c->y); else push16(c->y); break;
    case 0x7A: ldxr(&c->y, XF ? pull8() : pull16()); break;
    case 0x08: push8(c->p); break;
    case 0x28: c->p = pull8(); fix_x(); break;
    case 0x8B: push8(c->db); break;
    case 0xAB: c->db = pull8(); setnz8(c->db); break;
    case 0x4B: push8(c->pb); break;
    case 0x0B: push16(c->d); break;
    case 0x2B: c->d = pull16(); setnz16(c->d); break;
    case 0xF4: push16(fetch16()); break;
    case 0xD4: push16(rd16b0((u16)(c->d + fetch()))); break;
    case 0x62: { u16 d = fetch16(); push16(c->pc + d); } break;
    /* branches */
    case 0x10: branch(!(c->p & FN)); break; case 0x30: branch(c->p & FN); break;
    case 0x50: branch(!(c->p & FV)); break; case 0x70: branch(c->p & FV); break;
    case 0x90: branch(!(c->p & FC)); break; case 0xB0: branch(c->p & FC); break;
    case 0xD0: branch(!(c->p & FZ)); break; case 0xF0: branch(c->p & FZ); break;
    case 0x80: branch(1); break;
    case 0x82: { u16 d = fetch16(); c->pc += d; } break;
    /* jumps */
    case 0x4C: c->pc = fetch16(); break;
    case 0x5C: { u32 t = fetch24(); c->pc = t; c->pb = t >> 16; } break;
    case 0x6C: c->pc = rd16b0(fetch16()); break;
    case 0x7C: { u16 a = fetch16() + c->x; c->pc = rd16((c->pb << 16) | a); } break;
    case 0xDC: { u16 a = fetch16(); u32 t = rd24b0(a); c->pc = t; c->pb = t >> 16; } break;
    case 0x20: { u16 t = fetch16(); push16(c->pc - 1); c->pc = t; } break;
    case 0xFC: { u16 a = fetch16() + c->x; push16(c->pc - 1); c->pc = rd16((c->pb << 16) | a); } break;
    case 0x22: { u32 t = fetch24(); push8(c->pb); push16(c->pc - 1); c->pc = t; c->pb = t >> 16; } break;
    case 0x60: c->pc = pull16() + 1; break;
    case 0x6B: c->pc = pull16() + 1; c->pb = pull8(); break;
    case 0x40: c->p = pull8(); fix_x(); c->pc = pull16(); if (!c->e) c->pb = pull8(); break;
    /* block moves */
    case 0x54: case 0x44: {
        u8 dst = fetch(), src = fetch(); c->db = dst;
        wr((dst << 16) | c->y, rd((src << 16) | c->x));
        if (op == 0x54) { c->x++; c->y++; } else { c->x--; c->y--; }
        if (XF) { c->x &= 0xFF; c->y &= 0xFF; }
        c->a--; if (c->a != 0xFFFF) c->pc -= 3;
    } break;
    case 0x00: fetch(); interrupt(0xFFE6, 0xFFFE); break;
    case 0x02: fetch(); interrupt(0xFFE4, 0xFFF4); break;
    case 0x42: fetch(); break;
    case 0xEA: break;
    case 0xCB: c->wai = 1; break;
    case 0xDB: c->stp = 1; break;
    default: fprintf(stderr, "unhandled opcode %02X at %06X\n", op, pcfull); exit(1);
    }
    return 1;
}

/* ======================================================================
 * Exported operations for statically translated (generated) code.
 * Each mirrors exactly what cpu_step does for the corresponding
 * addressing mode / operation, including bus access order.
 * ====================================================================== */
u8  x_rd(u32 a) { return rd(a); }
void x_wr(u32 a, u8 v) { wr(a, v); }
u16 x_rd16(u32 a) { return rd16(a); }
u16 x_rd16b0(u16 a) { return rd16b0(a); }
u32 x_rd24b0(u16 a) { return rd24b0(a); }
void x_push8(u8 v) { push8(v); }
void x_push16(u16 v) { push16(v); }
u8  x_pull8(void) { return pull8(); }
u16 x_pull16(void) { return pull16(); }
void x_setnz8(u8 v) { setnz8(v); }
void x_setnz16(u16 v) { setnz16(v); }
void x_fix_x(void) { fix_x(); }
/* addressing with the operand already known */
u32 xa_dp(u8 o)    { return (u16)(c->d + o); }
u32 xa_dpx(u8 o)   { return (u16)(c->d + o + c->x); }
u32 xa_dpy(u8 o)   { return (u16)(c->d + o + c->y); }
u32 xa_dpi(u8 o)   { return (c->db << 16) | rd16b0((u16)(c->d + o)); }
u32 xa_dpil(u8 o)  { return rd24b0((u16)(c->d + o)); }
u32 xa_dpix(u8 o)  { return (c->db << 16) | rd16b0((u16)(c->d + o + c->x)); }
u32 xa_dpiy(u8 o)  { return (((c->db << 16) | rd16b0((u16)(c->d + o))) + c->y) & 0xFFFFFF; }
u32 xa_dpily(u8 o) { return (rd24b0((u16)(c->d + o)) + c->y) & 0xFFFFFF; }
u32 xa_abs(u16 o)  { return (c->db << 16) | o; }
u32 xa_absx(u16 o) { return (((c->db << 16) | o) + c->x) & 0xFFFFFF; }
u32 xa_absy(u16 o) { return (((c->db << 16) | o) + c->y) & 0xFFFFFF; }
u32 xa_long(u32 o) { return o; }
u32 xa_longx(u32 o){ return (o + c->x) & 0xFFFFFF; }
u32 xa_sr(u8 o)    { return (u16)(c->s + o); }
u32 xa_sriy(u8 o)  { return (((c->db << 16) | rd16b0((u16)(c->s + o))) + c->y) & 0xFFFFFF; }
/* operations */
u16 x_ldm(u32 ea) { return ldm(ea); }
u16 x_ldx(u32 ea) { return ldx(ea); }
void x_stm(u32 ea, u16 v) { stm(ea, v); }
void x_stx(u32 ea, u16 v) { stx_(ea, v); }
void x_lda(u16 v) { lda(v); }
void x_ora(u16 v) { ora(v); }
void x_and(u16 v) { and_(v); }
void x_eor(u16 v) { eor(v); }
void x_adc(u16 v) { op_adc(v); }
void x_sbc(u16 v) { op_sbc(v); }
void x_cmpa(u16 v) { cmpa(v); }
void x_cmp(u16 reg, u16 v, int small) { cmp(reg, v, small); }
void x_bit(u16 v, int imm) { bit(v, imm); }
void x_ldx_x(u16 v) { ldxr(&c->x, v); }
void x_ldx_y(u16 v) { ldxr(&c->y, v); }
void x_asl(u32 ea) { rmw(ea, f_asl); } void x_asla(void) { rmwa(f_asl); }
void x_lsr(u32 ea) { rmw(ea, f_lsr); } void x_lsra(void) { rmwa(f_lsr); }
void x_rol(u32 ea) { rmw(ea, f_rol); } void x_rola(void) { rmwa(f_rol); }
void x_ror(u32 ea) { rmw(ea, f_ror); } void x_rora(void) { rmwa(f_ror); }
void x_inc(u32 ea) { rmw(ea, f_inc); } void x_inca(void) { rmwa(f_inc); }
void x_dec(u32 ea) { rmw(ea, f_dec); } void x_deca(void) { rmwa(f_dec); }
void x_tsb(u32 ea) { tsb(ea); }
void x_trb(u32 ea) { trb(ea); }
int x_io_cycles(u8 op) { return io_cycles[op]; }
