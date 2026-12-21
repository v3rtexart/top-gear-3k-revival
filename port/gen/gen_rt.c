/* Dispatch between generated routines and the interpreter. */
#include "gen_rt.h"

typedef struct { u32 addr; void (*fn)(void); } Ent;
static Ent tab[4096];
int gen_enabled, rd_enabled;
extern void (*rd_lookup(u32 a))(void);
extern void hook_register_gen(u32 pc, void (*fn)(void), const char *name, int handler);

static unsigned slot(u32 a) { return (a * 2654435761u) >> 20; }
static void reg(u32 addr, void (*fn)(void), int handler);
void gen_register(u32 addr, void (*fn)(void)) { reg(addr, fn, 0); }
void gen_register_handler(u32 addr, void (*fn)(void)) { reg(addr, fn, 1); }
static void reg(u32 addr, void (*fn)(void), int handler) {
    static int nreg;
    if (nreg >= 4000) { fprintf(stderr, "[gen] routine table full, %06X not registered\n", addr); return; }   /* keeps the probe loops below terminating */
    nreg++;
    unsigned i = slot(addr);
    while (tab[i].fn && tab[i].addr != addr) i = (i + 1) & 4095;
    tab[i].addr = addr; tab[i].fn = fn;
    static char names[4096][16]; static int n;
    snprintf(names[n], 16, "G_%06X", addr);
    hook_register_gen(addr, fn, names[n++], handler);
}
static void (*lookup(u32 a))(void) {
    unsigned i = slot(a);
    while (tab[i].fn) { if (tab[i].addr == a) return tab[i].fn; i = (i + 1) & 4095; }
    return NULL;
}
/* call target (return address already pushed); returns when the callee has returned */
void (*gen_lookup_exact(u32 a))(void) { return gen_enabled ? lookup(a) : NULL; }
void gen_call(u32 target, u16 s_before) {
    /* exact generated code (interrupt handlers and everything they call) stays exact:
       raster effects depend on its cycle timing */
    void (*fn)(void) = gen_enabled ? lookup(target) : NULL;
    if (!fn && rd_enabled) fn = rd_lookup(target);
    if (fn) fn();
    else gen_run_until_s(s_before);
}
