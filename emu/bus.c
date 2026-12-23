/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Memory map, I/O registers, DMA/HDMA, scanline timing. */
#include "snes.h"

Snes S;
Cpu C;

#define MASTER_PER_LINE 1364

static void vram_inc(int high) {
    int inc_on_high = S.vmain & 0x80;
    if ((high && inc_on_high) || (!high && !inc_on_high)) {
        static const int incs[4] = {1, 32, 128, 128};
        S.vmaddr += incs[S.vmain & 3];
    }
}
static u16 vram_xlate(u16 a) {
    switch ((S.vmain >> 2) & 3) {
    case 1: return (a & 0xFF00) | ((a & 0xE0) >> 5) | ((a & 0x1F) << 3);
    case 2: return (a & 0xFE00) | ((a & 0x1C0) >> 6) | ((a & 0x3F) << 3);
    case 3: return (a & 0xFC00) | ((a & 0x380) >> 7) | ((a & 0x7F) << 3);
    }
    return a;
}

static u8 ppu_read(u8 r) {
    switch (r) {
    case 0x34: return (S.m7[0] * (s8)(S.m7[1] >> 8)) & 0xFF;
    case 0x35: return ((S.m7[0] * (s8)(S.m7[1] >> 8)) >> 8) & 0xFF;
    case 0x36: return ((S.m7[0] * (s8)(S.m7[1] >> 8)) >> 16) & 0xFF;
    case 0x37: return S.mdr;
    case 0x38: { u8 v = S.oam[S.oamaddr % 0x220]; S.oamaddr = (S.oamaddr + 1) % 0x220; return v; }
    case 0x39: { u8 v = S.vram_prefetch & 0xFF; if (!(S.vmain & 0x80)) { u16 a = vram_xlate(S.vmaddr) & 0x7FFF; S.vram_prefetch = S.vram[a*2] | (S.vram[a*2+1] << 8); vram_inc(0);} return v; }
    case 0x3A: { u8 v = S.vram_prefetch >> 8; if (S.vmain & 0x80) { u16 a = vram_xlate(S.vmaddr) & 0x7FFF; S.vram_prefetch = S.vram[a*2] | (S.vram[a*2+1] << 8); vram_inc(1);} return v; }
    case 0x3B: { u8 v = S.cgram[(S.cgaddr * 2 + S.cgflip) & 0x1FF]; if (S.cgflip) S.cgaddr = (S.cgaddr + 1) & 0xFF; S.cgflip ^= 1; return v; }
    case 0x3C: case 0x3D: return 0;
    case 0x3E: return 0x01;
    case 0x3F: return 0x03 | (S.frame & 1 ? 0x80 : 0);
    case 0x40: case 0x41: case 0x42: case 0x43: { extern void apu_sync(void); extern void apu_cpu_reading(void); apu_sync(); apu_cpu_reading(); return S.apu_out[r & 3]; }
    case 0x80: { u8 v = S.wram[S.wmaddr]; S.wmaddr = (S.wmaddr + 1) & 0x1FFFF; return v; }
    }
    return S.mdr;
}

static u64 linestart;
u8 vram_frame_start[0x10000];
VramJournal vram_journal[VRAM_JOURNAL_MAX];
int vram_journal_n;
static void vram_note(u32 a, u8 v) {
    if (S.line >= 225 || S.vblank) return;            /* VBlank uploads: next frame */
    if (vram_journal_n < VRAM_JOURNAL_MAX) { VramJournal *j = &vram_journal[vram_journal_n++]; j->a = a; j->v = v; j->line = S.line; }
}
static void ppu_write(u8 r, u8 v) {
    { static long wf = -2; static int wr_ = -1; if (wf == -2) { wf = getenv("PPUWATCH_FRAME") ? atol(getenv("PPUWATCH_FRAME")) : -1; wr_ = getenv("PPUWATCH_REG") ? strtol(getenv("PPUWATCH_REG"), 0, 16) : -1; }
      if (wf >= 0 && (long)S.frame == wf && (wr_ < 0 || r == wr_)) fprintf(stderr, "[ppu] line %3d h %4d reg 21%02X = %02X  pc %02X:%04X\n", S.line, (int)(C.cycles - linestart), r, v, C.pb, C.pc); }
    S.ppureg[r] = v;
    switch (r) {
    case 0x02: S.oamaddr = S.oamaddr_reload = (S.oamaddr_reload & 0x100) | v; S.oamaddr = S.oamaddr_reload * 2; break;
    case 0x03: S.oamaddr_reload = (S.oamaddr_reload & 0xFF) | ((v & 1) << 8); S.oamaddr = S.oamaddr_reload * 2; break;
    case 0x04: {
        u16 a = S.oamaddr % 0x220;
        if (a >= 0x200) S.oam[a] = v;
        else if (!(a & 1)) S.oamlatch = v;
        else { S.oam[a - 1] = S.oamlatch; S.oam[a] = v; }
        S.oamaddr = (S.oamaddr + 1) % 0x220;
    } break;
    case 0x0D: case 0x0E: case 0x0F: case 0x10: case 0x11: case 0x12: case 0x13: case 0x14: {
        int i = r - 0x0D;
        if (i & 1) S.bgofs[i] = ((v << 8) | S.bgofs_latch) & 0x3FF;
        else S.bgofs[i] = ((v << 8) | (S.bgofs_latch & ~7) | (S.bgofs_hlatch & 7)) & 0x3FF, S.bgofs_hlatch = v;
        S.bgofs_latch = v;
    } break;
    case 0x15: S.vmain = v; break;
    case 0x32:   /* COLDATA: fixed colour components kept in ppureg[F0..F2] (unused $21F0-$21F2) */
        if (v & 0x20) S.ppureg[0xF0] = v & 0x1F;
        if (v & 0x40) S.ppureg[0xF1] = v & 0x1F;
        if (v & 0x80) S.ppureg[0xF2] = v & 0x1F;
        break;
    case 0x16: S.vmaddr = (S.vmaddr & 0xFF00) | v; goto prefetch;
    case 0x17: S.vmaddr = (S.vmaddr & 0xFF) | (v << 8);
    prefetch: { u16 a = vram_xlate(S.vmaddr) & 0x7FFF; S.vram_prefetch = S.vram[a*2] | (S.vram[a*2+1] << 8); } break;
    case 0x18: { u16 a = vram_xlate(S.vmaddr) & 0x7FFF; S.vram[a * 2] = v; vram_note(a * 2, v); vram_inc(0); } break;
    case 0x19: { u16 a = vram_xlate(S.vmaddr) & 0x7FFF; S.vram[a * 2 + 1] = v; vram_note(a * 2 + 1, v); vram_inc(1); } break;
    case 0x1B: case 0x1C: case 0x1D: case 0x1E: S.m7[r - 0x1B] = (v << 8) | S.m7latch; S.m7latch = v; break;
    case 0x1F: case 0x20: S.m7[r - 0x1B] = ((v << 8) | S.m7latch); S.m7latch = v; break;
    case 0x21: S.cgaddr = v; S.cgflip = 0; break;
    case 0x22:
        if (!S.cgflip) S.cglatch = v;
        else { S.cgram[S.cgaddr * 2] = S.cglatch; S.cgram[S.cgaddr * 2 + 1] = v & 0x7F; S.cgaddr = (S.cgaddr + 1) & 0xFF; }
        S.cgflip ^= 1; break;
    case 0x80: S.wram[S.wmaddr] = v; S.wmaddr = (S.wmaddr + 1) & 0x1FFFF; break;
    case 0x81: S.wmaddr = (S.wmaddr & 0x1FF00) | v; break;
    case 0x82: S.wmaddr = (S.wmaddr & 0x100FF) | (v << 8); break;
    case 0x83: S.wmaddr = (S.wmaddr & 0xFFFF) | ((v & 1) << 16); break;
    }
}

/* APU stand-in: mirrors the IPL handshake/echo so upload loops complete. */
extern void apu_cpu_wrote(int port, u8 v);
extern u8 apu_cpu_read(int port);

static void do_dma(u8 mask);

/* ---- controller port 2, read bit by bit through $4017 (the game's reader: $83:87C1) ----
   One extra pad sits there directly; with three or four players the port holds a multitap, which gives
   two pads at a time on D0 / D1, chosen by the port's I/O line ($4201 bit 7). After its 16 buttons a pad
   answers 1; nothing plugged in answers 0, which is how the game tells. pads_present: bit i = pad i + 1. */
int pads_present = 1;
static int ser_strobe, ser_n[2]; static u16 ser_pad[4];
static void ser_write(u8 v) {
    if (ser_strobe && !(v & 1)) { for (int i = 0; i < 4; i++) ser_pad[i] = S.joy_input[i]; ser_n[0] = ser_n[1] = 0; }
    ser_strobe = v & 1;
}
static int ser_bit(int pad, int n) { return !(pads_present >> pad & 1) ? 0 : n < 16 ? ser_pad[pad] >> (15 - n) & 1 : 1; }
static u8 ser_read(void) {
    if (!(pads_present & 0x0E)) return 0x1D;                                   /* player one alone */
    if (!(pads_present & 0x0C)) return 0x1C | ser_bit(1, ser_n[0]++);          /* two players: a plain pad */
    int second = !(S.wrio & 0x80), n = ser_n[second]++;                        /* multitap: pads 2 and 3, or 4 (and no 5th) */
    return second ? 0x1C | ser_bit(3, n) : 0x1C | ser_bit(1, n) | ser_bit(2, n) << 1;
}

static u8 io_read(u16 a) {
    if (a >= 0x4300 && a < 0x4380) {
        DmaCh *d = &S.dma[(a >> 4) & 7];
        switch (a & 0xF) {
        case 0: return d->ctrl; case 1: return d->dest; case 2: return d->addr & 0xFF; case 3: return d->addr >> 8;
        case 4: return d->bank; case 5: return d->size & 0xFF; case 6: return d->size >> 8; case 7: return d->ibank;
        case 8: return d->haddr & 0xFF; case 9: return d->haddr >> 8; case 0xA: return d->line;
        }
        return S.mdr;
    }
    switch (a) {
    case 0x4016: return 0x01;          /* pad present: serial reads 1 after 16 bits */
    case 0x4017: return ser_read();
    case 0x4210: { u8 v = (S.rdnmi ? 0x80 : 0) | 0x02; S.rdnmi = 0; return v; }
    case 0x4211: { u8 v = S.timeup ? 0x80 : 0; S.timeup = 0; S.irq_line = 0; return v; }
    case 0x4212: return (S.vblank ? 0x80 : 0) | (S.hblank ? 0x40 : 0);
    case 0x4213: return 0xFF;
    case 0x4214: return S.rddiv & 0xFF; case 0x4215: return S.rddiv >> 8;
    case 0x4216: return S.rdmpy & 0xFF; case 0x4217: return S.rdmpy >> 8;
    case 0x4218: case 0x4219: case 0x421A: case 0x421B: case 0x421C: case 0x421D: case 0x421E: case 0x421F: {
        int i = (a - 0x4218) >> 1; return (a & 1) ? S.joy[i] >> 8 : S.joy[i] & 0xFF; }
    }
    return S.mdr;
}

static void io_write(u16 a, u8 v) {
    { static long iw = -2; if (iw == -2) iw = getenv("IOWATCH_FRAME") ? atol(getenv("IOWATCH_FRAME")) : -1;
      if (iw >= 0 && (long)S.frame == iw && a >= 0x4200 && a <= 0x420C) fprintf(stderr, "[io] line %3d h %4d %04X = %02X  pc %02X:%04X\n", S.line, (int)(C.cycles - linestart), a, v, C.pb, C.pc); }
    if (a >= 0x4300 && a < 0x4380) {
        DmaCh *d = &S.dma[(a >> 4) & 7];
        switch (a & 0xF) {
        case 0: d->ctrl = v; break; case 1: d->dest = v; break;
        case 2: d->addr = (d->addr & 0xFF00) | v; break; case 3: d->addr = (d->addr & 0xFF) | (v << 8); break;
        case 4: d->bank = v; break; case 5: d->size = (d->size & 0xFF00) | v; break; case 6: d->size = (d->size & 0xFF) | (v << 8); break;
        case 7: d->ibank = v; break; case 8: d->haddr = (d->haddr & 0xFF00) | v; break; case 9: d->haddr = (d->haddr & 0xFF) | (v << 8); break;
        case 0xA: d->line = v; break;
        }
        return;
    }
    switch (a) {
    case 0x4200: S.nmitimen = v; if (!(v & 0x30)) { S.irq_line = 0; S.timeup = 0; } break;
    case 0x4016: ser_write(v); break;
    case 0x4201: S.wrio = v; break;
    case 0x4202: S.wrmpya = v; break;
    case 0x4203: S.wrmpyb = v; S.rdmpy = S.wrmpya * v; break;
    case 0x4204: S.wrdiv = (S.wrdiv & 0xFF00) | v; break;
    case 0x4205: S.wrdiv = (S.wrdiv & 0xFF) | (v << 8); break;
    case 0x4206: if (v) { S.rddiv = S.wrdiv / v; S.rdmpy = S.wrdiv % v; } else { S.rddiv = 0xFFFF; S.rdmpy = S.wrdiv; } break;
    case 0x4207: S.htimel = v; break; case 0x4208: S.htimeh = v & 1; break;
    case 0x4209: S.vtimel = v; break; case 0x420A: S.vtimeh = v & 1; break;
    case 0x420B: do_dma(v); break;
    case 0x420C: S.hdmaen = v; break;
    case 0x420D: S.memsel = v; break;
    }
}

static inline int access_cycles(u8 bank, u16 off) {
    if (bank == 0x7E || bank == 0x7F) return 8;
    if (!(bank & 0x40)) {
        if (off < 0x2000) return 8;
        if (off < 0x4000) return 6;
        if (off < 0x4200) return 12;
        if (off < 0x6000) return 6;
        if (off < 0x8000) return 8;
    }
    return ((bank & 0x80) && (S.memsel & 1)) ? 6 : 8;
}

int bus_free;   /* set while translated C code runs in the verifier's sandbox: no cycle cost */
/* effective-address profile (dev runner, EA_PROF=file): per instruction, did its data
   accesses hit WRAM (bit 0) and/or anything else (bit 1)? */
u8 *ea_prof; u32 ea_cur_pc; extern u8 bus_in_fetch;
static inline void ea_note(u8 bank, u16 off) {
    if (!ea_prof || bus_in_fetch) return;
    u8 b = ea_cur_pc >> 16; u16 o = ea_cur_pc & 0xFFFF;
    if ((b & 0x7F) >= 0x20 || o < 0x8000) return;
    int wram = bank == 0x7E || (!(bank & 0x40) && off < 0x2000);   /* $7F is WRAM too, but not the same bytes as the low mirror */
    ea_prof[(b & 0x1F) * 0x8000 + (o - 0x8000)] |= wram ? 1 : 2;
}
u8 bus_read(u32 a) {
    u8 bank = a >> 16; u16 off = a & 0xFFFF; u8 v = S.mdr;
    ea_note(bank, off);
    if (!bus_free) C.cycles += access_cycles(bank, off);
    if (bank == 0x7E || bank == 0x7F) v = S.wram[((bank & 1) << 16) | off];   /* not a - 0x7E0000: stays in bounds if a has bits above 24 */
    else if (!(bank & 0x40)) {
        if (off < 0x2000) v = S.wram[off];
        else if (off >= 0x2100 && off < 0x2200) v = ppu_read(off & 0xFF);
        else if (off >= 0x4000 && off < 0x4400) v = io_read(off);
        else if (off >= 0x8000) {
            if ((bank & 0x7F) >= 0x30 && (bank & 0x7F) < 0x40) v = dsp4_read(off);
            else v = S.rom[((bank & 0x7F) * 0x8000 + (off - 0x8000)) % S.romsize];
        }
    } else if (off >= 0x8000) v = S.rom[((bank & 0x7F) * 0x8000 + (off - 0x8000)) % S.romsize];
    S.mdr = v;
    return v;
}

void bus_write(u32 a, u8 v) {
    u8 bank = a >> 16; u16 off = a & 0xFFFF;
    ea_note(bank, off);
    { static long ww = -2; if (ww == -2) ww = getenv("WWATCH") ? strtol(getenv("WWATCH"), 0, 16) : -1;
      if (ww >= 0 && !(bank & 0x40) && off == ww && S.frame >= (u64)(getenv("WW_F0") ? atol(getenv("WW_F0")) : 0) && S.frame < (u64)(getenv("WW_F1") ? atol(getenv("WW_F1")) : 0)) fprintf(stderr, "[ww] frame %llu line %d %04X=%02X pc %06X\n", (unsigned long long)S.frame, S.line, off, v, ea_cur_pc); }
    if (!bus_free) C.cycles += access_cycles(bank, off);
    S.mdr = v;
    if (bank == 0x7E || bank == 0x7F) { S.wram[((bank & 1) << 16) | off] = v; return; }
    if (bank & 0x40) return;
    if (off < 0x2000) { { static long wa = -2; if (wa == -2) wa = getenv("WATCH") ? strtol(getenv("WATCH"), 0, 16) : -1;
        if (wa >= 0 && off == wa && S.frame >= 4499 && S.frame <= 4500) fprintf(stderr, "WATCH %04X <- %02X pc %02X:%04X A=%04X X=%04X Y=%04X D=%04X\n", off, v, C.pb, C.pc, C.a, C.x, C.y, C.d); }
        S.wram[off] = v; }
    else if (off >= 0x2100 && off < 0x2200) { ppu_write(off & 0xFF, v); if ((off & 0xFC) == 0x40) apu_cpu_wrote(off & 3, v); }
    else if (off >= 0x4000 && off < 0x4400) io_write(off, v);
    else if (off >= 0x8000 && (bank & 0x7F) >= 0x30 && (bank & 0x7F) < 0x40) dsp4_write(off, v);
}

/* B-bus helpers for DMA */
static u8 bbus_read(u8 r) { return ppu_read(r); }
static void bbus_write(u8 r, u8 v) { ppu_write(r, v); if ((r & 0xFC) == 0x40) apu_cpu_wrote(r & 3, v); }
static const int pattern[8][4] = {{0,0,0,0},{0,1,0,1},{0,0,0,0},{0,0,1,1},{0,1,2,3},{0,1,0,1},{0,0,0,0},{0,0,1,1}};
static const int patlen[8] = {1,2,2,4,4,4,2,4};

static u8 abus_read_nocyc(u32 a) { u64 c = C.cycles; u8 v = bus_read(a); C.cycles = c; return v; }
static void abus_write_nocyc(u32 a, u8 v) { u64 c = C.cycles; bus_write(a, v); C.cycles = c; }

static void do_dma(u8 mask) {
    for (int ch = 0; ch < 8; ch++) {
        if (!(mask & (1 << ch))) continue;
        DmaCh *d = &S.dma[ch];
        int mode = d->ctrl & 7, dir = d->ctrl & 0x80, step = (d->ctrl & 8) ? 0 : ((d->ctrl & 0x10) ? -1 : 1);
        u32 count = d->size ? d->size : 0x10000; int i = 0;
        { static int dl = -1; if (dl < 0) dl = getenv("DMALOG2") != NULL;
          if (dl && !dir && (d->dest == 0x18 || d->dest == 0x22)) { u16 sp = C.s; fprintf(stderr, "DMA f%llu dest=21%02X vram=%04X src=%02X:%04X size=%X stack %02X%02X%02X %02X%02X%02X %02X%02X%02X\n",
              (unsigned long long)S.frame, d->dest, d->dest == 0x18 ? S.vmaddr : S.ppureg[0x21], d->bank, d->addr, count,
              S.wram[(sp+3)&0x1FFF], S.wram[(sp+2)&0x1FFF], S.wram[(sp+1)&0x1FFF], S.wram[(sp+6)&0x1FFF], S.wram[(sp+5)&0x1FFF], S.wram[(sp+4)&0x1FFF], S.wram[(sp+9)&0x1FFF], S.wram[(sp+8)&0x1FFF], S.wram[(sp+7)&0x1FFF]); } }
        if (count > 0x4000 && getenv("DMALOG")) fprintf(stderr, "big DMA ch%d ctrl=%02X dest=21%02X src=%02X:%04X size=%X frame=%llu pc=%02X:%04X\n", ch, d->ctrl, d->dest, d->bank, d->addr, count, (unsigned long long)S.frame, C.pb, C.pc);
        while (count--) {
            u8 b = d->dest + pattern[mode][i & 3]; i++;
            u32 aa = (d->bank << 16) | d->addr;
            if (dir) abus_write_nocyc(aa, bbus_read(b));
            else bbus_write(b, abus_read_nocyc(aa));
            d->addr += step; C.cycles += 8;
        }
        d->size = 0;
    }
}

/* ---- HDMA ---- */
/* TEARWATCH=1: report HDMA reading table bytes that changed since the frame started
   (the game rewrote a table the PPU was in the middle of using: a torn frame) */
static u8 *tw_snap; static int tw_on = -1; static u64 tw_frame = ~0ull; static u64 tw_events;
static int wram_index(u32 a) {
    u8 b = a >> 16; u16 o = a & 0xFFFF;
    if (b == 0x7E || b == 0x7F) return ((b & 1) << 16) | o;
    if (!(b & 0x40) && o < 0x2000) return o;
    return -1;
}
static u8 hdma_rd(u32 a, int ch) {
    if (tw_on > 0) { int i = wram_index(a);
        if (i >= 0 && S.wram[i] != tw_snap[i]) {
            tw_events++;
            if (tw_frame != S.frame) { tw_frame = S.frame;
                fprintf(stderr, "[tear] frame %llu line %d ch%d dest 21%02X table byte %06X changed during display (%02X -> %02X)\n",
                    (unsigned long long)S.frame, S.line, ch, S.dma[ch].dest, a, tw_snap[i], S.wram[i]); } } }
    return abus_read_nocyc(a);
}
static void hdma_init(void) {
    if (tw_on < 0) { tw_on = getenv("TEARWATCH") != NULL; if (tw_on) tw_snap = malloc(0x20000); }
    if (tw_on) memcpy(tw_snap, S.wram, 0x20000);
    for (int ch = 0; ch < 8; ch++) {
        DmaCh *d = &S.dma[ch];
        d->hdma_done = !(S.hdmaen & (1 << ch));
        if (d->hdma_done) continue;
        d->haddr = d->addr;
        d->line = hdma_rd((d->bank << 16) | d->haddr++, ch);
        if (!d->line) { d->hdma_done = 1; continue; }
        if (d->ctrl & 0x40) { u8 lo = hdma_rd((d->bank << 16) | d->haddr++, ch); u8 hi = hdma_rd((d->bank << 16) | d->haddr++, ch); d->size = lo | (hi << 8); }
        d->hdma_do = 1;
    }
}
static void hdma_line(void) {
    for (int ch = 0; ch < 8; ch++) {
        DmaCh *d = &S.dma[ch];
        if (d->hdma_done || !(S.hdmaen & (1 << ch))) continue;
        if (d->hdma_do) {
            int mode = d->ctrl & 7, n = patlen[mode];
            for (int i = 0; i < n; i++) {
                u8 v;
                if (d->ctrl & 0x40) v = hdma_rd((d->ibank << 16) | d->size++, ch);
                else v = hdma_rd((d->bank << 16) | d->haddr++, ch);
                bbus_write(d->dest + pattern[mode][i], v);
            }
        }
        d->line--;
        d->hdma_do = d->line & 0x80;
        if (!(d->line & 0x7F)) {
            d->line = hdma_rd((d->bank << 16) | d->haddr++, ch);
            if (d->ctrl & 0x40) { u8 lo = hdma_rd((d->bank << 16) | d->haddr++, ch); u8 hi = hdma_rd((d->bank << 16) | d->haddr++, ch); d->size = lo | (hi << 8); }
            if (!d->line) d->hdma_done = 1;
            d->hdma_do = 1;
        }
    }
}

static int nmi_pending;
static int prev_h = -1;

/* H/V timer IRQ: fires when the beam position crosses the programmed
   HTIME/VTIME point (re-evaluated continuously, so handlers that move
   HTIME later on the same line get a second IRQ, as on hardware). */
static void irq_poll(void) {
    int virq = S.nmitimen & 0x20, hirq = S.nmitimen & 0x10;
    int h = (int)(C.cycles - linestart);
    if (virq || hirq) {
        int vt = S.vtimel | (S.vtimeh << 8), ht = S.htimel | (S.htimeh << 8);
        int target = hirq ? ht * 4 + 14 : 0;
        if ((!virq || S.line == vt) && prev_h < target && h >= target) { S.timeup = 1; S.irq_line = 1; }
    }
    prev_h = h;
}

/* ---- event scheduler (re-entrant: C code may run the machine from inside a hook) ---- */
static int phase;            /* 0: line start pending, 1: before hblank, 2: after hblank */
static int started;
u64 nmi_count, irq_count;
void (*frame_end_cb)(u64 finished_frame);
int (*hook_check)(void);     /* returns 1 if it handled the instruction at PC */

static void process_events(void) {
    if (!started) { started = 1; linestart = C.cycles; S.line = 0; phase = 0; }
    for (;;) {
        if (phase == 0) {
            int line = S.line;
            prev_h = -1;
            if (line == 0) { S.vblank = 0; S.rdnmi = 0; memcpy(vram_frame_start, S.vram, sizeof S.vram); vram_journal_n = 0; hdma_init(); }
            if (line == 225) {
                S.vblank = 1; S.rdnmi = 1;
                if (S.nmitimen & 1) for (int i = 0; i < 4; i++) S.joy[i] = S.joy_input[i];
                if (S.nmitimen & 0x80) nmi_pending = 1;   /* edge-triggered latch, taken at next instruction */
            }
            S.hblank = 0;
            irq_poll();
            phase = 1;
        }
        if (phase == 1 && C.cycles >= linestart + 1096) {
            int line = S.line;
            S.hblank = 1;
            if (line < 225) {
                /* capture per-line register state before HDMA updates the next line */
                memcpy(S.linereg[line], S.ppureg, 0x100); memcpy(S.linebgofs[line], S.bgofs, sizeof S.bgofs);
                memcpy(S.linem7[line], S.m7, sizeof S.m7); memcpy(S.lineoam[line], S.oam, sizeof S.oam);
                memcpy(S.linecgram[line], S.cgram, sizeof S.cgram);
                hdma_line();
            }
            phase = 2;
            continue;
        }
        if (phase == 2 && C.cycles >= linestart + MASTER_PER_LINE) {
            linestart += MASTER_PER_LINE;
            if (++S.line == 262) {
                S.line = 0;
                { extern void apu_sync(void); apu_sync(); }
                S.frame++;
                if (frame_end_cb) frame_end_cb(S.frame - 1);
            }
            phase = 0;
            continue;
        }
        break;
    }
}

/* advance the machine by one CPU instruction (or one interrupt entry / hooked routine) */
static void int_log(const char *k) {
    static long a = -2, b; if (a == -2) { a = getenv("INTLOG") ? atol(getenv("INTLOG")) : -1; b = a + (getenv("INTLOG_N") ? atol(getenv("INTLOG_N")) : 3); }
    if (a >= 0 && (long)S.frame >= a && (long)S.frame < b) fprintf(stderr, "[int] %s frame %llu line %d S=%04X pc=%02X:%04X wai=%d\n", k, (unsigned long long)S.frame, S.line, C.s, C.pb, C.pc, C.wai);
}
extern int rd_fiber_mode;
extern u8 cpu_last_op;
void rd_interrupts_at(u32 pc);
extern int state_pending; extern void state_safe_point(u32 pc);
void machine_step(void) {
    process_events();
    irq_poll();
    if (state_pending) state_safe_point(~0u);
    if (rd_fiber_mode && (nmi_pending || (S.irq_line && !(C.p & 0x04)))) {
        u8 lo = cpu_last_op;          /* keep "entered by a call" for the hook check below */
        rd_interrupts_at(((u32)C.pb << 16) | C.pc);
        cpu_last_op = lo;
    }
    if (nmi_pending) int_log("NMI"); else if (S.irq_line && !(C.p & 0x04)) int_log("IRQ");
    if (nmi_pending) { nmi_pending = 0; nmi_count++; cpu_nmi(); }
    else if (S.irq_line && !(C.p & 0x04)) { irq_count++; cpu_irq(); }
    else if (S.irq_line && C.wai) C.wai = 0;
    if (hook_check && hook_check()) return;
    cpu_step();
}

/* advance time without executing CPU instructions (verifier catch-up):
   process events exactly as machine_step would have up to the start of the
   original's last instruction, then set the clock to its end. */
void machine_advance_to(u64 last_start, u64 end) {
    for (;;) {
        process_events();
        irq_poll();
        u64 next = phase == 1 ? linestart + 1096 : linestart + MASTER_PER_LINE;
        if (next > last_start) break;
        C.cycles = next;
    }
    if (C.cycles < last_start) { C.cycles = last_start; process_events(); irq_poll(); }
    C.cycles = end;
}

void run_frame(void) {
    u64 f = S.frame;
    while (S.frame == f) machine_step();
}

/* state that must be part of a machine snapshot */
void bus_state_regions(void (*reg)(void *, size_t)) {
    reg(&nmi_pending, sizeof nmi_pending); reg(&linestart, sizeof linestart); reg(&prev_h, sizeof prev_h);
    reg(&phase, sizeof phase); reg(&started, sizeof started); reg(&nmi_count, sizeof nmi_count); reg(&irq_count, sizeof irq_count);
}

/* ======================================================================
 * Runtime support for generated (statically translated) code.
 * gen_pre() does exactly what machine_step does before an instruction:
 * hardware events, IRQ polling, interrupt entry (the handler runs to its
 * RTI here), and WAI. The generated code then performs the instruction.
 * ====================================================================== */
u64 gen_instr;
void gen_pre(u32 addr) {
    gen_instr++;
    C.pc = addr & 0xFFFF; C.pb = addr >> 16;
    if (state_pending) state_safe_point(~0u);
    for (;;) {
        process_events();
        irq_poll();
        int took = 0;
        u16 s0 = C.s;
        if (nmi_pending) { nmi_pending = 0; nmi_count++; cpu_nmi(); took = 1; }
        else if (S.irq_line && !(C.p & 0x04)) { irq_count++; cpu_irq(); took = 1; }
        else if (S.irq_line && C.wai) C.wai = 0;
        if (took) {
            /* the same machine_step that entered the interrupt also runs the handler's first instruction */
            if (!(hook_check && hook_check())) cpu_step();
            while (!(C.pc == (addr & 0xFFFF) && C.pb == (addr >> 16) && C.s == s0)) machine_step();
            continue;
        }
        if (C.wai) { C.cycles += 8; continue; }   /* cpu_step's WAI idle */
        if (C.stp) { C.cycles += 8; continue; }
        break;
    }
}

/* Readable translations (port/src): hardware events and interrupts between
   basic blocks. The CPU's PC is not maintained by translated code, so the
   interrupt returns to a marker address and we wait for that. */
int rd_sandbox;     /* verifier sandbox: time and hardware events advance (up to the original's end), interrupts are not taken */
u64 rd_sandbox_limit;

/* Readable translations (port/src): advance hardware time (no interrupts). */
void rd_events(void) {
    if (rd_sandbox) {
        /* keep the C run inside the original's time span, unless it is waiting for hardware
           (APU handshake) that needs more time than that: then let time run on */
        static int at_cap;
        static int nocap = -1; if (nocap < 0) nocap = getenv("RD_NOCAP") != NULL;
        if (rd_sandbox == 1) { at_cap = 0; rd_sandbox = 2; }
        if (!nocap && C.cycles > rd_sandbox_limit && at_cap < 2000) { C.cycles = rd_sandbox_limit; at_cap++; }
        if (C.cycles > rd_sandbox_limit + 21477272ULL) { extern void rd_sandbox_timeout(void); rd_sandbox_timeout(); }  /* 1 s past the original */
    }
    process_events(); irq_poll();
}

/* ---------------------------------------------------------------------------
   Readable translations: interrupts and game threads.
   rd_interrupts_at(pc) is called at the start of every translated basic block
   (and, in fiber mode, before every interpreted instruction). Pending interrupts
   are taken exactly as the CPU would before the instruction at pc; the handler
   runs as readable C when it has a translation. If the handler returns onto a
   different stack (the game's IRQ handlers switch between two threads by
   swapping S), the current game thread's C stack is parked in its fiber and the
   fiber of the thread now on the CPU continues (or a new one starts).
   --------------------------------------------------------------------------- */
#include "fiber.h"
int rd_fiber_mode;                 /* set by hooks_init for HOOKS=on RD=1 (not in verify runs) */
extern void (*rd_lookup(u32 a))(void);
extern u8 cpu_last_op;
static u8 peek8(u32 a) {
    u8 b = a >> 16; u16 o = a & 0xFFFF;
    if (b == 0x7E || b == 0x7F) return S.wram[((b & 1) << 16) | o];
    if ((b & 0x40) == 0 && o < 0x2000) return S.wram[o];
    if (o >= 0x8000) return S.rom[(((b & 0x7F) << 15) | (o & 0x7FFF)) % S.romsize];
    return 0;
}
u64 rd_handler_c, rd_handler_interp;
/* run the interrupt handler the CPU has just vectored to, up to its RTI */
static void run_handler(void) {
    /* RAM trampolines: JML long at the vector address */
    for (int k = 0; k < 4; k++) {
        u32 a = ((u32)C.pb << 16) | C.pc;
        if (peek8(a) != 0x5C) break;
        u32 t = peek8(a + 1) | (peek8(a + 2) << 8) | ((u32)peek8(a + 3) << 16);
        C.pc = t & 0xFFFF; C.pb = t >> 16; C.cycles += 4 * 6;
    }
    void (*fn)(void) = rd_lookup(((u32)C.pb << 16) | C.pc);
    if (fn) {
        extern int rd_handler_s; int outer = rd_handler_s; rd_handler_s = C.s;
        rd_handler_c++; cpu_last_op = 0x5C; fn(); cpu_last_op = 0x40;
        rd_handler_s = outer; return;
    }
    rd_handler_interp++;
    for (;;) {                      /* no translation: interpret up to the matching RTI */
        machine_step();
        if (cpu_last_op == 0x40) break;
    }
}

#define MAXT 8
typedef struct { Fiber *f; u16 s; u32 pc; int live; u64 used; } GThread;
static GThread gt[MAXT]; static int gcur = -1; static u64 gclock;
u64 rd_thread_switches, rd_threads_started;
static void thread_main(void);
static void thread_switch(u16 s0, u32 pc) {
    if (gcur < 0) { gcur = 0; gt[0].f = fiber_self(); gt[0].live = 1; }
    GThread *me = &gt[gcur];
    me->s = s0; me->pc = pc; me->used = ++gclock;
    u32 npc = ((u32)C.pb << 16) | C.pc;
    int j = -1;
    for (int i = 0; i < MAXT; i++) if (i != gcur && gt[i].live && gt[i].s == C.s && gt[i].pc == npc) { j = i; break; }
    if (j < 0) {
        /* a thread with no fiber yet: a new one (reuse a free slot, else the least recently run) */
        for (int i = 0; i < MAXT; i++) if (!gt[i].live) { j = i; break; }
        if (j < 0) { u64 best = ~0ull; for (int i = 0; i < MAXT; i++) if (i != gcur && i != 0 && gt[i].used < best) { best = gt[i].used; j = i; } fiber_free(gt[j].f); }
        gt[j].f = fiber_new(thread_main, 1 << 20); gt[j].live = 1; gt[j].s = C.s; gt[j].pc = npc;
        rd_threads_started++;
        if (getenv("THREADLOG")) fprintf(stderr, "[thread] new #%d at %06X S=%04X D=%04X frame %llu\n", j, npc, C.s, C.d, (unsigned long long)S.frame);
    }
    int from = gcur; gcur = j; gt[j].used = ++gclock; rd_thread_switches++;
    fiber_switch(gt[from].f, gt[j].f);
    /* resumed: the CPU is back on this thread, at pc with stack level s0 */
}
/* after loading a state: forget every game-thread fiber (savestate.c frees their stacks) */
void rd_threads_reset(void) { for (int i = 0; i < MAXT; i++) gt[i].live = 0; gcur = -1; }
static void thread_main(void) {
    for (;;) {
        u32 p = ((u32)C.pb << 16) | C.pc;
        u8 op = peek8(p);
        if (op == 0x60) { C.pc = (u16)((S.wram[(u16)(C.s + 1)] | (S.wram[(u16)(C.s + 2)] << 8)) + 1); C.s += 2; C.cycles += 36; continue; }
        if (op == 0x6B) { C.pc = (u16)((S.wram[(u16)(C.s + 1)] | (S.wram[(u16)(C.s + 2)] << 8)) + 1); C.pb = S.wram[(u16)(C.s + 3)]; C.s += 3; C.cycles += 48; continue; }
        void (*fn)(void) = rd_lookup(p);
        if (fn) { cpu_last_op = 0x20; fn(); continue; }
        { static u32 seen[64]; static int ns; int k; for (k = 0; k < ns; k++) if (seen[k] == p) break;
          if (k == ns && ns < 64) { seen[ns++] = p; fprintf(stderr, "[thread-entry] %06X %d %d   (no translation: interpreted)\n", p, (C.p >> 5) & 1, (C.p >> 4) & 1); } }
        cpu_last_op = 0xEA;
        machine_step();
    }
}

void rd_interrupts_at(u32 pc) {
    if (rd_sandbox) return;
    for (;;) {
        process_events();
        irq_poll();
        int nmi = nmi_pending, irq = S.irq_line && !(C.p & 0x04);
        if (!nmi && !irq) return;
        u16 s0 = C.s;
        C.pc = pc & 0xFFFF; C.pb = pc >> 16;
        if (nmi) int_log("rd NMI"); else int_log("rd IRQ");
        if (!nmi && getenv("IRQLAT")) { static long n; int ht = (S.htimel | (S.htimeh << 8)) * 4 + 14; int lat = (int)(C.cycles - linestart) - ht;
            if (n++ < 400000 && lat > 300) fprintf(stderr, "[lat] frame %llu line %d late by %d cycles at %06X\n", (unsigned long long)S.frame, S.line, lat, pc); }
        if (nmi) { nmi_pending = 0; nmi_count++; cpu_nmi(); }
        else { irq_count++; cpu_irq(); }
        if (rd_fiber_mode) {
            run_handler();
            if (!(C.pc == (pc & 0xFFFF) && C.pb == (pc >> 16) && C.s == s0)) thread_switch(s0, pc);
        } else {
            if (!(hook_check && hook_check())) cpu_step();
            while (!(C.pc == (pc & 0xFFFF) && C.pb == (pc >> 16) && C.s == s0)) machine_step();
        }
        int_log("rd ret");
    }
}

/* WAI: let time pass until an interrupt is pending (it is taken at the next block start) */
void rd_wai(void) {
    if (rd_sandbox) return;
    for (;;) {
        process_events(); irq_poll();
        if (nmi_pending || (S.irq_line && !(C.p & 0x04))) return;
        if (S.irq_line) return;                 /* IRQ with I set: wakes without being taken */
        C.cycles += 8;
    }
}

/* cycles for fetching len instruction bytes starting at addr */
int gen_fetch_cycles(u32 addr, int len) {
    int n = 0;
    for (int i = 0; i < len; i++) { u32 a = addr + i; n += access_cycles((a >> 16) & 0xFF, a & 0xFFFF); }
    return n;
}

/* run the interpreter until the stack is back at (or above) level s */
void gen_run_until_s(u16 s) { do machine_step(); while (C.s < s); }

/* hand the rest of the current routine to the interpreter: run until the
   routine returns (stack above its entry level) */
static u32 bail_pc[256]; static u64 bail_n[256]; static int bail_k;
void gen_bail_report(void) {
    for (int i = 0; i < bail_k; i++) fprintf(stderr, "[bail] %06X x%llu\n", bail_pc[i], (unsigned long long)bail_n[i]);
}
void gen_bail(u16 s_entry) {
    u32 pc = (C.pb << 16) | C.pc;
    int i; for (i = 0; i < bail_k; i++) if (bail_pc[i] == pc) break;
    if (i == bail_k && bail_k < 256) { bail_pc[bail_k] = pc; bail_n[bail_k++] = 0; }
    if (i < 256) bail_n[i]++;
    while (!(C.s > s_entry)) machine_step();
}
