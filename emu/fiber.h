#pragma once
#include <stddef.h>
typedef struct Fiber Fiber;
Fiber *fiber_current_main(void);                     /* the fiber the program started on */
Fiber *fiber_new(void (*fn)(void), size_t stack);    /* fn must never return */
void fiber_switch(Fiber *from, Fiber *to);
void fiber_free(Fiber *f);                           /* only for a fiber that is not running */
Fiber *fiber_self(void);                             /* the fiber running now */
int fiber_collect(Fiber **out, int max);
