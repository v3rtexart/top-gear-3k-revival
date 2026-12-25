/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Save states: the whole emulated machine (CPU, WRAM, video, sound CPU and DSP, DSP-4,
   timing) in one file. Saving is a plain copy. Loading restores the machine and then
   continues on a fresh C stack: the translated code that was running when the state
   was saved can't be serialised, so the routines that were in progress finish in the
   interpreter (their callees run as C again at once) and everything after that is C. */
#include "snes.h"
#include "fiber.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern Cpu C;
extern u8 cpu_last_op;
extern void bus_state_regions(void (*)(void *, size_t));
extern void apu_state_regions(void (*)(void *, size_t));
extern void dsp4_state_regions(void (*)(void *, size_t));
extern void dsp4_reset_legacy(void);
extern void hooks_reset_runtime(void);
extern void rd_threads_reset(void);
extern void sdsp_discard(void);

#define MAGIC "TG3KSAV1"
typedef struct { char magic[8]; u32 version, romsum, size; u64 frame; u32 thumb_w, thumb_h; } Header;

/* Format versions.
   1: DSP-4 state in the layout of the original DSP-4 implementation (a 1332-byte blob).
   2: DSP-4 state in the layout of the clean-room DSP-4 (emu/dsp4.c, one plain struct).
   Only the DSP-4 region differs; every other region is identical in both versions.
   Saves are always written as version 2. Version-1 files (players' slots and auto.sav made
   by older builds) still load: every region except the DSP-4 one is restored, the old
   DSP-4 bytes (whose layout this build does not know) are skipped, and the chip is reset
   instead (dsp4_reset_legacy).
   Why that works: the game re-sends everything a DSP-4 command needs with every command,
   and the state carried between commands (sprite budget, fork offset) is rebuilt by the
   commands of each frame. So at a frame boundary where no command is in progress a reset
   leaves the game's future unchanged: the DSP-4 specification's reference runs show this
   (ref/: quiescent saves made by resetting the chip at the end of a frame, converted with
   SAV_CONVERT in refhooks.c, give the same hashes as the unconverted save).
   A save can also be taken while the game is half way through a command (tests/race_wide.sav
   was taken in the middle of a 07 road command). A plain reset would then pair the game's
   bytes one off, and the game would read empty replies from then on and crawl. So
   dsp4_reset_legacy also arms a short recovery mode in the chip (see dsp4.c): the first
   time the game reads a reply that is not there, the chip drops the half-received command
   and answers 00, and the game's next command is aligned again. With that, loading
   tests/race_wide.sav (version 1) gives exactly the reference hashes from frame 4650 on. */
#define SAVE_VERSION 2
#define SAVE_VERSION_OLD_DSP4 1
#define OLD_DSP4_BYTES 1332
static int legacy_dsp4;        /* set while measuring / loading a version-1 file */
static int version_ok(u32 v) { return v == SAVE_VERSION || v == SAVE_VERSION_OLD_DSP4; }

static u8 *buf; static size_t bsize, bpos; static int writing;
static void reg_io(void *p, size_t n) {
    if (writing) { if (bpos + n <= bsize) memcpy(buf + bpos, p, n); }
    else { if (bpos + n <= bsize) memcpy(p, buf + bpos, n); }
    bpos += n;
}
static void all_regions(void) {
    /* the Snes struct minus the ROM pointer, which stays */
    u8 *rom = S.rom; u32 romsize = S.romsize;
    if (writing) S.rom = NULL;      /* no heap address in the file (reproducible saves) */
    reg_io(&S, sizeof S);
    S.rom = rom; S.romsize = romsize;
    reg_io(&C, sizeof C); reg_io(&cpu_last_op, 1);
    bus_state_regions(reg_io);
    apu_state_regions(reg_io);
    if (legacy_dsp4) bpos += OLD_DSP4_BYTES;     /* old DSP-4 layout: skipped (see above) */
    else dsp4_state_regions(reg_io);
    reg_io(vram_frame_start, sizeof vram_frame_start);
    reg_io(&vram_journal_n, sizeof vram_journal_n);
    reg_io(vram_journal, (size_t)vram_journal_n * sizeof vram_journal[0] <= sizeof(VramJournal) * VRAM_JOURNAL_MAX
           ? (size_t)vram_journal_n * sizeof vram_journal[0] : 0);
}
/* Checksum of the ROM as loaded from disk. The front end patches the ROM image at run time
   (game options: rival speed, prize money - tune_apply in game_ui.c), so the checksum must not be
   taken from the live image, or every save is refused once an option is changed. cpu_reset()
   calls state_rom_loaded() at power-on, right after the ROM is loaded and before any frame runs;
   rom_sum() returns that value (same formula as before, so existing saves still match). It is
   recomputed only if a different ROM buffer appears without a reset. */
static u32 rom_sum_val; static const u8 *rom_sum_ptr; static u32 rom_sum_size;
void state_rom_loaded(void) {
    u32 s = 0; for (u32 i = 0; i < S.romsize; i++) s = s * 31 + S.rom[i];
    rom_sum_val = s; rom_sum_ptr = S.rom; rom_sum_size = S.romsize;
}
/* Saves made by builds before 7 Dec 2026 were stamped with the checksum of the ROM image
   after the Rival speed / Prize money settings had patched it, so the stamp depends on the
   settings at the time. The front end can accept those: it computes the checksums of the
   16 setting combinations (state_romsum_alt, set by frontend/game_ui.c). */
int (*state_romsum_alt)(u32 sum);
static u32 rom_sum(void);
static int romsum_ok(u32 s) { return s == rom_sum() || (state_romsum_alt && state_romsum_alt(s)); }
static u32 rom_sum(void) {
    if (!rom_sum_ptr || rom_sum_ptr != S.rom || rom_sum_size != S.romsize) state_rom_loaded();
    return rom_sum_val;
}
static size_t state_size(void) {
    /* measure once (journal length varies: measure with the current one, plus room) */
    writing = 1; buf = NULL; bsize = 0; bpos = 0; all_regions();
    return bpos + sizeof(VramJournal) * VRAM_JOURNAL_MAX;
}
/* payload size of this build's layout without the VRAM journal (whose length is the int
   stored just before it) */
static size_t state_fixed_size(void) {
    int jn = vram_journal_n; vram_journal_n = 0;
    writing = 1; buf = NULL; bsize = 0; bpos = 0; all_regions();
    vram_journal_n = jn;
    return bpos;
}
/* does a header (and, if given, its payload) have exactly this build's layout? A file from a
   build whose machine structs differ, or a damaged one, must be refused before it is applied:
   the copy is raw, and a wrong journal length would index vram_journal out of bounds. */
static int state_layout_ok(const Header *h, const u8 *payload) {
    size_t fixed = state_fixed_size();
    if (h->size < fixed || h->size > fixed + sizeof(VramJournal) * VRAM_JOURNAL_MAX) return 0;
    if (!payload) return 1;
    int jn; memcpy(&jn, payload + fixed - sizeof jn, sizeof jn);
    return jn >= 0 && jn <= VRAM_JOURNAL_MAX && h->size == fixed + (size_t)jn * sizeof(VramJournal);
}

/* A few bytes of the front end's own behind each save (frontend/achieve.c). They follow the picture, where
   builds that do not know them never look. */
#define EXTRA_MAGIC "TG3KEXT1"
#define EXTRA_MAX 1024
int (*state_extra_save)(u8 *buf, int max);
void (*state_extra_load)(const u8 *buf, int n);          /* n = 0: the save has none */

int state_save(const char *path, const u32 *thumb) {
    size_t n = state_size();
    buf = malloc(n); if (!buf) return 0;
    bsize = n; bpos = 0; writing = 1;
    all_regions();
    /* write a temporary file and replace the slot only once it is complete: a failed or
       interrupted write (full disk, crash) must not destroy the slot's previous save */
    size_t pl = strlen(path);
    char *tmp = malloc(pl + 5);
    if (!tmp) { free(buf); buf = NULL; return 0; }
    memcpy(tmp, path, pl); memcpy(tmp + pl, ".tmp", 5);
    FILE *f = fopen(tmp, "wb");
    if (!f) { free(tmp); free(buf); buf = NULL; return 0; }
    Header h; memset(&h, 0, sizeof h);           /* no uninitialised padding in the file */
    memcpy(h.magic, MAGIC, 8); h.version = SAVE_VERSION; h.romsum = rom_sum(); h.size = (u32)bpos; h.frame = S.frame;
    h.thumb_w = thumb ? 256 : 0; h.thumb_h = thumb ? 224 : 0;
    int ok = fwrite(&h, sizeof h, 1, f) == 1 && fwrite(buf, 1, bpos, f) == bpos;
    if (thumb) ok = ok && fwrite(thumb, 4, 256 * 224, f) == 256 * 224;
    if (state_extra_save) {
        u8 x[EXTRA_MAX]; u32 xn = (u32)state_extra_save(x, EXTRA_MAX);
        ok = ok && fwrite(EXTRA_MAGIC, 8, 1, f) == 1 && fwrite(&xn, 4, 1, f) == 1 && fwrite(x, 1, xn, f) == xn;
    }
    if (fclose(f) != 0) ok = 0;
    free(buf); buf = NULL;
    if (ok && rename(tmp, path) != 0) {          /* Windows: rename does not replace an existing file */
        remove(path);
        ok = rename(tmp, path) == 0;
    }
    if (!ok) remove(tmp);
    free(tmp);
    return ok;
}

/* Saving waits for a safe point, where the whole CPU state is exact: the start of a
   translated block (the readable code keeps PC only there), or an instruction
   boundary in the interpreter / exact generated code. */
int state_pending; int state_last_result = -1;
static char pend_path[512]; static u32 pend_thumb[256 * 224]; static int pend_thumb_ok;
void state_request_save(const char *path, const u32 *thumb) {
    snprintf(pend_path, sizeof pend_path, "%s", path);
    pend_thumb_ok = thumb != NULL; if (thumb) memcpy(pend_thumb, thumb, sizeof pend_thumb);
    state_last_result = -1; state_pending = 1;
}
/* The same, into memory (rewind): state_request_mem(b, n) fills b[0..n) at the next safe point; n =
   state_mem_size(), the rest is zeros. state_load_mem is state_load for such a copy. */
u32 snap_pc;                                             /* where the last copy was taken (tests) */
static u8 *mem_dst; static size_t mem_max;
size_t state_mem_size(void) { return state_size(); }
int state_request_mem(u8 *b, size_t n) { if (state_pending) return 0; mem_dst = b; mem_max = n; state_pending = 2; return 1; }
static void resume(void (*loop)(void));
int state_load_mem(const u8 *b, size_t n, void (*loop)(void)) {
    buf = (u8 *)b; bsize = n; bpos = 0; writing = 0; all_regions(); buf = NULL;
    state_pending = 0;
    resume(loop); return 0;
}
void state_safe_point(u32 pc) {     /* pc: the block about to run, or ~0 when C.pc is already exact */
    if (!state_pending) return;
    extern int rd_sandbox; if (rd_sandbox) return;
    state_pending = 0;
    if (pc != ~0u) { C.pc = pc & 0xFFFF; C.pb = pc >> 16; }
    if (mem_dst) {
        snap_pc = pc;
        u8 *d = mem_dst; mem_dst = NULL;
        buf = d; bsize = mem_max; bpos = 0; writing = 1; all_regions(); buf = NULL;
        if (bpos < mem_max) memset(d + bpos, 0, mem_max - bpos);
        return;
    }
    state_last_result = state_save(pend_path, pend_thumb_ok ? pend_thumb : NULL);
}

/* read a slot's header (and thumbnail if wanted) without loading it */
int state_peek(const char *path, u64 *frame, u32 *thumb) {
    FILE *f = fopen(path, "rb"); if (!f) return 0;
    Header h; int ok = fread(&h, sizeof h, 1, f) == 1 && !memcmp(h.magic, MAGIC, 8) && version_ok(h.version) && romsum_ok(h.romsum);
    if (ok) { legacy_dsp4 = h.version == SAVE_VERSION_OLD_DSP4; ok = state_layout_ok(&h, NULL); legacy_dsp4 = 0; }
    if (ok && frame) *frame = h.frame;
    if (ok && thumb && h.thumb_w == 256) { fseek(f, (long)(sizeof h + h.size), SEEK_SET); ok = fread(thumb, 4, 256 * 224, f) == 256 * 224; }
    fclose(f); return ok;
}

/* set before state_load: called once the state is restored, before execution continues (the music
   player uses it to point the restored machine at a small program of its own) */
void (*state_patch)(void);
static void (*loop_fn)(void);
static Fiber *old_fibers[16]; static int n_old;
static void restart_main(void) {
    for (int i = 0; i < n_old; i++) fiber_free(old_fibers[i]);   /* the C stacks of the old run */
    n_old = 0;
    loop_fn();
    abort();
}

/* returns 0 on failure (bad file); on success it does not return: execution continues
   in loop (the front end's frame loop) on a new C stack */
int state_load(const char *path, void (*loop)(void)) {
    FILE *f = fopen(path, "rb"); if (!f) return 0;
    Header h;
    if (fread(&h, sizeof h, 1, f) != 1 || memcmp(h.magic, MAGIC, 8) || !version_ok(h.version) || !romsum_ok(h.romsum)) { fclose(f); return 0; }
    legacy_dsp4 = h.version == SAVE_VERSION_OLD_DSP4;
    if (!state_layout_ok(&h, NULL)) { legacy_dsp4 = 0; fclose(f); return 0; }
    u8 *pl = malloc(h.size);
    if (!pl) { legacy_dsp4 = 0; fclose(f); return 0; }
    if (fread(pl, 1, h.size, f) != h.size || !state_layout_ok(&h, pl)) { legacy_dsp4 = 0; fclose(f); free(pl); return 0; }
    u8 x[EXTRA_MAX]; char xm[8]; u32 xn = 0;
    if (fseek(f, (long)h.thumb_w * h.thumb_h * 4, SEEK_CUR) || fread(xm, 8, 1, f) != 1 || memcmp(xm, EXTRA_MAGIC, 8)
        || fread(&xn, 4, 1, f) != 1 || xn > EXTRA_MAX || fread(x, 1, xn, f) != xn) xn = 0;
    fclose(f);
    if (state_extra_load) state_extra_load(x, (int)xn);
    buf = pl; bsize = h.size; bpos = 0;
    writing = 0; all_regions(); free(buf); buf = NULL;
    if (legacy_dsp4) { legacy_dsp4 = 0; dsp4_reset_legacy(); }   /* version 1: the chip starts from reset */
    if (state_patch) { void (*f)(void) = state_patch; state_patch = NULL; f(); }   /* the caller alters the restored machine */
    resume(loop); return 0;
}
/* the machine has just been restored: run it. Does not return. */
static void resume(void (*loop)(void)) {
    /* "this frame was drawn wide" is a frame number outside the state: going back in time it must not lie ahead */
    extern u64 dsp4_wide_frame, dsp4_split_frame;
    if (dsp4_wide_frame != ~0ull && dsp4_wide_frame > S.frame) dsp4_wide_frame = S.frame;
    if (dsp4_split_frame != ~0ull && dsp4_split_frame > S.frame) dsp4_split_frame = ~0ull;
    sdsp_discard();
    hooks_reset_runtime();
    rd_threads_reset();
    /* abandon every C stack of the old run and continue on a new one */
    extern int fiber_collect(Fiber **out, int max);
    n_old = fiber_collect(old_fibers, 16);
    loop_fn = loop;
    Fiber *nf = fiber_new(restart_main, 1 << 20);
    fiber_switch(fiber_self(), nf);
    abort();                     /* never resumed */
}
