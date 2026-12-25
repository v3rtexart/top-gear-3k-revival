/* Runtime for the readable translations: timing, interrupts, calls into code
   that has no readable translation, and fallbacks to the exact versions. */
#include "rd.h"

extern int bus_free;
extern u8 cpu_last_op;
extern void machine_step(void);
extern void (*gen_lookup_exact(u32 a))(void);

extern int rd_sandbox;
extern void rd_events(void), rd_interrupts_at(u32 pc), rd_wai(void);
static void rd_log(const char *why, u32 a, u32 b);
u16 (*rd_rival_top)(int, u16), (*rd_rival_acc)(int, u16); void (*rd_rival_bump)(int, int);      /* the computer's cars */
void (*rd_crash)(void); u16 (*rd_car_hit)(u16); void (*rd_car_tune)(void); u16 (*rd_car_gear)(u16); u16 rd_energy_use = 0x3000, rd_offroad_drag = 0x80;      /* the player's car (frontend/cartune.c) */
u32 rd_cur_pc;                 /* address of the current block (for interruptible block moves) */

/* Charge n master cycles. Time advances in small steps so every scanline's
   timer-IRQ check happens close to its real time. */
void cyc(int n) {
    if (bus_free && !rd_sandbox) return;
    while (n > 0) {
        int d = n > 64 ? 64 : n;
        C.cycles += d; n -= d;
        rd_events();
    }
}

u32 rd_path[1 << 16]; int rd_path_n, rd_path_on;
extern int state_pending; extern void state_safe_point(u32 pc);
void blk(u32 pc, int n) {
    rd_cur_pc = pc;
    if (state_pending) state_safe_point(pc);     /* block start: the CPU state is exact here */
    if (rd_path_on && rd_path_n < (1 << 16)) rd_path[rd_path_n++] = pc;
    if (bus_free && !rd_sandbox) return;
    /* Time for this block passes before its statements run, in small steps; an
       interrupt that becomes due is taken right then, here at the block's start,
       where the state is exact. Handlers thus start within ~32 cycles of their IRQ. */
    if (!bus_free) rd_interrupts_at(pc);
    while (n > 0) {
        int d = n > 32 ? 32 : n;
        C.cycles += d; n -= d;
        rd_events();
        if (!bus_free) rd_interrupts_at(pc);
    }
}

void wai(void) {
    if (bus_free || rd_sandbox) return;
    rd_wai();
}

/* run the interpreter (or exact generated code) until the routine whose frame
   starts at stack level s0 returns to its caller (RTS or RTL) */
/* An interrupt handler has no caller: it ends with RTI, possibly onto another thread's stack. While one runs,
   rd_handler_s is its entry stack level (run_handler in emu/bus.c), and its frame is over at that RTI. Without
   this, a handler that left the readable code never "returned": each picture's interrupt ran inside the one
   before, and some 2700 pictures later the program was out of stack (a VS race that runs late does this). */
int rd_handler_s = -1;
static void finish_frame(u16 s0, void (*exact)(void)) {
    int handler = rd_handler_s == (int)s0;
    u16 r2 = (u16)(S.wram[(u16)(s0 + 1)] | (S.wram[(u16)(s0 + 2)] << 8)) + 1;
    u8 b3 = S.wram[(u16)(s0 + 3)];
    int saved = bus_free; bus_free = 0;
    if (exact) exact();
    if (handler && exact && cpu_last_op == 0x40) { bus_free = saved; return; }
    cpu_last_op = 0xEA;            /* don't re-enter a translation at the current pc; later calls dispatch normally */
    for (;;) {
        if (C.s == (u16)(s0 + 2) && C.pc == r2) break;
        if (C.s == (u16)(s0 + 3) && C.pc == r2 && C.pb == b3) break;
        machine_step();
        if (handler && cpu_last_op == 0x40) break;
    }
    bus_free = saved;
}

void call16(u32 target, u16 ret) {
    rd_log("call16", target, ret);
    u16 s0 = C.s - 2;
    push16(ret);
    C.pc = target & 0xFFFF; C.pb = target >> 16;
    cpu_last_op = 0x20;
    extern void (*rd_lookup(u32 a))(void);
    void (*fn)(void) = rd_lookup(target);
    if (!fn) fn = gen_lookup_exact(target);
    finish_frame(s0, fn);
}
void call24(u32 target, u32 ret) {
    rd_log("call24", target, ret);
    u16 s0 = C.s - 3;
    push8(ret >> 16); push16(ret & 0xFFFF);
    C.pc = target & 0xFFFF; C.pb = target >> 16;
    cpu_last_op = 0x22;
    void (*fn)(void) = gen_lookup_exact(target);
    finish_frame(s0, fn);
}

/* RD_LOG=1: report why control leaves the readable code (first few of each kind/address) */
#include <stdio.h>
#include <stdlib.h>
static void rd_log(const char *why, u32 a, u32 b) {
    static int on = -1; if (on < 0) on = getenv("RD_LOG") != NULL; if (!on) return;
    static u32 seen[4096]; static int nseen; static unsigned cnt[4096];
    u32 key = (u32)(why[0] << 24) ^ a;
    for (int i = 0; i < nseen; i++) if (seen[i] == key) { if (++cnt[i] == 10 || cnt[i] == 1000 || cnt[i] == 100000) fprintf(stderr, "[rdlog] %s %06X (x%u)\n", why, a, cnt[i]); return; }
    if (nseen < 4096) { seen[nseen] = key; cnt[nseen++] = 1; }
    fprintf(stderr, "[rdlog] %s %06X  (%06X) frame %llu A=%04X X=%04X Y=%04X D=%04X DB=%02X P=%02X S=%04X\n", why, a, b, (unsigned long long)S.frame, C.a, C.x, C.y, C.d, C.db, C.p, C.s);
}

/* entry assumptions failed: run the exact (generated or interpreted) version */
void rd_fallback(u32 addr) {
    rd_log("fallback", addr, 0);
    C.pc = addr & 0xFFFF; C.pb = addr >> 16;
    finish_frame(C.s, gen_lookup_exact(addr));
}

/* unusual path: let the interpreter finish the routine from pc */
void rd_bail(u32 pc, u16 s_entry) {
    rd_log("bail", pc, 0);
    C.pc = pc & 0xFFFF; C.pb = pc >> 16;
    finish_frame(s_entry, NULL);
}

/* a callee returned somewhere unexpected: the interpreter continues from there */
void rd_resume(u16 s_entry) {
    /* the callee returned past this routine's own frame (the game drops return addresses to
       return two levels up): this routine is already gone, so return too and let the caller's
       return check settle it, one C level at a time - no interpretation needed */
    u16 above = (u16)(C.s - s_entry);
    if (above >= 2 && above < 0x80) { rd_log("unwind", (u32)C.pb << 16 | C.pc, 0); return; }
    rd_log("resume", (u32)C.pb << 16 | C.pc, 0);
    finish_frame(s_entry, NULL);
}

void rd_tailjump(u32 target) {
    rd_log("tailjump", target, 0);
    C.pc = target & 0xFFFF; C.pb = target >> 16;
    cpu_last_op = 0x4C;
    finish_frame(C.s, gen_lookup_exact(target));
}

static void blockmove(u8 dst, u8 src, int dir) {
    C.db = dst;
    do {
        if (!bus_free) C.cycles += 3 * 6 + 2 * 6 + 16;   /* the interpreter re-executes MVN/MVP per byte (fetch, internal, read+write) */
        wr8(((u32)dst << 16) | C.y, rd8(((u32)src << 16) | C.x));
        C.x += dir; C.y += dir;
        if (C.p & 0x10) { C.x &= 0xFF; C.y &= 0xFF; }
        C.a--;
        if (!bus_free && C.a != 0xFFFF) { rd_events(); rd_interrupts_at(rd_cur_pc); }   /* MVN is interruptible per byte */
    } while (C.a != 0xFFFF);
}
void mvn(u8 dst, u8 src) { blockmove(dst, src, 1); }
void mvp(u8 dst, u8 src) { blockmove(dst, src, -1); }

/* lookup table for readable routines */
typedef struct { u32 addr; void (*fn)(void); } Ent;
static Ent tab[4096];
static unsigned slot(u32 a) { return (a * 2654435761u) >> 20; }
extern void hook_register_rd(u32 pc, void (*fn)(void), const char *name, u8 pmask, u8 rmask, int returns);
void rd_register(u32 addr, void (*fn)(void), const char *name, u8 pmask, u8 rmask, int returns) {
    static int nreg;
    if (nreg >= 4000) { fprintf(stderr, "[rd] routine table full, %s not registered\n", name); return; }   /* keeps the probe loops terminating */
    nreg++;
    unsigned i = slot(addr);
    while (tab[i].fn && tab[i].addr != addr) i = (i + 1) & 4095;
    tab[i].addr = addr; tab[i].fn = fn;
    hook_register_rd(addr, fn, name, pmask, rmask, returns);
}
void (*rd_lookup(u32 a))(void) {
    unsigned i = slot(a);
    while (tab[i].fn) { if (tab[i].addr == a) return tab[i].fn; i = (i + 1) & 4095; }
    return NULL;
}

/* XCE: exchange carry and emulation flags (the boot code's switch to native mode) */
void rd_xce(void) {
    int c = C.p & 1;
    C.p = (C.p & ~1) | (C.e & 1); C.e = c;
    if (C.e) { C.p |= 0x30; C.x &= 0xFF; C.y &= 0xFF; C.s = 0x100 | (C.s & 0xFF); }
}
