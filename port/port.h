/* Port layer: translated Top Gear 3000 routines operate on the emulated machine
 * (WRAM, PPU, DSP-4, APU ports) through these helpers. CPU registers live in C.
 * Routine names: <Description>_<BBAAAA> after the original entry address. */
#pragma once
#include "../emu/snes.h"

void hook_register(u32 pc, void (*fn)(void), int is_long, const char *name, u8 pmask);
void cpu_call(u32 addr, int is_long);      /* call an untranslated 65816 routine */
void port_register(void);

/* flag bits */
enum { P_C = 0x01, P_Z = 0x02, P_I = 0x04, P_D = 0x08, P_X = 0x10, P_M = 0x20, P_V = 0x40, P_N = 0x80 };
#define PMASK_MODES (P_I | P_D | P_X | P_M)   /* compare only mode bits; NVZC not relied on by callers */
#define PMASK_ALL 0xFF

static inline u8  rd8(u32 a)  { return bus_read(a & 0xFFFFFF); }
static inline u16 rd16(u32 a) { u16 lo = rd8(a); return lo | (rd8(a + 1) << 8); }   /* sequenced: bus reads have side effects */
static inline void wr8(u32 a, u8 v)   { bus_write(a & 0xFFFFFF, v); }
static inline void wr16(u32 a, u16 v) { wr8(a, v & 0xFF); wr8(a + 1, v >> 8); }
/* direct page (bank 0, relative to D) */
static inline u32 dpa(u16 o) { return (u16)(C.d + o); }
static inline u8  dp8(u16 o)  { return rd8(dpa(o)); }
static inline u16 dp16(u16 o) { u16 lo = rd8(dpa(o)); return lo | (rd8(dpa((u16)(o + 1))) << 8); }
static inline void dpw8(u16 o, u8 v)   { wr8(dpa(o), v); }
static inline void dpw16(u16 o, u16 v) { wr8(dpa(o), v & 0xFF); wr8(dpa((u16)(o + 1)), v >> 8); }
/* data-bank absolute */
static inline u32 dba(u16 o) { return (C.db << 16) | o; }

static inline void set_nz16(u16 v) { C.p = (C.p & ~(P_N | P_Z)) | ((v >> 8) & 0x80) | (v ? 0 : P_Z); }
static inline void set_nz8(u8 v)   { C.p = (C.p & ~(P_N | P_Z)) | (v & 0x80) | (v ? 0 : P_Z); }

/* ---- ALU helpers with exact 65816 flag behaviour (binary mode) ---- */
static inline u16 adc16(u16 a, u16 b) {
    u32 r = (u32)a + b + (C.p & P_C);
    C.p &= ~(P_C | P_V);
    if (r > 0xFFFF) C.p |= P_C;
    if (~(a ^ b) & (a ^ r) & 0x8000) C.p |= P_V;
    set_nz16((u16)r); return (u16)r;
}
static inline u8 adc8(u8 a, u8 b) {
    u32 r = (u32)a + b + (C.p & P_C);
    C.p &= ~(P_C | P_V);
    if (r > 0xFF) C.p |= P_C;
    if (~(a ^ b) & (a ^ r) & 0x80) C.p |= P_V;
    set_nz8((u8)r); return (u8)r;
}
static inline u16 sbc16(u16 a, u16 b) { return adc16(a, (u16)~b); }
static inline u8  sbc8(u8 a, u8 b)    { return adc8(a, (u8)~b); }
static inline void cmp16(u16 a, u16 b) { C.p = (C.p & ~P_C) | (a >= b ? P_C : 0); set_nz16((u16)(a - b)); }
static inline void cmp8(u8 a, u8 b)    { C.p = (C.p & ~P_C) | (a >= b ? P_C : 0); set_nz8((u8)(a - b)); }
static inline void clc(void) { C.p &= ~P_C; }
static inline void sec(void) { C.p |= P_C; }
/* indexed absolute in the data bank (24-bit add, like the CPU) */
static inline u32 absx(u16 base) { return (((u32)C.db << 16) + base + C.x) & 0xFFFFFF; }
static inline u32 absy(u16 base) { return (((u32)C.db << 16) + base + C.y) & 0xFFFFFF; }
static inline u32 longx(u32 base) { return (base + C.x) & 0xFFFFFF; }
/* emulated stack (for routines whose stack effects matter) */
static inline void push16(u16 v) { wr8(C.s, v >> 8); C.s--; wr8(C.s, v & 0xFF); C.s--; }
