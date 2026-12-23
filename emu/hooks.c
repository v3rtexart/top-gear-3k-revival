/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Hooks: replace original 65816 routines with translated C, and verify them.
 *
 * HOOKS=off     original code only (default)
 * HOOKS=on      translated C runs for real
 * HOOKS=verify  every call runs the original AND the C version from the same
 *               machine state; results are compared; the original's result is
 *               kept so emulation stays on the exact original timeline.
 * HOOK_ONLY=name1,name2  restrict to some hooks
 * VERIFY_MAX=n  stop printing after n mismatches per hook (default 5)
 */
#include "snes.h"
#include "../port/port.h"
#include <stddef.h>
#include <setjmp.h>
static jmp_buf sbx_jmp;
u32 orig_path[1 << 20]; int orig_path_n, orig_path_on;   /* RD_PATHCHECK: instructions of the original run (filled by the dev runner) */
void rd_sandbox_timeout(void) { longjmp(sbx_jmp, 1); }

extern void machine_step(void);
extern int (*hook_check)(void);
extern u64 nmi_count, irq_count;
extern void bus_state_regions(void (*)(void *, size_t));
extern void apu_state_regions(void (*)(void *, size_t));
extern void dsp4_state_regions(void (*)(void *, size_t));
extern u8 cpu_last_op;
extern int bus_free;
extern void machine_advance_to(u64, u64);

/* ---------------- machine snapshots ---------------- */
typedef struct { void *p; size_t n; int compare; const char *name; } Region;
static Region regions[64]; static int nregions; static size_t total_size;
static int reg_compare = 1; static const char *reg_name = "";
static void add_region(void *p, size_t n) {
    if (nregions >= (int)(sizeof regions / sizeof regions[0])) { fprintf(stderr, "[hooks] too many snapshot regions\n"); exit(1); }
    regions[nregions++] = (Region){p, n, reg_compare, reg_name}; total_size += n;
}

static void save_state(u8 *buf) { for (int i = 0; i < nregions; i++) { memcpy(buf, regions[i].p, regions[i].n); buf += regions[i].n; } }
static void load_state(const u8 *buf) { for (int i = 0; i < nregions; i++) { memcpy(regions[i].p, buf, regions[i].n); buf += regions[i].n; } }

/* ---------------- hook table ---------------- */
typedef struct {
    u32 pc; void (*fn)(void); int is_long; const char *name; u8 pmask;
    u64 calls, verified, mismatches, skipped;
    u64 cyc_sum, cyc_n; u32 cyc_avg;      /* original's cost, measured in verify mode */
    int is_gen;                           /* generated: cycle-exact, performs its own return */
    int is_handler;                       /* interrupt handler: entered by interrupt or RAM JML trampoline */
    int is_rd;                            /* readable translation (port/src): performs its own return, approximate timing */
    u8 rmask;                             /* rd: registers callers use after return (1 AL, 2 AH, 4 X, 8 Y) */
    u64 cyc_mismatch;
} Hook;
static Hook hooks[2048]; static int nhooks;
static u8 hookbits[1 << 21];          /* one bit per 24-bit address */
static int mode;                      /* 0 off, 1 on, 2 verify */
static int sandbox, in_original;
static int verify_max = 5;

void hook_register(u32 pc, void (*fn)(void), int is_long, const char *name, u8 pmask) {
    const char *only = getenv("HOOK_ONLY");
    if (only) {
        char buf[512]; snprintf(buf, sizeof buf, "%s", only);
        int ok = 0;
        for (char *t = strtok(buf, ","); t; t = strtok(NULL, ",")) if (strstr(name, t)) ok = 1;
        if (!ok) return;
    }
    if (nhooks >= (int)(sizeof hooks / sizeof hooks[0])) { fprintf(stderr, "[hooks] hook table full, %s not registered\n", name); return; }
    Hook *h = &hooks[nhooks++];
    memset(h, 0, sizeof *h);
    h->pc = pc; h->fn = fn; h->is_long = is_long; h->name = name; h->pmask = pmask;
    hookbits[pc >> 3] |= 1 << (pc & 7);
}

int hooks_in_sandbox(void) { return sandbox; }


static Hook *find(u32 pc) {
    if (!(hookbits[pc >> 3] & (1 << (pc & 7)))) return NULL;
    for (int i = 0; i < nhooks; i++) if (hooks[i].pc == pc) return &hooks[i];
    return NULL;
}

void hook_register_gen(u32 pc, void (*fn)(void), const char *name, int handler) {
    if (find(pc)) return;                 /* hand translation takes priority */
    const char *g = getenv("GEN");
    if (g && !strcmp(g, "0")) return;
    hook_register(pc, fn, 0, name, PMASK_ALL);
    if (find(pc)) { find(pc)->is_gen = 1; find(pc)->is_handler = handler; }
}

void hook_register_rd(u32 pc, void (*fn)(void), const char *name, u8 pmask, u8 rmask, int returns) {
    if (find(pc)) return;                 /* hand translation takes priority */
    if (mode == 2 && !returns) return;    /* never returns (main loop): cannot be compared call by call */
    hook_register(pc, fn, 0, name, pmask);
    if (find(pc)) { find(pc)->is_rd = 1; find(pc)->rmask = rmask; }
}

static u8 pull8(void) { C.s++; return bus_read(C.s); }
static void emulate_return(int is_long) {
    u16 lo = pull8(); u16 hi = pull8();
    C.pc = (u16)((lo | (hi << 8)) + 1);
    if (is_long) C.pb = pull8();
}

/* return address/stack level the routine will come back to */
static void return_point(int is_long, u32 *ret, u16 *s_after) {
    int saved = bus_free; bus_free = 1;     /* inspection only: no emulated time */
    u16 s = C.s;
    u16 w = bus_read((u16)(s + 1)); w |= bus_read((u16)(s + 2)) << 8;   /* sequenced (open-bus latch) */
    u8 bank = is_long ? bus_read((u16)(s + 3)) : C.pb;
    *ret = (bank << 16) | (u16)(w + 1);
    *s_after = s + (is_long ? 3 : 2);
    bus_free = saved;
}

static void run_c(Hook *h) {
    if (h->is_gen || h->is_rd) { h->fn(); return; }
    h->fn();
    emulate_return(h->is_long);
    cpu_last_op = h->is_long ? 0x6B : 0x60;
}

/* HDMA's per-line progress (table pointer, line counter, indirect address) depends on
   exactly when code ran relative to the beam; translated code with approximate timing
   legitimately differs there, so those bytes are not compared for readable routines. */
static int hdma_progress_byte(const u8 *p) {
    for (int i = 0; i < 8; i++) {
        const DmaCh *d = &S.dma[i];
        const u8 *b = (const u8 *)d;
        if (p < b || p >= b + sizeof *d) continue;
        size_t o = p - b;
        if (o >= offsetof(DmaCh, haddr) && o < offsetof(DmaCh, haddr) + 2) return 1;
        if (o >= offsetof(DmaCh, line) && o < offsetof(DmaCh, line) + 1) return 1;
        if (o >= offsetof(DmaCh, size) && o < offsetof(DmaCh, size) + 2) return 1;
        if (o >= offsetof(DmaCh, hdma_done)) return 1;
    }
    return 0;
}

/* Hardware state that depends on exact beam timing rather than on what the code did:
   IRQ/NMI flags, and registers that HDMA rewrites every line. Translated code with
   approximate timing legitimately differs there. */
static int timing_byte_rd(const Region *r, size_t k) {
    const u8 *p = (const u8 *)r->p + k;
    if (hdma_progress_byte(p)) return 1;
    if (p >= (const u8 *)S.joy_input && p < (const u8 *)(S.joy_input + 4)) return 1;   /* harness input injection */
    if (p == &S.timeup || p == &S.rdnmi || (p >= (const u8 *)&S.irq_line && p < (const u8 *)(&S.irq_line + 1))) return 1;
    if (S.hdmaen) {
        if (!strcmp(r->name, "bgofs") || !strcmp(r->name, "m7")) return 1;
        if (r->p == (void *)S.ppureg) {
            static const u8 nregs[8] = {1, 2, 1, 2, 4, 4, 1, 2};
            for (int i = 0; i < 8; i++) if (S.hdmaen & (1 << i)) {
                int d = S.dma[i].dest, n = nregs[S.dma[i].ctrl & 7];
                if ((int)k >= d && (int)k < d + n) return 1;
                if (k >= 0xF0 && k <= 0xF2 && 0x32 >= d && 0x32 < d + n) return 1;   /* fixed colour components behind COLDATA */
            }
        }
    }
    return 0;
}

/* compare live state against a saved snapshot */
static Cpu orig_cpu;
static int compare_with(const u8 *buf, Hook *h, u64 callno) {
    int diffs = 0;
    const u8 *b = buf;
    for (int i = 0; i < nregions; i++) {
        const Region *r = &regions[i];
        if (r->compare) {
            const u8 *live = r->p;
            for (size_t k = 0; k < r->n; k++) {
                if (b[k] == live[k]) continue;
                /* ignore the stack page in WRAM */
                if (r->p == (void *)S.wram && k >= 0x1F00 && k < 0x2000) continue;
                /* and dead bytes just below the stack pointer (the second thread's stack lives lower in WRAM) */
                if (r->p == (void *)S.wram && k <= orig_cpu.s && k + 0x100 > orig_cpu.s) continue;
                if (h->is_rd && timing_byte_rd(r, k)) continue;
                if (diffs < 12 && (int)h->mismatches < verify_max)
                    fprintf(stderr, "    %s+%05zX: orig %02X  c %02X\n", r->name, k, b[k], live[k]);
                diffs++;
            }
        }
        b += r->n;
    }
    /* CPU registers */
    const Cpu *o = &orig_cpu;
    #define CHK(f, w) if (o->f != C.f) { if ((int)h->mismatches < verify_max) fprintf(stderr, "    cpu." #f ": orig %0" #w "X  c %0" #w "X\n", (unsigned)o->f, (unsigned)C.f); diffs++; }
    if (h->is_rd) {
        u16 am = ((h->rmask & 1) ? 0x00FF : 0) | ((h->rmask & 2) ? 0xFF00 : 0);
        if ((o->a & am) != (C.a & am)) { if ((int)h->mismatches < verify_max) fprintf(stderr, "    cpu.a: orig %04X  c %04X (mask %04X)\n", o->a, C.a, am); diffs++; }
        if ((h->rmask & 4) && o->x != C.x) { if ((int)h->mismatches < verify_max) fprintf(stderr, "    cpu.x: orig %04X  c %04X\n", o->x, C.x); diffs++; }
        if ((h->rmask & 8) && o->y != C.y) { if ((int)h->mismatches < verify_max) fprintf(stderr, "    cpu.y: orig %04X  c %04X\n", o->y, C.y); diffs++; }
    } else { CHK(a, 4) CHK(x, 4) CHK(y, 4) }
    CHK(s, 4) CHK(d, 4) CHK(pc, 4) CHK(db, 2) CHK(pb, 2) CHK(e, 1)
    if ((o->p & h->pmask) != (C.p & h->pmask)) { if ((int)h->mismatches < verify_max) fprintf(stderr, "    cpu.p: orig %02X  c %02X (mask %02X)\n", o->p, C.p, h->pmask); diffs++; }
    (void)callno;
    return diffs;
}

static u8 *buf0, *buf1;

static Cpu entry_cpu;
static u64 orig_last_start;
static Hook *verify_stack[64]; static int verify_depth;
static u8 *bufs0[16], *bufs1[16];
static u32 skip_once_pc = 0xFFFFFFFF;
static void verify_call(Hook *h) {
    u32 ret; u16 s_after;
    int depth = verify_depth;
    verify_stack[verify_depth++ & 63] = h;
    if (!bufs0[depth]) { bufs0[depth] = malloc(total_size); bufs1[depth] = malloc(total_size); }
    u8 *buf0 = bufs0[depth], *buf1 = bufs1[depth];
    Cpu entry_cpu = C;
    return_point(h->is_long, &ret, &s_after);
    u64 n0 = nmi_count, i0 = irq_count;
    { static int dbg = -1; if (dbg < 0) dbg = getenv("HOOK_DEBUG") ? 40 : 0;
      if (dbg > 0) { dbg--; fprintf(stderr, "[dbg] enter %s depth %d S=%04X s_after=%04X ret=%06X frame %llu\n", h->name, depth, C.s, s_after, ret, (unsigned long long)S.frame); } }
    save_state(buf0);
    /* 1. original (calls to other translated routines inside it are verified too, nested) */
    in_original++;
    u64 guard = 0;
    u64 last_start = C.cycles;
    int abandoned = 0;
    extern u32 orig_path[]; extern int orig_path_n, orig_path_on;
    static int pathchk = -1; if (pathchk < 0) pathchk = getenv("RD_PATHCHECK") != NULL;
    if (pathchk && h->is_rd && depth == 0) { orig_path_n = 0; orig_path_on = 1; }
    skip_once_pc = (C.pb << 16) | C.pc;           /* the original's first instruction must not re-enter this hook */
    for (;;) {
        last_start = C.cycles;
        machine_step();
        skip_once_pc = 0xFFFFFFFF;
        if (((C.pb << 16) | C.pc) == ret && C.s == s_after) break;
        if (C.s > s_after && !C.e) { abandoned = 1; break; }    /* stack reset: the routine never returns */
        if (++guard > 200000000ULL) { fprintf(stderr, "[verify] %s: original did not return\n", h->name); exit(1); }
    }
    in_original--;
    if (pathchk && depth == 0) orig_path_on = 0;
    if (abandoned) { h->calls++; h->skipped++; verify_depth--; return; }
    if (nmi_count == n0 && irq_count == i0) { h->cyc_sum += C.cycles - entry_cpu.cycles; h->cyc_n++; }
    int interrupted = (nmi_count != n0) || (irq_count != i0);
    orig_last_start = last_start;
    orig_cpu = C;
    if (getenv("VERIFY_NOSANDBOX")) { h->calls++; verify_depth--; return; }
    save_state(buf1);
    /* 2. C version in a sandbox from the same starting state */
    load_state(buf0);
    sandbox = 1;
    if (h->is_gen) {
        run_c(h);                                   /* cycle-exact: no catch-up, interrupts happen identically */
        interrupted = 0;
        if (C.cycles != orig_cpu.cycles) h->cyc_mismatch++;
    } else if (h->is_rd && interrupted) {
        /* an interrupt ran inside the original: not comparable, do not run the C version */
    } else if (h->is_rd) {
        extern int rd_sandbox; extern u64 rd_sandbox_limit;
        rd_sandbox = 1; rd_sandbox_limit = orig_cpu.cycles; bus_free = 0;
        u64 c0 = C.cycles;
        extern u32 rd_path[]; extern int rd_path_n, rd_path_on;
        if (pathchk && depth == 0) { rd_path_n = 0; rd_path_on = 1; }
        if (setjmp(sbx_jmp) == 0) run_c(h);         /* block estimates advance time; no interrupts */
        else fprintf(stderr, "[verify] %s: C version still running 1 s after the original returned (frame %llu)\n", h->name, (unsigned long long)S.frame);
        { static FILE *cf; static int ci = -1; if (ci < 0) { ci = getenv("RD_CYCLOG") != NULL; if (ci) cf = fopen(getenv("RD_CYCLOG"), "w"); }
          if (cf) fprintf(cf, "%s %llu %llu\n", h->name, (unsigned long long)(orig_cpu.cycles - entry_cpu.cycles), (unsigned long long)(C.cycles - c0)); }
        rd_path_on = 0;
        rd_sandbox = 0; bus_free = 0;
        machine_advance_to(orig_last_start, orig_cpu.cycles);
    } else {
        bus_free = 1;
        run_c(h);
        bus_free = 0;
        if (!interrupted) machine_advance_to(orig_last_start, orig_cpu.cycles);   /* replay hardware time (HDMA, scanlines, APU) */
    }
    sandbox = 0;
    h->calls++;
    if (interrupted) h->skipped++;
    else {
        if (h->mismatches < (u64)verify_max) {
            /* print header lazily: compare quietly first */
            int save = verify_max; verify_max = 0;
            int nd = compare_with(buf1, h, h->calls);
            verify_max = save;
            if (nd) {
                fprintf(stderr, "[verify] %s call #%llu frame %llu: %d differences (entry A=%04X X=%04X Y=%04X D=%04X DB=%02X P=%02X)\n", h->name, (unsigned long long)h->calls, (unsigned long long)S.frame, nd,
                        entry_cpu.a, entry_cpu.x, entry_cpu.y, entry_cpu.d, entry_cpu.db, entry_cpu.p);
                compare_with(buf1, h, h->calls);
                h->mismatches++;
                if (pathchk && depth == 0 && h->is_rd) {
                    extern u32 rd_path[], orig_path[]; extern int rd_path_n, orig_path_n;
                    int j = 0;
                    for (int i = 0; i < rd_path_n; i++) {
                        while (j < orig_path_n && orig_path[j] != rd_path[i]) j++;
                        if (j >= orig_path_n) {
                            fprintf(stderr, "    path: C reached block %06X (#%d) which the original never executed after that point; previous C blocks:", rd_path[i], i);
                            for (int k = i - 6 < 0 ? 0 : i - 6; k < i; k++) fprintf(stderr, " %06X", rd_path[k]);
                            fprintf(stderr, "\n");
                            break;
                        }
                        j++;
                    }
                }
            } else h->verified++;
        } else {
            if (compare_with(buf1, h, h->calls)) h->mismatches++; else h->verified++;
        }
    }
    /* 3. continue from the original's result (or, with VERIFY_KEEP_C, from the C version's,
          so the run follows the path the translated code takes) */
    { static int keep = -1; if (keep < 0) keep = getenv("VERIFY_KEEP_C") != NULL;
      if (keep && h->is_rd && !interrupted) { verify_depth--; return; }
      if (keep && h->is_rd && interrupted) { load_state(buf1); C = orig_cpu; verify_depth--; return; } }
    load_state(buf1);
    C = orig_cpu;
    verify_depth--;
}

static int check(void) {
    static int flat = -1; if (flat < 0) flat = getenv("VERIFY_FLAT") != NULL;
    if (in_original && (mode != 2 || verify_depth >= 15 || flat)) return 0;
    u32 pc = (C.pb << 16) | C.pc;
    if (!(hookbits[pc >> 3] & (1 << (pc & 7)))) return 0;
    if (pc == skip_once_pc) return 0;
    { static int dbg = -1; if (dbg < 0) dbg = getenv("HOOK_DEBUG") ? 20 : 0;
      if (dbg > 0 && pc == 0x8AA25D) { dbg--; fprintf(stderr, "[dbg] hit %06X last_op %02X in_orig %d depth %d sandbox %d\n", pc, cpu_last_op, in_original, verify_depth, sandbox); } }
    Hook *h = find(pc);
    if (!h) return 0;
    int by_call = cpu_last_op == 0x20 || cpu_last_op == 0x22 || cpu_last_op == 0xFC;
    int by_irq = h->is_handler && (cpu_last_op == 0x00 || cpu_last_op == 0x5C);
    int by_reset = pc == 0x008002 && h->is_rd;     /* power-on: the boot code (it never returns) */
    if (!by_call && !by_irq && !by_reset) return 0;
    if (h->is_rd || h->is_gen) h->is_long = cpu_last_op == 0x22;   /* translated code returns however it was called */
    if (mode == 1 || sandbox) {
        h->calls++;
        if (h->is_gen || h->is_rd) {
            static int hl = -1; if (hl < 0) hl = getenv("HOOK_LINE") != NULL;
            int l0 = S.line; u64 f0 = S.frame;
            h->fn();
            if (hl && S.frame > 4000 && S.frame < 4010) fprintf(stderr, "[line] %s frame %llu line %d -> frame %llu line %d\n", h->name, (unsigned long long)f0, l0, (unsigned long long)S.frame, S.line);
            cpu_last_op = 0xEA;
            return 1;
        }
        if (mode == 1 && !sandbox) {
            /* run C with no per-access cost, then charge the original's measured cost */
            bus_free = 1; run_c(h); bus_free = 0;
            C.cycles += h->cyc_avg;
        } else run_c(h);
        return 1;
    }
    { static long lim = -2; if (lim == -2) lim = getenv("VERIFY_PER_HOOK") ? atol(getenv("VERIFY_PER_HOOK")) : -1;
      if (lim >= 0 && (long)(h->verified + h->mismatches) >= lim) { h->calls++; return 0; } }   /* enough samples: run the original */
    verify_call(h);
    return 1;
}

/* C -> 65816 call of an untranslated routine (or a hooked one) */
void cpu_call(u32 addr, int is_long) {
    int saved_free = bus_free; bus_free = 0;
    u16 s_before = C.s;
    u32 ret_pc = 0xFFFF;               /* sentinel: never executed */
    if (is_long) {
        bus_write(C.s--, 0x00); bus_write(C.s--, 0xFF); bus_write(C.s--, 0xFE);   /* returns to 00:FFFF */
        /* note: written high byte first, like JSL */
    } else {
        bus_write(C.s--, 0xFF); bus_write(C.s--, 0xFE);
    }
    u8 ret_bank = is_long ? 0x00 : (addr >> 16);
    C.pb = addr >> 16; C.pc = addr & 0xFFFF;
    cpu_last_op = is_long ? 0x22 : 0x20;
    for (;;) {
        if (C.pc == ret_pc && C.pb == ret_bank && C.s == s_before) break;
        machine_step();
    }
    bus_free = saved_free;
}

void hooks_report(void) {
    if (!mode) return;
    fprintf(stderr, "[hooks] verify depth at exit %d, in_original %d\n", verify_depth, in_original);
    if (verify_depth > 0) fprintf(stderr, "[verify] still inside original %s (never returned during the run)\n", verify_stack[(verify_depth - 1) & 63]->name);
    { u64 calls = 0, ver = 0, mis = 0, cm = 0; int ng = 0, nused = 0;
      for (int i = 0; i < nhooks; i++) if (hooks[i].is_gen) { ng++; if (hooks[i].calls) nused++; calls += hooks[i].calls; ver += hooks[i].verified; mis += hooks[i].mismatches; cm += hooks[i].cyc_mismatch; }
      if (ng) fprintf(stderr, "[gen] %d generated routines (%d called): calls %llu verified %llu mismatched %llu cycle-mismatch %llu\n", ng, nused,
                      (unsigned long long)calls, (unsigned long long)ver, (unsigned long long)mis, (unsigned long long)cm); }
    if (mode == 2) {
        FILE *f = fopen(getenv("HOOK_CYCLES") ? getenv("HOOK_CYCLES") : "hook_cycles.txt", "w");
        if (f) { for (int i = 0; i < nhooks; i++) if (hooks[i].cyc_n) fprintf(f, "%s %llu\n", hooks[i].name, (unsigned long long)(hooks[i].cyc_sum / hooks[i].cyc_n)); fclose(f); }
    }
    { u64 calls = 0, ver = 0, mis = 0, sk = 0; int nr = 0, nused = 0, nbad = 0;
      for (int i = 0; i < nhooks; i++) if (hooks[i].is_rd) { nr++; if (hooks[i].calls) nused++; if (hooks[i].mismatches) nbad++;
          calls += hooks[i].calls; ver += hooks[i].verified; mis += hooks[i].mismatches; sk += hooks[i].skipped; }
      if (nr) fprintf(stderr, "[rd] %d readable routines (%d called, %d with mismatches): calls %llu verified %llu mismatched %llu skipped(interrupt) %llu\n",
                      nr, nused, nbad, (unsigned long long)calls, (unsigned long long)ver, (unsigned long long)mis, (unsigned long long)sk); }
    for (int i = 0; i < nhooks; i++) {
        Hook *h = &hooks[i];
        if (!h->calls) continue;
        if (!getenv("REPORT_ALL") && (h->is_gen || h->is_rd) && !h->mismatches && !h->cyc_mismatch) continue;
        if (mode == 2)
            fprintf(stderr, "[hooks] %-28s calls %-8llu verified %-8llu mismatched %-6llu skipped(interrupt) %llu%s\n", h->name,
                    (unsigned long long)h->calls, (unsigned long long)h->verified, (unsigned long long)h->mismatches, (unsigned long long)h->skipped,
                    h->cyc_mismatch ? " CYCLES DIFFER" : "");
        else
            fprintf(stderr, "[hooks] %-28s calls %llu\n", h->name, (unsigned long long)h->calls);
    }
}

void hooks_init(void) {
    const char *m = getenv("HOOKS");
    mode = !m ? 0 : !strcmp(m, "on") ? 1 : !strcmp(m, "verify") ? 2 : 0;
    if (getenv("VERIFY_MAX")) verify_max = atoi(getenv("VERIFY_MAX"));
    if (!mode) return;
    /* snapshot layout: compared regions first */
    reg_compare = 1;
    reg_name = "wram"; add_region(S.wram, sizeof S.wram);
    reg_name = "vram"; add_region(S.vram, sizeof S.vram);
    reg_name = "cgram"; add_region(S.cgram, sizeof S.cgram);
    reg_name = "oam"; add_region(S.oam, sizeof S.oam);
    reg_name = "ppu"; add_region(S.ppureg, sizeof S.ppureg);
    reg_name = "wmaddr"; add_region(&S.wmaddr, sizeof S.wmaddr);
    reg_name = "ppustate"; add_region(&S.vmaddr, offsetof(Snes, linereg) - offsetof(Snes, vmaddr));
    reg_name = "bgofs"; add_region(&S.bgofs_latch, offsetof(Snes, linebgofs) - offsetof(Snes, bgofs_latch));
    reg_name = "m7"; add_region(&S.m7latch, offsetof(Snes, linem7) - offsetof(Snes, m7latch));
    reg_name = "io"; add_region(&S.nmitimen, offsetof(Snes, line) - offsetof(Snes, nmitimen));
    { extern u8 *apu_cpu_ports(void); reg_name = "cpu_to_apu"; add_region(apu_cpu_ports(), 4); }
    reg_name = "dsp4"; dsp4_state_regions(add_region);
    /* timing-dependent state: restored but not compared */
    reg_compare = 0; reg_name = "timing";
    add_region(S.linereg, sizeof S.linereg); add_region(S.linebgofs, sizeof S.linebgofs);
    add_region(S.linem7, sizeof S.linem7); add_region(S.lineoam, sizeof S.lineoam); add_region(S.linecgram, sizeof S.linecgram);
    add_region(&S.line, offsetof(Snes, apu_in) - offsetof(Snes, line));
    add_region(S.apu_in, sizeof S.apu_in); add_region(S.apu_out, sizeof S.apu_out);
    add_region(&cpu_last_op, sizeof cpu_last_op);
    add_region(&C, sizeof C);
    bus_state_regions(add_region);
    apu_state_regions(add_region);
    buf0 = malloc(total_size); buf1 = malloc(total_size);
    { const char *hd = getenv("HAND"); if (!hd || strcmp(hd, "0")) port_register(); }
    { extern int rd_enabled; extern void rd_register_all(void); const char *r = getenv("RD"); if (r && strcmp(r, "0")) { rd_enabled = 1; rd_register_all();
        extern int rd_fiber_mode; if (mode == 1 && !getenv("RD_NOFIBER")) rd_fiber_mode = 1; } }
    { extern int gen_enabled; extern void gen_register_all(void); const char *g = getenv("GEN"); if (!g || strcmp(g, "0")) { gen_enabled = 1; gen_register_all(); } }
    if (mode == 1) {
        FILE *f = fopen(getenv("HOOK_CYCLES") ? getenv("HOOK_CYCLES") : "hook_cycles.txt", "r");
        char nm[128]; unsigned long long cy;
        if (f) { while (fscanf(f, "%127s %llu", nm, &cy) == 2) for (int i = 0; i < nhooks; i++) if (!strcmp(hooks[i].name, nm)) hooks[i].cyc_avg = (u32)cy; fclose(f); }
    }
    hook_check = check;
    fprintf(stderr, "[hooks] mode=%s, %d hooks, snapshot %zu bytes\n", mode == 1 ? "on" : "verify", nhooks, total_size);
    atexit(hooks_report);
}

/* after loading a save state: the translated code that was running is gone */
void hooks_reset_runtime(void) {
    extern int bus_free, rd_sandbox;
    sandbox = 0; in_original = 0; verify_depth = 0; skip_once_pc = 0xFFFFFFFF;
    bus_free = 0; rd_sandbox = 0;
}


/* The main game thread's call chain, outermost first, read off the emulated stack: every value
   that is the return address of a JSL / JSR in ROM (targets[i] = routine called, or 0 for an
   indirect JSR; sites[i] = caller pc). Used to tell which screen routine the game is in: the
   screens are nested blocking routines, so the chain names the screen exactly, with no transient
   states. */
static int stack_scan(int top, int sp, u32 *targets, u32 *sites, int max);
int callstack_scan(u32 *targets, u32 *sites, int max) {
    int sp = C.s;
    if (sp < 0x1D8D || sp > 0x1FFF) sp = S.wram[0x178] | (S.wram[0x179] << 8);     /* thread 2 or elsewhere: thread 1's saved SP */
    if (sp < 0x1D8D || sp > 0x1FFF) return 0;
    return stack_scan(0x1FFF, sp, targets, sites, max);
}
/* the second player's thread on the screens that serve both at once (results, workshop): its stack starts at $1D9B */
int callstack_scan2(u32 *targets, u32 *sites, int max) {
    int sp = C.s;
    if (sp >= 0x1D8D) sp = S.wram[0x278] | (S.wram[0x279] << 8);
    if (sp < 0x1C00 || sp > 0x1D9B) return 0;
    return stack_scan(0x1D9B, sp, targets, sites, max);
}
static int stack_scan(int top, int sp, u32 *targets, u32 *sites, int max) {
    int n = 0; u32 bank = 0x80;
    for (int a = top; a > sp && n < max; ) {
        if (a - 2 > sp) {                                                            /* JSL frame: bank, hi, lo */
            u32 ret = (S.wram[a - 2] | (S.wram[a - 1] << 8) | (S.wram[a] << 16)) + 1, b = ret >> 16;
            u32 site = ret - 4, off = ((b & 0x7F) << 15) | (site & 0x7FFF);
            if (b >= 0x80 && b <= 0x8A && (site & 0xFFFF) >= 0x8000 && off + 4 <= S.romsize && S.rom[off] == 0x22) {
                u32 t = S.rom[off + 1] | (S.rom[off + 2] << 8) | (S.rom[off + 3] << 16);
                if ((t >> 16) >= 0x80 && (t >> 16) <= 0x8A && (t & 0xFFFF) >= 0x8000) { targets[n] = t; sites[n] = site; n++; bank = t >> 16; a -= 3; continue; }
            }
        }
        if (a - 1 > sp) {                                                            /* JSR frame: hi, lo (same bank) */
            u32 ret = ((S.wram[a - 1] | (S.wram[a] << 8)) + 1) & 0xFFFF, site = ret - 3, off = ((bank & 0x7F) << 15) | (site & 0x7FFF);
            if (site >= 0x8000 && ret >= 0x8003 && off + 3 <= S.romsize && (S.rom[off] == 0x20 || S.rom[off] == 0xFC)) {
                u32 t = S.rom[off] == 0x20 ? (bank << 16) | S.rom[off + 1] | (S.rom[off + 2] << 8) : 0;
                if (!t || (t & 0xFFFF) >= 0x8000) { targets[n] = t; sites[n] = (bank << 16) | site; n++; a -= 2; continue; }
            }
        }
        a--;
    }
    return n;
}


/* Test driver: in a 1-player race, hold accelerate and steer back to the middle of the road
   (player lateral position $0202, 0 = centre). Returns the pad bits to add, 0 outside races. */
u16 autopilot_pad(void) {
    u32 nmi = S.wram[1] | (S.wram[2] << 8) | (S.wram[3] << 16);
    if (nmi != 0x858377 && nmi != 0x858AF2) return 0;
    s16 x = (s16)(S.wram[0x202] | (S.wram[0x203] << 8));
    return 0x0040 | (x > 10 ? 0x0200 : x < -10 ? 0x0100 : 0);
}


/* Test bot: plays through the menus of a 1-player championship (BOT=1 in the runners): leaves the
   driver setup and the workshop by their last row, confirms everything else. Returns pad bits. */
u16 menubot_pad(u64 frame) {
    u32 tg[48], st[48]; int n = callstack_scan(tg, st, 48);
    int garage = 0, incat = 0, setup = 0, sub = 0, race = 0, brief = 0;
    for (int i = 0; i < n; i++) {
        if (tg[i] == 0x808BC5) garage = 1; if (tg[i] == 0x808EB4) incat = 1;
        if (tg[i] == 0x80BEC6) setup = 1; if (tg[i] == 0x80C4F9) sub = 1; if (tg[i] == 0x80D823) brief = 1;
        if (tg[i] == 0x828342) race = 1;
    }
    if (race) return 0;
    int ph = (int)(frame % 40);
    if (ph >= 6) return 0;
    if (garage) { if (incat) return 0x0200; return S.wram[0x148] < S.wram[0x1F0] ? 0x0400 : 0x8000; }
    if (setup && !brief) { if (sub) return 0x8000; return S.wram[0x148] < 3 ? 0x0400 : 0x8000; }
    return 0x8000;
}
