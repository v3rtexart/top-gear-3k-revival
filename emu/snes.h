#pragma once
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef int8_t s8; typedef int16_t s16; typedef int32_t s32;
typedef uint64_t u64;

typedef struct {
    u16 a, x, y, s, d, pc;
    u8 db, pb, p, e;
    int wai, stp;
    u64 cycles;
} Cpu;

typedef struct {
    u8 ctrl, dest, bank, ibank;
    u16 addr, size;          /* A1T, DAS */
    u16 haddr; u8 line; u8 unused;
    int hdma_done, hdma_do;
} DmaCh;

typedef struct {
    /* memory */
    u8 *rom; u32 romsize;
    u8 wram[0x20000]; u32 wmaddr;
    u8 vram[0x10000]; u8 cgram[0x200]; u8 oam[0x220];
    u8 ppureg[0x100];          /* raw last write per $21xx */
    /* ppu state */
    u16 vmaddr; u16 vram_prefetch; u8 vmain;
    u16 cgaddr; u8 cglatch; int cgflip;
    u16 oamaddr, oamaddr_reload; u8 oamlatch;
    /* per-scanline captured registers for the renderer (HDMA changes them) */
    u8 linereg[240][0x100];
    u8 bgofs_latch, bgofs_hlatch; u16 bgofs[8]; /* BG1H,BG1V,...BG4V */
    u16 linebgofs[240][8];
    u8 m7latch; s16 m7[6]; s16 linem7[240][6];
    u8 lineoam[240][0x220];
    u8 linecgram[240][0x200];
    /* cpu io */
    u8 nmitimen, wrio, wrmpya, wrmpyb, htimel, htimeh, vtimel, vtimeh, memsel, hdmaen;
    u16 wrdiv; u8 wrdivb; u16 rddiv, rdmpy;
    u8 rdnmi, timeup;
    int irq_line;
    u16 joy[4]; u16 joy_input[4];
    DmaCh dma[8];
    int line, hblank, vblank;
    u64 frame;
    u8 mdr;
    /* apu stub */
    u8 apu_in[4];   /* written by CPU */
    u8 apu_out[4];  /* read by CPU */
} Snes;

extern Snes S;
extern Cpu C;

u8 bus_read(u32 a);
void bus_write(u32 a, u8 v);
void cpu_reset(Cpu *cpu);
int cpu_step(void);
void cpu_nmi(void);
void cpu_irq(void);
void trace_exec(u32 pc, Cpu *c);
void run_frame(void);
void snes_init(const char *rompath);

/* dsp4 */
u8 dsp4_read(u16 off);
void dsp4_write(u16 off, u8 v);
void dsp4_reset(void);
extern FILE *dsp4_log;
#define DSP4_CARS 24
#define DSP4_CAR_PARTS 48
#define DSP4_CAR_LISTS 6
typedef struct { s16 x, y, scale, ground, left, right; u16 attr; u8 n, px[DSP4_CAR_PARTS], py[DSP4_CAR_PARTS]; u16 tag[DSP4_CAR_PARTS]; } Dsp4Car;
typedef struct { u64 frame; int n; Dsp4Car c[DSP4_CARS]; } Dsp4Cars;
extern Dsp4Cars dsp4_cars[DSP4_CAR_LISTS]; extern int dsp4_cars_at;    /* the newest list */

/* ppu renderer */
void ppu_render_frame(u32 *fb);   /* 256x224 RGBA */

/* VRAM as the renderer must see it: the state when the frame's display started,
   plus the writes made during the visible lines (mid-frame uploads in forced blank).
   Uploads in VBlank belong to the next frame and are not mixed into this one. */
typedef struct { u16 a; u8 v; u8 line; } VramJournal;
#define VRAM_JOURNAL_MAX 0x40000
extern u8 vram_frame_start[0x10000];
extern VramJournal vram_journal[VRAM_JOURNAL_MAX];
extern int vram_journal_n;

