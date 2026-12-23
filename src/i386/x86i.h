/* A small i386 user-mode interpreter: the integer, SSE2 scalar and x87 load/store instructions GCC 4.0 emits.
 * Guest addresses are 32-bit offsets from `mem`. Code is decoded once into a dense array and run with computed gotos. */
#pragma once
#include <stdint.h>
typedef union { double d[2]; float f[4]; uint32_t u[4]; uint64_t q[2]; int32_t i[4]; } xmm_t;
typedef struct x86 {
    uint32_t r[9];          /* eax ecx edx ebx esp ebp esi edi, and an always-zero slot for "no register" */
    uint32_t fk, fa, fb;    /* lazy flags: kind and operands */
    xmm_t x[8];
    double st[8]; int top;  /* x87 as doubles. ponytail: no 80-bit precision; the code here only passes doubles through */
    uint32_t jump, pop;     /* set by a native: continue at guest code `jump`; pop extra bytes on return */
    uint64_t count;         /* decoded instructions run (only with X86_COUNT) */
} x86;
typedef void (*x86_native)(x86 *c, uint32_t *arg);   /* arg[0] is the first stacked argument */
extern uint8_t *mem;
void x86_bind(uint32_t addr, x86_native fn);         /* a call to addr runs fn */
void x86_call(x86 *c, uint32_t addr);                /* arguments already pushed (cdecl) */
void x86_init(uint32_t lo, uint32_t hi);             /* range of addresses that hold code */
static inline void x86_ret_st(x86 *c, double v) { c->st[c->top = (c->top - 1) & 7] = v; }
