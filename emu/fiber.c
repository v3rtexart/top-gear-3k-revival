/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Minimal fibers (cooperative C stacks), one per game thread.
   Top Gear 3000 runs two 65816 threads that an IRQ handler switches between by
   swapping the stack pointer. The readable C translation keeps each game thread's
   C call stack in its own fiber, so a thread switch in the game becomes a fiber
   switch here and both threads stay in C. */
#include "fiber.h"
#include <stdio.h>
#include <stdlib.h>

/* registry of live fibers, and which one is running */
static Fiber *all[64]; static int nall;
static Fiber *cur_f;
static void track(Fiber *f) { if (nall < 64) all[nall++] = f; }
static void untrack(Fiber *f) { for (int i = 0; i < nall; i++) if (all[i] == f) { all[i] = all[--nall]; return; } }

#ifdef _WIN32
#include <windows.h>
struct Fiber { LPVOID h; void (*fn)(void); };
static Fiber main_f;
static VOID CALLBACK tramp(LPVOID p) { Fiber *f = (Fiber *)p; f->fn(); abort(); }
Fiber *fiber_current_main(void) {
    if (!main_f.h) { main_f.h = ConvertThreadToFiber(NULL); if (!main_f.h) main_f.h = GetCurrentFiber(); }
    return &main_f;
}
Fiber *fiber_self(void) { fiber_current_main(); return cur_f ? cur_f : &main_f; }
Fiber *fiber_new(void (*fn)(void), size_t stack) {
    Fiber *f = calloc(1, sizeof *f);
    if (!f) { fprintf(stderr, "fiber: out of memory\n"); abort(); }
    f->fn = fn;
    fiber_current_main();
    f->h = CreateFiber(stack, tramp, f);
    if (!f->h) { fprintf(stderr, "fiber: CreateFiber failed (%lu)\n", (unsigned long)GetLastError()); abort(); }
    track(f);
    return f;
}
void fiber_switch(Fiber *from, Fiber *to) { (void)from; cur_f = to; SwitchToFiber(to->h); }
void fiber_free(Fiber *f) { if (f && f != &main_f) { untrack(f); DeleteFiber(f->h); free(f); } }
#else
#include <ucontext.h>
struct Fiber { ucontext_t uc; void *stack; void (*fn)(void); };
static Fiber main_f;
static Fiber *starting;
static void tramp(void) { starting->fn(); abort(); }
Fiber *fiber_current_main(void) { return &main_f; }
Fiber *fiber_self(void) { return cur_f ? cur_f : &main_f; }
Fiber *fiber_new(void (*fn)(void), size_t stack) {
    Fiber *f = calloc(1, sizeof *f);
    if (f) f->stack = malloc(stack);
    if (!f || !f->stack) { fprintf(stderr, "fiber: out of memory\n"); abort(); }
    f->fn = fn;
    getcontext(&f->uc);
    f->uc.uc_stack.ss_sp = f->stack; f->uc.uc_stack.ss_size = stack; f->uc.uc_link = NULL;
    makecontext(&f->uc, tramp, 0);
    track(f);
    return f;
}
void fiber_switch(Fiber *from, Fiber *to) {
    cur_f = to;
    if (!to->stack || to == &main_f) { swapcontext(&from->uc, &to->uc); return; }
    starting = to;                  /* read by tramp() the first time this fiber runs */
    swapcontext(&from->uc, &to->uc);
}
void fiber_free(Fiber *f) { if (f && f != &main_f) { untrack(f); free(f->stack); free(f); } }
#endif

/* every fiber created so far (for discarding them all after loading a state) */
int fiber_collect(Fiber **out, int max) { int n = 0; for (int i = 0; i < nall && n < max; i++) out[n++] = all[i]; return n; }
