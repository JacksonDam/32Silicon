#ifndef S32_X64_CPU_H
#define S32_X64_CPU_H

#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "x64.h"

#define F_CF 0x0001u
#define F_PF 0x0004u
#define F_AF 0x0010u
#define F_ZF 0x0040u
#define F_SF 0x0080u
#define F_TF 0x0100u
#define F_IF 0x0200u
#define F_DF 0x0400u
#define F_OF 0x0800u
#define F_AC 0x40000u
#define F_ID 0x200000u
#define F_ARITH (F_CF | F_PF | F_AF | F_ZF | F_SF | F_OF)
#define F_FIXED 0x202u

#define PFX_66 0x01
#define PFX_F2 0x02
#define PFX_F3 0x04
#define PFX_LOCK 0x08
#define PFX_67 0x10

enum { SEG_NONE, SEG_FS, SEG_GS };

enum { LF_NONE, LF_ADD, LF_ADC, LF_SUB, LF_SBB, LF_LOGIC, LF_INC, LF_DEC, LF_RAW /* as translated code left them */ };

typedef union __attribute__((may_alias)) {
    uint8_t b[16];
    int8_t sb[16];
    uint16_t w[8];
    int16_t sw[8];
    uint32_t d[4];
    int32_t sd[4];
    uint64_t q[2];
    int64_t sq[2];
    float f[4];
    double fd[2];
} xvec;

/* made by the translator: the call for a variable of the thread, and code that is not what was translated (imm bytes) */
enum { OP_THREAD_VARIABLE = 0x3ff, OP_CHANGED = 0x3fe, OP_FP_KIND = 0x3fd };
void x64_jit_other_kind(struct x64_cpu *c, uint64_t start); /* the code of the block that starts there does not fit */

/* an x87 register as it lies in memory */
struct f80 {
    uint64_t m;
    uint16_t se;
};

struct xinsn {
    uint64_t rip, next;
    uint64_t imm; /* extended to 64 bits as the instruction does; enter: size | level << 16 */
    int64_t disp; /* of a rip-relative operand: the address */
    uint16_t op;  /* 0xx, 0f xx: 1xx, 0f 38 xx: 2xx, 0f 3a xx: 3xx */
    uint8_t len, pfx, rex, seg;
    uint8_t modrm, mod, reg, rm; /* reg and rm with their REX bits */
    uint8_t base, index, scale;  /* 0xff: none */
    uint8_t osz; /* 2, 4 or 8 */
    uint8_t has_modrm;
};

/* one x64_run and what is below it */
struct xlevel {
    struct xlevel *outer;
    uint64_t rsp; /* where the return address is */
    uint64_t returns, seen, serial;
    uint64_t caller_rsp, caller_rip;
    uint64_t *at; /* for x64_resume; 0: the level is part of a frame that the translator made */
    uint32_t held; /* the run below was stopped inside a block, which must not go away */
    uint32_t direct, in_system, kind; /* kind: 0 in C, 1 + how the result is narrowed in a frame of the translator */
};

enum { X_EXC_DE, X_EXC_DB, X_EXC_BP, X_EXC_UD, X_EXC_GP, X_EXC_MF, X_EXC_XM };

/* decoded instructions up to a jump */
struct xblock {
    uint64_t start;
    struct xblock *next; /* in the table */
    struct xblock *next_near; /* that starts in the same page */
    uint8_t *copy;       /* the bytes, where the program may write to them; compared before each run */
    uint32_t size;
    uint16_t count;
    uint8_t dead;
    uint8_t runs;        /* until it is translated */
    struct jblock *translation;
    struct xblock *next_dropped;
    uint64_t dropped;    /* the generation from which on nobody can come to it */
    struct xinsn in[];
};

enum { NEAR_BITS = 11, RETURNS = 1 << 20 };

#define X87_CONTROL(v) ((uint16_t)(((v) & 0x1f3f) | 0x40))

struct xengine {
    uint8_t lf_op, lf_size;
    uint64_t lf_res, lf_a, lf_cin;
    struct f80 st[8]; /* by number, not from the top */
    uint8_t top, empty;
    uint16_t cw, sw, fop;
    uint64_t fip, fdp;
    const struct xinsn *at; /* the instruction being carried out; 0: the program is not running or has called the system */
    struct xlevel *level;
    uint64_t serial; /* of the latest level */
    struct xengine *next_engine;
    struct x64_cpu *cpu;
    uint8_t *returns; /* the translator's stack of return addresses, RETURNS bytes with an inaccessible page at each end */
    struct xinsn one;
    uint8_t alone;    /* the interpreter carries out the next instruction, whatever is translated */
    uint8_t changed;  /* the instruction being carried out has written to code */
    uint32_t thread;
    uint64_t seen; /* no block dropped before this generation is in use here */
    uint64_t near_gen;
    struct xblock *near[1 << NEAR_BITS];
    uint64_t slow[64]; /* functions of the system that only the dispatcher can call */
};

#define E(c) ((struct xengine *)(c)->engine)
#define XMM(c, n) ((xvec *)&(c)->x[n])

int x64_decode(uint64_t rip, struct xinsn *i);
void x64_exec(struct x64_cpu *c, const struct xinsn *i);
uint64_t x64_raw_flags(struct x64_cpu *c);
void x64_raw_store(struct x64_cpu *c, uint64_t flags);
__attribute__((noreturn)) void x64_raise(struct x64_cpu *c, int kind);

int x64_sse(struct x64_cpu *c, const struct xinsn *i);
extern uint16_t x64_rcp_table[2048], x64_rsqrt_table[2048];
void x64_x87(struct x64_cpu *c, const struct xinsn *i);
void x87_reset(struct xengine *e);
void x87_push(struct xengine *e, struct f80 v);
struct f80 x87_pop(struct xengine *e);
void x64_fxsave(struct x64_cpu *c, uint8_t image[512], int wide);
int x64_fxrstor(struct x64_cpu *c, const uint8_t image[512], int wide);

double f80_to_double(struct f80 v);
struct f80 f80_from_double(double v);

static inline void set_arith(struct x64_cpu *c, uint32_t flags)
{
    c->flags = (c->flags & ~(uint64_t)F_ARITH) | flags;
    E(c)->lf_op = LF_NONE;
}

static inline uint64_t x64_ea(const struct x64_cpu *c, const struct xinsn *i)
{
    uint64_t a = (uint64_t)i->disp;
    if (i->base != 0xff) a += c->r[i->base];
    if (i->index != 0xff) a += c->r[i->index] << i->scale;
    if (i->pfx & PFX_67) a = (uint32_t)a;
    if (i->seg == SEG_GS) a += c->gs;
    return a;
}

/* Memory as x86 orders it: loads in order, stores in order, loads before later stores. */
#define X_ORDERED(bits) \
    static inline uint##bits##_t ld##bits(uint64_t a) \
    { \
        uint##bits##_t v; \
        if (__builtin_expect((a & 15) + sizeof(v) <= 16, 1)) \
            return __atomic_load_n((const uint##bits##_t *)a, __ATOMIC_ACQUIRE); \
        memcpy(&v, (const void *)a, sizeof(v)); \
        __atomic_thread_fence(__ATOMIC_ACQUIRE); \
        return v; \
    } \
    static inline void st##bits(uint64_t a, uint##bits##_t v) \
    { \
        if (__builtin_expect((a & 15) + sizeof(v) <= 16, 1)) { \
            __atomic_store_n((uint##bits##_t *)a, v, __ATOMIC_RELEASE); \
            return; \
        } \
        __atomic_thread_fence(__ATOMIC_RELEASE); \
        memcpy((void *)a, &v, sizeof(v)); \
    }
X_ORDERED(8)
X_ORDERED(16)
X_ORDERED(32)
X_ORDERED(64)
#undef X_ORDERED

static inline void ld128(uint64_t a, xvec *v)
{
    uint64_t lo = ld64(a), hi = ld64(a + 8);
    v->q[0] = lo;
    v->q[1] = hi;
}

/* faults when the program may not write there */
static inline void may_write(uint64_t a) { __atomic_fetch_or((uint8_t *)a, 0, __ATOMIC_RELAXED); }

/* the same for the page that it reaches into */
static inline void may_write_all(uint64_t a, unsigned size)
{
    uint64_t next = (a + size - 1) & ~(uint64_t)0x3fff;
    if (next > a) may_write(next);
}

static inline void st128(uint64_t a, const xvec *v)
{
    may_write_all(a, 16);
    st64(a, v->q[0]);
    st64(a + 8, v->q[1]);
}

#endif
