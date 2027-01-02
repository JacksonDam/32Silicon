#include "interp.h"
#include "../loader/loader.h"
#include "decode.h"
#include "low_page.h"
#include "../cpu/backend.h"
#include "../cpu/fault_report.h"
#include "../host.h"
#include "../log.h"
#include "../footprint.h"
#include "../fork_locks.h"

#include <math.h>
#include <stddef.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <mach/mach_time.h>

#pragma STDC FP_CONTRACT OFF

#define MASK(sz) ((sz) == 4 ? 0xffffffffu : (sz) == 2 ? 0xffffu : 0xffu)
#define SIGN(sz) ((sz) == 4 ? 0x80000000u : (sz) == 2 ? 0x8000u : 0x80u)

enum {
    BLOCK_INSNS = 64,
    HASH_BITS_FIRST = 9,
    HASH_BITS_LAST = 17,
    ARENA_SIZE = 256u << 20,
    ARENA_SPARE = 1 << 20,
    RAS_SIZE = 32,
    JCACHE_SIZE = 1024,
    JJC_BITS_FIRST = 11,
    JJC_BITS_LAST = 17,
};

struct block;
struct uop;
typedef int uop_fn(struct icpu *c, struct uop *u, uint8_t *m);

/* One pre-decoded instruction. Specialised handlers read the flat operand
   fields; generic ones read `in`. Branches keep their successor blocks in
   `br`, which overlaps `in`. */
struct uop {
    uop_fn *fn;
    uint32_t eip;
    uint32_t next;
    int32_t disp;
    uint32_t imm;
    uint8_t d, s, bx, ix;
    uint8_t sc, cc, t, pad;
    union {
        struct insn in;
        struct {
            struct block *chain[2];
            uint32_t target;
        } br;
        struct {
            sse_vop fn;
        } vx;
    };
};

/* The snapshot of the guest bytes is stored just below the header: the
   (masked) last word at [-1], then the whole words from the start. */
struct block {
    uint32_t start;
    uint16_t len;
    uint16_t nsnap;
    int32_t toff;
    uint32_t hits;
    uint64_t tmask;
    struct block *hnext;
    uop_fn *first;
    void *jit;
    union {
        struct jmap *jmap;
        uint64_t *jstat;
    };
    uint8_t nuop;
    uint8_t jindexed;
    uint8_t jfx;
    uint8_t jfail : 1, spent : 1, plain : 1; /* not to be translated; of the uops only the first handler is left; see block_plain */
    uint8_t jmx;
    uint8_t jwide;
    uint16_t wp_dead;
    struct uop uops[];
};

_Static_assert(sizeof(struct uop) == 64, "uop layout");
_Static_assert(sizeof(struct block) == 64, "block layout");

struct ras_entry {
    uint32_t eip;
    struct block **slot;
};

struct jjc_entry {
    uint64_t eip;
    void *code;
};

struct ithread {
    ICORE_FIELDS;
    struct block **hash;
    unsigned hash_bits, hash_count;
    uint8_t *arena;
    uint8_t *arena_pos;
    uint8_t *arena_end;
    struct block *no_block;
    struct block **miss_slot;
    uint32_t *jit_patch;
    void **jit_slot;
    uintptr_t jit_resume;
    struct block *jit_mxblock;
    struct jctx *jctx;
    uintptr_t jit_fxblock;
    uint64_t fx_tmp;
    struct fx_entry { uint8_t top, empty; uint16_t cw; } fx_seen;
    int jit_rz;                 /* translated x87 code may leave FPCR rounding toward zero */
    uint8_t flags_kept;
    uint8_t x87_kept; /* translated code leaves x87_ip and x87_data right */
    const struct jmap *fx_chain;
    uint32_t jit_on;
    uint32_t *jit_stale_code;
    struct jjc_entry *jjc;
    unsigned jjc_bits, jjc_filled;
    uint8_t *jit_base;
    uint8_t *jit_pos;
    uint8_t *jit_cold; /* like jit_pos, for the code that seldom runs */
    uint8_t *jit_top;  /* the end of the piece both are in */
    uint8_t *jit_site;
    uint8_t *jit_end;
    uint32_t jit_indexed;
    pthread_t jit_host;
    uint32_t *jrec; /* where the maps of the translations are in the arena, in the order of their code */
    uint32_t njrec;
    uint32_t capjrec;
    uint8_t *jit_eh;
    uint8_t *jit_fde[2];
    struct ras_entry ras[RAS_SIZE];
    struct undo {
        struct uop *of;
        uint32_t r[8];
        uint32_t flags[7];
        struct x87_state fpu;
    } undo;
    uint64_t low_xmm[8];
    struct uop *low_xmm_for;
    struct block *jcache[JCACHE_SIZE];
    uint32_t built[16], nbuilt; /* the last blocks */
    uint32_t breakpoints[4], breaking; /* in the debug registers, and a bit for each that is on */
};

#define TH(c) ((struct ithread *)(c))

/* a page fault's error code, kept in exc_info */
enum { PF_PRESENT = 1, PF_WRITE = 2, PF_USER = 4, PF_FETCH = 16 };

static _Thread_local struct ithread *current;
static uint8_t parity[256];
static pthread_mutex_t split_lock = PTHREAD_MUTEX_INITIALIZER;
static _Thread_local int split_held;
static int trace_enabled;
static int flags_abi = 3;

static uint32_t sext8(uint32_t v) { return (uint32_t)(int32_t)(int8_t)v; }
static uint32_t sext16(uint32_t v) { return (uint32_t)(int32_t)(int16_t)v; }

static uint32_t sext(uint32_t v, unsigned sz)
{
    return sz == 1 ? sext8(v) : sz == 2 ? sext16(v) : v;
}

void interp_raise(struct icpu *c, int exception, uint32_t info)
{
    c->exc = exception;
    c->exc_info = info;
    if (!c->fault_jump && !c->level) s32_fatal("interpreter exception %d outside a run loop", exception);
    interp_jump(c, LEVEL_FAULT);
}

static inline uint32_t greg(const struct icpu *c, unsigned r, unsigned sz)
{
    if (sz == 4) return c->r[r];
    if (sz == 2) return c->r[r] & 0xffff;
    return r < 4 ? c->r[r] & 0xff : (c->r[r - 4] >> 8) & 0xff;
}

/* i386_set_ldt: the entries a program made, whose bases %fs and %gs take */
uint64_t interp_ldt[8192];
uint32_t interp_ldt_count = 3;

static void set_segment(struct icpu *c, unsigned segment, uint16_t selector)
{
    c->seg_sel[segment] = selector;
    if (segment != S_FS && segment != S_GS) return;
    uint64_t entry = selector & 4 ? interp_ldt[selector >> 3] : 0;
    uint32_t base = (uint32_t)(entry >> 16 & 0xffffff) | (uint32_t)(entry >> 56) << 24;
    c->seg_base[segment] = entry ? base : segment == S_GS && c->thread ? ((struct gthread *)c->thread)->tsd : 0;
}

static inline void sreg(struct icpu *c, unsigned r, unsigned sz, uint32_t v)
{
    if (sz == 4) c->r[r] = v;
    else if (sz == 2) c->r[r] = (c->r[r] & 0xffff0000u) | (v & 0xffff);
    else if (r < 4) c->r[r] = (c->r[r] & 0xffffff00u) | (v & 0xff);
    else c->r[r - 4] = (c->r[r - 4] & 0xffff00ffu) | ((v & 0xff) << 8);
}

static inline uint32_t gmem(uint32_t a, unsigned sz)
{
    return sz == 4 ? mr32(a) : sz == 2 ? mr16(a) : mr8(a);
}

static inline void smem(uint32_t a, unsigned sz, uint32_t v)
{
    if (sz == 4) mw32(a, v);
    else if (sz == 2) mw16(a, (uint16_t)v);
    else mw8(a, (uint8_t)v);
}

static inline uint32_t rm_read(struct icpu *c, const struct insn *i, unsigned sz, uint32_t *addr)
{
    if (i->mod == 3) return greg(c, i->rm, sz);
    *addr = insn_ea(c, i);
    return gmem(*addr, sz);
}

static inline void rm_write(struct icpu *c, const struct insn *i, unsigned sz, uint32_t addr, uint32_t v)
{
    if (i->mod == 3) sreg(c, i->rm, sz, v);
    else smem(addr, sz, v);
}

static inline void push32(struct icpu *c, uint32_t v)
{
    c->r[R_ESP] -= 4;
    mw32(c->r[R_ESP], v);
}

static inline uint32_t pop32(struct icpu *c)
{
    uint32_t v = mr32(c->r[R_ESP]);
    c->r[R_ESP] += 4;
    return v;
}

static inline void push16(struct icpu *c, uint16_t v)
{
    c->r[R_ESP] -= 2;
    mw16(c->r[R_ESP], v);
}

static inline uint16_t pop16(struct icpu *c)
{
    uint16_t v = mr16(c->r[R_ESP]);
    c->r[R_ESP] += 2;
    return v;
}

static inline void lazy(struct icpu *c, uint32_t op, unsigned sz, uint32_t res, uint32_t a)
{
    c->lf_word = op | sz << 8;
    c->lf_res = res;
    c->lf_a = a;
}

static inline uint32_t lazy_b(const struct icpu *c)
{
    uint32_t m = MASK(c->lf_size);
    switch (c->lf_op) {
    case LF_SUB: return (c->lf_a - c->lf_res) & m;
    case LF_SBB: return (c->lf_a - c->lf_res - c->lf_cin) & m;
    case LF_ADD: return (c->lf_res - c->lf_a) & m;
    case LF_ADC: return (c->lf_res - c->lf_a - c->lf_cin) & m;
    default: return 1;
    }
}

static inline uint32_t get_cf(const struct icpu *c)
{
    switch (c->lf_op) {
    case LF_NONE: return c->eflags & F_CF;
    case LF_ADD: return c->lf_res < c->lf_a;
    case LF_ADC: return c->lf_cin ? c->lf_res <= c->lf_a : c->lf_res < c->lf_a;
    case LF_SUB: return c->lf_a < c->lf_res;
    case LF_SBB: return c->lf_cin ? c->lf_a <= c->lf_res : c->lf_a < c->lf_res;
    case LF_INC:
    case LF_DEC: return c->lf_cin;
    case LF_SZP: return c->lf_a & F_CF;
    default: return 0;
    }
}

uint32_t interp_flags(struct icpu *c)
{
    if (c->lf_op == LF_NONE) return c->eflags;
    unsigned sz = c->lf_size;
    uint32_t sign = SIGN(sz);
    uint32_t res = c->lf_res, a = c->lf_a, b = lazy_b(c);
    uint32_t f = 0;
    if (get_cf(c)) f |= F_CF;
    switch (c->lf_op) {
    case LF_ADD:
    case LF_ADC:
    case LF_INC:
        if ((a ^ res) & (b ^ res) & sign) f |= F_OF;
        f |= (a ^ b ^ res) & F_AF;
        break;
    case LF_SUB:
    case LF_SBB:
    case LF_DEC:
        if ((a ^ b) & (a ^ res) & sign) f |= F_OF;
        f |= (a ^ b ^ res) & F_AF;
        break;
    case LF_SZP:
        f |= a & (F_OF | F_AF);
        break;
    default:
        break;
    }
    if (res == 0) f |= F_ZF;
    if (res & sign) f |= F_SF;
    f |= parity[res & 0xff];
    c->eflags = (c->eflags & ~F_ARITH) | f;
    c->lf_op = LF_NONE;
    return c->eflags;
}

static inline int cond(struct icpu *c, unsigned cc)
{
    int r;
    if (c->lf_op == LF_SUB) {
        uint32_t a = c->lf_a, b = lazy_b(c);
        unsigned sz = c->lf_size;
        switch (cc >> 1) {
        case 1: r = a < b; return r ^ (cc & 1);
        case 2: r = a == b; return r ^ (cc & 1);
        case 3: r = a <= b; return r ^ (cc & 1);
        case 4: r = (c->lf_res & SIGN(sz)) != 0; return r ^ (cc & 1);
        case 6: r = (int32_t)sext(a, sz) < (int32_t)sext(b, sz); return r ^ (cc & 1);
        case 7: r = (int32_t)sext(a, sz) <= (int32_t)sext(b, sz); return r ^ (cc & 1);
        default: break;
        }
    } else if (c->lf_op == LF_LOGIC) {
        uint32_t res = c->lf_res;
        int neg = (res & SIGN(c->lf_size)) != 0;
        switch (cc >> 1) {
        case 0: r = 0; return r ^ (cc & 1);
        case 1: r = 0; return r ^ (cc & 1);
        case 2: r = res == 0; return r ^ (cc & 1);
        case 3: r = res == 0; return r ^ (cc & 1);
        case 4: r = neg; return r ^ (cc & 1);
        case 6: r = neg; return r ^ (cc & 1);
        case 7: r = res == 0 || neg; return r ^ (cc & 1);
        default: break;
        }
    } else if (c->lf_op != LF_NONE && ((cc >> 1) == 2 || (cc >> 1) == 4)) {
        if ((cc >> 1) == 2) r = c->lf_res == 0;
        else r = (c->lf_res & SIGN(c->lf_size)) != 0;
        return r ^ (cc & 1);
    }
    uint32_t f = interp_flags(c);
    switch (cc >> 1) {
    case 0: r = (f & F_OF) != 0; break;
    case 1: r = (f & F_CF) != 0; break;
    case 2: r = (f & F_ZF) != 0; break;
    case 3: r = (f & (F_CF | F_ZF)) != 0; break;
    case 4: r = (f & F_SF) != 0; break;
    case 5: r = (f & F_PF) != 0; break;
    case 6: r = ((f & F_SF) != 0) != ((f & F_OF) != 0); break;
    default: r = (f & F_ZF) || (((f & F_SF) != 0) != ((f & F_OF) != 0)); break;
    }
    return r ^ (cc & 1);
}

static inline uint32_t alu_value(unsigned op, unsigned sz, uint32_t a, uint32_t b, uint32_t cin)
{
    uint32_t m = MASK(sz);
    switch (op & 7) {
    case 0: return (a + b) & m;
    case 1: return (a | b) & m;
    case 2: return (a + b + cin) & m;
    case 3: return (a - b - cin) & m;
    case 4: return a & b & m;
    case 5: return (a - b) & m;
    case 6: return (a ^ b) & m;
    default: return (a - b) & m;
    }
}

static inline void alu_flags(struct icpu *c, unsigned op, unsigned sz, uint32_t a, uint32_t b,
                             uint32_t cin, uint32_t r)
{
    switch (op & 7) {
    case 0: lazy(c, LF_ADD, sz, r, a); break;
    case 2: c->lf_cin = cin; lazy(c, LF_ADC, sz, r, a); break;
    case 3: c->lf_cin = cin; lazy(c, LF_SBB, sz, r, a); break;
    case 5:
    case 7: lazy(c, LF_SUB, sz, r, a); break;
    default: lazy(c, LF_LOGIC, sz, r, a); break;
    }
}

static inline uint32_t alu(struct icpu *c, unsigned op, unsigned sz, uint32_t a, uint32_t b)
{
    uint32_t cin = ((op & 7) == 2 || (op & 7) == 3) ? get_cf(c) : 0;
    uint32_t r = alu_value(op, sz, a, b, cin);
    alu_flags(c, op, sz, a, b, cin, r);
    return r;
}

static void split_enter(void)
{
    pthread_mutex_lock(&split_lock);
    split_held = 1;
}

/* also after a fault inside */
static void split_leave(void)
{
    if (!split_held) return;
    split_held = 0;
    pthread_mutex_unlock(&split_lock);
}

static int cas_mem(uint32_t addr, unsigned sz, uint32_t *expected, uint32_t desired)
{
    void *p = g2h(addr);
    if (sz == 4 && !(addr & 3)) {
        return __atomic_compare_exchange_n((uint32_t *)p, expected, desired, 0,
                                           __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    }
    if (sz == 2 && !(addr & 1)) {
        uint16_t e = (uint16_t)*expected;
        int ok = __atomic_compare_exchange_n((uint16_t *)p, &e, (uint16_t)desired, 0,
                                             __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
        *expected = e;
        return ok;
    }
    if (sz == 1) {
        uint8_t e = (uint8_t)*expected;
        int ok = __atomic_compare_exchange_n((uint8_t *)p, &e, (uint8_t)desired, 0,
                                             __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
        *expected = e;
        return ok;
    }
    split_enter();
    uint32_t now = gmem(addr, sz);
    int ok = now == *expected;
    if (ok) smem(addr, sz, desired);
    else *expected = now;
    split_leave();
    return ok;
}

static void locked_alu(struct icpu *c, unsigned op, unsigned sz, uint32_t addr, uint32_t b)
{
    uint32_t cin = ((op & 7) == 2 || (op & 7) == 3) ? get_cf(c) : 0;
    uint32_t old = gmem(addr, sz), r;
    do {
        r = alu_value(op, sz, old, b, cin);
    } while (!cas_mem(addr, sz, &old, r));
    alu_flags(c, op, sz, old, b, cin, r);
}

static uint32_t xchg_mem(uint32_t addr, unsigned sz, uint32_t v)
{
    void *p = g2h(addr);
    if (sz == 4 && !(addr & 3)) return __atomic_exchange_n((uint32_t *)p, v, __ATOMIC_SEQ_CST);
    if (sz == 2 && !(addr & 1)) return __atomic_exchange_n((uint16_t *)p, (uint16_t)v, __ATOMIC_SEQ_CST);
    if (sz == 1) return __atomic_exchange_n((uint8_t *)p, (uint8_t)v, __ATOMIC_SEQ_CST);
    split_enter();
    uint32_t old = gmem(addr, sz);
    smem(addr, sz, v);
    split_leave();
    return old;
}

static void set_flag(struct icpu *c, uint32_t flag, int on)
{
    interp_flags(c);
    if (on) c->eflags |= flag;
    else c->eflags &= ~flag;
}

static inline void set_szp(struct icpu *c, unsigned sz, uint32_t res, uint32_t other)
{
    uint32_t f = other;
    if ((res & MASK(sz)) == 0) f |= F_ZF;
    if (res & SIGN(sz)) f |= F_SF;
    f |= parity[res & 0xff];
    interp_set_arith_flags(c, f);
}

static uint32_t shift_op(struct icpu *c, unsigned kind, unsigned sz, uint32_t a, uint32_t count)
{
    unsigned bits = sz * 8;
    uint32_t m = MASK(sz), sign = SIGN(sz);
    count &= 0x1f;
    if (!count) return a;
    uint32_t r, cf, of = 0, f;
    switch (kind) {
    case 0: {
        unsigned n = count % bits;
        r = n ? ((a << n) | (a >> (bits - n))) & m : a;
        f = interp_flags(c) & ~(F_CF | F_OF);
        cf = r & 1;
        of = ((r & sign) != 0) ^ cf;
        c->eflags = f | (cf ? F_CF : 0) | (of ? F_OF : 0);
        return r;
    }
    case 1: {
        unsigned n = count % bits;
        r = n ? ((a >> n) | (a << (bits - n))) & m : a;
        f = interp_flags(c) & ~(F_CF | F_OF);
        cf = (r & sign) != 0;
        of = ((r & sign) != 0) ^ ((r & (sign >> 1)) != 0);
        c->eflags = f | (cf ? F_CF : 0) | (of ? F_OF : 0);
        return r;
    }
    case 2: {
        unsigned n = count % (bits + 1);
        f = interp_flags(c);
        cf = f & F_CF;
        r = a;
        for (unsigned k = 0; k < n; ++k) {
            uint32_t out = (r & sign) != 0;
            r = ((r << 1) | cf) & m;
            cf = out;
        }
        of = ((r & sign) != 0) ^ cf;
        c->eflags = (f & ~(F_CF | F_OF)) | (cf ? F_CF : 0) | (of ? F_OF : 0);
        return r;
    }
    case 3: {
        unsigned n = count % (bits + 1);
        f = interp_flags(c);
        cf = f & F_CF;
        of = ((a & sign) != 0) ^ cf;
        r = a;
        for (unsigned k = 0; k < n; ++k) {
            uint32_t out = r & 1;
            r = (r >> 1) | (cf ? sign : 0);
            cf = out;
        }
        c->eflags = (f & ~(F_CF | F_OF)) | (cf ? F_CF : 0) | (of ? F_OF : 0);
        return r;
    }
    case 4:
    case 6: {
        uint64_t wide = (uint64_t)a << count;
        r = (uint32_t)wide & m;
        cf = count <= bits ? (uint32_t)((wide >> bits) & 1) : 0;
        of = ((r & sign) != 0) ^ cf;
        break;
    }
    case 5:
        r = count < 32 ? (a >> count) & m : 0;
        cf = count <= bits ? (a >> (count - 1)) & 1 : 0;
        of = (a & sign) != 0;
        break;
    default: {
        int32_t s = (int32_t)sext(a, sz);
        unsigned n = count >= bits ? bits - 1 : count;
        r = (uint32_t)(s >> n) & m;
        cf = count >= bits ? (s < 0) : (uint32_t)((s >> (count - 1)) & 1);
        of = 0;
        break;
    }
    }
    set_szp(c, sz, r, (cf ? F_CF : 0) | (of ? F_OF : 0));
    return r;
}

static uint32_t shld_op(struct icpu *c, unsigned sz, uint32_t dst, uint32_t src, uint32_t count, int right)
{
    count &= 0x1f;
    if (!count) return dst;
    uint32_t sign = SIGN(sz);
    uint32_t r, cf;
    if (sz == 4) {
        if (!right) {
            r = (dst << count) | (src >> (32 - count));
            cf = (dst >> (32 - count)) & 1;
        } else {
            r = (dst >> count) | (src << (32 - count));
            cf = (dst >> (count - 1)) & 1;
        }
    } else if (!right) {
        uint64_t wide = (uint64_t)(((dst & 0xffff) << 16) | (src & 0xffff)) << count;
        r = (uint32_t)(wide >> 16) & 0xffff;
        cf = (uint32_t)(wide >> 32) & 1;
    } else {
        uint32_t wide = ((src & 0xffff) << 16) | (dst & 0xffff);
        r = (wide >> count) & 0xffff;
        cf = (wide >> (count - 1)) & 1;
    }
    uint32_t of = ((r ^ dst) & sign) != 0;
    set_szp(c, sz, r, (cf ? F_CF : 0) | (of ? F_OF : 0));
    return r;
}

static void do_div(struct icpu *c, unsigned sz, uint32_t divisor, int is_signed)
{
    if (sz == 1) {
        uint32_t dividend = c->r[R_EAX] & 0xffff;
        if ((divisor & 0xff) == 0) interp_raise(c, EXC_DE, 0);
        uint32_t q, rem;
        if (is_signed) {
            int32_t n = (int16_t)dividend, d = (int8_t)divisor;
            int32_t qs = n / d;
            if (qs > 127 || qs < -128) interp_raise(c, EXC_DE, 0);
            q = (uint32_t)qs & 0xff;
            rem = (uint32_t)(n % d) & 0xff;
        } else {
            q = dividend / (divisor & 0xff);
            if (q > 0xff) interp_raise(c, EXC_DE, 0);
            rem = dividend % (divisor & 0xff);
        }
        c->r[R_EAX] = (c->r[R_EAX] & 0xffff0000u) | (rem << 8) | q;
    } else if (sz == 2) {
        uint32_t dividend = ((c->r[R_EDX] & 0xffff) << 16) | (c->r[R_EAX] & 0xffff);
        if ((divisor & 0xffff) == 0) interp_raise(c, EXC_DE, 0);
        uint32_t q, rem;
        if (is_signed) {
            int32_t n = (int32_t)dividend, d = (int16_t)divisor;
            if (n == INT32_MIN && d == -1) interp_raise(c, EXC_DE, 0);
            int32_t qs = n / d;
            if (qs > 32767 || qs < -32768) interp_raise(c, EXC_DE, 0);
            q = (uint32_t)qs & 0xffff;
            rem = (uint32_t)(n % d) & 0xffff;
        } else {
            q = dividend / (divisor & 0xffff);
            if (q > 0xffff) interp_raise(c, EXC_DE, 0);
            rem = dividend % (divisor & 0xffff);
        }
        sreg(c, R_EAX, 2, q);
        sreg(c, R_EDX, 2, rem);
    } else {
        uint64_t dividend = ((uint64_t)c->r[R_EDX] << 32) | c->r[R_EAX];
        if (divisor == 0) interp_raise(c, EXC_DE, 0);
        if (is_signed) {
            int64_t n = (int64_t)dividend, d = (int32_t)divisor;
            if (n == INT64_MIN && d == -1) interp_raise(c, EXC_DE, 0);
            int64_t qs = n / d;
            if (qs > INT32_MAX || qs < INT32_MIN) interp_raise(c, EXC_DE, 0);
            c->r[R_EAX] = (uint32_t)qs;
            c->r[R_EDX] = (uint32_t)(n % d);
        } else {
            uint64_t q = dividend / divisor;
            if (q > 0xffffffffu) interp_raise(c, EXC_DE, 0);
            c->r[R_EAX] = (uint32_t)q;
            c->r[R_EDX] = (uint32_t)(dividend % divisor);
        }
    }
}

static void do_mul(struct icpu *c, unsigned sz, uint32_t src, int is_signed)
{
    uint32_t over;
    uint32_t low;
    if (sz == 1) {
        uint32_t r;
        if (is_signed) {
            int32_t p = (int8_t)(c->r[R_EAX] & 0xff) * (int8_t)src;
            r = (uint32_t)p & 0xffff;
            over = (int32_t)(int8_t)r != p;
        } else {
            r = (c->r[R_EAX] & 0xff) * (src & 0xff);
            over = (r >> 8) != 0;
        }
        sreg(c, R_EAX, 2, r);
        low = r & 0xff;
    } else if (sz == 2) {
        uint32_t r;
        if (is_signed) {
            int32_t p = (int16_t)(c->r[R_EAX] & 0xffff) * (int16_t)src;
            r = (uint32_t)p;
            over = (int32_t)(int16_t)r != p;
        } else {
            r = (c->r[R_EAX] & 0xffff) * (src & 0xffff);
            over = (r >> 16) != 0;
        }
        sreg(c, R_EAX, 2, r);
        sreg(c, R_EDX, 2, r >> 16);
        low = r & 0xffff;
    } else {
        uint64_t r;
        if (is_signed) {
            int64_t p = (int64_t)(int32_t)c->r[R_EAX] * (int32_t)src;
            r = (uint64_t)p;
            over = (int64_t)(int32_t)r != p;
        } else {
            r = (uint64_t)c->r[R_EAX] * src;
            over = (r >> 32) != 0;
        }
        c->r[R_EAX] = (uint32_t)r;
        c->r[R_EDX] = (uint32_t)(r >> 32);
        low = (uint32_t)r;
    }
    set_szp(c, sz, low, over ? (F_CF | F_OF) : 0);
}

static inline uint32_t imul2(struct icpu *c, unsigned sz, uint32_t a, uint32_t b)
{
    int64_t p = (int64_t)(int32_t)sext(a, sz) * (int32_t)sext(b, sz);
    uint32_t r = (uint32_t)p & MASK(sz);
    int over = (int64_t)(int32_t)sext(r, sz) != p;
    set_szp(c, sz, r, over ? (F_CF | F_OF) : 0);
    return r;
}

static uint32_t seg_offset(const struct icpu *c, const struct insn *i)
{
    return (i->seg == S_FS || i->seg == S_GS) ? c->seg_base[i->seg] : 0;
}

/* The bytes both addresses have left in their pages, in whole elements, so that a fault finds the registers right. */
static uint32_t page_run(uint32_t src, uint32_t dst, uint32_t n, unsigned sz)
{
    uint32_t a = 0x1000 - (src & 0xfff), b = 0x1000 - (dst & 0xfff), k = (a < b ? a : b) & ~(sz - 1);
    if (!k) k = sz;
    return k < n ? k : n;
}

/* how many of the n bytes at a and b are the same before the first that is not */
static uint32_t equal_run(const uint8_t *a, const uint8_t *b, uint32_t n)
{
    uint32_t k = 0;
    for (; n - k >= 8; k += 8) {
        uint64_t x, y;
        memcpy(&x, a + k, 8);
        memcpy(&y, b + k, 8);
        if (x != y) return k + (uint32_t)__builtin_ctzll(x ^ y) / 8;
    }
    while (k < n && a[k] == b[k]) ++k;
    return k;
}

/* the offset of the first element that is (or with equal 0, is not) v, or n */
static uint32_t scan_run(const uint8_t *at, uint32_t v, uint32_t n, unsigned sz, int equal)
{
    if (sz == 1 && equal) {
        const uint8_t *hit = memchr(at, (int)v, n);
        return hit ? (uint32_t)(hit - at) : n;
    }
    for (uint32_t k = 0; k < n; k += sz) {
        uint32_t x = 0;
        memcpy(&x, at + k, sz);
        if ((x == v) == equal) return k;
    }
    return n;
}

/* repe cmps, repne scas and repe scas forwards */
static void string_run(struct icpu *c, uint32_t sbase, unsigned kind, unsigned sz, int equal)
{
    uint32_t v = kind == 2 ? greg(c, R_EAX, sz) : 0;
    for (;;) {
        uint32_t n = c->r[R_ECX] < 0x1000 ? c->r[R_ECX] * sz : 0x1000, src = c->r[R_ESI] + sbase, dst = c->r[R_EDI];
        uint32_t k = page_run(kind == 1 ? src : dst, dst, n, sz), at;
        if (kind == 1) at = equal_run(g2h(src), g2h(dst), k) & ~(sz - 1);
        else at = scan_run(g2h(dst), v, k, sz, equal);
        int hit = at < k;
        uint32_t last = hit ? at : k - sz, done = last + sz;
        if (hit || c->r[R_ECX] == k / sz) alu(c, 7, sz, kind == 1 ? gmem(src + last, sz) : v, gmem(dst + last, sz));
        if (kind == 1) c->r[R_ESI] += done;
        c->r[R_EDI] += done;
        c->r[R_ECX] -= done / sz;
        if (hit || !c->r[R_ECX]) return;
    }
}

static void string_op(struct icpu *c, const struct insn *i, unsigned kind, unsigned sz)
{
    int rep = (i->pfx & (PFX_F2 | PFX_F3)) != 0;
    int32_t delta = (c->eflags & F_DF) ? -(int32_t)sz : (int32_t)sz;
    uint32_t sbase = seg_offset(c, i);
    if (rep && c->r[R_ECX] == 0) return;
    if (rep && kind == 0 && delta > 0) {
        uint32_t n = c->r[R_ECX] * sz;
        uint32_t src = c->r[R_ESI] + sbase, dst = c->r[R_EDI];
        if ((uint64_t)n == (uint64_t)c->r[R_ECX] * sz && (dst >= src + n || dst <= src) && src + n >= src && dst + n >= dst) {
            while (n) {
                uint32_t k = gmem_enforced ? page_run(src, dst, n, sz) : n;
                memmove(g2h(dst), g2h(src), k);
                src += k;
                dst += k;
                n -= k;
                c->r[R_ESI] += k;
                c->r[R_EDI] += k;
                c->r[R_ECX] -= k / sz;
            }
            return;
        }
    }
    if (rep && kind == 3 && delta > 0) {
        uint32_t n = c->r[R_ECX] * sz, dst = c->r[R_EDI], v = greg(c, R_EAX, sz);
        if ((uint64_t)n == (uint64_t)c->r[R_ECX] * sz && dst + n >= dst) {
            if (sz == 2) v |= v << 16;
            while (n) {
                uint32_t k = gmem_enforced ? page_run(dst, dst, n, sz) : n;
                if (sz == 1 || v == (v & 0xff) * 0x01010101u) memset(g2h(dst), (int)(v & 0xff), k);
                else memset_pattern4(g2h(dst), &v, k);
                dst += k;
                n -= k;
                c->r[R_EDI] += k;
                c->r[R_ECX] -= k / sz;
            }
            return;
        }
    }
    if (delta > 0 && ((kind == 1 && (i->pfx & PFX_F3) && !(i->pfx & PFX_F2)) || (kind == 2 && rep))) {
        string_run(c, sbase, kind, sz, (i->pfx & PFX_F2) != 0);
        return;
    }
    for (;;) {
        switch (kind) {
        case 0:
            smem(c->r[R_EDI], sz, gmem(c->r[R_ESI] + sbase, sz));
            c->r[R_ESI] += (uint32_t)delta;
            c->r[R_EDI] += (uint32_t)delta;
            break;
        case 1: {
            uint32_t a = gmem(c->r[R_ESI] + sbase, sz), b = gmem(c->r[R_EDI], sz);
            alu(c, 7, sz, a, b);
            c->r[R_ESI] += (uint32_t)delta;
            c->r[R_EDI] += (uint32_t)delta;
            break;
        }
        case 2: {
            uint32_t b = gmem(c->r[R_EDI], sz);
            alu(c, 7, sz, greg(c, R_EAX, sz), b);
            c->r[R_EDI] += (uint32_t)delta;
            break;
        }
        case 3:
            smem(c->r[R_EDI], sz, greg(c, R_EAX, sz));
            c->r[R_EDI] += (uint32_t)delta;
            break;
        default:
            sreg(c, R_EAX, sz, gmem(c->r[R_ESI] + sbase, sz));
            c->r[R_ESI] += (uint32_t)delta;
            break;
        }
        if (!rep) return;
        if (--c->r[R_ECX] == 0) return;
        if (kind == 1 || kind == 2) {
            int zf = cond(c, 4);
            if ((i->pfx & PFX_F3) && !zf) return;
            if ((i->pfx & PFX_F2) && zf) return;
        }
    }
}

/* sldt, str, sgdt, sidt and smsw, which programs may use too: tables as a 64-bit Mac OS X has them */
static void system_register(struct icpu *c, const struct insn *i)
{
    enum { LDT = 0x30, TASK = 0x40, GDT_LIMIT = 0x97, IDT_LIMIT = 0xfff };
    const uint32_t gdt = 0x00202000, idt = 0x00203000, cr0 = 0x80010033;
    int table = i->op == 0x101 && i->reg < 2;
    if ((i->op == 0x100 && i->reg > 1) || (i->op == 0x101 && !table && i->reg != 4) || (table && i->mod == 3))
        interp_raise(c, EXC_GP, i->op);
    if (table) {
        uint32_t address = insn_ea(c, i);
        mw16(address, i->reg ? IDT_LIMIT : GDT_LIMIT);
        mw32(address + 2, i->reg ? idt : gdt);
        return;
    }
    uint32_t value = i->op == 0x101 ? cr0 : i->reg ? TASK : LDT;
    if (i->mod == 3) sreg(c, i->rm, (i->pfx & PFX_66) ? 2 : 4, value);
    else mw16(insn_ea(c, i), (uint16_t)value);
}

/* lar, lsl, verr and verw */
static uint32_t descriptor_high(uint16_t selector, uint32_t *limit)
{
    uint64_t d = 0;
    if (selector & 4) d = interp_ldt[selector >> 3];
    else if (selector >> 3 == 3) d = 0x00cffb000000ffff;
    else if (selector >> 3 == 4) d = 0x00cff3000000ffff;
    else if (selector >> 3 == 5) d = 0x00affb000000ffff;
    enum { MEMORY = 1u << 12, FOR_ALL = 3u << 13 };
    uint32_t high = (uint32_t)(d >> 32);
    if (!(high & MEMORY) || (high & FOR_ALL) != FOR_ALL) return 0;
    *limit = (uint32_t)(d & 0xffff) | (high & 0xf0000);
    if (high >> 23 & 1) *limit = *limit << 12 | 0xfff;
    return high;
}

static void segment_query(struct icpu *c, const struct insn *i, unsigned osz)
{
    uint32_t addr, limit = 0, high = descriptor_high((uint16_t)rm_read(c, i, 2, &addr), &limit);
    int code = high >> 11 & 1, readable_code_or_writable_data = high >> 9 & 1;
    if (i->op == 0x100) {
        set_flag(c, F_ZF, high && (i->reg == 4 ? !code || readable_code_or_writable_data : !code && readable_code_or_writable_data));
        return;
    }
    if (high) sreg(c, i->reg, osz, i->op == 0x102 ? high & 0x00f0ff00 : limit);
    set_flag(c, F_ZF, high != 0);
}

static void do_cpuid(struct icpu *c)
{
    uint32_t leaf = c->r[R_EAX];
    uint32_t a = 0, b = 0, cc = 0, d = 0;
    static const char brand[48] = "32Silicon i386 interpreter";
    switch (leaf) {
    case 0:
        a = 1;
        b = 0x756e6547;
        d = 0x49656e69;
        cc = 0x6c65746e;
        break;
    case 1:
        a = 0x000006fb;
        b = 0x00020800;
        cc = 0x00000201;
        d = 0x1f8bfbfd;
        break;
    case 0x80000000:
        a = 0x80000004;
        break;
    case 0x80000001:
        cc = 1;
        d = 0x00100000;
        break;
    case 0x80000002:
    case 0x80000003:
    case 0x80000004:
        memcpy(&a, brand + (leaf - 0x80000002) * 16 + 0, 4);
        memcpy(&b, brand + (leaf - 0x80000002) * 16 + 4, 4);
        memcpy(&cc, brand + (leaf - 0x80000002) * 16 + 8, 4);
        memcpy(&d, brand + (leaf - 0x80000002) * 16 + 12, 4);
        break;
    default:
        break;
    }
    c->r[R_EAX] = a;
    c->r[R_EBX] = b;
    c->r[R_ECX] = cc;
    c->r[R_EDX] = d;
}

static uint64_t tsc_now(void)
{
    return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) * (INTERP_CLOCK_HZ / 1000000000);
}

static void bcd_adjust(struct icpu *c, uint8_t op)
{
    uint32_t f = interp_flags(c);
    uint8_t al = (uint8_t)c->r[R_EAX];
    int cf = (f & F_CF) != 0, af = (f & F_AF) != 0;
    uint32_t nf = 0;
    switch (op) {
    case 0x27: {
        uint8_t old = al;
        int oldcf = cf;
        cf = 0;
        if ((al & 0x0f) > 9 || af) {
            cf = oldcf || al > 0xf9;
            al = (uint8_t)(al + 6);
            af = 1;
        } else af = 0;
        if (old > 0x99 || oldcf) {
            al = (uint8_t)(al + 0x60);
            cf = 1;
        }
        sreg(c, R_EAX, 1, al);
        nf = (cf ? F_CF : 0) | (af ? F_AF : 0);
        set_szp(c, 1, al, nf);
        return;
    }
    case 0x2f: {
        uint8_t old = al;
        int oldcf = cf;
        cf = 0;
        if ((al & 0x0f) > 9 || af) {
            cf = oldcf || al < 6;
            al = (uint8_t)(al - 6);
            af = 1;
        } else af = 0;
        if (old > 0x99 || oldcf) {
            al = (uint8_t)(al - 0x60);
            cf = 1;
        }
        sreg(c, R_EAX, 1, al);
        nf = (cf ? F_CF : 0) | (af ? F_AF : 0);
        set_szp(c, 1, al, nf);
        return;
    }
    case 0x37:
    case 0x3f: {
        uint16_t ax = (uint16_t)c->r[R_EAX];
        if ((al & 0x0f) > 9 || af) {
            if (op == 0x37) ax = (uint16_t)(ax + 0x106);
            else {
                ax = (uint16_t)(ax - 6);
                ax = (uint16_t)(ax - 0x100);
            }
            af = cf = 1;
        } else af = cf = 0;
        ax &= 0xff0f;
        sreg(c, R_EAX, 2, ax);
        nf = (cf ? F_CF : 0) | (af ? F_AF : 0);
        set_szp(c, 1, ax & 0xff, nf);
        return;
    }
    default:
        return;
    }
}

static void exec_two(struct icpu *c, const struct insn *i);

/* Two-byte opcodes the integer core executes itself; the rest go to sse_exec. */
static int two_byte_integer(unsigned op)
{
    if ((op >= 0x140 && op <= 0x14f) || (op >= 0x180 && op <= 0x19f) || (op >= 0x1c8 && op <= 0x1cf)) return 1;
    switch (op) {
    case 0x100: case 0x101: case 0x102: case 0x103: case 0x10b: case 0x105: case 0x134:
    case 0x119: case 0x11a: case 0x11b: case 0x11c: case 0x11d: case 0x11e: case 0x11f:
    case 0x131: case 0x1a2: case 0x1a0: case 0x1a8: case 0x1a1: case 0x1a9:
    case 0x1a3: case 0x1ab: case 0x1b3: case 0x1bb: case 0x1ba:
    case 0x1a4: case 0x1a5: case 0x1ac: case 0x1ad: case 0x1af: case 0x1b0: case 0x1b1:
    case 0x1c7: case 0x1b6: case 0x1b7: case 0x1be: case 0x1bf: case 0x1b8: case 0x1bc:
    case 0x1bd: case 0x1c0: case 0x1c1:
        return 1;
    default:
        return 0;
    }
}

static void put_flags(struct icpu *c, uint32_t v)
{
    const uint32_t writable = F_ARITH | F_DF | 0x40000u | F_ID;
    c->eflags = (c->eflags & ~writable) | (v & writable) | 0x2 | F_IF;
    c->lf_op = LF_NONE;
}

/* Compilers read only the byte that holds TF, and a fault there names the wrong address. */
static int trap_flag_at(uint32_t a)
{
    volatile uint16_t flags = mr16(a);
    return flags & F_TF;
}

static void step_check(struct icpu *c, uint32_t flags)
{
    if (trap_flag_at(flags) && c->thread && !c->stepping) interp_raise(c, EXC_STEP, 0);
}

static void exec(struct icpu *c, const struct insn *i)
{
    unsigned op = i->op;
    unsigned osz = (i->pfx & PFX_66) ? 2 : 4;
    uint32_t addr = 0, a, b, r;

    if (op >= 0x100) {
        exec_two(c, i);
        return;
    }
    if (op < 0x40 && (op & 7) < 6) {
        unsigned kind = op >> 3, form = op & 7;
        unsigned sz = (form & 1) ? osz : 1;
        switch (form) {
        case 0:
        case 1:
            b = greg(c, i->reg, sz);
            if (i->mod != 3 && (i->pfx & PFX_LOCK) && kind != 7) {
                locked_alu(c, kind, sz, insn_ea(c, i), b);
                return;
            }
            a = rm_read(c, i, sz, &addr);
            r = alu(c, kind, sz, a, b);
            if (kind != 7) rm_write(c, i, sz, addr, r);
            return;
        case 2:
        case 3:
            a = greg(c, i->reg, sz);
            b = rm_read(c, i, sz, &addr);
            r = alu(c, kind, sz, a, b);
            if (kind != 7) sreg(c, i->reg, sz, r);
            return;
        case 4:
            r = alu(c, kind, 1, c->r[R_EAX] & 0xff, i->imm & 0xff);
            if (kind != 7) sreg(c, R_EAX, 1, r);
            return;
        default:
            r = alu(c, kind, osz, greg(c, R_EAX, osz), i->imm);
            if (kind != 7) sreg(c, R_EAX, osz, r);
            return;
        }
    }

    switch (op) {
    case 0x06: case 0x0e: case 0x16: case 0x1e:
        push32(c, c->seg_sel[op >> 3]);
        return;
    case 0x07: case 0x17: case 0x1f:
        c->seg_sel[op >> 3] = (uint16_t)pop32(c);
        return;
    case 0x27: case 0x2f: case 0x37: case 0x3f:
        bcd_adjust(c, (uint8_t)op);
        return;
    case 0x40: case 0x41: case 0x42: case 0x43:
    case 0x44: case 0x45: case 0x46: case 0x47:
        a = greg(c, op & 7, osz);
        c->lf_cin = get_cf(c);
        r = (a + 1) & MASK(osz);
        lazy(c, LF_INC, osz, r, a);
        sreg(c, op & 7, osz, r);
        return;
    case 0x48: case 0x49: case 0x4a: case 0x4b:
    case 0x4c: case 0x4d: case 0x4e: case 0x4f:
        a = greg(c, op & 7, osz);
        c->lf_cin = get_cf(c);
        r = (a - 1) & MASK(osz);
        lazy(c, LF_DEC, osz, r, a);
        sreg(c, op & 7, osz, r);
        return;
    case 0x50: case 0x51: case 0x52: case 0x53:
    case 0x54: case 0x55: case 0x56: case 0x57:
        if (osz == 2) push16(c, (uint16_t)c->r[op & 7]);
        else push32(c, c->r[op & 7]);
        return;
    case 0x58: case 0x59: case 0x5a: case 0x5b:
    case 0x5c: case 0x5d: case 0x5e: case 0x5f:
        if (osz == 2) sreg(c, op & 7, 2, pop16(c));
        else c->r[op & 7] = pop32(c);
        return;
    case 0x60: {
        uint32_t sp = c->r[R_ESP];
        for (unsigned k = 0; k < 8; ++k) {
            uint32_t v = k == R_ESP ? sp : c->r[k];
            if (osz == 2) push16(c, (uint16_t)v);
            else push32(c, v);
        }
        return;
    }
    case 0x61:
        for (int k = 7; k >= 0; --k) {
            uint32_t v = osz == 2 ? pop16(c) : pop32(c);
            if (k != R_ESP) sreg(c, (unsigned)k, osz, v);
        }
        return;
    case 0x62: {
        if (i->mod == 3) interp_raise(c, EXC_UD, op);
        addr = insn_ea(c, i);
        int32_t at = (int32_t)c->r[i->reg], low = (int32_t)gmem(addr, osz), high = (int32_t)gmem(addr + osz, osz);
        if (osz == 2) at = (int16_t)at, low = (int16_t)low, high = (int16_t)high;
        if (at < low || at > high) interp_raise(c, EXC_BR, 5);
        return;
    }
    case 0x63: {
        uint32_t level = c->r[i->reg] & 3;
        a = rm_read(c, i, 2, &addr);
        int raise = (a & 3) < level;
        if (raise) rm_write(c, i, 2, addr, (a & ~3u) | level);
        set_flag(c, F_ZF, raise);
        return;
    }
    case 0x68:
        if (osz == 2) push16(c, (uint16_t)i->imm);
        else push32(c, i->imm);
        return;
    case 0x6a:
        if (osz == 2) push16(c, (uint16_t)sext8(i->imm));
        else push32(c, sext8(i->imm));
        return;
    case 0x69:
        b = rm_read(c, i, osz, &addr);
        sreg(c, i->reg, osz, imul2(c, osz, b, i->imm));
        return;
    case 0x6b:
        b = rm_read(c, i, osz, &addr);
        sreg(c, i->reg, osz, imul2(c, osz, b, sext8(i->imm)));
        return;
    case 0x70: case 0x71: case 0x72: case 0x73:
    case 0x74: case 0x75: case 0x76: case 0x77:
    case 0x78: case 0x79: case 0x7a: case 0x7b:
    case 0x7c: case 0x7d: case 0x7e: case 0x7f:
        if (cond(c, op & 15)) c->eip = i->next + sext8(i->imm);
        return;
    case 0x80: case 0x81: case 0x82: case 0x83: {
        unsigned sz = (op == 0x81 || op == 0x83) ? osz : 1;
        b = op == 0x83 ? sext8(i->imm) & MASK(sz) : i->imm & MASK(sz);
        if (i->mod != 3 && (i->pfx & PFX_LOCK) && i->reg != 7) {
            locked_alu(c, i->reg, sz, insn_ea(c, i), b);
            return;
        }
        a = rm_read(c, i, sz, &addr);
        r = alu(c, i->reg, sz, a, b);
        if (i->reg != 7) rm_write(c, i, sz, addr, r);
        return;
    }
    case 0x84: case 0x85: {
        unsigned sz = op == 0x85 ? osz : 1;
        a = rm_read(c, i, sz, &addr);
        alu(c, 4, sz, a, greg(c, i->reg, sz));
        return;
    }
    case 0x86: case 0x87: {
        unsigned sz = op == 0x87 ? osz : 1;
        b = greg(c, i->reg, sz);
        if (i->mod == 3) {
            a = greg(c, i->rm, sz);
            sreg(c, i->rm, sz, b);
        } else {
            a = xchg_mem(insn_ea(c, i), sz, b);
        }
        sreg(c, i->reg, sz, a);
        return;
    }
    case 0x88: case 0x89: {
        unsigned sz = op == 0x89 ? osz : 1;
        b = greg(c, i->reg, sz);
        if (i->mod == 3) sreg(c, i->rm, sz, b);
        else smem(insn_ea(c, i), sz, b);
        return;
    }
    case 0x8a: case 0x8b: {
        unsigned sz = op == 0x8b ? osz : 1;
        sreg(c, i->reg, sz, rm_read(c, i, sz, &addr));
        return;
    }
    case 0x8c:
        if (i->mod == 3) sreg(c, i->rm, osz, i->reg < 6 ? c->seg_sel[i->reg] : 0);
        else mw16(insn_ea(c, i), i->reg < 6 ? c->seg_sel[i->reg] : 0);
        return;
    case 0x8d:
        if (i->mod == 3) interp_raise(c, EXC_UD, op);
        {
            struct insn copy = *i;
            copy.seg = S_NONE;
            sreg(c, i->reg, osz, insn_ea(c, &copy));
        }
        return;
    case 0x8e:
        if (i->reg < 6 && i->reg != S_CS) {
            set_segment(c, i->reg, (uint16_t)rm_read(c, i, 2, &addr));
        }
        return;
    case 0x8f:
        if (osz == 2) {
            uint16_t v = pop16(c);
            if (i->mod == 3) sreg(c, i->rm, 2, v);
            else mw16(insn_ea(c, i), v);
        } else {
            uint32_t v = pop32(c);
            if (i->mod == 3) c->r[i->rm] = v;
            else mw32(insn_ea(c, i), v);
        }
        return;
    case 0x90:
        return;
    case 0x91: case 0x92: case 0x93: case 0x94: case 0x95: case 0x96: case 0x97:
        a = greg(c, R_EAX, osz);
        sreg(c, R_EAX, osz, greg(c, op & 7, osz));
        sreg(c, op & 7, osz, a);
        return;
    case 0x98:
        if (osz == 2) sreg(c, R_EAX, 2, sext8(c->r[R_EAX] & 0xff));
        else c->r[R_EAX] = sext16(c->r[R_EAX] & 0xffff);
        return;
    case 0x99:
        if (osz == 2) sreg(c, R_EDX, 2, (c->r[R_EAX] & 0x8000) ? 0xffff : 0);
        else c->r[R_EDX] = (c->r[R_EAX] & 0x80000000u) ? 0xffffffffu : 0;
        return;
    case 0x9b:
        return;
    case 0x9c: {
        uint32_t f = (interp_flags(c) & 0x00fcffff) | 0x2;
        if (osz == 2) push16(c, (uint16_t)f);
        else push32(c, f);
        return;
    }
    case 0x9d:
        step_check(c, c->r[R_ESP]);
        put_flags(c, osz == 2 ? (pop16(c) | (c->eflags & 0xffff0000u)) : pop32(c));
        return;
    case 0x9e: {
        uint32_t ah = (c->r[R_EAX] >> 8) & 0xff;
        interp_flags(c);
        c->eflags = (c->eflags & ~(F_SF | F_ZF | F_AF | F_PF | F_CF)) |
                    (ah & (F_SF | F_ZF | F_AF | F_PF | F_CF));
        return;
    }
    case 0x9f: {
        uint32_t f = (interp_flags(c) & 0xd5) | 0x2;
        c->r[R_EAX] = (c->r[R_EAX] & 0xffff00ffu) | (f << 8);
        return;
    }
    case 0xa0:
        sreg(c, R_EAX, 1, mr8(i->imm + seg_offset(c, i)));
        return;
    case 0xa1:
        sreg(c, R_EAX, osz, gmem(i->imm + seg_offset(c, i), osz));
        return;
    case 0xa2:
        mw8(i->imm + seg_offset(c, i), (uint8_t)c->r[R_EAX]);
        return;
    case 0xa3:
        smem(i->imm + seg_offset(c, i), osz, c->r[R_EAX]);
        return;
    case 0xa4: string_op(c, i, 0, 1); return;
    case 0xa5: string_op(c, i, 0, osz); return;
    case 0xa6: string_op(c, i, 1, 1); return;
    case 0xa7: string_op(c, i, 1, osz); return;
    case 0xa8: alu(c, 4, 1, c->r[R_EAX] & 0xff, i->imm & 0xff); return;
    case 0xa9: alu(c, 4, osz, greg(c, R_EAX, osz), i->imm); return;
    case 0xaa: string_op(c, i, 3, 1); return;
    case 0xab: string_op(c, i, 3, osz); return;
    case 0xac: string_op(c, i, 4, 1); return;
    case 0xad: string_op(c, i, 4, osz); return;
    case 0xae: string_op(c, i, 2, 1); return;
    case 0xaf: string_op(c, i, 2, osz); return;
    case 0xb0: case 0xb1: case 0xb2: case 0xb3:
    case 0xb4: case 0xb5: case 0xb6: case 0xb7:
        sreg(c, op & 7, 1, i->imm);
        return;
    case 0xb8: case 0xb9: case 0xba: case 0xbb:
    case 0xbc: case 0xbd: case 0xbe: case 0xbf:
        sreg(c, op & 7, osz, i->imm);
        return;
    case 0xc0: case 0xc1: case 0xd0: case 0xd1: case 0xd2: case 0xd3: {
        unsigned sz = (op & 1) ? osz : 1;
        uint32_t count = op <= 0xc1 ? i->imm : op <= 0xd1 ? 1 : (c->r[R_ECX] & 0xff);
        a = rm_read(c, i, sz, &addr);
        r = shift_op(c, i->reg, sz, a, count);
        if (count & 0x1f) rm_write(c, i, sz, addr, r);
        return;
    }
    case 0xc2:
        c->eip = pop32(c);
        c->r[R_ESP] += i->imm;
        return;
    case 0xc3:
        c->eip = pop32(c);
        return;
    case 0xcf:
        if (osz == 2) break;
        step_check(c, c->r[R_ESP] + 8);
        c->eip = pop32(c);
        c->r[R_ESP] += 4; /* cs */
        put_flags(c, pop32(c));
        return;
    case 0xc6:
        if (i->mod == 3) sreg(c, i->rm, 1, i->imm);
        else mw8(insn_ea(c, i), (uint8_t)i->imm);
        return;
    case 0xc7:
        if (i->mod == 3) sreg(c, i->rm, osz, i->imm);
        else smem(insn_ea(c, i), osz, i->imm);
        return;
    case 0xc8: {
        uint32_t size = i->imm & 0xffff, level = i->imm2 & 0x1f;
        push32(c, c->r[R_EBP]);
        uint32_t frame = c->r[R_ESP];
        if (level) {
            for (uint32_t k = 1; k < level; ++k) {
                c->r[R_EBP] -= 4;
                push32(c, mr32(c->r[R_EBP]));
            }
            push32(c, frame);
        }
        c->r[R_EBP] = frame;
        c->r[R_ESP] -= size;
        return;
    }
    case 0xc9:
        c->r[R_ESP] = c->r[R_EBP];
        if (osz == 2) sreg(c, R_EBP, 2, pop16(c));
        else c->r[R_EBP] = pop32(c);
        return;
    case 0xcc:
        interp_raise(c, EXC_INT3, 3);
    case 0xce:
        if (cond(c, 0)) interp_raise(c, EXC_OF, 4);
        return;
    case 0xf1:
        interp_raise(c, EXC_DB, 1);
    case 0xcd: {
        unsigned vector = i->imm & 0xff;
        uint32_t a = c->r[R_EAX];
        if ((vector != 0x80 && vector != 0x81) || !c->thread) interp_raise(c, EXC_INT, vector);
        s32_system_call(c->thread, vector == 0x80 ? a & 0xffff : SYSTEM_CALL_MACH | ((a >> 31 ? 0 - a : a) & 0xffff), i->next,
                        &c->r[R_ESP], &c->eip);
        return;
    }
    case 0xd4: {
        uint8_t base = (uint8_t)i->imm;
        if (!base) interp_raise(c, EXC_DE, 0);
        uint8_t al = (uint8_t)c->r[R_EAX];
        uint32_t ax = ((uint32_t)(al / base) << 8) | (al % base);
        sreg(c, R_EAX, 2, ax);
        set_szp(c, 1, ax & 0xff, 0);
        return;
    }
    case 0xd5: {
        uint8_t base = (uint8_t)i->imm;
        uint32_t ax = c->r[R_EAX];
        uint8_t al = (uint8_t)(((ax >> 8) & 0xff) * base + (ax & 0xff));
        sreg(c, R_EAX, 2, al);
        set_szp(c, 1, al, 0);
        return;
    }
    case 0xd6:
        sreg(c, R_EAX, 1, get_cf(c) ? 0xff : 0);
        return;
    case 0xd7:
        sreg(c, R_EAX, 1, mr8(c->r[R_EBX] + (c->r[R_EAX] & 0xff) + seg_offset(c, i)));
        return;
    case 0xd8: case 0xd9: case 0xda: case 0xdb:
    case 0xdc: case 0xdd: case 0xde: case 0xdf:
        x87_exec(c, i);
        return;
    case 0xe0: case 0xe1: case 0xe2: {
        uint32_t ecx = --c->r[R_ECX];
        int go = ecx != 0;
        if (op == 0xe0) go = go && !cond(c, 4);
        if (op == 0xe1) go = go && cond(c, 4);
        if (go) c->eip = i->next + sext8(i->imm);
        return;
    }
    case 0xe3:
        if (c->r[R_ECX] == 0) c->eip = i->next + sext8(i->imm);
        return;
    case 0xe8:
        push32(c, i->next);
        c->eip = i->next + (osz == 2 ? sext16(i->imm) : i->imm);
        return;
    case 0xe9:
        c->eip = i->next + (osz == 2 ? sext16(i->imm) : i->imm);
        return;
    case 0xeb:
        c->eip = i->next + sext8(i->imm);
        return;
    case 0xf4:
        interp_raise(c, EXC_HLT, 0);
    case 0xf5:
        set_flag(c, F_CF, !get_cf(c));
        return;
    case 0xf6: case 0xf7: {
        unsigned sz = op == 0xf7 ? osz : 1;
        switch (i->reg) {
        case 0:
        case 1:
            a = rm_read(c, i, sz, &addr);
            alu(c, 4, sz, a, i->imm & MASK(sz));
            return;
        case 2:
            a = rm_read(c, i, sz, &addr);
            rm_write(c, i, sz, addr, ~a & MASK(sz));
            return;
        case 3:
            a = rm_read(c, i, sz, &addr);
            r = (0 - a) & MASK(sz);
            lazy(c, LF_SUB, sz, r, 0);
            rm_write(c, i, sz, addr, r);
            return;
        case 4:
        case 5:
            do_mul(c, sz, rm_read(c, i, sz, &addr), i->reg == 5);
            return;
        default:
            do_div(c, sz, rm_read(c, i, sz, &addr), i->reg == 7);
            return;
        }
    }
    case 0xf8: set_flag(c, F_CF, 0); return;
    case 0xf9: set_flag(c, F_CF, 1); return;
    case 0xfc: c->eflags &= ~F_DF; return;
    case 0xfd: c->eflags |= F_DF; return;
    case 0xfe: case 0xff: {
        unsigned sz = op == 0xff ? osz : 1;
        switch (i->reg) {
        case 0:
        case 1: {
            uint32_t cin = get_cf(c);
            if (i->mod != 3 && (i->pfx & PFX_LOCK)) {
                addr = insn_ea(c, i);
                uint32_t old = gmem(addr, sz);
                do {
                    r = (i->reg ? old - 1 : old + 1) & MASK(sz);
                } while (!cas_mem(addr, sz, &old, r));
                a = old;
            } else {
                a = rm_read(c, i, sz, &addr);
                r = (i->reg ? a - 1 : a + 1) & MASK(sz);
                rm_write(c, i, sz, addr, r);
            }
            c->lf_cin = cin;
            lazy(c, i->reg ? LF_DEC : LF_INC, sz, r, a);
            return;
        }
        case 2:
            if (op == 0xfe) break;
            a = rm_read(c, i, 4, &addr);
            push32(c, i->next);
            c->eip = a;
            return;
        case 4:
            if (op == 0xfe) break;
            c->eip = rm_read(c, i, 4, &addr);
            return;
        case 6:
            if (op == 0xfe) break;
            a = rm_read(c, i, osz, &addr);
            if (osz == 2) push16(c, (uint16_t)a);
            else push32(c, a);
            return;
        default:
            break;
        }
        interp_raise(c, EXC_UD, op);
    }
    default:
        break;
    }
    interp_raise(c, EXC_UD, op);
}

static void exec_two(struct icpu *c, const struct insn *i)
{
    unsigned op = i->op;
    unsigned osz = (i->pfx & PFX_66) ? 2 : 4;
    uint32_t addr = 0, a, b, r;

    if (!two_byte_integer(op)) {
        if (sse_exec(c, i)) return;
        interp_raise(c, EXC_UD, op);
    }
    if (op >= 0x140 && op <= 0x14f) {
        a = rm_read(c, i, osz, &addr);
        if (cond(c, op & 15)) sreg(c, i->reg, osz, a);
        return;
    }
    if (op >= 0x180 && op <= 0x18f) {
        if (cond(c, op & 15)) c->eip = i->next + (osz == 2 ? sext16(i->imm) : i->imm);
        return;
    }
    if (op >= 0x190 && op <= 0x19f) {
        r = cond(c, op & 15);
        if (i->mod == 3) sreg(c, i->rm, 1, r);
        else mw8(insn_ea(c, i), (uint8_t)r);
        return;
    }
    if (op >= 0x1c8 && op <= 0x1cf) {
        r = c->r[op & 7];
        c->r[op & 7] = __builtin_bswap32(r);
        return;
    }
    switch (op) {
    case 0x100: case 0x101:
        if (op == 0x100 && (i->reg == 4 || i->reg == 5)) segment_query(c, i, 2);
        else system_register(c, i);
        return;
    case 0x102: case 0x103:
        segment_query(c, i, osz);
        return;
    case 0x10b:
        interp_raise(c, EXC_UD, op);
    case 0x134: {
        uint32_t a = c->r[R_EAX];
        if (!c->thread) interp_raise(c, EXC_INT, 0x8000 | op);
        c->r[R_ESP] = c->r[R_ECX];
        s32_system_call(c->thread, a >> 31 ? SYSTEM_CALL_MACH | ((0 - a) & 0xffff) : a & 0xffff, c->r[R_EDX], &c->r[R_ESP], &c->eip);
        return;
    }
    case 0x105:
        interp_raise(c, EXC_INT, 0x8000 | op);
    case 0x119: case 0x11a: case 0x11b: case 0x11c: case 0x11d: case 0x11e: case 0x11f:
        return;
    case 0x131: {
        uint64_t t = tsc_now();
        c->r[R_EAX] = (uint32_t)t;
        c->r[R_EDX] = (uint32_t)(t >> 32);
        return;
    }
    case 0x1a2:
        do_cpuid(c);
        return;
    case 0x1a0:
        push32(c, c->seg_sel[S_FS]);
        return;
    case 0x1a8:
        push32(c, c->seg_sel[S_GS]);
        return;
    case 0x1a1:
        set_segment(c, S_FS, (uint16_t)pop32(c));
        return;
    case 0x1a9:
        set_segment(c, S_GS, (uint16_t)pop32(c));
        return;
    case 0x1a3: case 0x1ab: case 0x1b3: case 0x1bb: case 0x1ba: {
        unsigned kind;
        uint32_t bit;
        int imm_form = op == 0x1ba;
        if (imm_form) {
            if (i->reg < 4) interp_raise(c, EXC_UD, op);
            kind = i->reg - 4;
            bit = i->imm;
        } else {
            kind = op == 0x1a3 ? 0 : op == 0x1ab ? 1 : op == 0x1b3 ? 2 : 3;
            bit = greg(c, i->reg, osz);
        }
        unsigned bits = osz * 8;
        if (i->mod == 3) {
            bit &= bits - 1;
            a = greg(c, i->rm, osz);
        } else {
            addr = insn_ea(c, i);
            if (!imm_form) {
                int32_t offset = osz == 2 ? (int16_t)bit : (int32_t)bit;
                addr += (uint32_t)((offset >> (osz == 2 ? 4 : 5)) * (int32_t)osz);
            }
            bit &= bits - 1;
            a = gmem(addr, osz);
        }
        uint32_t mask = 1u << bit;
        set_flag(c, F_CF, (a & mask) != 0);
        if (kind == 0) return;
        r = kind == 1 ? (a | mask) : kind == 2 ? (a & ~mask) : (a ^ mask);
        if (i->mod == 3) {
            sreg(c, i->rm, osz, r);
        } else if (i->pfx & PFX_LOCK) {
            uint32_t old = a;
            while (!cas_mem(addr, osz, &old, kind == 1 ? (old | mask) : kind == 2 ? (old & ~mask) : (old ^ mask))) {}
            set_flag(c, F_CF, (old & mask) != 0);
        } else {
            smem(addr, osz, r);
        }
        return;
    }
    case 0x1a4: case 0x1a5: case 0x1ac: case 0x1ad: {
        uint32_t count = (op == 0x1a4 || op == 0x1ac) ? i->imm : (c->r[R_ECX] & 0xff);
        a = rm_read(c, i, osz, &addr);
        b = greg(c, i->reg, osz);
        r = shld_op(c, osz, a, b, count, op >= 0x1ac);
        if (count & 0x1f) rm_write(c, i, osz, addr, r);
        return;
    }
    case 0x1af:
        b = rm_read(c, i, osz, &addr);
        sreg(c, i->reg, osz, imul2(c, osz, greg(c, i->reg, osz), b));
        return;
    case 0x1b0: case 0x1b1: {
        unsigned sz = op == 0x1b1 ? osz : 1;
        uint32_t acc = greg(c, R_EAX, sz);
        b = greg(c, i->reg, sz);
        if (i->mod == 3) {
            a = greg(c, i->rm, sz);
            alu(c, 7, sz, acc, a);
            if (a == acc) sreg(c, i->rm, sz, b);
            else sreg(c, R_EAX, sz, a);
        } else {
            addr = insn_ea(c, i);
            uint32_t expected = acc;
            if (cas_mem(addr, sz, &expected, b)) {
                alu(c, 7, sz, acc, acc);
            } else {
                alu(c, 7, sz, acc, expected);
                sreg(c, R_EAX, sz, expected);
            }
        }
        return;
    }
    case 0x1b6:
        sreg(c, i->reg, osz, rm_read(c, i, 1, &addr));
        return;
    case 0x1b7:
        sreg(c, i->reg, osz, rm_read(c, i, 2, &addr));
        return;
    case 0x1be:
        sreg(c, i->reg, osz, sext8(rm_read(c, i, 1, &addr)));
        return;
    case 0x1bf:
        sreg(c, i->reg, osz, sext16(rm_read(c, i, 2, &addr)));
        return;
    case 0x1b8:
        if (!(i->pfx & PFX_F3)) interp_raise(c, EXC_UD, op);
        a = rm_read(c, i, osz, &addr);
        r = (uint32_t)__builtin_popcount(a);
        sreg(c, i->reg, osz, r);
        interp_set_arith_flags(c, a ? 0 : F_ZF);
        return;
    case 0x1bc: case 0x1bd:
        a = rm_read(c, i, osz, &addr);
        if (a == 0) {
            set_flag(c, F_ZF, 1);
            return;
        }
        r = op == 0x1bc ? (uint32_t)__builtin_ctz(a) : 31u - (uint32_t)__builtin_clz(a);
        sreg(c, i->reg, osz, r);
        set_flag(c, F_ZF, 0);
        return;
    case 0x1c0: case 0x1c1: {
        unsigned sz = op == 0x1c1 ? osz : 1;
        b = greg(c, i->reg, sz);
        if (i->mod == 3) {
            a = greg(c, i->rm, sz);
            r = (a + b) & MASK(sz);
            sreg(c, i->reg, sz, a);
            sreg(c, i->rm, sz, r);
        } else {
            addr = insn_ea(c, i);
            a = gmem(addr, sz);
            do {
                r = (a + b) & MASK(sz);
            } while (!cas_mem(addr, sz, &a, r));
            sreg(c, i->reg, sz, a);
        }
        lazy(c, LF_ADD, sz, r, a);
        return;
    }
    case 0x1c7: {
        if (i->reg != 1 || i->mod == 3) interp_raise(c, EXC_UD, op);
        addr = insn_ea(c, i);
        uint64_t expected = ((uint64_t)c->r[R_EDX] << 32) | c->r[R_EAX];
        uint64_t desired = ((uint64_t)c->r[R_ECX] << 32) | c->r[R_EBX];
        int ok;
        if (!(addr & 7)) {
            ok = __atomic_compare_exchange_n((uint64_t *)g2h(addr), &expected, desired, 0,
                                             __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
        } else {
            split_enter();
            uint64_t now = mr64(addr);
            ok = now == expected;
            if (ok) mw64(addr, desired);
            else expected = now;
            split_leave();
        }
        if (!ok) {
            c->r[R_EAX] = (uint32_t)expected;
            c->r[R_EDX] = (uint32_t)(expected >> 32);
        }
        set_flag(c, F_ZF, ok);
        return;
    }
    default:
        break;
    }
    interp_raise(c, EXC_UD, op);
}

int interp_exec_probe(struct icpu *c, const struct insn *i)
{
    sigjmp_buf jump;
    sigjmp_buf *saved = c->fault_jump;
    c->exc = -1;
    c->fault_jump = &jump;
    if (!sigsetjmp(jump, 0)) {
        exec(c, i);
        c->exc = -1;
    }
    c->fault_jump = saved;
    return c->exc;
}

static pthread_t sampled_threads[256];
static int sampled_count;
static pthread_mutex_t sampled_lock = PTHREAD_MUTEX_INITIALIZER;

static void sampler_register(pthread_t thread, int add)
{
    pthread_mutex_lock(&sampled_lock);
    if (add) {
        if (sampled_count < 256) sampled_threads[sampled_count++] = thread;
    } else {
        for (int k = 0; k < sampled_count; ++k) {
            if (pthread_equal(sampled_threads[k], thread)) sampled_threads[k] = sampled_threads[--sampled_count];
        }
    }
    pthread_mutex_unlock(&sampled_lock);
}

static struct ithread *ithread_for(struct gthread *t)
{
    return (struct ithread *)t->backend;
}

static void reset_cpu(struct icpu *c)
{
    memset(c, 0, offsetof(struct icpu, thread));
    c->eflags = 0x202;
    c->lf_op = LF_NONE;
    c->mxcsr = 0x1f80;
    c->seg_sel[S_CS] = s32_guest_cs;
    c->seg_sel[S_DS] = c->seg_sel[S_ES] = c->seg_sel[S_SS] = s32_guest_ds;
    c->seg_sel[S_GS] = THREAD_GS;
    x87_reset(&c->fpu);
}

static inline uint32_t ld8(const uint8_t *m, uint32_t a) { return g_load8(m + a); }
static inline uint32_t ld16(const uint8_t *m, uint32_t a) { return g_load16(m + a); }
static inline uint32_t ld32(const uint8_t *m, uint32_t a) { return g_load32(m + a); }
static inline uint64_t ld64(const uint8_t *m, uint32_t a) { return g_load64(m + a); }
static inline void st8(uint8_t *m, uint32_t a, uint32_t v) { g_store8(m + a, (uint8_t)v); }
static inline void st16(uint8_t *m, uint32_t a, uint32_t v) { g_store16(m + a, (uint16_t)v); }
static inline void st32(uint8_t *m, uint32_t a, uint32_t v) { g_store32(m + a, v); }
static inline void st64(uint8_t *m, uint32_t a, uint64_t v) { g_store64(m + a, v); }
static inline uint64_t raw64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }

/* A block is valid while the guest bytes it was decoded from are unchanged.
   A store into the block that is running takes effect when it is next entered. */
static inline __attribute__((always_inline)) int block_ok(const struct block *b, const uint8_t *m)
{
    const uint8_t *p = m + b->start;
    const uint64_t *s = (const uint64_t *)(const void *)b - 1;
    uint64_t d = (raw64(p + b->toff) & b->tmask) ^ s[0];
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
    for (unsigned k = 1; k < b->nsnap; ++k) d |= raw64(p + 8 * (k - 1)) ^ s[-(int)k];
    return d == 0;
}

static struct block *block_find(struct ithread *t, uint32_t eip);

static inline const uint8_t *code_base(uint32_t eip) { return eip < GMEM_LOW ? gmem_low : gmem_base; }

#define HANDLER(name) static int name(struct icpu *c, struct uop *u, uint8_t *m)
#define SLOW_HANDLER(name) static __attribute__((noinline)) int name(struct icpu *c, struct uop *u, uint8_t *m)
#define DISPATCH(n) do { struct uop *n_ = (n); __attribute__((musttail)) return n_->fn(c, n_, m); } while (0)
#define NEXT() DISPATCH(u + 1)
#define MARK() (TH(c)->cur = u)
#define EA() (c->rx[u->bx] + (c->rx[u->ix] << u->sc) + (uint32_t)u->disp)
#define R8(o) (((uint8_t *)c->r)[o])

/* Slow paths leave through tail calls too, so the fast paths need no stack frame. */
#define TAIL(fn) do { __attribute__((musttail)) return fn(c, u, m); } while (0)

static __attribute__((noinline)) int op_miss(struct icpu *c, struct uop *u, uint8_t *m);
static __attribute__((noinline)) int op_sse(struct icpu *c, struct uop *u, uint8_t *m);

#define MISS(slot_ptr, target) do { \
    c->eip = (target); \
    TH(c)->miss_slot = (slot_ptr); \
    TAIL(op_miss); \
} while (0)

#define GOTO_DIRECT(slot, target) do { \
    struct block *b_ = u->br.chain[slot]; \
    if (__builtin_expect(b_ != NULL, 1) && block_ok(b_, m)) DISPATCH(b_->uops); \
    MISS(&u->br.chain[slot], (target)); \
} while (0)

static inline unsigned jcache_index(uint32_t eip)
{
    return (eip ^ (eip >> 10)) & (JCACHE_SIZE - 1);
}

/* Indirect targets: the site's last target, then the thread's target cache. */
#define GOTO_INDIRECT(slot, target) do { \
    uint32_t t_ = (target); \
    struct block *b_ = u->br.chain[slot]; \
    if (b_ && b_->start == t_ && block_ok(b_, m)) DISPATCH(b_->uops); \
    b_ = TH(c)->jcache[jcache_index(t_)]; \
    if (b_ && b_->start == t_ && block_ok(b_, m)) DISPATCH(b_->uops); \
    MISS(&u->br.chain[slot], t_); \
} while (0)

/* The target is in c->eip and the cache slot to fill in miss_slot. */
SLOW_HANDLER(op_miss)
{
    struct ithread *t = TH(c);
    uint32_t target = c->eip;
    if (target >= STUB_BASE) return 0;
    struct block **slot = t->miss_slot;
    uint64_t gen = t->gen;
    struct block *b = block_find(t, target);
    if (t->gen == gen) *slot = b;
    t->jcache[jcache_index(target)] = b;
    DISPATCH(b->uops);
}

#define RG4(x) c->r[x]
#define RS4(x, v) (c->r[x] = (v))
#define RG1(x) R8(x)
#define RS1(x, v) (R8(x) = (uint8_t)(v))
#define MG4(a) ld32(m, a)
#define MS4(a, v) st32(m, a, v)
#define MG1(a) ld8(m, a)
#define MS1(a, v) st8(m, a, v)

static inline void logic_flags(struct icpu *c, unsigned sz, uint32_t r)
{
    c->lf_word = LF_LOGIC | sz << 8;
    c->lf_res = r;
}

static inline __attribute__((always_inline)) uint32_t alu_fast(struct icpu *c, unsigned k, unsigned sz,
                                                               uint32_t a, uint32_t b, int fl)
{
    uint32_t cin = (k == 2 || k == 3) ? get_cf(c) : 0;
    uint32_t r = alu_value(k, sz, a, b, cin);
    if (fl) {
        if (k == 1 || k == 4 || k == 6) logic_flags(c, sz, r);
        else alu_flags(c, k, sz, a, b, cin, r);
    }
    return r;
}

HANDLER(op_nop) { NEXT(); }

_Static_assert(offsetof(struct icpu, seg_base) - offsetof(struct icpu, eflags) == 28, "flag fields");

/* An instruction that faults leaves the registers as they were, for a handler that returns to it. */
static inline void undo_note(struct ithread *t, struct uop *u)
{
    if (__builtin_expect(!s32_fault_handlers, 1)) return;
    t->undo.of = u;
    memcpy(t->undo.r, t->cpu.r, sizeof(t->undo.r));
    memcpy(t->undo.flags, &t->cpu.eflags, sizeof(t->undo.flags));
    t->undo.fpu = t->cpu.fpu;
}

static void undo_apply(struct ithread *t)
{
    struct icpu *c = &t->cpu;
    if (!t->cur || t->undo.of != t->cur) return;
    const struct insn *i = &t->cur->in;
    if ((i->pfx & (PFX_F2 | PFX_F3)) && ((i->op >= 0xa4 && i->op <= 0xa7) || (i->op >= 0xaa && i->op <= 0xaf))) {
        /* the element ecx has come to, with the flags from before the instruction; the host may have reached the page at
           another byte */
        uint32_t source = c->r[R_ESI] + seg_offset(c, i), target = c->r[R_EDI];
        if (c->exc != EXC_PF) return;
        if (!((c->exc_addr ^ target) >> 12)) c->exc_addr = target;
        else if (!((c->exc_addr ^ source) >> 12)) c->exc_addr = source;
        memcpy(&c->eflags, t->undo.flags, sizeof(t->undo.flags));
        return;
    }
    memcpy(c->r, t->undo.r, sizeof(t->undo.r));
    memcpy(&c->eflags, t->undo.flags, sizeof(t->undo.flags));
    c->fpu = t->undo.fpu;
}

SLOW_HANDLER(op_generic)
{
    MARK();
    undo_note(TH(c), u);
    exec(c, &u->in);
    NEXT();
}

SLOW_HANDLER(op_generic_end)
{
    MARK();
    undo_note(TH(c), u);
    c->eip = u->in.next;
    exec(c, &u->in);
    return 0;
}

static void x87_seen(struct icpu *c)
{
    if (TH(c)->jit_on && !TH(c)->x87_kept) interp_raise(c, EXC_X87_SEEN, 0);
}

SLOW_HANDLER(op_x87)
{
    MARK();
    undo_note(TH(c), u);
    if (x87_shows_pointers(&u->in)) x87_seen(c);
    x87_exec(c, &u->in);
    NEXT();
}

SLOW_HANDLER(op_sse)
{
    MARK();
    if (x87_shows_pointers(&u->in)) x87_seen(c);
    if (!sse_exec(c, &u->in)) interp_raise(c, EXC_UD, u->in.op);
    NEXT();
}

#define ALU_FORMS(k, nm, sz, fl, sfx) \
    HANDLER(alu##sz##rr_##nm##sfx) \
    { \
        uint32_t r = alu_fast(c, k, sz, RG##sz(u->d), RG##sz(u->s), fl); \
        if (k != 7) RS##sz(u->d, r); \
        NEXT(); \
    } \
    HANDLER(alu##sz##ri_##nm##sfx) \
    { \
        uint32_t r = alu_fast(c, k, sz, RG##sz(u->d), u->imm, fl); \
        if (k != 7) RS##sz(u->d, r); \
        NEXT(); \
    } \
    HANDLER(alu##sz##rm_##nm##sfx) \
    { \
        MARK(); \
        uint32_t r = alu_fast(c, k, sz, RG##sz(u->d), MG##sz(EA()), fl); \
        if (k != 7) RS##sz(u->d, r); \
        NEXT(); \
    } \
    HANDLER(alu##sz##mr_##nm##sfx) \
    { \
        MARK(); \
        if (fl && k != 7 && __builtin_expect(s32_fault_handlers, 0)) TAIL(op_generic); \
        uint32_t a = EA(); \
        uint32_t r = alu_fast(c, k, sz, MG##sz(a), RG##sz(u->s), fl); \
        if (k != 7) MS##sz(a, r); \
        NEXT(); \
    } \
    HANDLER(alu##sz##mi_##nm##sfx) \
    { \
        MARK(); \
        if (fl && k != 7 && __builtin_expect(s32_fault_handlers, 0)) TAIL(op_generic); \
        uint32_t a = EA(); \
        uint32_t r = alu_fast(c, k, sz, MG##sz(a), u->imm, fl); \
        if (k != 7) MS##sz(a, r); \
        NEXT(); \
    }

#define ALU_SET(k, nm) \
    ALU_FORMS(k, nm, 4, 1, ) ALU_FORMS(k, nm, 4, 0, _nf) ALU_FORMS(k, nm, 1, 1, ) ALU_FORMS(k, nm, 1, 0, _nf)

ALU_SET(0, add)
ALU_SET(1, or)
ALU_SET(2, adc)
ALU_SET(3, sbb)
ALU_SET(4, and)
ALU_SET(5, sub)
ALU_SET(6, xor)
ALU_SET(7, cmp)

enum { FM_RR, FM_RI, FM_RM, FM_MR, FM_MI };

#define ALU_PAIR(sz, form, nm) { alu##sz##form##_##nm, alu##sz##form##_##nm##_nf }
#define ALU_ROW(sz, form) \
    { ALU_PAIR(sz, form, add), ALU_PAIR(sz, form, or), ALU_PAIR(sz, form, adc), ALU_PAIR(sz, form, sbb), \
      ALU_PAIR(sz, form, and), ALU_PAIR(sz, form, sub), ALU_PAIR(sz, form, xor), ALU_PAIR(sz, form, cmp) }

static uop_fn *const alu_table[2][5][8][2] = {
    { ALU_ROW(4, rr), ALU_ROW(4, ri), ALU_ROW(4, rm), ALU_ROW(4, mr), ALU_ROW(4, mi) },
    { ALU_ROW(1, rr), ALU_ROW(1, ri), ALU_ROW(1, rm), ALU_ROW(1, mr), ALU_ROW(1, mi) },
};

HANDLER(test4rr) { logic_flags(c, 4, c->r[u->d] & c->r[u->s]); NEXT(); }
HANDLER(test4ri) { logic_flags(c, 4, c->r[u->d] & u->imm); NEXT(); }
HANDLER(test4mr) { MARK(); logic_flags(c, 4, ld32(m, EA()) & c->r[u->s]); NEXT(); }
HANDLER(test4mi) { MARK(); logic_flags(c, 4, ld32(m, EA()) & u->imm); NEXT(); }
HANDLER(test1rr) { logic_flags(c, 1, (uint32_t)R8(u->d) & R8(u->s)); NEXT(); }
HANDLER(test1ri) { logic_flags(c, 1, R8(u->d) & u->imm); NEXT(); }
HANDLER(test1mr) { MARK(); logic_flags(c, 1, ld8(m, EA()) & R8(u->s)); NEXT(); }
HANDLER(test1mi) { MARK(); logic_flags(c, 1, ld8(m, EA()) & u->imm); NEXT(); }

HANDLER(inc4r)
{
    uint32_t a = c->r[u->d], r = a + 1;
    c->lf_cin = get_cf(c);
    lazy(c, LF_INC, 4, r, a);
    c->r[u->d] = r;
    NEXT();
}

HANDLER(dec4r)
{
    uint32_t a = c->r[u->d], r = a - 1;
    c->lf_cin = get_cf(c);
    lazy(c, LF_DEC, 4, r, a);
    c->r[u->d] = r;
    NEXT();
}

HANDLER(inc4m)
{
    MARK();
    if (__builtin_expect(s32_fault_handlers, 0)) TAIL(op_generic);
    uint32_t ad = EA(), a = ld32(m, ad), r = a + 1;
    c->lf_cin = get_cf(c);
    lazy(c, LF_INC, 4, r, a);
    st32(m, ad, r);
    NEXT();
}

HANDLER(dec4m)
{
    MARK();
    if (__builtin_expect(s32_fault_handlers, 0)) TAIL(op_generic);
    uint32_t ad = EA(), a = ld32(m, ad), r = a - 1;
    c->lf_cin = get_cf(c);
    lazy(c, LF_DEC, 4, r, a);
    st32(m, ad, r);
    NEXT();
}

HANDLER(inc4r_nf) { c->r[u->d] += 1; NEXT(); }
HANDLER(dec4r_nf) { c->r[u->d] -= 1; NEXT(); }
HANDLER(inc4m_nf) { MARK(); uint32_t ad = EA(); st32(m, ad, ld32(m, ad) + 1); NEXT(); }
HANDLER(dec4m_nf) { MARK(); uint32_t ad = EA(); st32(m, ad, ld32(m, ad) - 1); NEXT(); }

HANDLER(neg4r)
{
    uint32_t a = c->r[u->d], r = 0 - a;
    lazy(c, LF_SUB, 4, r, 0);
    c->r[u->d] = r;
    NEXT();
}

HANDLER(neg4r_nf) { c->r[u->d] = 0 - c->r[u->d]; NEXT(); }
HANDLER(not4r) { c->r[u->d] = ~c->r[u->d]; NEXT(); }

/* shl (kind 0), shr (1) and sar (2) of a 32-bit value by 1..31 */
static inline __attribute__((always_inline)) uint32_t shift32(struct icpu *c, unsigned kind, uint32_t a,
                                                              uint32_t n, int fl)
{
    uint32_t r, cf, of;
    if (kind == 0) {
        r = a << n;
        cf = (a >> (32 - n)) & 1;
        of = (r >> 31) ^ cf;
    } else if (kind == 1) {
        r = a >> n;
        cf = (a >> (n - 1)) & 1;
        of = a >> 31;
    } else {
        r = (uint32_t)((int32_t)a >> n);
        cf = (uint32_t)((int32_t)a >> (n - 1)) & 1;
        of = 0;
    }
    if (fl) set_szp(c, 4, r, (cf ? F_CF : 0) | (of ? F_OF : 0));
    return r;
}

#define SHIFT_FORMS(nm, kind) \
    HANDLER(nm##4ri) { c->r[u->d] = shift32(c, kind, c->r[u->d], u->imm, 1); NEXT(); } \
    HANDLER(nm##4ri_nf) { c->r[u->d] = shift32(c, kind, c->r[u->d], u->imm, 0); NEXT(); } \
    HANDLER(nm##4rc) \
    { \
        uint32_t n = c->r[R_ECX] & 0x1f; \
        if (n) c->r[u->d] = shift32(c, kind, c->r[u->d], n, 1); \
        NEXT(); \
    } \
    HANDLER(nm##4rc_nf) \
    { \
        uint32_t n = c->r[R_ECX] & 0x1f; \
        if (n) c->r[u->d] = shift32(c, kind, c->r[u->d], n, 0); \
        NEXT(); \
    }

SHIFT_FORMS(shl, 0)
SHIFT_FORMS(shr, 1)
SHIFT_FORMS(sar, 2)

/* one-operand mul/imul/div/idiv on edx:eax; division errors re-run generically to raise #DE */
#define MUL_FORMS(nm, SIGNED) \
    static inline __attribute__((always_inline)) void nm##_do(struct icpu *c, uint32_t src, int fl) \
    { \
        uint64_t r; \
        uint32_t over; \
        if (SIGNED) { \
            int64_t p = (int64_t)(int32_t)c->r[R_EAX] * (int32_t)src; \
            r = (uint64_t)p; \
            over = (int64_t)(int32_t)r != p; \
        } else { \
            r = (uint64_t)c->r[R_EAX] * src; \
            over = (r >> 32) != 0; \
        } \
        c->r[R_EAX] = (uint32_t)r; \
        c->r[R_EDX] = (uint32_t)(r >> 32); \
        if (fl) set_szp(c, 4, (uint32_t)r, over ? (F_CF | F_OF) : 0); \
    } \
    HANDLER(nm##4r) { nm##_do(c, c->r[u->s], 1); NEXT(); } \
    HANDLER(nm##4r_nf) { nm##_do(c, c->r[u->s], 0); NEXT(); } \
    HANDLER(nm##4m) { MARK(); nm##_do(c, ld32(m, EA()), 1); NEXT(); } \
    HANDLER(nm##4m_nf) { MARK(); nm##_do(c, ld32(m, EA()), 0); NEXT(); }

MUL_FORMS(mul1, 0)
MUL_FORMS(imul1, 1)

static inline __attribute__((always_inline)) int div32(struct icpu *c, uint32_t divisor, int is_signed)
{
    uint64_t n = ((uint64_t)c->r[R_EDX] << 32) | c->r[R_EAX];
    if (!is_signed) {
        if (divisor == 0 || (n >> 32) >= divisor) return 0;
        c->r[R_EAX] = (uint32_t)(n / divisor);
        c->r[R_EDX] = (uint32_t)(n % divisor);
        return 1;
    }
    int64_t sn = (int64_t)n, d = (int32_t)divisor;
    if (d == 0 || (sn == INT64_MIN && d == -1)) return 0;
    int64_t q = sn / d;
    if (q > INT32_MAX || q < INT32_MIN) return 0;
    c->r[R_EAX] = (uint32_t)q;
    c->r[R_EDX] = (uint32_t)(sn % d);
    return 1;
}

static __attribute__((noinline)) int op_generic(struct icpu *c, struct uop *u, uint8_t *m);

HANDLER(div4r) { if (!div32(c, c->r[u->s], 0)) TAIL(op_generic); NEXT(); }
HANDLER(idiv4r) { if (!div32(c, c->r[u->s], 1)) TAIL(op_generic); NEXT(); }
HANDLER(div4m) { MARK(); if (!div32(c, ld32(m, EA()), 0)) TAIL(op_generic); NEXT(); }
HANDLER(idiv4m) { MARK(); if (!div32(c, ld32(m, EA()), 1)) TAIL(op_generic); NEXT(); }

HANDLER(imul4rri) { c->r[u->d] = imul2(c, 4, c->r[u->s], u->imm); NEXT(); }
HANDLER(imul4rmi) { MARK(); c->r[u->d] = imul2(c, 4, ld32(m, EA()), u->imm); NEXT(); }
HANDLER(imul4rr) { c->r[u->d] = imul2(c, 4, c->r[u->d], c->r[u->s]); NEXT(); }
HANDLER(imul4rm) { MARK(); c->r[u->d] = imul2(c, 4, c->r[u->d], ld32(m, EA())); NEXT(); }
HANDLER(imul4rri_nf) { c->r[u->d] = c->r[u->s] * u->imm; NEXT(); }
HANDLER(imul4rmi_nf) { MARK(); c->r[u->d] = ld32(m, EA()) * u->imm; NEXT(); }
HANDLER(imul4rr_nf) { c->r[u->d] = c->r[u->d] * c->r[u->s]; NEXT(); }
HANDLER(imul4rm_nf) { MARK(); c->r[u->d] = c->r[u->d] * ld32(m, EA()); NEXT(); }

HANDLER(mov4rr) { c->r[u->d] = c->r[u->s]; NEXT(); }
HANDLER(mov4ri) { c->r[u->d] = u->imm; NEXT(); }
HANDLER(mov4rm) { MARK(); c->r[u->d] = ld32(m, EA()); NEXT(); }
HANDLER(mov4mr) { MARK(); st32(m, EA(), c->r[u->s]); NEXT(); }
HANDLER(mov4mi) { MARK(); st32(m, EA(), u->imm); NEXT(); }
HANDLER(mov2rm) { MARK(); uint32_t v = ld16(m, EA()); c->r[u->d] = (c->r[u->d] & 0xffff0000u) | v; NEXT(); }
HANDLER(mov2mr) { MARK(); st16(m, EA(), c->r[u->s]); NEXT(); }
HANDLER(mov2mi) { MARK(); st16(m, EA(), u->imm); NEXT(); }
HANDLER(mov1rr) { R8(u->d) = R8(u->s); NEXT(); }
HANDLER(mov1ri) { R8(u->d) = (uint8_t)u->imm; NEXT(); }
HANDLER(mov1rm) { MARK(); R8(u->d) = (uint8_t)ld8(m, EA()); NEXT(); }
HANDLER(mov1mr) { MARK(); st8(m, EA(), R8(u->s)); NEXT(); }
HANDLER(mov1mi) { MARK(); st8(m, EA(), u->imm); NEXT(); }
HANDLER(lea4) { c->r[u->d] = EA(); NEXT(); }
HANDLER(movzb4rr) { c->r[u->d] = R8(u->s); NEXT(); }
HANDLER(movzb4rm) { MARK(); c->r[u->d] = ld8(m, EA()); NEXT(); }
HANDLER(movzw4rr) { c->r[u->d] = c->r[u->s] & 0xffff; NEXT(); }
HANDLER(movzw4rm) { MARK(); c->r[u->d] = ld16(m, EA()); NEXT(); }
HANDLER(movsb4rr) { c->r[u->d] = sext8(R8(u->s)); NEXT(); }
HANDLER(movsb4rm) { MARK(); c->r[u->d] = sext8(ld8(m, EA())); NEXT(); }
HANDLER(movsw4rr) { c->r[u->d] = sext16(c->r[u->s] & 0xffff); NEXT(); }
HANDLER(movsw4rm) { MARK(); c->r[u->d] = sext16(ld16(m, EA())); NEXT(); }
HANDLER(xchg4rr) { uint32_t v = c->r[u->d]; c->r[u->d] = c->r[u->s]; c->r[u->s] = v; NEXT(); }
HANDLER(op_cdq) { c->r[R_EDX] = (uint32_t)((int32_t)c->r[R_EAX] >> 31); NEXT(); }
HANDLER(op_cwde) { c->r[R_EAX] = sext16(c->r[R_EAX] & 0xffff); NEXT(); }

HANDLER(push4r)
{
    MARK();
    uint32_t v = c->r[u->s], sp = c->r[R_ESP] - 4;
    st32(m, sp, v);
    c->r[R_ESP] = sp;
    NEXT();
}

HANDLER(push4i)
{
    MARK();
    uint32_t sp = c->r[R_ESP] - 4;
    st32(m, sp, u->imm);
    c->r[R_ESP] = sp;
    NEXT();
}

HANDLER(push4m)
{
    MARK();
    uint32_t v = ld32(m, EA()), sp = c->r[R_ESP] - 4;
    st32(m, sp, v);
    c->r[R_ESP] = sp;
    NEXT();
}

HANDLER(pop4r)
{
    MARK();
    uint32_t sp = c->r[R_ESP], v = ld32(m, sp);
    c->r[R_ESP] = sp + 4;
    c->r[u->d] = v;
    NEXT();
}

HANDLER(op_leave)
{
    MARK();
    uint32_t sp = c->r[R_EBP], v = ld32(m, sp);
    c->r[R_ESP] = sp + 4;
    c->r[R_EBP] = v;
    NEXT();
}

static inline __attribute__((always_inline)) int cc_sub(unsigned cc, unsigned sz, uint32_t a, uint32_t b, uint32_t r)
{
    uint32_t sign = SIGN(sz);
    int v;
    switch (cc >> 1) {
    case 0: v = ((a ^ b) & (a ^ r) & sign) != 0; break;
    case 1: v = a < b; break;
    case 2: v = a == b; break;
    case 3: v = a <= b; break;
    case 4: v = (r & sign) != 0; break;
    case 5: v = parity[r & 0xff] != 0; break;
    case 6: v = (int32_t)sext(a, sz) < (int32_t)sext(b, sz); break;
    default: v = (int32_t)sext(a, sz) <= (int32_t)sext(b, sz); break;
    }
    return v ^ (int)(cc & 1);
}

static inline __attribute__((always_inline)) int cc_logic(unsigned cc, unsigned sz, uint32_t r)
{
    int neg = (r & SIGN(sz)) != 0, v;
    switch (cc >> 1) {
    case 0: case 1: v = 0; break;
    case 2: case 3: v = r == 0; break;
    case 4: case 6: v = neg; break;
    case 5: v = parity[r & 0xff] != 0; break;
    default: v = r == 0 || neg; break;
    }
    return v ^ (int)(cc & 1);
}

#define CC16(X, ...) \
    X(__VA_ARGS__, 0) X(__VA_ARGS__, 1) X(__VA_ARGS__, 2) X(__VA_ARGS__, 3) \
    X(__VA_ARGS__, 4) X(__VA_ARGS__, 5) X(__VA_ARGS__, 6) X(__VA_ARGS__, 7) \
    X(__VA_ARGS__, 8) X(__VA_ARGS__, 9) X(__VA_ARGS__, 10) X(__VA_ARGS__, 11) \
    X(__VA_ARGS__, 12) X(__VA_ARGS__, 13) X(__VA_ARGS__, 14) X(__VA_ARGS__, 15)
#define CC_ROW(p) \
    { p##0, p##1, p##2, p##3, p##4, p##5, p##6, p##7, \
      p##8, p##9, p##10, p##11, p##12, p##13, p##14, p##15 }

static inline __attribute__((always_inline)) int flags_cc(uint32_t f, unsigned cc)
{
    int r;
    switch (cc >> 1) {
    case 0: r = (f & F_OF) != 0; break;
    case 1: r = (f & F_CF) != 0; break;
    case 2: r = (f & F_ZF) != 0; break;
    case 3: r = (f & (F_CF | F_ZF)) != 0; break;
    case 4: r = (f & F_SF) != 0; break;
    case 5: r = (f & F_PF) != 0; break;
    case 6: r = ((f & F_SF) != 0) != ((f & F_OF) != 0); break;
    default: r = (f & F_ZF) || (((f & F_SF) != 0) != ((f & F_OF) != 0)); break;
    }
    return r ^ (int)(cc & 1);
}

/* cond() without materialising the flags; -1 when that would be needed. */
static inline __attribute__((always_inline)) int cond_quick(const struct icpu *c, unsigned cc)
{
    uint32_t res = c->lf_res, op = c->lf_op;
    if (op == LF_NONE) return flags_cc(c->eflags, cc);
    if (op == LF_SUB) return cc_sub(cc, c->lf_size, c->lf_a, lazy_b(c), res);
    if (op == LF_LOGIC) return cc_logic(cc, c->lf_size, res);
    int cf;
    switch (cc >> 1) {
    case 2: return (res == 0) ^ (int)(cc & 1);
    case 4: return ((res & SIGN(c->lf_size)) != 0) ^ (int)(cc & 1);
    case 1:
    case 3:
        if (op == LF_ADD) cf = res < c->lf_a;
        else if (op == LF_INC || op == LF_DEC) cf = c->lf_cin != 0;
        else return -1;
        if ((cc >> 1) == 3) cf = cf || res == 0;
        return cf ^ (int)(cc & 1);
    default:
        return -1;
    }
}

SLOW_HANDLER(jcc_slow)
{
    if (cond(c, u->cc)) GOTO_DIRECT(0, u->br.target);
    GOTO_DIRECT(1, u->next);
}

SLOW_HANDLER(setcc_slow) { R8(u->d) = (uint8_t)cond(c, u->cc); NEXT(); }
SLOW_HANDLER(cmovrr_slow) { if (cond(c, u->cc)) c->r[u->d] = c->r[u->s]; NEXT(); }
SLOW_HANDLER(cmovrm_slow) { MARK(); uint32_t v = ld32(m, EA()); if (cond(c, u->cc)) c->r[u->d] = v; NEXT(); }

#define DEF_JCC(unused, cc) \
    HANDLER(jcc##cc) \
    { \
        int t_ = cond_quick(c, cc); \
        if (__builtin_expect(t_ < 0, 0)) TAIL(jcc_slow); \
        if (t_) GOTO_DIRECT(0, u->br.target); \
        GOTO_DIRECT(1, u->next); \
    }
#define DEF_SETCC(unused, cc) \
    HANDLER(setcc##cc) \
    { \
        int t_ = cond_quick(c, cc); \
        if (__builtin_expect(t_ < 0, 0)) TAIL(setcc_slow); \
        R8(u->d) = (uint8_t)t_; \
        NEXT(); \
    }
#define DEF_CMOV(unused, cc) \
    HANDLER(cmovrr##cc) \
    { \
        int t_ = cond_quick(c, cc); \
        if (__builtin_expect(t_ < 0, 0)) TAIL(cmovrr_slow); \
        if (t_) c->r[u->d] = c->r[u->s]; \
        NEXT(); \
    } \
    HANDLER(cmovrm##cc) \
    { \
        MARK(); \
        uint32_t v = ld32(m, EA()); \
        int t_ = cond_quick(c, cc); \
        if (__builtin_expect(t_ < 0, 0)) TAIL(cmovrm_slow); \
        if (t_) c->r[u->d] = v; \
        NEXT(); \
    }

CC16(DEF_JCC, 0)
CC16(DEF_SETCC, 0)
CC16(DEF_CMOV, 0)

static uop_fn *const jcc_table[16] = CC_ROW(jcc);
static uop_fn *const setcc_table[16] = CC_ROW(setcc);
static uop_fn *const cmovrr_table[16] = CC_ROW(cmovrr);
static uop_fn *const cmovrm_table[16] = CC_ROW(cmovrm);

static const uint16_t cc_reads[8] = {
    F_OF, F_CF, F_ZF, F_CF | F_ZF, F_SF, F_PF, F_SF | F_OF, F_ZF | F_SF | F_OF,
};

/* cmp or test fused with the jcc that ends the block */
#define DEF_FC(form, sz, MK, A, B, cc) \
    HANDLER(fc_##form##_##cc) \
    { \
        MK; \
        uint32_t a = (A), b = (B), r = (a - b) & MASK(sz); \
        lazy(c, LF_SUB, sz, r, a); \
        if (cc_sub(cc, sz, a, b, r)) GOTO_DIRECT(0, u->br.target); \
        GOTO_DIRECT(1, u->next); \
    }
#define DEF_FT(form, sz, MK, A, B, cc) \
    HANDLER(fc_##form##_##cc) \
    { \
        MK; \
        uint32_t r = (A) & (B); \
        logic_flags(c, sz, r); \
        if (cc_logic(cc, sz, r)) GOTO_DIRECT(0, u->br.target); \
        GOTO_DIRECT(1, u->next); \
    }

#define NOMARK ((void)0)
CC16(DEF_FC, c4rr, 4, NOMARK, RG4(u->d), RG4(u->s))
CC16(DEF_FC, c4ri, 4, NOMARK, RG4(u->d), u->imm)
CC16(DEF_FC, c4rm, 4, MARK(), RG4(u->d), MG4(EA()))
CC16(DEF_FC, c4mr, 4, MARK(), MG4(EA()), RG4(u->s))
CC16(DEF_FC, c4mi, 4, MARK(), MG4(EA()), u->imm)
CC16(DEF_FC, c1rr, 1, NOMARK, RG1(u->d), RG1(u->s))
CC16(DEF_FC, c1ri, 1, NOMARK, RG1(u->d), u->imm)
CC16(DEF_FC, c1rm, 1, MARK(), RG1(u->d), MG1(EA()))
CC16(DEF_FC, c1mr, 1, MARK(), MG1(EA()), RG1(u->s))
CC16(DEF_FC, c1mi, 1, MARK(), MG1(EA()), u->imm)
CC16(DEF_FT, t4rr, 4, NOMARK, RG4(u->d), RG4(u->s))
CC16(DEF_FT, t4ri, 4, NOMARK, RG4(u->d), u->imm)
CC16(DEF_FT, t4mr, 4, MARK(), MG4(EA()), RG4(u->s))
CC16(DEF_FT, t4mi, 4, MARK(), MG4(EA()), u->imm)
CC16(DEF_FT, t1rr, 1, NOMARK, (uint32_t)RG1(u->d), RG1(u->s))
CC16(DEF_FT, t1ri, 1, NOMARK, RG1(u->d), u->imm)
CC16(DEF_FT, t1mr, 1, MARK(), MG1(EA()), RG1(u->s))
CC16(DEF_FT, t1mi, 1, MARK(), MG1(EA()), u->imm)

enum {
    FU_C4 = 1, FU_C1 = FU_C4 + 5, FU_T4 = FU_C1 + 5, FU_T1 = FU_T4 + 4, FU_X = FU_T1 + 4,
};

static uop_fn *const fused_table[18][16] = {
    CC_ROW(fc_c4rr_), CC_ROW(fc_c4ri_), CC_ROW(fc_c4rm_), CC_ROW(fc_c4mr_), CC_ROW(fc_c4mi_),
    CC_ROW(fc_c1rr_), CC_ROW(fc_c1ri_), CC_ROW(fc_c1rm_), CC_ROW(fc_c1mr_), CC_ROW(fc_c1mi_),
    CC_ROW(fc_t4rr_), CC_ROW(fc_t4ri_), CC_ROW(fc_t4mr_), CC_ROW(fc_t4mi_),
    CC_ROW(fc_t1rr_), CC_ROW(fc_t1ri_), CC_ROW(fc_t1mr_), CC_ROW(fc_t1mi_),
};

static inline void ras_push(struct ithread *t, uint32_t eip, struct block **slot)
{
    unsigned k = (t->ras_top + 1) & (RAS_SIZE - 1);
    t->ras_top = k;
    t->ras[k].eip = eip;
    t->ras[k].slot = slot;
}

HANDLER(op_jmp) { GOTO_DIRECT(0, u->br.target); }
HANDLER(op_exit) { GOTO_DIRECT(0, u->next); }
HANDLER(op_jmpr) { GOTO_INDIRECT(0, c->r[u->s]); }
HANDLER(op_jmpm) { MARK(); GOTO_INDIRECT(0, ld32(m, EA())); }

HANDLER(op_call)
{
    MARK();
    uint32_t sp = c->r[R_ESP] - 4;
    st32(m, sp, u->next);
    c->r[R_ESP] = sp;
    ras_push(TH(c), u->next, &u->br.chain[1]);
    GOTO_DIRECT(0, u->br.target);
}

HANDLER(op_callr)
{
    MARK();
    uint32_t target = c->r[u->s], sp = c->r[R_ESP] - 4;
    st32(m, sp, u->next);
    c->r[R_ESP] = sp;
    ras_push(TH(c), u->next, &u->br.chain[1]);
    GOTO_INDIRECT(0, target);
}

HANDLER(op_callm)
{
    MARK();
    uint32_t target = ld32(m, EA()), sp = c->r[R_ESP] - 4;
    st32(m, sp, u->next);
    c->r[R_ESP] = sp;
    ras_push(TH(c), u->next, &u->br.chain[1]);
    GOTO_INDIRECT(0, target);
}

HANDLER(op_ret)
{
    MARK();
    uint32_t sp = c->r[R_ESP], target = ld32(m, sp);
    c->r[R_ESP] = sp + 4 + u->imm;
    struct ithread *t = TH(c);
    struct ras_entry *e = &t->ras[t->ras_top];
    t->ras_top = (t->ras_top - 1) & (RAS_SIZE - 1);
    if (__builtin_expect(e->eip == target, 1)) {
        struct block **slot = e->slot;
        struct block *b = *slot;
        if (b && block_ok(b, m)) DISPATCH(b->uops);
        MISS(slot, target);
    }
    GOTO_INDIRECT(0, target);
}

HANDLER(op_jecxz)
{
    if (c->r[R_ECX] == 0) GOTO_DIRECT(0, u->br.target);
    GOTO_DIRECT(1, u->next);
}

HANDLER(op_loop)
{
    if (--c->r[R_ECX] != 0) GOTO_DIRECT(0, u->br.target);
    GOTO_DIRECT(1, u->next);
}

/* SSE fast paths fall back to sse_exec for NaN results, a non-default MXCSR or misaligned operands. */

#define MX_FAST(c) (((c)->mxcsr & 0xe040u) == 0)
#define MX_NODAZ(c) (((c)->mxcsr & 0x0040u) == 0)
#define MX_NEAREST(c) (((c)->mxcsr & 0x6000u) == 0)
#define SSE_SLOW() TAIL(op_sse)

static inline double bits_d(uint64_t v) { double d; memcpy(&d, &v, 8); return d; }
static inline float bits_f(uint32_t v) { float f; memcpy(&f, &v, 4); return f; }

HANDLER(xmov_rr) { c->xmm[u->d] = c->xmm[u->s]; NEXT(); }
HANDLER(xld_u) { MARK(); memcpy(&c->xmm[u->d], m + EA(), 16); NEXT(); }
HANDLER(xst_u) { MARK(); memcpy(m + EA(), &c->xmm[u->s], 16); NEXT(); }

HANDLER(xld_a)
{
    MARK();
    uint32_t a = EA();
    if (a & 15) SSE_SLOW();
    memcpy(&c->xmm[u->d], m + a, 16);
    NEXT();
}

HANDLER(xst_a)
{
    MARK();
    uint32_t a = EA();
    if (a & 15) SSE_SLOW();
    memcpy(m + a, &c->xmm[u->s], 16);
    NEXT();
}

HANDLER(movsd_rr) { c->xmm[u->d].q[0] = c->xmm[u->s].q[0]; NEXT(); }
HANDLER(movsd_rm) { MARK(); uint64_t v = ld64(m, EA()); c->xmm[u->d].q[0] = v; c->xmm[u->d].q[1] = 0; NEXT(); }
HANDLER(movsd_mr) { MARK(); st64(m, EA(), c->xmm[u->s].q[0]); NEXT(); }
HANDLER(movss_rr) { c->xmm[u->d].d[0] = c->xmm[u->s].d[0]; NEXT(); }
HANDLER(movss_rm) { MARK(); uint32_t v = ld32(m, EA()); memset(&c->xmm[u->d], 0, 16); c->xmm[u->d].d[0] = v; NEXT(); }
HANDLER(movss_mr) { MARK(); st32(m, EA(), c->xmm[u->s].d[0]); NEXT(); }
HANDLER(movq_xr) { uint64_t v = c->xmm[u->s].q[0]; c->xmm[u->d].q[0] = v; c->xmm[u->d].q[1] = 0; NEXT(); }
HANDLER(movq_xm) { MARK(); uint64_t v = ld64(m, EA()); c->xmm[u->d].q[0] = v; c->xmm[u->d].q[1] = 0; NEXT(); }
HANDLER(movq_mx) { MARK(); st64(m, EA(), c->xmm[u->s].q[0]); NEXT(); }
HANDLER(movd_xr) { uint32_t v = c->r[u->s]; memset(&c->xmm[u->d], 0, 16); c->xmm[u->d].d[0] = v; NEXT(); }
HANDLER(movd_xm) { MARK(); uint32_t v = ld32(m, EA()); memset(&c->xmm[u->d], 0, 16); c->xmm[u->d].d[0] = v; NEXT(); }
HANDLER(movd_rx) { c->r[u->d] = c->xmm[u->s].d[0]; NEXT(); }
HANDLER(movd_mx) { MARK(); st32(m, EA(), c->xmm[u->s].d[0]); NEXT(); }

#define SD_OP(name, OP) \
    HANDLER(name##_rr) \
    { \
        double r = c->xmm[u->d].fd[0] OP c->xmm[u->s].fd[0]; \
        if (__builtin_expect(MX_FAST(c) && !isnan(r), 1)) { \
            c->xmm[u->d].fd[0] = r; \
            NEXT(); \
        } \
        SSE_SLOW(); \
    } \
    HANDLER(name##_rm) \
    { \
        MARK(); \
        double r = c->xmm[u->d].fd[0] OP bits_d(ld64(m, EA())); \
        if (__builtin_expect(MX_FAST(c) && !isnan(r), 1)) { \
            c->xmm[u->d].fd[0] = r; \
            NEXT(); \
        } \
        SSE_SLOW(); \
    }

#define SS_OP(name, OP) \
    HANDLER(name##_rr) \
    { \
        float r = c->xmm[u->d].f[0] OP c->xmm[u->s].f[0]; \
        if (__builtin_expect(MX_FAST(c) && !isnan(r), 1)) { \
            c->xmm[u->d].f[0] = r; \
            NEXT(); \
        } \
        SSE_SLOW(); \
    } \
    HANDLER(name##_rm) \
    { \
        MARK(); \
        float r = c->xmm[u->d].f[0] OP bits_f(ld32(m, EA())); \
        if (__builtin_expect(MX_FAST(c) && !isnan(r), 1)) { \
            c->xmm[u->d].f[0] = r; \
            NEXT(); \
        } \
        SSE_SLOW(); \
    }

/* movaps/movapd d, t fused with the scalar op on d that follows it */
#define MOV_OP(name, T, LANE, LOAD, OP) \
    HANDLER(m##name##_rr) \
    { \
        xmm_t v = c->xmm[u->t]; \
        T r = v.LANE[0] OP c->xmm[u->s].LANE[0]; \
        if (__builtin_expect(MX_FAST(c) && !isnan(r), 1)) { \
            v.LANE[0] = r; \
            c->xmm[u->d] = v; \
            NEXT(); \
        } \
        c->xmm[u->d] = c->xmm[u->t]; \
        SSE_SLOW(); \
    } \
    HANDLER(m##name##_rm) \
    { \
        MARK(); \
        xmm_t v = c->xmm[u->t]; \
        T r = v.LANE[0] OP LOAD; \
        if (__builtin_expect(MX_FAST(c) && !isnan(r), 1)) { \
            v.LANE[0] = r; \
            c->xmm[u->d] = v; \
            NEXT(); \
        } \
        c->xmm[u->d] = c->xmm[u->t]; \
        SSE_SLOW(); \
    }

#define SD_ALL(name, OP) SD_OP(name, OP) MOV_OP(name, double, fd, bits_d(ld64(m, EA())), OP)
#define SS_ALL(name, OP) SS_OP(name, OP) MOV_OP(name, float, f, bits_f(ld32(m, EA())), OP)

SD_ALL(addsd, +)
SD_ALL(subsd, -)
SD_ALL(mulsd, *)
SD_ALL(divsd, /)
SS_ALL(addss, +)
SS_ALL(subss, -)
SS_ALL(mulss, *)
SS_ALL(divss, /)

static uop_fn *const mov_op_pairs[][2] = {
    {addsd_rr, maddsd_rr}, {addsd_rm, maddsd_rm}, {subsd_rr, msubsd_rr}, {subsd_rm, msubsd_rm},
    {mulsd_rr, mmulsd_rr}, {mulsd_rm, mmulsd_rm}, {divsd_rr, mdivsd_rr}, {divsd_rm, mdivsd_rm},
    {addss_rr, maddss_rr}, {addss_rm, maddss_rm}, {subss_rr, msubss_rr}, {subss_rm, msubss_rm},
    {mulss_rr, mmulss_rr}, {mulss_rm, mmulss_rm}, {divss_rr, mdivss_rr}, {divss_rm, mdivss_rm},
};

static void fuse_moves(struct uop *u, unsigned n)
{
    for (unsigned k = 0; k + 1 < n; ++k) {
        if (u[k].fn != xmov_rr || u[k + 1].d != u[k].d) continue;
        for (unsigned j = 0; j < sizeof(mov_op_pairs) / sizeof(mov_op_pairs[0]); ++j) {
            if (u[k + 1].fn != mov_op_pairs[j][0]) continue;
            int rr = (j & 1) == 0;
            if (!rr && s32_fault_handlers) break;
            u[k + 1].fn = mov_op_pairs[j][1];
            u[k + 1].t = u[k].s;
            if (rr && u[k + 1].s == u[k].d) u[k + 1].s = u[k].s;
            u[k].fn = op_nop;
            break;
        }
    }
}

static inline double daz_d(uint64_t v, uint32_t mx)
{
    if ((mx & 0x40) && !(v & 0x7ff0000000000000ull)) v &= 0x8000000000000000ull;
    return bits_d(v);
}

static inline float daz_f(uint32_t v, uint32_t mx)
{
    if ((mx & 0x40) && !(v & 0x7f800000u)) v &= 0x80000000u;
    return bits_f(v);
}

static inline uint32_t comis_value(double x, double y)
{
    if (isnan(x) || isnan(y)) return F_ZF | F_PF | F_CF;
    if (x < y) return F_CF;
    if (x == y) return F_ZF;
    return 0;
}

#define CMX_SDRR() daz_d(c->xmm[u->d].q[0], c->mxcsr), daz_d(c->xmm[u->s].q[0], c->mxcsr)
#define CMX_SDRM() daz_d(c->xmm[u->d].q[0], c->mxcsr), daz_d(ld64(m, EA()), c->mxcsr)
#define CMX_SSRR() daz_f(c->xmm[u->d].d[0], c->mxcsr), daz_f(c->xmm[u->s].d[0], c->mxcsr)
#define CMX_SSRM() daz_f(c->xmm[u->d].d[0], c->mxcsr), daz_f(ld32(m, EA()), c->mxcsr)

HANDLER(comisd_rr) { interp_set_arith_flags(c, comis_value(CMX_SDRR())); NEXT(); }
HANDLER(comisd_rm) { MARK(); interp_set_arith_flags(c, comis_value(CMX_SDRM())); NEXT(); }
HANDLER(comiss_rr) { interp_set_arith_flags(c, comis_value(CMX_SSRR())); NEXT(); }
HANDLER(comiss_rm) { MARK(); interp_set_arith_flags(c, comis_value(CMX_SSRM())); NEXT(); }

#define DEF_FX(form, MK, ARGS, cc) \
    HANDLER(fc_##form##_##cc) \
    { \
        MK; \
        uint32_t f = comis_value(ARGS()); \
        interp_set_arith_flags(c, f); \
        if (flags_cc(f, cc)) GOTO_DIRECT(0, u->br.target); \
        GOTO_DIRECT(1, u->next); \
    }

CC16(DEF_FX, xsdrr, NOMARK, CMX_SDRR)
CC16(DEF_FX, xsdrm, MARK(), CMX_SDRM)
CC16(DEF_FX, xssrr, NOMARK, CMX_SSRR)
CC16(DEF_FX, xssrm, MARK(), CMX_SSRM)

static uop_fn *const fused_comis[4][16] = {
    CC_ROW(fc_xsdrr_), CC_ROW(fc_xsdrm_), CC_ROW(fc_xssrr_), CC_ROW(fc_xssrm_),
};

HANDLER(cvtsi2sd_rr) { c->xmm[u->d].fd[0] = (double)(int32_t)c->r[u->s]; NEXT(); }
HANDLER(cvtsi2sd_rm) { MARK(); c->xmm[u->d].fd[0] = (double)(int32_t)ld32(m, EA()); NEXT(); }

HANDLER(cvtsi2ss_rr)
{
    if (!MX_NEAREST(c)) SSE_SLOW();
    c->xmm[u->d].f[0] = (float)(int32_t)c->r[u->s];
    NEXT();
}

HANDLER(cvtsi2ss_rm)
{
    MARK();
    if (!MX_NEAREST(c)) SSE_SLOW();
    c->xmm[u->d].f[0] = (float)(int32_t)ld32(m, EA());
    NEXT();
}

static inline uint32_t trunc_i32(double x)
{
    double r = trunc(x);
    return (r >= -0x1p31 && r < 0x1p31) ? (uint32_t)(int32_t)r : 0x80000000u;
}

HANDLER(cvttsd2si_rr) { if (!MX_NODAZ(c)) SSE_SLOW(); c->r[u->d] = trunc_i32(c->xmm[u->s].fd[0]); NEXT(); }
HANDLER(cvttsd2si_rm) { MARK(); if (!MX_NODAZ(c)) SSE_SLOW(); c->r[u->d] = trunc_i32(bits_d(ld64(m, EA()))); NEXT(); }
HANDLER(cvttss2si_rr) { if (!MX_NODAZ(c)) SSE_SLOW(); c->r[u->d] = trunc_i32(c->xmm[u->s].f[0]); NEXT(); }
HANDLER(cvttss2si_rm) { MARK(); if (!MX_NODAZ(c)) SSE_SLOW(); c->r[u->d] = trunc_i32(bits_f(ld32(m, EA()))); NEXT(); }

HANDLER(cvtsd2ss_rr)
{
    double x = c->xmm[u->s].fd[0];
    if (!MX_FAST(c) || isnan(x)) SSE_SLOW();
    c->xmm[u->d].f[0] = (float)x;
    NEXT();
}

HANDLER(cvtsd2ss_rm)
{
    MARK();
    double x = bits_d(ld64(m, EA()));
    if (!MX_FAST(c) || isnan(x)) SSE_SLOW();
    c->xmm[u->d].f[0] = (float)x;
    NEXT();
}

HANDLER(cvtss2sd_rr)
{
    float x = c->xmm[u->s].f[0];
    if (!MX_NODAZ(c) || isnan(x)) SSE_SLOW();
    c->xmm[u->d].fd[0] = (double)x;
    NEXT();
}

HANDLER(cvtss2sd_rm)
{
    MARK();
    float x = bits_f(ld32(m, EA()));
    if (!MX_NODAZ(c) || isnan(x)) SSE_SLOW();
    c->xmm[u->d].fd[0] = (double)x;
    NEXT();
}

#define XLOGIC(name, EXPR) \
    HANDLER(name##_rr) \
    { \
        xmm_t *dv = &c->xmm[u->d]; \
        const xmm_t *sv = &c->xmm[u->s]; \
        for (int k = 0; k < 2; ++k) { \
            uint64_t x = dv->q[k], y = sv->q[k]; \
            dv->q[k] = EXPR; \
        } \
        NEXT(); \
    } \
    HANDLER(name##_rm) \
    { \
        MARK(); \
        uint32_t a = EA(); \
        if (a & 15) SSE_SLOW(); \
        xmm_t *dv = &c->xmm[u->d]; \
        for (int k = 0; k < 2; ++k) { \
            uint64_t x = dv->q[k], y = ld64(m, a + 8 * (uint32_t)k); \
            dv->q[k] = EXPR; \
        } \
        NEXT(); \
    }

#define LOAD_A16(var) do { \
    uint32_t ad_ = EA(); \
    if (ad_ & 15) SSE_SLOW(); \
    memcpy(&(var), m + ad_, 16); \
} while (0)

#define PACKED_OP(name, LANE, N, OP) \
    static inline __attribute__((always_inline)) int name##_do(struct icpu *c, xmm_t *d, const xmm_t *s) \
    { \
        xmm_t r; \
        int bad = 0; \
        for (int k = 0; k < N; ++k) { \
            r.LANE[k] = d->LANE[k] OP s->LANE[k]; \
            bad |= isnan(r.LANE[k]); \
        } \
        if (bad || !MX_FAST(c)) return 0; \
        *d = r; \
        return 1; \
    } \
    HANDLER(name##_rr) \
    { \
        xmm_t s = c->xmm[u->s]; \
        if (!name##_do(c, &c->xmm[u->d], &s)) SSE_SLOW(); \
        NEXT(); \
    } \
    HANDLER(name##_rm) \
    { \
        MARK(); \
        xmm_t s; \
        LOAD_A16(s); \
        if (!name##_do(c, &c->xmm[u->d], &s)) SSE_SLOW(); \
        NEXT(); \
    }

PACKED_OP(addps, f, 4, +)
PACKED_OP(subps, f, 4, -)
PACKED_OP(mulps, f, 4, *)
PACKED_OP(divps, f, 4, /)
PACKED_OP(addpd, fd, 2, +)
PACKED_OP(subpd, fd, 2, -)
PACKED_OP(mulpd, fd, 2, *)
PACKED_OP(divpd, fd, 2, /)

#define SHUF_OP(name, BODY) \
    static inline __attribute__((always_inline)) void name##_do(xmm_t *d, const xmm_t *s, unsigned imm) \
    { \
        xmm_t r; \
        BODY; \
        *d = r; \
    } \
    HANDLER(name##_rr) \
    { \
        xmm_t s = c->xmm[u->s]; \
        name##_do(&c->xmm[u->d], &s, u->imm); \
        NEXT(); \
    } \
    HANDLER(name##_rm) \
    { \
        MARK(); \
        xmm_t s; \
        LOAD_A16(s); \
        name##_do(&c->xmm[u->d], &s, u->imm); \
        NEXT(); \
    }

SHUF_OP(shufps, r.d[0] = d->d[imm & 3]; r.d[1] = d->d[(imm >> 2) & 3];
        r.d[2] = s->d[(imm >> 4) & 3]; r.d[3] = s->d[(imm >> 6) & 3])
SHUF_OP(shufpd, r.q[0] = d->q[imm & 1]; r.q[1] = s->q[(imm >> 1) & 1])
SHUF_OP(pshufd, for (unsigned k = 0; k < 4; k++) r.d[k] = s->d[(imm >> (2 * k)) & 3])
SHUF_OP(pshuflw, r = *s; for (unsigned k = 0; k < 4; k++) r.w[k] = s->w[(imm >> (2 * k)) & 3])
SHUF_OP(pshufhw, r = *s; for (unsigned k = 0; k < 4; k++) r.w[4 + k] = s->w[4 + ((imm >> (2 * k)) & 3)])

HANDLER(cvtdq2ps_rr)
{
    if (!MX_NEAREST(c)) SSE_SLOW();
    xmm_t s = c->xmm[u->s], *d = &c->xmm[u->d];
    for (int k = 0; k < 4; ++k) d->f[k] = (float)(int32_t)s.d[k];
    NEXT();
}

HANDLER(cvtdq2ps_rm)
{
    MARK();
    if (!MX_NEAREST(c)) SSE_SLOW();
    xmm_t s, *d = &c->xmm[u->d];
    LOAD_A16(s);
    for (int k = 0; k < 4; ++k) d->f[k] = (float)(int32_t)s.d[k];
    NEXT();
}

HANDLER(cvttps2dq_rr)
{
    if (!MX_NODAZ(c)) SSE_SLOW();
    xmm_t s = c->xmm[u->s], *d = &c->xmm[u->d];
    for (int k = 0; k < 4; ++k) d->d[k] = trunc_i32(s.f[k]);
    NEXT();
}

HANDLER(cvttps2dq_rm)
{
    MARK();
    if (!MX_NODAZ(c)) SSE_SLOW();
    xmm_t s, *d = &c->xmm[u->d];
    LOAD_A16(s);
    for (int k = 0; k < 4; ++k) d->d[k] = trunc_i32(s.f[k]);
    NEXT();
}

HANDLER(vint_rr)
{
    xmm_t s = c->xmm[u->s];
    u->vx.fn(&c->xmm[u->d], &s, 16);
    NEXT();
}

HANDLER(vint_rm)
{
    MARK();
    uint32_t a = EA();
    if (a & 15) interp_raise(c, EXC_GP, 0);
    xmm_t s;
    memcpy(&s, m + a, 16);
    u->vx.fn(&c->xmm[u->d], &s, 16);
    NEXT();
}

XLOGIC(xand, x & y)
XLOGIC(xandn, ~x & y)
XLOGIC(xor_, x | y)
XLOGIC(xxor, x ^ y)

struct binfo {
    uop_fn *nf;
    uint16_t rd;
    uint16_t wr;
    uint16_t may;
    uint8_t fuse;
    uint8_t jcc;
};

enum { SEL_NORMAL, SEL_END, SEL_SKIP };

static uint8_t r8off(unsigned k)
{
    return (uint8_t)(k < 4 ? 4 * k : 4 * (k - 4) + 1);
}

static int mem_operand(struct uop *u, const struct insn *in)
{
    if (in->seg == S_FS || in->seg == S_GS) return 0;
    u->bx = in->base == 0xff ? 8 : in->base;
    u->ix = in->index == 0xff ? 8 : in->index;
    u->sc = in->scale;
    u->disp = in->disp;
    return 1;
}

static int sel_alu(struct uop *u, struct binfo *bi, const struct insn *in, unsigned k, unsigned sz, unsigned form)
{
    unsigned z = sz == 1;
    u->fn = alu_table[z][form][k][0];
    bi->nf = alu_table[z][form][k][1];
    bi->wr = F_ARITH;
    bi->rd = (k == 2 || k == 3) ? F_CF : 0;
    if (k == 7) {
        if (form == FM_RR || form == FM_RI) bi->nf = op_nop;
        bi->fuse = (uint8_t)((z ? FU_C1 : FU_C4) + form);
    } else if (form == FM_MR || form == FM_MI) {
        u->in = *in;
    }
    return SEL_NORMAL;
}

static int sel_test(struct uop *u, struct binfo *bi, unsigned sz, unsigned form)
{
    static uop_fn *const fns[2][4] = {
        {test4rr, test4ri, test4mr, test4mi}, {test1rr, test1ri, test1mr, test1mi},
    };
    unsigned z = sz == 1;
    u->fn = fns[z][form];
    bi->wr = F_ARITH;
    if (form <= 1) bi->nf = op_nop;
    bi->fuse = (uint8_t)((z ? FU_T1 : FU_T4) + form);
    return SEL_NORMAL;
}

static int sel_branch(struct uop *u, uop_fn *fn, uint32_t target)
{
    u->fn = fn;
    u->br.target = target;
    return SEL_END;
}

static int sel_sse(struct uop *u, struct binfo *bi, const struct insn *in)
{
    if ((in->pfx & PFX_LOCK) || in->op >= 0x300) return 0;
    unsigned b = in->op >= 0x200 ? 0x100 : in->op & 0xff;
    int p = (in->pfx & PFX_F3) ? 3 : (in->pfx & PFX_F2) ? 2 : (in->pfx & PFX_66) ? 1 : 0;
    int reg = in->mod == 3;
    if (!in->has_modrm || (!reg && !mem_operand(u, in))) return 0;
    uint8_t R = in->reg, M = in->rm;
    uop_fn *fn = NULL;
    u->d = R;
    u->s = M;
    switch (b) {
    case 0x10:
        if (p <= 1) fn = reg ? xmov_rr : xld_u;
        else if (p == 2) fn = reg ? movsd_rr : movsd_rm;
        else fn = reg ? movss_rr : movss_rm;
        break;
    case 0x11:
        u->d = M;
        u->s = R;
        if (p <= 1) fn = reg ? xmov_rr : xst_u;
        else if (p == 2) fn = reg ? movsd_rr : movsd_mr;
        else fn = reg ? movss_rr : movss_mr;
        break;
    case 0x28:
        if (p <= 1) fn = reg ? xmov_rr : xld_a;
        break;
    case 0x29:
        u->d = M;
        u->s = R;
        if (p <= 1) fn = reg ? xmov_rr : xst_a;
        break;
    case 0x6f:
        if (p == 1) fn = reg ? xmov_rr : xld_a;
        else if (p == 3) fn = reg ? xmov_rr : xld_u;
        break;
    case 0x7f:
        u->d = M;
        u->s = R;
        if (p == 1) fn = reg ? xmov_rr : xst_a;
        else if (p == 3) fn = reg ? xmov_rr : xst_u;
        break;
    case 0x58: {
        static uop_fn *const fns[4][2] = {{addps_rr, addps_rm}, {addpd_rr, addpd_rm}, {addsd_rr, addsd_rm}, {addss_rr, addss_rm}};
        fn = fns[p][!reg];
        break;
    }
    case 0x59: {
        static uop_fn *const fns[4][2] = {{mulps_rr, mulps_rm}, {mulpd_rr, mulpd_rm}, {mulsd_rr, mulsd_rm}, {mulss_rr, mulss_rm}};
        fn = fns[p][!reg];
        break;
    }
    case 0x5c: {
        static uop_fn *const fns[4][2] = {{subps_rr, subps_rm}, {subpd_rr, subpd_rm}, {subsd_rr, subsd_rm}, {subss_rr, subss_rm}};
        fn = fns[p][!reg];
        break;
    }
    case 0x5e: {
        static uop_fn *const fns[4][2] = {{divps_rr, divps_rm}, {divpd_rr, divpd_rm}, {divsd_rr, divsd_rm}, {divss_rr, divss_rm}};
        fn = fns[p][!reg];
        break;
    }
    case 0x5b:
        if (p == 0) fn = reg ? cvtdq2ps_rr : cvtdq2ps_rm;
        else if (p == 3) fn = reg ? cvttps2dq_rr : cvttps2dq_rm;
        break;
    case 0xc6:
        if (p <= 1) fn = p ? (reg ? shufpd_rr : shufpd_rm) : (reg ? shufps_rr : shufps_rm);
        u->imm = in->imm & 0xff;
        break;
    case 0x70:
        if (p == 1) fn = reg ? pshufd_rr : pshufd_rm;
        else if (p == 2) fn = reg ? pshuflw_rr : pshuflw_rm;
        else if (p == 3) fn = reg ? pshufhw_rr : pshufhw_rm;
        u->imm = in->imm & 0xff;
        break;
    case 0x2e:
    case 0x2f:
        fn = p == 1 ? (reg ? comisd_rr : comisd_rm) : p == 0 ? (reg ? comiss_rr : comiss_rm) : NULL;
        if (fn) {
            bi->wr = F_ARITH;
            bi->fuse = (uint8_t)(FU_X + (p == 0) * 2 + !reg);
        }
        break;
    case 0x2a:
        fn = p == 2 ? (reg ? cvtsi2sd_rr : cvtsi2sd_rm) : p == 3 ? (reg ? cvtsi2ss_rr : cvtsi2ss_rm) : NULL;
        break;
    case 0x2c:
        fn = p == 2 ? (reg ? cvttsd2si_rr : cvttsd2si_rm) : p == 3 ? (reg ? cvttss2si_rr : cvttss2si_rm) : NULL;
        break;
    case 0x5a:
        fn = p == 2 ? (reg ? cvtsd2ss_rr : cvtsd2ss_rm) : p == 3 ? (reg ? cvtss2sd_rr : cvtss2sd_rm) : NULL;
        break;
    case 0x54: if (p <= 1) fn = reg ? xand_rr : xand_rm; break;
    case 0x55: if (p <= 1) fn = reg ? xandn_rr : xandn_rm; break;
    case 0x56: if (p <= 1) fn = reg ? xor__rr : xor__rm; break;
    case 0x57: if (p <= 1) fn = reg ? xxor_rr : xxor_rm; break;
    case 0xdb: if (p == 1) fn = reg ? xand_rr : xand_rm; break;
    case 0xdf: if (p == 1) fn = reg ? xandn_rr : xandn_rm; break;
    case 0xeb: if (p == 1) fn = reg ? xor__rr : xor__rm; break;
    case 0xef: if (p == 1) fn = reg ? xxor_rr : xxor_rm; break;
    case 0x6e:
        if (p == 1) fn = reg ? movd_xr : movd_xm;
        break;
    case 0x7e:
        if (p == 1) {
            u->d = M;
            u->s = R;
            fn = reg ? movd_rx : movd_mx;
        } else if (p == 3) {
            fn = reg ? movq_xr : movq_xm;
        }
        break;
    case 0xd6:
        if (p == 1) {
            u->d = M;
            u->s = R;
            fn = reg ? movq_xr : movq_mx;
        }
        break;
    default:
        break;
    }
    if (!fn) {
        sse_vop f = sse_xmm_int_op(in);
        if (!f) return 0;
        u->fn = reg ? vint_rr : vint_rm;
        u->vx.fn = f;
        return 1;
    }
    u->fn = fn;
    u->in = *in;
    return 1;
}

/* the arithmetic flags an instruction exec() runs reads and always writes; unlisted ones read them all */
static void generic_flags(const struct insn *in, struct binfo *bi)
{
    unsigned op = in->op, r = in->reg;
    uint16_t rd = F_ARITH, wr = 0;
    const uint16_t szapc = F_SF | F_ZF | F_AF | F_PF | F_CF;
    if (op < 0x40 && (op & 7) < 6) {
        unsigned k = op >> 3;
        rd = (k == 2 || k == 3) ? F_CF : 0;
        wr = F_ARITH;
    } else if (op >= 0x200) {
        rd = 0;
    } else if (op >= 0x100) {
        if ((op >= 0x140 && op <= 0x14f) || (op >= 0x190 && op <= 0x19f)) {
            rd = cc_reads[(op & 15) >> 1];
        } else if ((op >= 0x110 && op <= 0x13f) || (op >= 0x150 && op <= 0x17f) || op >= 0x1c8) {
            rd = 0;
            if (op == 0x12e || op == 0x12f) wr = F_ARITH;
        } else {
            switch (op) {
            case 0x1a0: case 0x1a1: case 0x1a2: case 0x1a5: case 0x1a8: case 0x1a9: case 0x1ad: case 0x1ae:
            case 0x1af: case 0x1b6: case 0x1b7: case 0x1be: case 0x1bf: case 0x1c0: case 0x1c1:
                rd = 0;
                break;
            case 0x1c7:
                rd = 0, wr = r == 1 ? F_ZF : 0;
                break;
            case 0x1a3: case 0x1ab: case 0x1b3: case 0x1bb: case 0x1ba:
                rd = 0, wr = F_CF;
                break;
            case 0x1a4: case 0x1ac:
                rd = 0, wr = (in->imm & 0x1f) ? F_ARITH : 0;
                break;
            case 0x1b0: case 0x1b1: case 0x1b8:
                rd = 0, wr = F_ARITH;
                break;
            case 0x1bc: case 0x1bd:
                rd = 0, wr = F_ZF;
                break;
            default:
                break;
            }
        }
    } else if (op >= 0x40 && op <= 0x4f) {
        rd = 0, wr = F_ARITH & ~F_CF;
    } else if ((op >= 0x50 && op <= 0x61) || (op >= 0x86 && op <= 0x99) || (op >= 0xa0 && op <= 0xa5) ||
               (op >= 0xaa && op <= 0xad) || (op >= 0xb0 && op <= 0xbf) || (op >= 0xfa && op <= 0xfd)) {
        rd = 0;
    } else {
        switch (op) {
        case 0x68: case 0x69: case 0x6a: case 0x6b: case 0x9b: case 0xc6: case 0xc7: case 0xc8: case 0xc9:
        case 0xd4: case 0xd5: case 0xd7:
            rd = 0;
            break;
        case 0x80: case 0x81: case 0x82: case 0x83:
            rd = (r == 2 || r == 3) ? F_CF : 0, wr = F_ARITH;
            break;
        case 0x84: case 0x85: case 0xa8: case 0xa9:
            rd = 0, wr = F_ARITH;
            break;
        case 0x9d:
            rd = 0, wr = F_ARITH;
            break;
        case 0x9e:
            rd = 0, wr = szapc;
            break;
        case 0x9f:
            rd = szapc;
            break;
        case 0xa6: case 0xa7: case 0xae: case 0xaf:
            rd = 0, wr = (in->pfx & (PFX_F2 | PFX_F3)) ? 0 : F_ARITH;
            break;
        case 0xc0: case 0xc1: case 0xd0: case 0xd1: case 0xd2: case 0xd3: {
            unsigned count = op <= 0xc1 ? (in->imm & 0x1f) : op <= 0xd1 ? 1 : 0;
            rd = (r == 2 || r == 3) ? F_CF : 0;
            if (count) wr = r <= 1 ? (F_CF | F_OF) : r >= 4 ? F_ARITH : 0;
            break;
        }
        case 0xd6:
            rd = F_CF;
            break;
        case 0xf5:
            rd = F_CF, wr = F_CF;
            break;
        case 0xf8: case 0xf9:
            rd = 0, wr = F_CF;
            break;
        case 0xf6: case 0xf7:
            rd = 0, wr = (r <= 1 || r == 3) ? F_ARITH : 0;
            break;
        case 0xfe: case 0xff:
            if (r <= 1) rd = 0, wr = F_ARITH & ~F_CF;
            else if (op == 0xff && r == 6) rd = 0;
            break;
        default:
            break;
        }
    }
    bi->rd = rd;
    bi->wr = wr;
}

static int select_uop(struct uop *u, struct binfo *bi, const struct insn *in)
{
    unsigned op = in->op;
    unsigned osz = (in->pfx & PFX_66) ? 2 : 4;
    int lock = (in->pfx & PFX_LOCK) != 0;
    int reg = in->has_modrm && in->mod == 3;
    uint8_t R = in->reg, M = in->rm;
    memset(bi, 0, sizeof(*bi));

    if (op >= 0x100) {
        if (lock) goto generic;
        if (!two_byte_integer(op)) {
            if (sel_sse(u, bi, in)) return SEL_NORMAL;
            u->fn = op_sse;
            u->in = *in;
            return SEL_NORMAL;
        }
        if (op >= 0x180 && op <= 0x18f) {
            if (osz == 2) goto generic_end;
            u->cc = (uint8_t)(op & 15);
            bi->rd = cc_reads[(op & 15) >> 1];
            bi->jcc = 1;
            return sel_branch(u, jcc_table[op & 15], in->next + in->imm);
        }
        if (op >= 0x190 && op <= 0x19f) {
            if (!reg) goto generic;
            u->fn = setcc_table[op & 15];
            u->cc = (uint8_t)(op & 15);
            u->d = r8off(M);
            bi->rd = cc_reads[(op & 15) >> 1];
            return SEL_NORMAL;
        }
        if (op >= 0x140 && op <= 0x14f) {
            if (osz == 2 || (!reg && !mem_operand(u, in))) goto generic;
            u->fn = reg ? cmovrr_table[op & 15] : cmovrm_table[op & 15];
            u->cc = (uint8_t)(op & 15);
            u->d = R;
            u->s = M;
            bi->rd = cc_reads[(op & 15) >> 1];
            return SEL_NORMAL;
        }
        if (op >= 0x119 && op <= 0x11f) return SEL_SKIP;
        switch (op) {
        case 0x1b6: case 0x1b7: case 0x1be: case 0x1bf: {
            static uop_fn *const fns[4][2] = {
                {movzb4rr, movzb4rm}, {movzw4rr, movzw4rm}, {movsb4rr, movsb4rm}, {movsw4rr, movsw4rm},
            };
            unsigned kind = (op == 0x1b6) ? 0 : (op == 0x1b7) ? 1 : (op == 0x1be) ? 2 : 3;
            if (osz == 2 || (!reg && !mem_operand(u, in))) goto generic;
            u->fn = fns[kind][!reg];
            u->d = R;
            u->s = (kind & 1) ? M : r8off(M);
            return SEL_NORMAL;
        }
        case 0x1af:
            if (osz == 2 || (!reg && !mem_operand(u, in))) goto generic;
            u->fn = reg ? imul4rr : imul4rm;
            bi->nf = reg ? imul4rr_nf : imul4rm_nf;
            bi->wr = F_ARITH;
            u->d = R;
            u->s = M;
            return SEL_NORMAL;
        default:
            goto generic;
        }
    }

    if (lock) goto generic;

    if (op < 0x40 && (op & 7) < 6) {
        unsigned k = op >> 3, form = op & 7;
        unsigned sz = (form & 1) ? osz : 1;
        if (sz == 2) goto generic;
        if (form <= 1) {
            if (reg) {
                u->d = sz == 1 ? r8off(M) : M;
                u->s = sz == 1 ? r8off(R) : R;
                return sel_alu(u, bi, in, k, sz, FM_RR);
            }
            if (!mem_operand(u, in)) goto generic;
            u->s = sz == 1 ? r8off(R) : R;
            return sel_alu(u, bi, in, k, sz, FM_MR);
        }
        if (form <= 3) {
            u->d = sz == 1 ? r8off(R) : R;
            if (reg) {
                u->s = sz == 1 ? r8off(M) : M;
                return sel_alu(u, bi, in, k, sz, FM_RR);
            }
            if (!mem_operand(u, in)) goto generic;
            return sel_alu(u, bi, in, k, sz, FM_RM);
        }
        if (form == 4) {
            u->d = 0;
            u->imm = in->imm & 0xff;
            return sel_alu(u, bi, in, k, 1, FM_RI);
        }
        if (osz == 2) goto generic;
        u->d = R_EAX;
        u->imm = in->imm;
        return sel_alu(u, bi, in, k, 4, FM_RI);
    }

    switch (op) {
    case 0x40: case 0x41: case 0x42: case 0x43: case 0x44: case 0x45: case 0x46: case 0x47:
    case 0x48: case 0x49: case 0x4a: case 0x4b: case 0x4c: case 0x4d: case 0x4e: case 0x4f:
        if (osz == 2) goto generic;
        u->d = (uint8_t)(op & 7);
        u->fn = op < 0x48 ? inc4r : dec4r;
        bi->nf = op < 0x48 ? inc4r_nf : dec4r_nf;
        bi->wr = F_ARITH & ~F_CF;
        return SEL_NORMAL;
    case 0x50: case 0x51: case 0x52: case 0x53: case 0x54: case 0x55: case 0x56: case 0x57:
        if (osz == 2) goto generic;
        u->fn = push4r;
        u->s = (uint8_t)(op & 7);
        return SEL_NORMAL;
    case 0x58: case 0x59: case 0x5a: case 0x5b: case 0x5c: case 0x5d: case 0x5e: case 0x5f:
        if (osz == 2) goto generic;
        u->fn = pop4r;
        u->d = (uint8_t)(op & 7);
        return SEL_NORMAL;
    case 0x68:
    case 0x6a:
        if (osz == 2) goto generic;
        u->fn = push4i;
        u->imm = op == 0x6a ? sext8(in->imm) : in->imm;
        return SEL_NORMAL;
    case 0x69:
    case 0x6b:
        if (osz == 2 || (!reg && !mem_operand(u, in))) goto generic;
        u->fn = reg ? imul4rri : imul4rmi;
        bi->nf = reg ? imul4rri_nf : imul4rmi_nf;
        bi->wr = F_ARITH;
        u->d = R;
        u->s = M;
        u->imm = op == 0x6b ? sext8(in->imm) : in->imm;
        return SEL_NORMAL;
    case 0x70: case 0x71: case 0x72: case 0x73: case 0x74: case 0x75: case 0x76: case 0x77:
    case 0x78: case 0x79: case 0x7a: case 0x7b: case 0x7c: case 0x7d: case 0x7e: case 0x7f:
        u->cc = (uint8_t)(op & 15);
        bi->rd = cc_reads[(op & 15) >> 1];
        bi->jcc = 1;
        return sel_branch(u, jcc_table[op & 15], in->next + sext8(in->imm));
    case 0x80: case 0x81: case 0x82: case 0x83: {
        unsigned sz = (op == 0x81 || op == 0x83) ? osz : 1;
        if (sz == 2) goto generic;
        u->imm = op == 0x83 ? sext8(in->imm) : in->imm & MASK(sz);
        if (reg) {
            u->d = sz == 1 ? r8off(M) : M;
            return sel_alu(u, bi, in, R, sz, FM_RI);
        }
        if (!mem_operand(u, in)) goto generic;
        return sel_alu(u, bi, in, R, sz, FM_MI);
    }
    case 0x84: case 0x85: {
        unsigned sz = op == 0x85 ? osz : 1;
        if (sz == 2) goto generic;
        u->s = sz == 1 ? r8off(R) : R;
        if (reg) {
            u->d = sz == 1 ? r8off(M) : M;
            return sel_test(u, bi, sz, 0);
        }
        if (!mem_operand(u, in)) goto generic;
        return sel_test(u, bi, sz, 2);
    }
    case 0x87:
        if (osz == 2 || !reg) goto generic;
        u->fn = xchg4rr;
        u->d = R;
        u->s = M;
        return SEL_NORMAL;
    case 0x88: case 0x8a:
        if (reg) {
            u->fn = mov1rr;
            u->d = r8off(op == 0x88 ? M : R);
            u->s = r8off(op == 0x88 ? R : M);
            return SEL_NORMAL;
        }
        if (!mem_operand(u, in)) goto generic;
        u->fn = op == 0x88 ? mov1mr : mov1rm;
        u->d = u->s = r8off(R);
        return SEL_NORMAL;
    case 0x89: case 0x8b:
        if (reg) {
            if (osz == 2) goto generic;
            u->fn = mov4rr;
            u->d = op == 0x89 ? M : R;
            u->s = op == 0x89 ? R : M;
            return SEL_NORMAL;
        }
        if (!mem_operand(u, in)) goto generic;
        if (osz == 2) u->fn = op == 0x89 ? mov2mr : mov2rm;
        else u->fn = op == 0x89 ? mov4mr : mov4rm;
        u->d = u->s = R;
        return SEL_NORMAL;
    case 0x8d:
        if (reg || osz == 2) goto generic;
        u->fn = lea4;
        u->d = R;
        u->bx = in->base == 0xff ? 8 : in->base;
        u->ix = in->index == 0xff ? 8 : in->index;
        u->sc = in->scale;
        u->disp = in->disp;
        return SEL_NORMAL;
    case 0x90:
        return SEL_SKIP;
    case 0x91: case 0x92: case 0x93: case 0x94: case 0x95: case 0x96: case 0x97:
        if (osz == 2) goto generic;
        u->fn = xchg4rr;
        u->d = R_EAX;
        u->s = (uint8_t)(op & 7);
        return SEL_NORMAL;
    case 0x98:
        if (osz == 2) goto generic;
        u->fn = op_cwde;
        return SEL_NORMAL;
    case 0x99:
        if (osz == 2) goto generic;
        u->fn = op_cdq;
        return SEL_NORMAL;
    case 0xa0: case 0xa1: case 0xa2: case 0xa3:
        if (in->seg == S_FS || in->seg == S_GS) goto generic;
        u->bx = u->ix = 8;
        u->disp = (int32_t)in->imm;
        u->d = u->s = 0;
        if (op == 0xa0) u->fn = mov1rm;
        else if (op == 0xa2) u->fn = mov1mr;
        else if (op == 0xa1) u->fn = osz == 2 ? mov2rm : mov4rm;
        else u->fn = osz == 2 ? mov2mr : mov4mr;
        return SEL_NORMAL;
    case 0xa8:
        u->d = 0;
        u->imm = in->imm & 0xff;
        return sel_test(u, bi, 1, 1);
    case 0xa9:
        if (osz == 2) goto generic;
        u->d = R_EAX;
        u->imm = in->imm;
        return sel_test(u, bi, 4, 1);
    case 0xb0: case 0xb1: case 0xb2: case 0xb3: case 0xb4: case 0xb5: case 0xb6: case 0xb7:
        u->fn = mov1ri;
        u->d = r8off(op & 7);
        u->imm = in->imm & 0xff;
        return SEL_NORMAL;
    case 0xb8: case 0xb9: case 0xba: case 0xbb: case 0xbc: case 0xbd: case 0xbe: case 0xbf:
        if (osz == 2) goto generic;
        u->fn = mov4ri;
        u->d = (uint8_t)(op & 7);
        u->imm = in->imm;
        return SEL_NORMAL;
    case 0xc1: case 0xd1: {
        unsigned count = (op == 0xc1 ? in->imm : 1) & 0x1f;
        if (osz == 2 || !reg) goto generic;
        if (R != 4 && R != 5 && R != 6 && R != 7) goto generic;
        if (!count) return SEL_SKIP;
        u->d = M;
        u->imm = count;
        u->fn = R == 5 ? shr4ri : R == 7 ? sar4ri : shl4ri;
        bi->nf = R == 5 ? shr4ri_nf : R == 7 ? sar4ri_nf : shl4ri_nf;
        bi->wr = F_ARITH;
        return SEL_NORMAL;
    }
    case 0xd3:
        if (osz == 2 || !reg || (R != 4 && R != 5 && R != 6 && R != 7)) goto generic;
        u->d = M;
        u->fn = R == 5 ? shr4rc : R == 7 ? sar4rc : shl4rc;
        bi->nf = R == 5 ? shr4rc_nf : R == 7 ? sar4rc_nf : shl4rc_nf;
        bi->may = F_ARITH;
        return SEL_NORMAL;
    case 0xc2:
    case 0xc3:
        u->fn = op_ret;
        u->imm = op == 0xc2 ? (in->imm & 0xffff) : 0;
        return SEL_END;
    case 0xc6:
        u->imm = in->imm & 0xff;
        if (reg) {
            u->fn = mov1ri;
            u->d = r8off(M);
            return SEL_NORMAL;
        }
        if (!mem_operand(u, in)) goto generic;
        u->fn = mov1mi;
        return SEL_NORMAL;
    case 0xc7:
        u->imm = in->imm;
        if (reg) {
            if (osz == 2) goto generic;
            u->fn = mov4ri;
            u->d = M;
            return SEL_NORMAL;
        }
        if (!mem_operand(u, in)) goto generic;
        u->fn = osz == 2 ? mov2mi : mov4mi;
        return SEL_NORMAL;
    case 0xc9:
        if (osz == 2) goto generic;
        u->fn = op_leave;
        return SEL_NORMAL;
    case 0xd8: case 0xd9: case 0xda: case 0xdb: case 0xdc: case 0xdd: case 0xde: case 0xdf:
        u->fn = op_x87;
        u->in = *in;
        if (in->mod == 3 && (op == 0xda || op == 0xdb) && R <= 3) bi->rd = F_CF | F_ZF | F_PF;
        else if (in->mod == 3 && (op == 0xdb || op == 0xdf) && (R == 5 || R == 6)) bi->wr = F_ARITH;
        return SEL_NORMAL;
    case 0xe2:
        return sel_branch(u, op_loop, in->next + sext8(in->imm));
    case 0xe3:
        return sel_branch(u, op_jecxz, in->next + sext8(in->imm));
    case 0xe8:
        if (osz == 2) goto generic_end;
        if (!in->imm) { /* call 1f; 1: pop, which position-independent code finds its own address with */
            u->fn = push4i;
            u->imm = in->next;
            bi->rd = 0;
            return SEL_NORMAL;
        }
        return sel_branch(u, op_call, in->next + in->imm);
    case 0xe9:
        if (osz == 2) goto generic_end;
        return sel_branch(u, op_jmp, in->next + in->imm);
    case 0xeb:
        return sel_branch(u, op_jmp, in->next + sext8(in->imm));
    case 0xf6: case 0xf7: {
        unsigned sz = op == 0xf7 ? osz : 1;
        if (sz == 2) goto generic;
        if (R <= 1) {
            u->imm = in->imm & MASK(sz);
            if (reg) {
                u->d = sz == 1 ? r8off(M) : M;
                return sel_test(u, bi, sz, 1);
            }
            if (!mem_operand(u, in)) goto generic;
            return sel_test(u, bi, sz, 3);
        }
        if (sz != 4) goto generic;
        if (R >= 4) {
            static uop_fn *const fns[4][2][2] = {
                {{mul14r, mul14r_nf}, {mul14m, mul14m_nf}}, {{imul14r, imul14r_nf}, {imul14m, imul14m_nf}},
                {{div4r, NULL}, {div4m, NULL}}, {{idiv4r, NULL}, {idiv4m, NULL}},
            };
            if (!reg && !mem_operand(u, in)) goto generic;
            u->s = M;
            u->fn = fns[R - 4][!reg][0];
            bi->nf = fns[R - 4][!reg][1];
            if (R < 6) bi->wr = F_ARITH;
            else u->in = *in;
            return SEL_NORMAL;
        }
        if (!reg) goto generic;
        u->d = M;
        if (R == 2) {
            u->fn = not4r;
            return SEL_NORMAL;
        }
        if (R == 3) {
            u->fn = neg4r;
            bi->nf = neg4r_nf;
            bi->wr = F_ARITH;
            return SEL_NORMAL;
        }
        goto generic;
    }
    case 0xff:
        switch (R) {
        case 0: case 1:
            if (osz == 2) goto generic;
            if (reg) {
                u->d = M;
                u->fn = R ? dec4r : inc4r;
                bi->nf = R ? dec4r_nf : inc4r_nf;
            } else {
                if (!mem_operand(u, in)) goto generic;
                u->fn = R ? dec4m : inc4m;
                u->in = *in;
                bi->nf = R ? dec4m_nf : inc4m_nf;
            }
            bi->wr = F_ARITH & ~F_CF;
            return SEL_NORMAL;
        case 2:
        case 4:
            if (reg) {
                u->s = M;
                u->fn = R == 2 ? op_callr : op_jmpr;
                return SEL_END;
            }
            if (!mem_operand(u, in)) goto generic_end;
            u->fn = R == 2 ? op_callm : op_jmpm;
            return SEL_END;
        case 6:
            if (osz == 2) goto generic;
            if (reg) {
                u->fn = push4r;
                u->s = M;
                return SEL_NORMAL;
            }
            if (!mem_operand(u, in)) goto generic;
            u->fn = push4m;
            return SEL_NORMAL;
        default:
            goto generic_end;
        }
    case 0x9a: case 0xea: case 0xca: case 0xcb: case 0xcc: case 0xcd: case 0xce: case 0xcf:
    case 0xe0: case 0xe1: case 0xf1: case 0xf4:
        goto generic_end;
    default:
        break;
    }

generic:
    if (op == 0x10b || op == 0x105 || op == 0x134 || (op >= 0x180 && op <= 0x18f)) goto generic_end;
    u->fn = op_generic;
    u->in = *in;
    bi->may = 0;
    generic_flags(in, bi);
    return SEL_NORMAL;

generic_end:
    u->fn = op_generic_end;
    u->in = *in;
    bi->rd = F_ARITH;
    return SEL_END;
}

#if defined(__aarch64__)
#define S32_JIT 1
static void jit_reset(struct ithread *t);
static int op_jit_count(struct icpu *c, struct uop *u, uint8_t *m);
/* S32_JIT_COST: what decoding and translating take */
enum { JCOST_DECODE, JCOST_FIRST, JCOST_AGAIN, JCOST_KINDS };
static struct { uint64_t count, ticks, bytes; } jcost_sum[JCOST_KINDS];
static uint8_t *jcost;   /* a bit for every address at which a block was translated */
static void jcost_add(unsigned kind, uint64_t began, uint64_t bytes)
{
    __atomic_fetch_add(&jcost_sum[kind].count, 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&jcost_sum[kind].ticks, mach_absolute_time() - began, __ATOMIC_RELAXED);
    __atomic_fetch_add(&jcost_sum[kind].bytes, bytes, __ATOMIC_RELAXED);
}
static uint64_t jstats_ev[18];
static int jstats_on;
#define JSTAT_EV(k) do { if (__builtin_expect(jstats_on, 0)) __atomic_fetch_add(&jstats_ev[k], 1, __ATOMIC_RELAXED); } while (0)
#endif

static int fault_taken; /* a guest handler for a fault has run */

static void arena_reset(struct ithread *t)
{
#if S32_JIT
    JSTAT_EV(6);
    jit_reset(t);
#endif
    if (t->arena_pos) memset(t->hash, 0, sizeof(*t->hash) << t->hash_bits);
    t->hash_count = 0;
    t->arena_pos = t->arena;
    t->low_xmm_for = NULL;
    t->undo.of = NULL;
    ++t->gen;
    memset(t->jcache, 0, sizeof(t->jcache));
    for (unsigned k = 0; k < RAS_SIZE; ++k) {
        t->ras[k].eip = 0;
        t->ras[k].slot = &t->no_block;
    }
}

static inline struct block **hash_at(const struct ithread *t, uint32_t eip)
{
    return &t->hash[(eip * 0x9e3779b1u) >> (32 - t->hash_bits)];
}

/* four times the size; the blocks of a chain stay in their order */
static __attribute__((noinline)) void hash_grow(struct ithread *t)
{
    struct block **old = t->hash, **more = calloc((size_t)4 << t->hash_bits, sizeof(*more));
    unsigned count = 1u << t->hash_bits;
    if (!more) return;
    t->hash = more;
    t->hash_bits += 2;
    for (unsigned k = 0; k < count; ++k) {
        struct block *turned = NULL;
        for (struct block *b = old[k], *next; b; b = next) {
            next = b->hnext;
            b->hnext = turned;
            turned = b;
        }
        for (struct block *b = turned, *next; b; b = next) {
            next = b->hnext;
            struct block **head = hash_at(t, b->start);
            b->hnext = *head;
            *head = b;
        }
    }
    free(old);
}

/* the flag masks a uop's pad names: what it reads in its low four bits, what it always writes in the high four;
   a zero pad reads every flag and writes none */
static const uint16_t rd_sets[13] = {
    F_ARITH, 0, F_CF, F_OF, F_ZF, F_CF | F_ZF, F_SF, F_PF, F_SF | F_OF, F_ZF | F_SF | F_OF,
    F_CF | F_ZF | F_PF, F_SF | F_ZF | F_AF | F_PF | F_CF, F_CF | F_OF,
};
static const uint16_t wr_sets[8] = {
    0, F_ARITH, F_ARITH & ~F_CF, F_CF | F_OF, F_CF, F_ZF, F_SF | F_ZF | F_AF | F_PF | F_CF, F_OF,
};

static uint8_t flag_code(uint16_t rd, uint16_t wr)
{
    unsigned r = 0, w = 0;
    for (unsigned k = 0; k < 13; ++k)
        if (rd_sets[k] == rd) r = k;
    for (unsigned k = 0; k < 8; ++k)
        if (wr_sets[k] == wr) w = k;
    return (uint8_t)(r | w << 4);
}

/* which words near esp the code looked at so far has written; a ret that takes one of them is a jump */
struct stack_look { int32_t esp; uint64_t written; };

static void stack_mark(struct stack_look *s, int32_t at)
{
    if (at >= -128 && at < 128) s->written |= 1ull << ((at + 128) >> 2);
}

static int stack_marked(const struct stack_look *s)
{
    return s->esp >= -128 && s->esp < 128 && (s->written >> ((s->esp + 128) >> 2) & 1);
}

static void stack_note(struct stack_look *s, const struct insn *i)
{
    uint32_t op = i->op;
    int memory = i->has_modrm && i->mod != 3, size = i->pfx & PFX_66 ? 2 : 4;
    if (op == 0xc9 || (op == 0x8b && i->reg == R_ESP) || (op == 0x89 && !memory && i->rm == R_ESP) ||
        (op == 0x8d && i->reg == R_ESP && !(i->base == R_ESP && i->index == 0xff))) {
        *s = (struct stack_look){0};
    } else if (op == 0x8d && i->reg == R_ESP) {
        s->esp += i->disp;
    } else if ((op >= 0x50 && op <= 0x57) || op == 0x68 || op == 0x6a || op == 0x9c || (op == 0xff && i->reg == 6)) {
        s->esp -= size;
        stack_mark(s, s->esp);
    } else if ((op >= 0x58 && op <= 0x5f) || op == 0x9d || op == 0x8f) {
        s->esp += size;
    } else if (op == 0x60 || op == 0x61) {
        s->esp += (op == 0x60 ? -8 : 8) * size;
    } else if ((op == 0x81 || op == 0x83) && !memory && i->rm == R_ESP && (i->reg == 0 || i->reg == 5)) {
        int32_t by = op == 0x83 ? (int8_t)i->imm : (int32_t)i->imm;
        s->esp += i->reg ? -by : by;
    } else if (memory && i->base == R_ESP && i->index == 0xff &&
               ((op < 0x38 && (op & 7) < 2) || ((op == 0x81 || op == 0x83) && i->reg != 7) || op == 0x87 || op == 0x89 || op == 0xc7)) {
        stack_mark(s, s->esp + i->disp);
    }
}

/* compiled code keeps no flags live across a call or a return, except across the calls that only read the
   program counter: one to the next instruction, or to a mov (%esp), reg; ret thunk */
static int flags_dead_after(const struct uop *u, uop_fn *fn)
{
    if (fn == op_ret) return (flags_abi & 2) && !u->cc;
    if (fn == op_call) {
        uint32_t to = u->br.target;
        if (!(flags_abi & 1) || to == u->next) return 0;
        if (to >= STUB_BASE) return 1;
        if (!gmem_is_mapped(to, 4)) return 0;
        const uint8_t *p = g2code(to);
        return !(p[0] == 0x8b && (p[1] & 0xc7) == 0x04 && p[2] == 0x24 && p[3] == 0xc3);
    }
    return (flags_abi & 1) && (fn == op_callr || fn == op_callm);
}

/* With *length_of set, the block is known to go that far and ends there. */
static __attribute__((noinline)) unsigned block_decode(struct ithread *t, uint32_t start, struct uop *u, uint32_t *length_of)
{
    struct icpu *c = &t->cpu;
    struct binfo info[BLOCK_INSNS + 1];
    uint32_t pc = start, known = *length_of;
    unsigned n = 0;
    int ended = 0;
    struct stack_look look = {0};

    if ((gmem_enforced || start < GMEM_PAGE) && gmem_page_prot(start) <= 0) {
        c->exc_addr = start;
        interp_raise(c, EXC_PF, PF_FETCH);
    }

    for (unsigned count = 0; count < BLOCK_INSNS; ++count) {
        if (count && (((pc ^ start) & ~0xfffu) || pc >= STUB_BASE)) break;
        if (count && (known ? pc - start >= known : (pc & 0xfff) > 0xff0 && gmem_page_prot(pc + 15) <= 0)) break;
        struct insn in;
        c->insn_eip = pc;
        int length = interp_decode(pc, &in);
        if (length <= 0) {
            if (!count) interp_raise(c, EXC_UD, length == -2 ? 0x67 : 0);
            break;
        }
        struct uop *x = &u[n];
        memset(x, 0, sizeof(*x));
        x->eip = pc;
        x->next = in.next;
        int kind = select_uop(x, &info[n], &in);
        if (x->fn == op_ret) x->cc = (uint8_t)stack_marked(&look);
        else stack_note(&look, &in);
        pc = in.next;
        if (kind == SEL_SKIP) continue;
        ++n;
        if (kind == SEL_END) {
            ended = 1;
            break;
        }
    }
    if (!ended) {
        struct uop *x = &u[n];
        memset(x, 0, sizeof(*x));
        memset(&info[n], 0, sizeof(info[n]));
        x->fn = op_exit;
        x->eip = pc;
        x->next = pc;
        ++n;
    }

    if (ended && n >= 2 && info[n - 1].jcc && info[n - 2].fuse) {
        struct uop *a = &u[n - 2], *j = &u[n - 1];
        unsigned f = info[n - 2].fuse;
        a->fn = f >= FU_X ? fused_comis[f - FU_X][j->cc] : fused_table[f - 1][j->cc];
        a->next = j->next;
        a->br.target = j->br.target;
        a->br.chain[0] = a->br.chain[1] = NULL;
        info[n - 2].nf = NULL;
        --n;
    }

    uint32_t live = F_ARITH;
    if (flags_dead_after(&u[n - 1], u[n - 1].fn)) live = 0;
    for (unsigned k = n; k-- > 0;) {
        struct binfo *bi = &info[k];
        if (bi->nf && !((bi->may | bi->wr) & live)) u[k].fn = bi->nf;
        live = (live & ~(uint32_t)bi->wr) | bi->rd;
        u[k].pad = flag_code(bi->rd, bi->wr);
    }

    fuse_moves(u, n);
    unsigned w = 0;
    for (unsigned k = 0; k < n; ++k) {
        if (u[k].fn == op_nop) continue;
        if (w != k) u[w] = u[k];
        ++w;
    }
    *length_of = pc - start;
    return w;
}

static __attribute__((noinline)) struct block *block_build(struct ithread *t, uint32_t start)
{
    struct uop u[BLOCK_INSNS + 1];
    uint32_t len = 0;
    unsigned n = block_decode(t, start, u, &len);
    unsigned nsnap = len >= 8 ? 1 + (len - 1) / 8 : 1;
    size_t need = 8 * nsnap + 63 + sizeof(struct block) + n * sizeof(struct uop);
    if ((size_t)(t->arena_end - t->arena_pos) < need) arena_reset(t);
    uintptr_t header = ((uintptr_t)t->arena_pos + 8 * nsnap + 63) & ~(uintptr_t)63;
    struct block *b = (struct block *)header;
    uint64_t *snap = (uint64_t *)header - 1;
    const uint8_t *p = g2code(start);
    if (len >= 8) {
        b->toff = (int32_t)len - 8;
        b->tmask = ~UINT64_C(0);
        snap[0] = raw64(p + len - 8);
        for (unsigned k = 1; k < nsnap; ++k) snap[-(int)k] = raw64(p + 8 * (k - 1));
    } else if ((start & 0xfff) <= 0x1000 - 8) {
        b->toff = 0;
        b->tmask = (UINT64_C(1) << (8 * len)) - 1;
        snap[0] = raw64(p) & b->tmask;
    } else {
        b->toff = (int32_t)len - 8;
        b->tmask = ~UINT64_C(0) << (8 * (8 - len));
        snap[0] = raw64(p + b->toff) & b->tmask;
    }
    t->built[t->nbuilt++ % 16] = start;
    b->start = start;
    b->len = (uint16_t)len;
    b->nsnap = (uint16_t)nsnap;
    b->hnext = NULL;
    b->hits = 0;
    b->first = u[0].fn;
    b->jit = NULL;
    b->jmap = NULL;
    b->nuop = (uint8_t)n;
    b->jindexed = 0;
    b->jfail = b->spent = b->plain = 0;
    b->jmx = 0;
    b->jfx = 0;
    b->jwide = 0;
    b->wp_dead = 0;
    memcpy(b->uops, u, n * sizeof(struct uop));
#if S32_JIT
    if (t->jit_on) b->uops[0].fn = op_jit_count;
#endif
    t->arena_pos = (uint8_t *)(b->uops + n);
#if S32_JIT
    if (jstats_on) __atomic_fetch_add(&jstats_ev[8], (uint64_t)((uint8_t *)(b->uops + n) - (uint8_t *)header), __ATOMIC_RELAXED);
#endif
    return b;
}

static void block_add(struct ithread *t, struct block *b)
{
    if (++t->hash_count > 1u << (t->hash_bits - 1) && t->hash_bits < HASH_BITS_LAST) hash_grow(t);
    struct block **head = hash_at(t, b->start);
    b->hnext = *head;
    *head = b;
}

static struct block *block_find(struct ithread *t, uint32_t eip)
{
    const uint8_t *m = code_base(eip);
    struct block kept = {0};
    t->cur = NULL;
    t->cpu.insn_eip = eip;
    struct block **head = hash_at(t, eip);
    for (struct block *b = *head; b; b = b->hnext) {
        if (b->start != eip || b->plain || !block_ok(b, m)) continue;
        if (!b->spent || !(b->jfail || __atomic_load_n(&b->wp_dead, __ATOMIC_ACQUIRE))) return b;
        kept = *b;
        break;
    }
    for (struct block **p = head; *p;) {
        if ((*p)->start == eip) {
#if S32_JIT
            JSTAT_EV(7);
#endif
            *p = (*p)->hnext;
        } else {
            p = &(*p)->hnext;
        }
    }
#if S32_JIT
    uint64_t began = jcost ? mach_absolute_time() : 0;
#endif
    struct block *b = block_build(t, eip);
#if S32_JIT
    if (jcost) jcost_add(JCOST_DECODE, began, b->len);
    JSTAT_EV(5);
#endif
    if (kept.spent) {
        b->jfx = kept.jfx;
        b->jmx = kept.jmx;
        b->jwide = kept.jwide;
        b->jfail = kept.jfail;
        if (b->jfail) b->uops[0].fn = b->first;
    }
    block_add(t, b);
    return b;
}

#if S32_JIT
/* a block for the interpreter alone, which goes on there in the middle of a translated one */
static struct block *block_plain(struct ithread *t, uint32_t eip)
{
    const uint8_t *m = code_base(eip);
    t->cur = NULL;
    t->cpu.insn_eip = eip;
    for (struct block **p = hash_at(t, eip), *b; (b = *p);) {
        if (b->start == eip && b->plain) {
            if (block_ok(b, m)) return b;
            *p = b->hnext;
        } else {
            p = &b->hnext;
        }
    }
    struct block *b = block_build(t, eip);
    b->plain = 1;
    b->uops[0].fn = b->first;
    block_add(t, b);
    return b;
}
#endif

static void state_get(struct icpu *c, struct cpu_state *s);
static void state_set(struct icpu *c, const struct cpu_state *s);

/* a waiting signal, before the program goes on at c->eip */
static __attribute__((noinline)) int signal_before(struct ithread *t)
{
    struct cpu_state s;
    state_get(&t->cpu, &s);
    s.eip = t->cpu.eip;
    if (!s32_signal_inject(t->owner, &s)) return 0;
    state_set(&t->cpu, &s);
    t->cpu.insn_eip = s.eip;
    return 1;
}

static inline __attribute__((always_inline)) void import_call(struct ithread *t, uint32_t id)
{
    struct icpu *c = &t->cpu;
    struct gthread *g = t->owner;
    uint32_t esp = c->r[R_ESP];
    struct gcall call;
    memset(&call, 0, sizeof(call));
    call.args = g2h(esp + 4);
    call.sp = esp;
    call.ret = mr32(esp);
    call.id = id;
    uint32_t saved_sp = g->sp;
    g->sp = esp;
    bridge_dispatch(id, &call);
    g->sp = saved_sp;
    c->r[R_EAX] = call.eax;
    c->r[R_EDX] = *(volatile uint32_t *)&call.edx;
    if (call.fp) x87_push(c, call.fpv);
    c->r[R_ESP] = esp + 4 + call.pop;
    c->eip = call.ret;
    if (__builtin_expect(cpu_others_wrote(), 0)) s32_forget_written_code();
    if (__builtin_expect(__atomic_load_n(&g->sig_pending, __ATOMIC_RELAXED) != 0, 0)) signal_before(t);
}

static const char *exception_name(int exc)
{
    switch (exc) {
    case EXC_DE: return "divide error";
    case EXC_UD: return "invalid or unsupported instruction";
    case EXC_GP: return "general protection fault";
    case EXC_PF: return "page fault";
    case EXC_HLT: return "hlt";
    case EXC_INT3: return "breakpoint";
    case EXC_DB: return "int1";
    case EXC_OF: return "into after an overflow";
    case EXC_BR: return "bound with an index out of range";
    case EXC_INT: return "software interrupt";
    default: return "exception";
    }
}

static void report_exception(struct ithread *t)
{
    struct icpu *c = &t->cpu;
    char what[160];
    if (t->cur) c->insn_eip = t->cur->eip;
    if (c->exc == EXC_UD) {
        const uint8_t *code = g2code(c->insn_eip);
        snprintf(what, sizeof(what), "%s (bytes %02x %02x %02x %02x %02x %02x)",
                 exception_name(c->exc), code[0], code[1], code[2], code[3], code[4], code[5]);
    } else if (c->exc == EXC_INT) {
        snprintf(what, sizeof(what), "%s 0x%x",
                 exception_name(c->exc), c->exc_info);
    } else {
        snprintf(what, sizeof(what), "%s%s", exception_name(c->exc),
                 c->exc == EXC_PF && c->insn_eip < GMEM_PAGE ? " (call of an empty function pointer)" : "");
    }
    s32_leave_to_exit(what);
    cpu_report_crash(what, c->insn_eip, c->r, interp_flags(c),
                     c->exc == EXC_PF ? c->exc_addr : 0);
}

static inline __attribute__((always_inline)) void stub_run(struct ithread *t, uint32_t eip)
{
    t->cur = NULL;
    t->cpu.insn_eip = eip;
    import_call(t, (eip - STUB_BASE) / STUB_SIZE);
    struct ras_entry *e = &t->ras[t->ras_top];
    if (e->eip == t->cpu.eip) t->ras_top = (t->ras_top - 1) & (RAS_SIZE - 1);
}

/* return addresses of calls that ran a bridge with FPCR zero: see jit_by_bridge */
static uint32_t bridge_returns[4096];
#define BRIDGE_RETURN(eip) (&bridge_returns[((eip) ^ (eip) >> 12) & 4095])

void interp_bridge_return(uint32_t eip)
{
    uint32_t *at = BRIDGE_RETURN(eip);
    if (__atomic_load_n(at, __ATOMIC_RELAXED) != eip) __atomic_store_n(at, eip, __ATOMIC_RELAXED);
}

enum { STUB_FILL = 0x90909090u };

static inline int stub_patched(uint32_t stub)
{
    return mr32(stub) != STUB_FILL;
}

static int stub_call(struct ithread *t, uint32_t eip)
{
    if (eip >= STUB_END) return 0;
    if (!((eip - STUB_BASE) & (STUB_SIZE - 1)) && stub_patched(eip)) return 0;
    stub_run(t, eip);
    return 1;
}

#if S32_JIT
#include "jit_arm64.h"
#endif

static void exec_at(struct icpu *c, uint32_t eip)
{
    struct insn in;
    c->insn_eip = eip;
    int length = interp_decode(eip, &in);
    if (length <= 0) interp_raise(c, EXC_UD, length == -2 ? 0x67 : 0);
    c->eip = in.next;
    exec(c, &in);
}

/* Runs one instruction after the other while the debug registers hold breakpoints. 1 once the function is over. */
static __attribute__((noinline)) int run_breaking(struct ithread *t)
{
    struct icpu *c = &t->cpu;
    uint32_t on;
#if S32_JIT
    jit_unlink(t);
#endif
    while ((on = __atomic_load_n(&t->breaking, __ATOMIC_ACQUIRE))) {
        if (c->eip >= STUB_BASE) {
            if (c->eip == EXIT_STUB) return 1;
            if (stub_call(t, c->eip)) continue;
        }
        if (__atomic_load_n(&t->owner->sig_pending, __ATOMIC_RELAXED) && signal_before(t)) continue;
        uint32_t hit = 0;
        for (unsigned k = 0; k < 4; ++k) hit |= (uint32_t)(t->breakpoints[k] == c->eip) << k;
        t->cur = NULL;
        c->insn_eip = c->eip;
        if (!(hit & on)) {
            exec_at(c, c->eip);
            continue;
        }
        struct cpu_fault f = {SIGTRAP, 1, c->eip, 1, 0, 0};
        struct cpu_state s;
        s32_debug_status(hit & on);
        state_get(c, &s);
        if (!s32_fault_handlers || !s32_signal_fault(t->owner, &f, &s)) {
            c->exc = EXC_INT3;
            c->level = NULL;
            report_exception(t);
            _exit(128 + SIGTRAP);
        }
        state_set(c, &s);
    }
    return 0;
}

static __attribute__((noinline)) void run_blocks(struct ithread *t)
{
    struct icpu *c = &t->cpu;
    uint8_t *m = gmem_base;
    c->level->placed = 1;
    place_save(c->level->at);
    for (;;) {
        if (__builtin_expect(__atomic_load_n(&t->breaking, __ATOMIC_RELAXED) != 0, 0) && run_breaking(t)) return;
        uint32_t eip = c->eip;
        if (__builtin_expect(eip >= STUB_BASE, 0)) {
            t->jit_patch = NULL;
            t->jit_slot = NULL;
            t->jit_stale_code = NULL;
            if (eip == EXIT_STUB) return;
            if (stub_call(t, eip)) continue;
        }
#if S32_JIT
        if (t->jit_on && jit_fast_dispatch(t, eip)) continue;
        if (__builtin_expect(__atomic_load_n(&t->owner->sig_pending, __ATOMIC_RELAXED) != 0, 0) && signal_before(t)) {
            jit_unlink(t);
            continue;
        }
        uint64_t gen = t->gen;
        struct block *b = block_find(t, eip);
        if (t->jit_on && jit_dispatch(t, b, gen)) continue;
#else
        if (__builtin_expect(__atomic_load_n(&t->owner->sig_pending, __ATOMIC_RELAXED) != 0, 0) && signal_before(t)) continue;
        struct block *b = block_find(t, eip);
#endif
        b->uops[0].fn(c, b->uops, m);
    }
}

static void run_trace(struct ithread *t)
{
    struct icpu *c = &t->cpu;
    c->level->placed = 1;
    place_save(c->level->at);
    for (;;) {
        uint32_t eip = c->eip;
        if (eip >= STUB_BASE) {
            if (eip == EXIT_STUB) return;
            if (stub_call(t, eip)) continue;
        }
        t->cur = NULL;
        c->insn_eip = eip;
        struct insn in;
        int length = interp_decode(eip, &in);
        if (length <= 0) interp_raise(c, EXC_UD, length == -2 ? 0x67 : 0);
        fprintf(stderr, "trace %08x op=%03x eax=%08x ecx=%08x edx=%08x ebx=%08x esp=%08x ebp=%08x esi=%08x edi=%08x\n",
                eip, in.op, c->r[0], c->r[1], c->r[2], c->r[3], c->r[4], c->r[5], c->r[6], c->r[7]);
        c->eip = in.next;
        exec(c, &in);
        ++c->steps;
    }
}

void interp_run(struct icpu *c)
{
    struct ithread *t = TH(c);
#if S32_JIT
    /* a callback that stays in translated code needs nothing of run_blocks */
    while (t->jit_on && !t->breaking) {
        if (c->eip == EXIT_STUB) {
            jit_unlink(t);
            return;
        }
        if (c->eip >= STUB_BASE || !jit_fast_dispatch(t, c->eip)) break;
    }
#endif
    if (__builtin_expect(trace_enabled, 0)) run_trace(t);
    else run_blocks(t);
}

/* Interprets the first instructions of a thread that another one waits for, which is sooner than translating them. */
__attribute__((noinline)) void interp_run_begin(struct icpu *c)
{
    enum { MOST = 4096, CALLS = 64 };
    struct ithread *t = TH(c);
    uint32_t entered[CALLS] = {c->eip};
    unsigned calls = 1;
    c->level->placed = 1;
    place_save(c->level->at);
    for (int k = 0; k < MOST && c->eip < STUB_BASE; ++k) {
        struct insn in;
        t->cur = NULL;
        c->insn_eip = c->eip;
        int length = interp_decode(c->eip, &in);
        if (length <= 0) interp_raise(c, EXC_UD, length == -2 ? 0x67 : 0);
        c->eip = in.next;
        exec(c, &in);
        if (in.op == 0xe8 || (in.op == 0xff && in.reg == 2)) entered[calls++ % CALLS] = c->eip;
    }
    c->level->placed = 0;
    cpu_begun(t->owner);
#if S32_JIT
    /* the translator reads a function when it translates its start, which it does not see of these */
    for (unsigned k = 0; t->jit_on && k < CALLS && k < calls; ++k) pv_function(entered[k]);
#endif
}

static void state_get(struct icpu *c, struct cpu_state *s)
{
    memcpy(s->regs, c->r, sizeof(s->regs));
    s->eip = c->insn_eip;
    s->eflags = interp_flags(c);
    sse_fxsave_image(c, s->fx);
    s->fs = c->seg_sel[S_FS];
    s->gs = c->seg_sel[S_GS] ? c->seg_sel[S_GS] : THREAD_GS;
}

static void state_set(struct icpu *c, const struct cpu_state *s)
{
    memcpy(c->r, s->regs, sizeof(s->regs));
    c->eip = s->eip;
    c->eflags = (c->eflags & ~(F_ARITH | F_DF | F_ID)) | (s->eflags & (F_ARITH | F_DF | F_ID));
    c->lf_op = LF_NONE;
    sse_fxrstor_image(c, s->fx);
    if (s->fs != c->seg_sel[S_FS]) set_segment(c, S_FS, s->fs);
    if (s->gs != c->seg_sel[S_GS]) set_segment(c, S_GS, s->gs);
}

/* cli, sti, hlt, in, out and the 0f forms that only the system may use */
static int privileged(uint32_t eip)
{
    const uint8_t *p = g2code(eip);
    unsigned k = 0;
    while (k < 4 && (p[k] == 0x66 || p[k] == 0xf2 || p[k] == 0xf3)) ++k;
    if (p[k] == 0x0f)
        return p[k + 1] == 0x06 || p[k + 1] == 0x08 || p[k + 1] == 0x09 || (p[k + 1] >= 0x20 && p[k + 1] <= 0x23) || p[k + 1] == 0x30 ||
               p[k + 1] == 0x32;
    return p[k] == 0xfa || p[k] == 0xfb || p[k] == 0xf4 || (p[k] >= 0x6c && p[k] <= 0x6f) || (p[k] & 0xf4) == 0xe4;
}

static int fault_signal(struct icpu *c, struct cpu_fault *f)
{
    memset(f, 0, sizeof(*f));
    switch (c->exc) {
    case EXC_DE:
        *f = (struct cpu_fault){SIGFPE, 7, c->insn_eip, 0, 0, 0};
        return 1;
    case EXC_UD:
        if (privileged(c->insn_eip)) {
            *f = (struct cpu_fault){SIGSEGV, 0, 0, 13, 0, 0};
            return 1;
        }
        *f = (struct cpu_fault){SIGILL, 1, c->insn_eip, 6, 0, 0};
        return 1;
    case EXC_INT3:
        c->insn_eip += *g2code(c->insn_eip) == 0xcc ? 1 : 2;
        *f = (struct cpu_fault){SIGTRAP, 1, c->insn_eip, 3, 0, 0};
        return 1;
    case EXC_DB:
    case EXC_OF: {
        struct insn in;
        if (interp_decode(c->insn_eip, &in) > 0) c->insn_eip = in.next;
        *f = c->exc == EXC_DB ? (struct cpu_fault){SIGTRAP, 1, c->insn_eip, 1, 0, 0} : (struct cpu_fault){SIGFPE, 8, c->insn_eip, 4, 0, 0};
        return 1;
    }
    case EXC_BR:
        *f = (struct cpu_fault){SIGTRAP, 1, c->insn_eip, 5, 0, 0};
        return 1;
    case EXC_INT:
        if (c->exc_info >= 0x80) return 0;
        *f = (struct cpu_fault){SIGSEGV, 0, 0, 13, 8 * c->exc_info + 2, 0};
        return 1;
    case EXC_HLT:
    case EXC_GP:
        *f = (struct cpu_fault){SIGSEGV, 0, 0, 13, 0, 0};
        return 1;
    case EXC_PF: {
        uint32_t a = c->exc_addr;
        int prot = gmem_page_prot(a), known = a < GMEM_PAGE || prot >= 0;
        uint32_t err = PF_USER | c->exc_info | ((c->exc_info & PF_WRITE) && prot > 0 ? PF_PRESENT : 0);
        *f = (struct cpu_fault){known ? SIGBUS : SIGSEGV, known ? 2 : 1, a, 14, err, a};
        return 1;
    }
    default:
        return 0;
    }
}

/* Translated code stores consecutive pushes, or loads consecutive pops, before it moves esp. */
static void finish_stack_run(struct icpu *c)
{
    struct insn in;
    for (unsigned k = 0; k < 8; ++k) {
        if (interp_decode(c->insn_eip, &in) <= 0 || (in.op & ~15u) != 0x50) return;
        uint32_t a = c->r[R_ESP] - (in.op < 0x58 ? 4 : 0);
        if ((a ^ c->exc_addr) < 0x4000) {
            if (c->exc_addr - a >= 4) c->exc_addr = a;
            return;
        }
        exec(c, &in);
        c->insn_eip = in.next;
    }
}

/* The instruction at c->eip runs with the trap flag, which stops the program after it. */
static void step(struct ithread *t)
{
    struct icpu *c = &t->cpu;
    if (c->eip >= STUB_BASE) return;
    struct insn in;
    uint32_t flag = F_TF;
    c->insn_eip = c->eip;
    if (interp_decode(c->eip, &in) <= 0) in.op = 0;
    if (in.op == 0x9d) flag = trap_flag_at(c->r[R_ESP]);
    if (in.op == 0xcf) flag = trap_flag_at(c->r[R_ESP] + (in.pfx & PFX_66 ? 4 : 8));
    exec_at(c, c->eip);
    if (in.op == 0x9c) mw16(c->r[R_ESP], mr16(c->r[R_ESP]) | F_TF);
    if (c->eip >= STUB_BASE) return;
    struct cpu_fault f = {SIGTRAP, 1, c->eip, 1, 0, 0};
    struct cpu_state s;
    c->insn_eip = c->eip;
    state_get(c, &s);
    s.eflags |= flag;
    s32_debug_status(0x4000);
    if (s32_fault_handlers && s32_signal_fault(t->owner, &f, &s)) state_set(c, &s);
}

/* Translated code read STEP_ADDRESS, as popf took a trap flag from the stack, and not the program itself. */
static int stepped(const struct ithread *t)
{
    const struct icpu *c = &t->cpu;
    uint32_t eip = t->cur ? t->cur->eip : c->insn_eip, esp = c->r[R_ESP];
    return c->exc == EXC_PF && c->exc_addr == STEP_ADDRESS && !(c->exc_info & (PF_WRITE | PF_FETCH)) && gmem_is_mapped(eip, 1) &&
           *g2code(eip) == 0x9d && gmem_is_mapped(esp, 4) && (mr16(esp) & F_TF);
}

void interp_arrive(struct icpu *c, int why)
{
    struct ithread *t = TH(c);
    c->stepping = 0;
#if S32_JIT
    if (t->jit_base) jit_arrive(t);
#endif
    split_leave();
    t->jit_frame = NULL;
    if (why == LEVEL_FAULT && s32_fault_handlers) undo_apply(t);
    if (why == LEVEL_FAULT && c->exc == EXC_X87_SEEN) {
        if (t->cur) c->insn_eip = t->cur->eip;
        c->eip = c->insn_eip;
        t->x87_kept = 1;
        arena_reset(t);
    } else if (why == LEVEL_FAULT && (c->exc == EXC_STEP || stepped(t))) {
        if (t->cur) c->insn_eip = t->cur->eip;
        t->cur = NULL;
        c->stepping = 1;
        exec_at(c, c->insn_eip);
        step(t);
        c->stepping = 0;
    } else if (why == LEVEL_STEP) {
        t->cur = NULL;
        c->stepping = 1;
        step(t);
        c->stepping = 0;
    } else if (why == LEVEL_FAULT) {
        if (s32_fault_handlers && !t->cur && c->exc == EXC_PF && !(c->exc_info & PF_FETCH)) finish_stack_run(c);
        struct cpu_fault f;
        struct cpu_state s;
        uint32_t eip = c->insn_eip;
        if (t->cur) eip = c->insn_eip = t->cur->eip;
        int taken = 0;
        if (s32_fault_handlers && fault_signal(c, &f)) {
            state_get(c, &s);
            taken = s32_signal_fault(t->owner, &f, &s);
        }
        if (!taken) {
            c->insn_eip = eip;
            c->level = NULL;
            report_exception(t);
            _exit(c->exc == EXC_PF ? 139 : 132);
        }
        state_set(c, &s);
        __atomic_store_n(&fault_taken, 1, __ATOMIC_RELEASE);
        if (!t->flags_kept) {
            t->flags_kept = 1;
            arena_reset(t);
        }
    } else if (why == LEVEL_RETURN) {
        c->eip = EXIT_STUB;
    }
    t->cur = NULL;
}

__attribute__((noreturn)) static void interp_resume(struct gthread *g, const struct cpu_state *s)
{
    struct ithread *t = ithread_for(g);
    if (!t || !t->cpu.level) s32_fatal("no guest code to resume");
    state_set(&t->cpu, s);
    interp_jump(&t->cpu, s->eflags & F_TF ? LEVEL_STEP : LEVEL_RESUME);
}

static int in_host_function(const struct ithread *t);

/* Those on code. They work from now on in the thread itself and in one whose fault the program handles. */
static void interp_breakpoints(struct gthread *g, const uint32_t values[8])
{
    struct ithread *t = ithread_for(g);
    if (!t) return;
    uint32_t on = 0;
    for (unsigned k = 0; k < 4; ++k) {
        t->breakpoints[k] = values[k];
        if (values[k] >= GMEM_PAGE && (values[7] >> (2 * k) & 3) && !(values[7] >> (16 + 4 * k) & 3)) on |= 1u << k;
    }
    uint32_t before = __atomic_exchange_n(&t->breaking, on, __ATOMIC_ACQ_REL);
    if (!on || before || t != current || !t->cpu.level || !in_host_function(t)) return;
    struct cpu_state s;
    state_get(&t->cpu, &s);
    s.regs[R_EAX] = KERN_SUCCESS;
    s.eip = mr32(s.regs[R_ESP]);
    s.regs[R_ESP] += 4;
    interp_resume(g, &s);
}

static int interp_left(struct gthread *g, uint32_t esp)
{
    struct ithread *t = ithread_for(g);
    return t && interp_many_left(&t->cpu, esp);
}

static uint32_t interp_leaf_work(struct gthread *g, uint32_t (*work)(void *), void *opaque)
{
    struct ithread *t = ithread_for(g);
    struct icpu *c = &t->cpu;
    uint32_t sp = g->sp, esp = c->r[R_ESP];
    if (sp == esp) return work(opaque);
    uint64_t gen = t->gen;
#if defined(__aarch64__)
    uint64_t fpcr;
    __asm__ volatile("mrs %0, fpcr" : "=r"(fpcr));
#endif
    s32_host_fpcr();
    g->sp = esp;
    uint32_t value = work(opaque);
    g->sp = sp;
    if (t->gen != gen) {
        struct cpu_state s;
        state_get(c, &s);
        s.regs[R_EAX] = value;
        s.regs[R_ESP] = esp + 4;
        s.eip = mr32(esp);
        interp_resume(g, &s);
    }
#if defined(__aarch64__)
    if (fpcr) __asm__ volatile("msr fpcr, %0" : : "r"(fpcr));
#endif
    return value;
}

static int host_access_writes(void *context)
{
    const ucontext_t *uc = context;
#if defined(__aarch64__)
    return (uc->uc_mcontext->__es.__esr >> 6) & 1;
#else
    return (uc->uc_mcontext->__es.__err >> 1) & 1;
#endif
}

static uintptr_t context_pc(void *context)
{
    const ucontext_t *uc = context;
#if defined(__aarch64__)
    return (uintptr_t)arm_thread_state64_get_pc(uc->uc_mcontext->__ss);
#else
    return (uintptr_t)uc->uc_mcontext->__ss.__rip;
#endif
}

/* The guest called a host function, which is still running. */
static int in_host_function(const struct ithread *t)
{
    return !t->cur && t->cpu.insn_eip >= STUB_BASE && t->cpu.insn_eip < STUB_END;
}

/* 0 when no handler takes the fault. The function goes on where it was if the handler leaves the registers alone. */
static int fault_in_host_function(struct ithread *t, uint32_t address, uint32_t access)
{
    struct icpu *c = &t->cpu;
    struct cpu_fault f;
    struct cpu_state s;
    c->exc = EXC_PF;
    c->exc_addr = address;
    c->exc_info = access;
    if (interp_many_left(c, c->r[R_ESP])) interp_jump(c, LEVEL_FAULT);
    fault_signal(c, &f);
    uint32_t stub = c->insn_eip;
    uint64_t gen = t->gen;
    int leaf = t->owner->sp != c->r[R_ESP];
    state_get(c, &s);
    struct cpu_state before = s;
    int r = s32_signal_fault_nested(t->owner, &f, &s);
    if (!r) return 0;
    if (r == 2 || (leaf && t->gen != gen)) interp_resume(t->owner, &s);
    sse_fxrstor_image(c, before.fx);
    c->insn_eip = stub;
    return 1;
}

#if !S32_JIT
/* a block that leads to run_blocks once, which looks for signals */
HANDLER(op_to_run_blocks)
{
    (void)m;
    struct block *b = (struct block *)(void *)((uint8_t *)u - offsetof(struct block, uops));
    u->fn = b->first;
    c->eip = b->start;
    return 0;
}

static void leave_blocks(struct ithread *t)
{
    for (size_t k = 0; k < (size_t)1 << t->hash_bits; ++k)
        for (struct block *b = t->hash[k]; b; b = b->hnext) b->uops[0].fn = op_to_run_blocks;
}
#endif

/* A signal stopped the thread. In the program's code, that is left at its next block and the handler runs then; in a
   system call of a host function the program called, it runs here. */
static int interp_signal_here(struct gthread *g, void *context, int system_call)
{
    struct ithread *t = ithread_for(g);
    if (!t || !t->cpu.level) return 0;
#if S32_JIT
    if (jit_owns(t, context)) return jit_leave_blocks(t, context);
#else
    (void)context;
    if (t->cur || t->cpu.insn_eip < STUB_BASE) {
        leave_blocks(t);
        return 1;
    }
#endif
    if (!system_call || !in_host_function(t)) return 0;
    s32_host_fpcr();
    struct icpu *c = &t->cpu;
    struct cpu_state s;
    uint32_t stub = c->insn_eip;
    uint64_t gen = t->gen;
    int leaf = g->sp != c->r[R_ESP];
    state_get(c, &s);
    struct cpu_state before = s;
    int r = s32_signal_deliver_nested(g, &s);
    if (r == 2 || (leaf && t->gen != gen)) interp_resume(g, &s);
    sse_fxrstor_image(c, before.fx);
    c->insn_eip = stub;
    return 1;
}

#if S32_JIT
/* strlen, memcpy and the like, which on macOS fault as the program's own code does */
static int faulting_function(const struct ithread *t)
{
    return bridge_faults_low((t->cpu.insn_eip - STUB_BASE) / STUB_SIZE);
}

/* Whether the guest itself may not make this access. Host functions may write to code, and to page zero unless they
   are of the few above: many take a null pointer the function they stand for ignores. */
static int access_denied(uint32_t address, uint32_t access, int host, int lenient)
{
    if (lenient && address < GMEM_PAGE) return 0;
    int prot = gmem_page_prot(address);
    if (prot < 0 || !prot) return 1;
    return (access & PF_WRITE) && !(prot & GPROT_W) && !(host && jit_wp_code(address));
}
#endif

static void host_stack(void)
{
    void *frames[48];
    fflush(s32_log_stream());
    backtrace_symbols_fd(frames, backtrace(frames, 48), s32_log_fd());
}

static void fault_handler(int signal_number, siginfo_t *info, void *context)
{
    if (s32_fault_came_back(info)) return;
    if (s32_signal_entry && context && context_pc(context) == s32_signal_entry) return;
    struct ithread *t = current;
    uint8_t *address = info->si_addr;
    uintptr_t offset = (uintptr_t)address - (uintptr_t)gmem_base;
    uint32_t access = context && host_access_writes(context) ? PF_WRITE : 0;
    int host = t && in_host_function(t), running = t && (t->cpu.level || t->cpu.fault_jump), translated = 0;
#if S32_JIT
    translated = t && context && jit_owns(t, context);
    if (signal_number == SIGBUS && jit_split_fault(t, context)) return;
    if (info->si_code != SI_USER && jit_inline_fault(t, context)) return;
    if (translated) host = 0;
    int lenient = !running || (host && !faulting_function(t));
    if (gmem_low_state && offset < GMEM_LOW) {
        if (gmem_low_state == GMEM_LOW_CLOSED && context && low_page_access(context, lenient)) return;
        if (!access && (offset >= GMEM_PAGE || lenient)) {
            gmem_open_low();
            return;
        }
    }
    if (!(gmem_enforced && offset >> 32 == 0 && access_denied((uint32_t)offset, access, host, lenient)) && jit_wp_fault(address)) return;
    if (jit_wrap_fault(t, address, context)) return;
#endif
    if (!translated && s32_fault_offered(signal_number, info, context)) return;
    if (host && s32_fault_handlers && t->cpu.level && (offset >> 32 == 0 || (uintptr_t)address < 0x10000)) {
        uint32_t at = offset >> 32 == 0 ? (uint32_t)offset : (uint32_t)(uintptr_t)address;
        if (fault_in_host_function(t, at, access)) return;
    }
    if (running && (uintptr_t)address + GMEM_GUARD_BELOW >= (uintptr_t)gmem_base &&
        (uintptr_t)address + GMEM_GUARD_BELOW - (uintptr_t)gmem_base < UINT64_C(0x100000000) + GMEM_GUARD_BELOW + GMEM_GUARD_ABOVE) {
        t->cpu.exc_info = access | (!t->cur && !host ? PF_FETCH : 0);
#if S32_JIT
        jit_fault_fixup(t, context);
#endif
        t->cpu.exc = EXC_PF;
        t->cpu.exc_addr = (uint32_t)offset;
        interp_jump(&t->cpu, LEVEL_FAULT);
    }
    if (running && (uintptr_t)address < 0x10000) {
        fprintf(s32_log_stream(), "32silicon: signal %d at %p in a function of the host\n", signal_number, (void *)address);
        host_stack();
        t->cpu.exc = EXC_PF;
        t->cpu.exc_addr = (uint32_t)(uintptr_t)address;
        interp_jump(&t->cpu, LEVEL_FAULT);
    }
    fault_report(signal_number, address, context);
}

static void trap_handler(int signal_number, siginfo_t *info, void *context)
{
    if (s32_fault_came_back(info) || s32_fault_offered(signal_number, info, context)) return;
    fault_report(signal_number, info->si_addr, context);
}

static int interp_init(void)
{
    for (unsigned v = 0; v < 256; ++v) {
        parity[v] = (__builtin_popcount(v) & 1) ? 0 : F_PF;
    }
    trace_enabled = getenv("S32_TRACE") != NULL;
    const char *abi = getenv("S32_FLAGS_ABI");
    flags_abi = !abi ? 3 : !strcmp(abi, "0") ? 0 : !strcmp(abi, "call") ? 1 : !strcmp(abi, "ret") ? 2 : 3;
    s32_fork_lock(&split_lock, 0);
#if S32_JIT
    s32_fork_lock(&jit_solo_lock, 0);
    jit_init();
#endif
    memset(g2h(STUB_END), 0xcc, RUNTIME_DATA - STUB_END);
    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_sigaction = fault_handler;
    action.sa_flags = SA_SIGINFO | SA_NODEFER;
    sigemptyset(&action.sa_mask);
    s32_find_signal_entry();
    sigaction(SIGSEGV, &action, NULL);
    sigaction(SIGBUS, &action, NULL);
    action.sa_sigaction = trap_handler;
    sigaction(SIGTRAP, &action, NULL);
    sigaction(SIGILL, &action, NULL);
    return 0;
}

/* what a program finds when it reads the code of a system function; under the bridge table's lock */
static void interp_write_stub(uint32_t address, uint32_t id)
{
    static uint32_t filled = STUB_BASE;
    uint32_t page = (uint32_t)getpagesize();
    int closed = gmem_enforced || !gmem_base;
    (void)id;
    for (; filled <= address; filled += page) {
        if (closed) gmem_host_writable(filled);
        memset(g2h(filled), 0x90, page);
        if (closed) gmem_protect(filled, page, GPROT_R | GPROT_X);
    }
}

/* arenas of ended threads that used little of them, for the next threads */
static uint8_t *spare_arenas[4];

static uint8_t *arena_take(void)
{
    for (unsigned k = 0; k < 4; ++k) {
        uint8_t *spare = __atomic_exchange_n(&spare_arenas[k], NULL, __ATOMIC_ACQUIRE);
        if (spare) return spare;
    }
    void *arena = mmap(NULL, ARENA_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, S32_VM(S32_VM_MICRO_OPS), 0);
    return arena == MAP_FAILED ? NULL : arena;
}

static void arena_give(struct ithread *t)
{
    for (unsigned k = 0; k < 4 && t->gen == 1 && t->arena_pos - t->arena < ARENA_SPARE; ++k) {
        uint8_t *none = NULL;
        if (__atomic_compare_exchange_n(&spare_arenas[k], &none, t->arena, 0, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) return;
    }
    munmap(t->arena, ARENA_SIZE);
}

#if S32_JIT
#include "report.h"
#else
static void reported_thread(struct ithread *t, int added) {}
#endif

static void ithread_destroy(struct ithread *t)
{
#if S32_JIT
    jit_thread_free(t);
#endif
    if (t->arena) arena_give(t);
    free(t->hash);
    free(t);
}

static int interp_thread_init(struct gthread *g)
{
    struct ithread *t = calloc(1, sizeof(*t));
    if (!t) return -1;
    t->hash_bits = HASH_BITS_FIRST;
    t->hash = calloc((size_t)1 << t->hash_bits, sizeof(*t->hash));
    t->arena = arena_take();
    if (!t->hash || !t->arena) {
        ithread_destroy(t);
        return -1;
    }
    t->arena_end = t->arena + ARENA_SIZE;
    arena_reset(t);
#if S32_JIT
    static int threads;
    if (__atomic_fetch_add(&threads, 1, __ATOMIC_ACQ_REL)) jit_share();
    jit_thread_setup(t);
#endif
    reset_cpu(&t->cpu);
    t->cpu.thread = g;
    t->cpu.seg_base[S_GS] = g->tsd;
    t->owner = g;
    g->backend = t;
    current = t;
    reported_thread(t, 1);
    sampler_register(pthread_self(), 1);
    return 0;
}

static void interp_thread_free(struct gthread *g)
{
    struct ithread *t = ithread_for(g);
    if (!t) return;
    sampler_register(pthread_self(), 0);
    if (current == t) current = NULL;
    reported_thread(t, 0);
    ithread_destroy(t);
    g->backend = NULL;
}

void interp_leave_frame(struct icpu *c, void *frame)
{
#if S32_JIT
    jit_leave(TH(c), frame);
#endif
    s32_fatal("no translated code to leave");
}

static pthread_mutex_t sample_print_lock = PTHREAD_MUTEX_INITIALIZER;

static void sample_handler(int signal_number, siginfo_t *info, void *context)
{
    (void)signal_number;
    (void)info;
    struct ithread *t = current;
    if (!t) return;
    struct icpu *c = &t->cpu;
    uint32_t eip = t->cur ? t->cur->eip : c->insn_eip;
    uint32_t regs[8];
    memcpy(regs, c->r, sizeof(regs));
    int running = t->cur != NULL;
#if S32_JIT
    if (context) {
        ucontext_t *uc = context;
        uintptr_t pc = (uintptr_t)arm_thread_state64_get_pc(uc->uc_mcontext->__ss);
        if (jit_context_regs(t, pc, uc->uc_mcontext->__ss.__x, regs)) {
            uint32_t at = jit_pc_eip(t, pc);
            if (at) eip = at;
            running = 1;
        }
    }
#else
    (void)context;
#endif
    char what[96];
    uint64_t id = 0;
    pthread_threadid_np(NULL, &id);
    snprintf(what, sizeof(what), "thread %llu %s", (unsigned long long)id,
             running ? "running guest code" : "inside a bridge call");
    pthread_mutex_lock(&sample_print_lock);
    cpu_report_sample(what, eip, regs, 0);
    const char *peek = getenv("S32_SAMPLE_PEEK");
    if (peek && pthread_main_np()) {
        char name[256];
        unsigned length = 64;
        const char *colon = strchr(peek, ':');
        size_t n = colon ? (size_t)(colon - peek) : strlen(peek);
        if (n >= sizeof(name)) n = sizeof(name) - 1;
        memcpy(name, peek, n);
        name[n] = 0;
        if (colon) length = (unsigned)strtoul(colon + 1, NULL, 0);
        uint32_t cell = strncmp(name, "0x", 2) ? loader_lookup_global(name) : (uint32_t)strtoul(name, NULL, 16);
        uint32_t object = cell && gmem_is_mapped(cell, 4) ? gr32(cell) : 0;
        const char *chain = colon ? strchr(colon + 1, ':') : NULL;
        while (chain && object) {
            uint32_t off = (uint32_t)strtoul(chain + 1, NULL, 0);
            object = gmem_is_mapped(object + off, 4) ? gr32(object + off) : 0;
            chain = strchr(chain + 1, ':');
        }
        fprintf(stderr, "  peek %s at %08x -> %08x\n", name, cell, object);
        for (unsigned k = 0; object && k < length && gmem_is_mapped(object + k, 16); k += 16) {
            fprintf(stderr, "    +%04x:", k);
            for (unsigned b = 0; b < 16; ++b) fprintf(stderr, " %02x", gr8(object + k + b));
            fprintf(stderr, "\n");
        }
    }
    pthread_mutex_unlock(&sample_print_lock);
}

struct sampler {
    pthread_t target;
    double delay;
    int count;
};

static void *sampler_main(void *opaque)
{
    struct sampler *s = opaque;
    usleep((useconds_t)(s->delay * 1e6));
    for (int k = 0; k < s->count; ++k) {
        if (k) sleep(1);
        pthread_mutex_lock(&sampled_lock);
        for (int n = 0; n < sampled_count; ++n) pthread_kill(sampled_threads[n], SIGINFO);
        pthread_mutex_unlock(&sampled_lock);
        usleep(200000);
    }
    free(s);
    return NULL;
}

static void *trigger_main(void *opaque)
{
    const char *path = opaque;
    for (;;) {
        usleep(250000);
        if (unlink(path) != 0) continue;
        pthread_mutex_lock(&sampled_lock);
        for (int n = 0; n < sampled_count; ++n) pthread_kill(sampled_threads[n], SIGINFO);
        pthread_mutex_unlock(&sampled_lock);
    }
    return NULL;
}

static void install_sample_handler(void)
{
    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_sigaction = sample_handler;
    action.sa_flags = SA_SIGINFO;
    sigemptyset(&action.sa_mask);
    sigaction(SIGINFO, &action, NULL);
}

static void start_sampler(void)
{
    const char *trigger = getenv("S32_SAMPLE_TRIGGER");
    if (trigger && *trigger) {
        install_sample_handler();
        pthread_t thread;
        if (pthread_create(&thread, NULL, trigger_main, strdup(trigger)) == 0) pthread_detach(thread);
    }
    const char *after = getenv("S32_BACKTRACE_AFTER");
    if (!after || atof(after) <= 0) return;
    const char *count = getenv("S32_BACKTRACE_COUNT");
    struct sampler *s = calloc(1, sizeof(*s));
    s->target = pthread_self();
    s->delay = atof(after);
    s->count = count && atoi(count) > 0 ? atoi(count) : 1;
    install_sample_handler();
    pthread_t thread;
    if (pthread_create(&thread, NULL, sampler_main, s) == 0) pthread_detach(thread);
}

/* A program with an LC_MAIN entry is called through cpu_call and never reaches interp_start. */
void interp_first_run(struct icore *t)
{
    static pthread_once_t sampler_once = PTHREAD_ONCE_INIT;
    current = (struct ithread *)t;
    pthread_once(&sampler_once, start_sampler);
}

/* Blocks check their own bytes on entry, except those on read-only code. */
static void interp_flush(uint32_t address, uint32_t size)
{
#if S32_JIT
    if (gmem_code_hook) gmem_code_hook(address, size, 1);
#else
    (void)address;
    (void)size;
#endif
}

static void interp_report_current(const char *what)
{
    struct ithread *t = current;
    if (!t || !t->cpu.r[4]) return;
    cpu_report_sample(what, t->cur ? t->cur->eip : t->cpu.insn_eip, t->cpu.r, 0);
}

static int interp_fpu(struct gthread *g, struct cpu_fpu *fpu, int set)
{
    struct ithread *t = ithread_for(g);
    if (!t) return -1;
    struct icpu *c = &t->cpu;
    if (!set) {
        fpu->cw = c->fpu.cw;
        fpu->sw = (uint16_t)((c->fpu.sw & ~0x3800u) | ((c->fpu.top & 7u) << 11));
        fpu->mxcsr = c->mxcsr;
        return 0;
    }
    uint16_t sw = (uint16_t)((c->fpu.sw & ~0xbfu) | (fpu->sw & 0x3fu));
    c->fpu.cw = fpu->cw;
    c->fpu.sw = sw;
    c->mxcsr = fpu->mxcsr;
    return 0;
}

static int interp_thread_state(struct gthread *g, uint32_t regs[16], uint8_t fx[288])
{
    struct ithread *t = ithread_for(g);
    if (!t) return -1;
    const struct icpu *c = &t->cpu;
    static const int order[8] = {R_EAX, R_EBX, R_ECX, R_EDX, R_EDI, R_ESI, R_EBP, R_ESP};
    uint32_t r[8];
    memcpy(r, c->r, sizeof(r));
    struct icpu *held = NULL;
#if S32_JIT
    if (t->jit_base && g->host_thread && !pthread_equal((pthread_t)g->host_thread, pthread_self())) {
        arm_thread_state64_t st;
        mach_msg_type_number_t count = ARM_THREAD_STATE64_COUNT;
        mach_port_t port = pthread_mach_thread_np((pthread_t)g->host_thread);
        if (thread_get_state(port, ARM_THREAD_STATE64, (thread_state_t)&st, &count) == KERN_SUCCESS &&
            jit_context_regs(t, (uintptr_t)arm_thread_state64_get_pc(st), st.__x, r) && fx) {
            arm_neon_state64_t ns;
            count = ARM_NEON_STATE64_COUNT;
            if (thread_get_state(port, ARM_NEON_STATE64, (thread_state_t)&ns, &count) == KERN_SUCCESS &&
                (held = malloc(sizeof(*held)))) {
                memcpy(held, c, sizeof(*held));
                jit_stopped(t, held, (uintptr_t)arm_thread_state64_get_pc(st), (uintptr_t)arm_thread_state64_get_lr(st), ns.__v);
            }
        }
    }
#endif
    for (int k = 0; k < 8; ++k) regs[k] = r[order[k]];
    struct uop *cur = t->cur;
    regs[8] = s32_guest_ds;
    regs[9] = c->eflags;
    regs[10] = cur ? cur->eip : c->insn_eip;
    regs[11] = s32_guest_cs;
    regs[12] = regs[13] = s32_guest_ds;
    regs[14] = c->seg_sel[S_FS];
    regs[15] = c->seg_sel[S_GS] ? c->seg_sel[S_GS] : THREAD_GS;
    if (fx) sse_fxsave_image(held ? held : c, fx);
    free(held);
    return 0;
}

static unsigned interp_new_code(struct gthread *g, uint32_t *out, unsigned most)
{
    const struct ithread *t = ithread_for(g);
    unsigned n = 0;
    for (; t && n < most && n < 16 && n < t->nbuilt; ++n) out[n] = t->built[(t->nbuilt - 1 - n) % 16];
    return n;
}

#if S32_JIT
static const char *interp_title(void) { return jit_enabled ? "translator (arm64)" : "interpreter"; }
#endif

const struct cpu_backend interp_backend = {
    .name = "interpreter",
#if S32_JIT
    .title = interp_title,
#endif
    .init = interp_init,
    .write_stub = interp_write_stub,
    .thread_init = interp_thread_init,
    .thread_free = interp_thread_free,
    .call = interp_call,
    .start = interp_start,
    .flush = interp_flush,
#if S32_JIT
    .code_static = jit_wp_static,
#endif
    .report_current = interp_report_current,
    .fpu = interp_fpu,
    .thread_state = interp_thread_state,
    .signal_here = interp_signal_here,
    .resume = interp_resume,
    .breakpoints = interp_breakpoints,
    .many_left = interp_left,
    .leaf_work = interp_leaf_work,
    .new_code = interp_new_code,
};
