/* Runtime interface for generated code (tools/recomp.py output). */
#pragma once
#include "../../emu/snes.h"

extern u8 cpu_last_op;
u8  x_rd(u32 a); void x_wr(u32 a, u8 v); u16 x_rd16(u32 a); u16 x_rd16b0(u16 a); u32 x_rd24b0(u16 a);
void x_push8(u8 v); void x_push16(u16 v); u8 x_pull8(void); u16 x_pull16(void);
void x_setnz8(u8 v); void x_setnz16(u16 v); void x_fix_x(void);
u32 xa_dp(u8), xa_dpx(u8), xa_dpy(u8), xa_dpi(u8), xa_dpil(u8), xa_dpix(u8), xa_dpiy(u8), xa_dpily(u8);
u32 xa_abs(u16), xa_absx(u16), xa_absy(u16), xa_long(u32), xa_longx(u32), xa_sr(u8), xa_sriy(u8);
u16 x_ldm(u32), x_ldx(u32); void x_stm(u32, u16), x_stx(u32, u16);
void x_lda(u16), x_ora(u16), x_and(u16), x_eor(u16), x_adc(u16), x_sbc(u16), x_cmpa(u16);
void x_cmp(u16, u16, int), x_bit(u16, int), x_ldx_x(u16), x_ldx_y(u16);
void x_asl(u32), x_lsr(u32), x_rol(u32), x_ror(u32), x_inc(u32), x_dec(u32);
void x_asla(void), x_lsra(void), x_rola(void), x_rora(void), x_inca(void), x_deca(void);
void x_tsb(u32), x_trb(u32);

void gen_pre(u32 addr);
int  gen_fetch_cycles(u32 addr, int len);
void gen_bail(u16 s_entry);
void gen_run_until_s(u16 s);
void gen_call(u32 target, u16 s_before);
void gen_register(u32 addr, void (*fn)(void));
void gen_register_handler(u32 addr, void (*fn)(void));
void gen_register_all(void);
