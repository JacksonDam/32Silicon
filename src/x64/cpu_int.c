#include "cpu.h"
#include "load.h"

#include <mach/mach_time.h>
#include <pthread.h>
#include <time.h>

typedef unsigned __int128 u128;
typedef __int128 s128;

static inline uint64_t mask_of(unsigned sz) { return ~0ull >> (64 - 8 * sz); }
static inline uint64_t sign_of(unsigned sz) { return 1ull << (8 * sz - 1); }

static inline uint64_t sext(uint64_t v, unsigned sz)
{
    unsigned s = 64 - 8 * sz;
    return (uint64_t)((int64_t)(v << s) >> s);
}

static inline uint8_t *byte_reg(struct x64_cpu *c, const struct xinsn *i, unsigned n)
{
    return !i->rex && (n & ~3u) == 4 ? (uint8_t *)&c->r[n - 4] + 1 : (uint8_t *)&c->r[n];
}

static inline uint64_t get_reg(struct x64_cpu *c, const struct xinsn *i, unsigned n, unsigned sz)
{
    return sz == 8 ? c->r[n] : sz == 4 ? (uint32_t)c->r[n] : sz == 2 ? (uint16_t)c->r[n] : *byte_reg(c, i, n);
}

static inline void put_reg(struct x64_cpu *c, const struct xinsn *i, unsigned n, unsigned sz, uint64_t v)
{
    if (sz == 8) c->r[n] = v;
    else if (sz == 4) c->r[n] = (uint32_t)v;
    else if (sz == 2) memcpy(&c->r[n], &v, 2);
    else *byte_reg(c, i, n) = (uint8_t)v;
}

static inline uint64_t get_mem(uint64_t a, unsigned sz)
{
    return sz == 8 ? ld64(a) : sz == 4 ? ld32(a) : sz == 2 ? ld16(a) : ld8(a);
}

static inline void put_mem(uint64_t a, unsigned sz, uint64_t v)
{
    if (sz == 8) st64(a, v);
    else if (sz == 4) st32(a, (uint32_t)v);
    else if (sz == 2) st16(a, (uint16_t)v);
    else st8(a, (uint8_t)v);
}

static inline uint64_t get_rm(struct x64_cpu *c, const struct xinsn *i, unsigned sz, uint64_t *a)
{
    if (i->mod == 3) return get_reg(c, i, i->rm, sz);
    return get_mem(*a = x64_ea(c, i), sz);
}

static inline void put_rm(struct x64_cpu *c, const struct xinsn *i, unsigned sz, uint64_t a, uint64_t v)
{
    if (i->mod == 3) put_reg(c, i, i->rm, sz, v);
    else put_mem(a, sz, v);
}

static inline void push(struct x64_cpu *c, uint64_t v)
{
    st64(c->r[X_RSP] - 8, v);
    c->r[X_RSP] -= 8;
}

static inline uint64_t pop(struct x64_cpu *c)
{
    uint64_t v = ld64(c->r[X_RSP]);
    c->r[X_RSP] += 8;
    return v;
}

static inline void lazy(struct x64_cpu *c, unsigned op, unsigned sz, uint64_t res, uint64_t a)
{
    struct xengine *e = E(c);
    e->lf_op = (uint8_t)op;
    e->lf_size = (uint8_t)sz;
    e->lf_res = res;
    e->lf_a = a;
}

static inline uint64_t lazy_b(const struct xengine *e)
{
    uint64_t m = mask_of(e->lf_size);
    switch (e->lf_op) {
    case LF_SUB: return (e->lf_a - e->lf_res) & m;
    case LF_SBB: return (e->lf_a - e->lf_res - e->lf_cin) & m;
    case LF_ADD: return (e->lf_res - e->lf_a) & m;
    case LF_ADC: return (e->lf_res - e->lf_a - e->lf_cin) & m;
    default: return 1;
    }
}

static inline unsigned get_cf(struct x64_cpu *c)
{
    const struct xengine *e = E(c);
    switch (e->lf_op) {
    case LF_NONE: return c->flags & F_CF;
    case LF_ADD: return e->lf_res < e->lf_a;
    case LF_ADC: return e->lf_cin ? e->lf_res <= e->lf_a : e->lf_res < e->lf_a;
    case LF_SUB: return e->lf_a < e->lf_res;
    case LF_SBB: return e->lf_cin ? e->lf_a <= e->lf_res : e->lf_a < e->lf_res;
    case LF_INC:
    case LF_DEC: return (unsigned)e->lf_cin;
    case LF_RAW: return x64_flags(c) & F_CF;
    default: return 0;
    }
}

static inline uint32_t szp(unsigned sz, uint64_t res)
{
    uint32_t f = 0;
    if (!(res & mask_of(sz))) f |= F_ZF;
    if (res & sign_of(sz)) f |= F_SF;
    if (!__builtin_parity(res & 0xff)) f |= F_PF;
    return f;
}

uint64_t x64_flags(struct x64_cpu *c)
{
    struct xengine *e = E(c);
    if (e->lf_op == LF_NONE) return c->flags;
    if (e->lf_op == LF_RAW) {
        set_arith(c, (uint32_t)x64_raw_flags(c));
        return c->flags;
    }
    uint64_t sign = sign_of(e->lf_size), res = e->lf_res, a = e->lf_a, b = lazy_b(e);
    uint32_t f = szp(e->lf_size, res);
    if (get_cf(c)) f |= F_CF;
    switch (e->lf_op) {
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
    }
    c->flags = (c->flags & ~(uint64_t)F_ARITH) | f;
    e->lf_op = LF_NONE;
    return c->flags;
}

void x64_set_flags(struct x64_cpu *c, uint64_t flags)
{
    c->flags = flags;
    x64_raw_store(c, flags);
    E(c)->lf_op = LF_RAW;
}

static inline int cond(struct x64_cpu *c, unsigned cc)
{
    struct xengine *e = E(c);
    int r;
    if (e->lf_op == LF_SUB) {
        uint64_t a = e->lf_a, b = lazy_b(e);
        unsigned sz = e->lf_size;
        switch (cc >> 1 & 7) {
        case 1: r = a < b; return r ^ (cc & 1);
        case 2: r = a == b; return r ^ (cc & 1);
        case 3: r = a <= b; return r ^ (cc & 1);
        case 4: r = (e->lf_res & sign_of(sz)) != 0; return r ^ (cc & 1);
        case 6: r = (int64_t)sext(a, sz) < (int64_t)sext(b, sz); return r ^ (cc & 1);
        case 7: r = (int64_t)sext(a, sz) <= (int64_t)sext(b, sz); return r ^ (cc & 1);
        }
    } else if (e->lf_op == LF_LOGIC) {
        int neg = (e->lf_res & sign_of(e->lf_size)) != 0, zero = e->lf_res == 0;
        switch (cc >> 1 & 7) {
        case 0: case 1: return cc & 1;
        case 2: case 3: return zero ^ (int)(cc & 1);
        case 4: case 6: return neg ^ (int)(cc & 1);
        case 7: return (zero || neg) ^ (int)(cc & 1);
        }
    }
    uint64_t f = x64_flags(c);
    switch (cc >> 1 & 7) {
    case 0: r = (f & F_OF) != 0; break;
    case 1: r = (f & F_CF) != 0; break;
    case 2: r = (f & F_ZF) != 0; break;
    case 3: r = (f & (F_CF | F_ZF)) != 0; break;
    case 4: r = (f & F_SF) != 0; break;
    case 5: r = (f & F_PF) != 0; break;
    case 6: r = ((f & F_SF) != 0) != ((f & F_OF) != 0); break;
    default: r = (f & F_ZF) || ((f & F_SF) != 0) != ((f & F_OF) != 0); break;
    }
    return r ^ (int)(cc & 1);
}

static inline uint64_t alu_value(unsigned op, uint64_t m, uint64_t a, uint64_t b, unsigned cin)
{
    switch (op & 7) {
    case 0: return (a + b) & m;
    case 1: return (a | b) & m;
    case 2: return (a + b + cin) & m;
    case 3: return (a - b - cin) & m;
    case 4: return a & b & m;
    case 6: return (a ^ b) & m;
    default: return (a - b) & m;
    }
}

static inline void alu_flags(struct x64_cpu *c, unsigned op, unsigned sz, uint64_t a, unsigned cin, uint64_t r)
{
    static const uint8_t kind[8] = {LF_ADD, LF_LOGIC, LF_ADC, LF_SBB, LF_LOGIC, LF_SUB, LF_LOGIC, LF_SUB};
    E(c)->lf_cin = cin;
    lazy(c, kind[op & 7], sz, r, a);
}

static inline unsigned alu_carry(struct x64_cpu *c, unsigned op)
{
    return (op & 6) == 2 ? get_cf(c) : 0;
}

/* a and b without anything above their size */
static inline uint64_t alu(struct x64_cpu *c, unsigned op, unsigned sz, uint64_t a, uint64_t b)
{
    unsigned cin = alu_carry(c, op);
    uint64_t r = alu_value(op, mask_of(sz), a, b, cin);
    alu_flags(c, op, sz, a, cin, r);
    return r;
}

/* A locked access that crosses 16 bytes is atomic among the program's locked ones only. */
static pthread_mutex_t split_lock = PTHREAD_MUTEX_INITIALIZER;

static inline int whole(uint64_t a, unsigned sz) { return (a & 15) + sz <= 16; }

static void split_begin(uint64_t a, unsigned sz)
{
    may_write(a);
    may_write_all(a, sz);
    pthread_mutex_lock(&split_lock);
}

static int cas_mem(uint64_t a, unsigned sz, uint64_t *expected, uint64_t desired)
{
    if (__builtin_expect(whole(a, sz), 1)) {
        switch (sz) {
#define CAS(t) { \
        t was = (t)*expected; \
        int ok = __atomic_compare_exchange_n((t *)a, &was, (t)desired, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); \
        *expected = was; \
        return ok; \
    }
        case 1: CAS(uint8_t)
        case 2: CAS(uint16_t)
        case 4: CAS(uint32_t)
        default: CAS(uint64_t)
#undef CAS
        }
    }
    split_begin(a, sz);
    uint64_t now = get_mem(a, sz);
    int ok = now == *expected;
    if (ok) put_mem(a, sz, desired);
    else *expected = now;
    pthread_mutex_unlock(&split_lock);
    return ok;
}

static uint64_t xchg_mem(uint64_t a, unsigned sz, uint64_t v)
{
    if (__builtin_expect(whole(a, sz), 1)) {
        switch (sz) {
        case 1: return __atomic_exchange_n((uint8_t *)a, (uint8_t)v, __ATOMIC_SEQ_CST);
        case 2: return __atomic_exchange_n((uint16_t *)a, (uint16_t)v, __ATOMIC_SEQ_CST);
        case 4: return __atomic_exchange_n((uint32_t *)a, (uint32_t)v, __ATOMIC_SEQ_CST);
        default: return __atomic_exchange_n((uint64_t *)a, v, __ATOMIC_SEQ_CST);
        }
    }
    split_begin(a, sz);
    uint64_t old = get_mem(a, sz);
    put_mem(a, sz, v);
    pthread_mutex_unlock(&split_lock);
    return old;
}

static uint64_t add_mem(uint64_t a, unsigned sz, uint64_t v)
{
    if (__builtin_expect(whole(a, sz), 1)) {
        switch (sz) {
        case 1: return __atomic_fetch_add((uint8_t *)a, (uint8_t)v, __ATOMIC_SEQ_CST);
        case 2: return __atomic_fetch_add((uint16_t *)a, (uint16_t)v, __ATOMIC_SEQ_CST);
        case 4: return __atomic_fetch_add((uint32_t *)a, (uint32_t)v, __ATOMIC_SEQ_CST);
        default: return __atomic_fetch_add((uint64_t *)a, v, __ATOMIC_SEQ_CST);
        }
    }
    uint64_t old = get_mem(a, sz);
    while (!cas_mem(a, sz, &old, (old + v) & mask_of(sz))) {}
    return old;
}

/* Reads the operand, and writes what f gives: LOCK in one step, otherwise in two. */
#define CHANGE_RM(old, result) do { \
        if (i->mod != 3 && (i->pfx & PFX_LOCK)) { \
            a = x64_ea(c, i); \
            old = get_mem(a, sz); \
            for (;;) { \
                uint64_t made = (result); \
                if (cas_mem(a, sz, &old, made)) break; \
            } \
        } else { \
            old = get_rm(c, i, sz, &a); \
            put_rm(c, i, sz, a, (result)); \
        } \
    } while (0)

static void alu_rm(struct x64_cpu *c, const struct xinsn *i, unsigned op, unsigned sz, uint64_t b)
{
    uint64_t a = 0, old, m = mask_of(sz);
    unsigned cin = alu_carry(c, op);
    b &= m;
    if ((op & 7) == 7) old = get_rm(c, i, sz, &a);
    else if ((op & 7) == 0 && i->mod != 3 && (i->pfx & PFX_LOCK)) old = add_mem(x64_ea(c, i), sz, b);
    else CHANGE_RM(old, alu_value(op, m, old, b, cin));
    alu_flags(c, op, sz, old, cin, alu_value(op, m, old, b, cin));
}

static uint64_t rotate(struct x64_cpu *c, unsigned kind, unsigned sz, uint64_t a, unsigned count)
{
    unsigned bits = sz * 8, n;
    uint64_t m = mask_of(sz), sign = sign_of(sz), r = a, f = x64_flags(c);
    unsigned cf = f & F_CF, of;
    if (kind < 2) {
        n = count % bits;
        if (n) r = (kind ? a >> n | a << (bits - n) : a << n | a >> (bits - n)) & m;
        cf = kind ? (r & sign) != 0 : r & 1;
        of = kind ? ((r & sign) != 0) ^ ((r & sign >> 1) != 0) : ((r & sign) != 0) ^ cf;
    } else {
        n = count % (bits + 1);
        of = ((a & sign) != 0) ^ cf;
        for (unsigned k = 0; k < n; ++k) {
            unsigned out = kind == 2 ? (r & sign) != 0 : r & 1;
            r = kind == 2 ? (r << 1 | cf) & m : r >> 1 | (cf ? sign : 0);
            cf = out;
        }
        of = kind == 2 ? ((r & sign) != 0) ^ cf : ((r & sign) != 0) ^ ((r & sign >> 1) != 0);
        if (!n) return a;
    }
    c->flags = (f & ~(uint64_t)(F_CF | F_OF)) | cf | (of ? F_OF : 0);
    return r;
}

static uint64_t shift(struct x64_cpu *c, unsigned kind, unsigned sz, uint64_t a, unsigned count)
{
    unsigned bits = sz * 8, cf, of;
    uint64_t m = mask_of(sz), sign = sign_of(sz), r;
    count &= sz == 8 ? 63 : 31;
    if (!count) return a;
    if (kind < 4) return rotate(c, kind, sz, a, count);
    if (kind == 5) {
        r = a >> count;
        cf = a >> (count - 1) & 1;
        of = (a & sign) != 0;
    } else if (kind == 7) {
        int64_t s = (int64_t)sext(a, sz);
        r = (uint64_t)(s >> count) & m;
        cf = (unsigned)(s >> (count - 1)) & 1;
        of = 0;
    } else {
        r = a << count & m;
        cf = count <= bits ? a >> (bits - count) & 1 : 0;
        of = ((r & sign) != 0) ^ cf;
    }
    set_arith(c, szp(sz, r) | cf | (of ? F_OF : 0));
    return r;
}

static uint64_t shift_double(struct x64_cpu *c, unsigned sz, uint64_t a, uint64_t b, unsigned count, int right)
{
    unsigned bits = sz * 8, cf;
    uint64_t r;
    count &= sz == 8 ? 63 : 31;
    if (!count) return a;
    if (sz == 2) {
        if (!right) {
            uint64_t v = (a << 16 | b) << 16 | a;
            r = v >> (32 - count) & 0xffff;
            cf = v >> (48 - count) & 1;
        } else {
            uint64_t v = (a << 16 | b) << 16 | a;
            r = v >> count & 0xffff;
            cf = v >> (count - 1) & 1;
        }
    } else if (!right) {
        r = (a << count | b >> (bits - count)) & mask_of(sz);
        cf = a >> (bits - count) & 1;
    } else {
        r = (a >> count | b << (bits - count)) & mask_of(sz);
        cf = a >> (count - 1) & 1;
    }
    set_arith(c, szp(sz, r) | cf | ((r ^ a) & sign_of(sz) ? F_OF : 0));
    return r;
}

static void multiply(struct x64_cpu *c, const struct xinsn *i, unsigned sz, uint64_t v, int is_signed)
{
    uint64_t a = get_reg(c, i, X_RAX, sz), lo, hi;
    int over;
    if (sz == 8) {
        u128 p = is_signed ? (u128)((s128)(int64_t)a * (int64_t)v) : (u128)a * v;
        lo = (uint64_t)p;
        hi = (uint64_t)(p >> 64);
    } else {
        uint64_t p = is_signed ? sext(a, sz) * sext(v, sz) : a * v;
        lo = p & mask_of(sz);
        hi = p >> (8 * sz) & mask_of(sz);
    }
    over = is_signed ? hi != ((lo & sign_of(sz)) ? mask_of(sz) : 0) : hi != 0;
    if (sz == 1) {
        put_reg(c, i, X_RAX, 2, lo | hi << 8);
    } else {
        put_reg(c, i, X_RAX, sz, lo);
        put_reg(c, i, X_RDX, sz, hi);
    }
    set_arith(c, szp(sz, lo) | (over ? F_CF | F_OF : 0));
}

static uint64_t multiply_two(struct x64_cpu *c, unsigned sz, uint64_t a, uint64_t b)
{
    s128 p = (s128)(int64_t)sext(a, sz) * (int64_t)sext(b, sz);
    uint64_t r = (uint64_t)p & mask_of(sz);
    set_arith(c, szp(sz, r) | ((s128)(int64_t)sext(r, sz) != p ? F_CF | F_OF : 0));
    return r;
}

static void divide(struct x64_cpu *c, const struct xinsn *i, unsigned sz, uint64_t v, int is_signed)
{
    uint64_t lo = get_reg(c, i, X_RAX, sz == 1 ? 2 : sz), hi = sz == 1 ? 0 : get_reg(c, i, X_RDX, sz), q, r;
    if (!v) x64_raise(c, X_EXC_DE);
    if (sz == 8 && is_signed) {
        s128 n = (s128)((u128)hi << 64 | lo), d = (int64_t)v;
        if (d == -1 && n == (s128)((u128)1 << 127)) x64_raise(c, X_EXC_DE);
        s128 quotient = n / d;
        if (quotient != (int64_t)quotient) x64_raise(c, X_EXC_DE);
        q = (uint64_t)quotient;
        r = (uint64_t)(n % d);
    } else if (sz == 8) {
        if (hi >= v) x64_raise(c, X_EXC_DE);
        if (!hi) {
            q = lo / v;
            r = lo % v;
        } else {
            u128 n = (u128)hi << 64 | lo;
            q = (uint64_t)(n / v);
            r = (uint64_t)(n % v);
        }
    } else {
        unsigned bits = 8 * sz;
        uint64_t n = sz == 1 ? lo : hi << bits | lo;
        if (is_signed) {
            int64_t s = (int64_t)sext(n, sz == 1 ? 2 : 2 * sz), d = (int64_t)sext(v, sz);
            if (d == -1 && s == INT64_MIN) x64_raise(c, X_EXC_DE);
            int64_t quotient = s / d;
            if ((int64_t)sext((uint64_t)quotient, sz) != quotient) x64_raise(c, X_EXC_DE);
            q = (uint64_t)quotient;
            r = (uint64_t)(s % d);
        } else {
            q = n / v;
            r = n % v;
            if (q >> bits) x64_raise(c, X_EXC_DE);
        }
    }
    if (sz == 1) {
        put_reg(c, i, X_RAX, 2, (q & 0xff) | (r & 0xff) << 8);
    } else {
        put_reg(c, i, X_RAX, sz, q);
        put_reg(c, i, X_RDX, sz, r);
    }
}

/* how many elements both addresses have left in their pages, so that a fault finds the registers right */
static uint64_t page_run(uint64_t x, uint64_t y, uint64_t n, unsigned sz)
{
    uint64_t a = 0x4000 - (x & 0x3fff), b = 0x4000 - (y & 0x3fff), k = (a < b ? a : b) / sz;
    if (!k) k = 1;
    return k < n ? k : n;
}

static void string_op(struct x64_cpu *c, const struct xinsn *i, unsigned kind, unsigned sz)
{
    int rep = (i->pfx & (PFX_F2 | PFX_F3)) != 0, short_ = (i->pfx & PFX_67) != 0;
    int64_t delta = c->flags & F_DF ? -(int64_t)sz : (int64_t)sz;
    uint64_t *si = &c->r[X_RSI], *di = &c->r[X_RDI], *cx = &c->r[X_RCX], base = i->seg == SEG_GS ? c->gs : 0;
    uint64_t n = !rep ? 1 : short_ ? (uint32_t)*cx : *cx, m = short_ ? 0xffffffff : ~0ull;
    if (rep && !n) return;
#define ADVANCE(r, by) (*(r) = (*(r) + (uint64_t)(by)) & m)
    while (n) {
        uint64_t s = (*si & m) + base, d = *di & m, v, k = 1;
        switch (kind) {
        case 0: /* movs */
            if (n > 1 && delta > 0) {
                k = page_run(s, d, n, sz);
                if (d > s && d - s < k * sz) k = (d - s) / sz ? (d - s) / sz : 1;
                if (k > 1) {
                    memcpy((void *)d, (const void *)s, k * sz);
                    break;
                }
            }
            put_mem(d, sz, get_mem(s, sz));
            break;
        case 1: /* cmps */
            alu(c, 7, sz, get_mem(s, sz), get_mem(d, sz));
            break;
        case 2: /* scas */
            alu(c, 7, sz, get_reg(c, i, X_RAX, sz), get_mem(d, sz));
            break;
        case 3: /* stos */
            v = get_reg(c, i, X_RAX, sz);
            if (n > 1 && delta > 0) {
                k = page_run(d, d, n, sz);
                if (sz == 1) memset((void *)d, (int)v, k);
                else if (sz == 4) memset_pattern4((void *)d, &v, k * 4);
                else if (sz == 8) memset_pattern8((void *)d, &v, k * 8);
                else k = 1;
                if (k > 1 || sz != 2) break;
            }
            put_mem(d, sz, v);
            break;
        default: /* lods */
            put_reg(c, i, X_RAX, sz, get_mem(s, sz));
            break;
        }
        if (kind == 0 || kind == 1 || kind == 4) ADVANCE(si, delta * (int64_t)k);
        if (kind != 4) ADVANCE(di, delta * (int64_t)k);
        if (rep) ADVANCE(cx, -k);
        n -= k;
        if (rep && (kind == 1 || kind == 2)) {
            int equal = E(c)->lf_res == 0;
            if (equal == ((i->pfx & PFX_F2) != 0)) break;
        }
    }
#undef ADVANCE
}

static void cpuid(struct x64_cpu *c)
{
    static const char brand[48] = "Intel(R) Core(TM) i5 CPU 750 @ 2.67GHz";
    uint32_t leaf = (uint32_t)c->r[X_RAX], sub = (uint32_t)c->r[X_RCX], v[4] = {0, 0, 0, 0};
    switch (leaf) {
    case 0: {
        static const uint32_t name[4] = {11, 0x756e6547, 0x6c65746e, 0x49656e69};
        memcpy(v, name, 16);
        break;
    }
    case 1: /* SSE to SSE4.2, CX16, POPCNT; no AVX, no XSAVE */
        v[0] = 0x000106e5;
        v[1] = 0x00100800;
        v[2] = 1u << 0 | 1u << 9 | 1u << 13 | 1u << 19 | 1u << 20 | 1u << 23;
        v[3] = 0x178bfbff;
        break;
    case 4:
        if (sub < 4) {
            static const uint32_t caches[4][4] = {{0x1c004121, 0x01c0003f, 63, 0}, {0x1c004122, 0x00c0003f, 127, 0},
                                                  {0x1c004143, 0x01c0003f, 511, 0}, {0x1c03c163, 0x03c0003f, 8191, 2}};
            memcpy(v, caches[sub], 16);
        }
        break;
    case 0x80000000:
        v[0] = 0x80000008;
        break;
    case 0x80000001:
        v[2] = 1;
        v[3] = 1u << 11 | 1u << 20 | 1u << 27 | 1u << 29;
        break;
    case 0x80000002: case 0x80000003: case 0x80000004:
        memcpy(v, brand + (leaf - 0x80000002) * 16, 16);
        break;
    case 0x80000006:
        v[2] = 0x01006040;
        break;
    case 0x80000008:
        v[0] = 0x3024;
        break;
    }
    c->r[X_RAX] = v[0];
    c->r[X_RBX] = v[1];
    c->r[X_RCX] = v[2];
    c->r[X_RDX] = v[3];
}

static void two_byte(struct x64_cpu *c, const struct xinsn *i);

static inline void jump_if(struct x64_cpu *c, const struct xinsn *i, int taken)
{
    if (taken) c->rip = i->next + i->imm;
}

static void change_flags(struct x64_cpu *c, uint64_t v)
{
    const uint64_t may = F_ARITH | F_DF | F_AC | F_ID | 0x4000;
    c->flags = (v & may) | F_FIXED;
    E(c)->lf_op = LF_NONE;
}

static int may_lock(const struct xinsn *i)
{
    unsigned op = i->op, g = i->reg & 7;
    if (!i->has_modrm || i->mod == 3) return 0;
    if (op < 0x40) return (op & 7) < 2 && op < 0x38;
    switch (op) {
    case 0x80: case 0x81: case 0x83: return g != 7;
    case 0x86: case 0x87: case 0xfe: case 0xff: return op < 0xfe || g < 2;
    case 0xf6: case 0xf7: return g == 2 || g == 3;
    case 0x1ab: case 0x1b3: case 0x1bb: case 0x1b0: case 0x1b1: case 0x1c0: case 0x1c1: return 1;
    case 0x1ba: return g > 4;
    case 0x1c7: return g == 1;
    }
    return 0;
}

void x64_exec(struct x64_cpu *c, const struct xinsn *i)
{
    unsigned op = i->op, sz = op & 1 ? i->osz : 1, osz = i->osz;
    uint64_t a = 0, v, old;

    if (__builtin_expect(i->pfx & PFX_LOCK, 0) && !may_lock(i)) x64_raise(c, X_EXC_UD);
    if (op >= 0x100) {
        if (op == OP_THREAD_VARIABLE) x64_thread_variable(c);
        else if (op == OP_CHANGED) x64_code_changed(i->rip, (uint64_t)i->imm);
        else if (op == OP_FP_KIND) x64_jit_other_kind(c, (uint64_t)i->imm);
        else two_byte(c, i);
        return;
    }

    switch (op) {
#define ALU_CASES(k) \
    case k: case k + 1: alu_rm(c, i, k >> 3, sz, get_reg(c, i, i->reg, sz)); return; \
    case k + 2: case k + 3: \
        v = get_reg(c, i, i->reg, sz); \
        old = get_rm(c, i, sz, &a); \
        v = alu(c, k >> 3, sz, v, old); \
        if (k != 0x38) put_reg(c, i, i->reg, sz, v); \
        return; \
    case k + 4: case k + 5: \
        v = alu(c, k >> 3, sz, get_reg(c, i, X_RAX, sz), i->imm & mask_of(sz)); \
        if (k != 0x38) put_reg(c, i, X_RAX, sz, v); \
        return;
    ALU_CASES(0x00) ALU_CASES(0x08) ALU_CASES(0x10) ALU_CASES(0x18)
    ALU_CASES(0x20) ALU_CASES(0x28) ALU_CASES(0x30) ALU_CASES(0x38)

    case 0x50 ... 0x57:
        v = c->r[(op & 7) | (i->rex & 1) << 3];
        if (osz == 2) {
            st16(c->r[X_RSP] - 2, (uint16_t)v);
            c->r[X_RSP] -= 2;
        } else {
            push(c, v);
        }
        return;
    case 0x58 ... 0x5f: {
        unsigned n = (op & 7) | (i->rex & 1) << 3;
        if (osz == 2) {
            v = ld16(c->r[X_RSP]);
            c->r[X_RSP] += 2;
            put_reg(c, i, n, 2, v);
        } else {
            v = pop(c);
            c->r[n] = v;
        }
        return;
    }
    case 0x63:
        if (osz == 2) put_reg(c, i, i->reg, 2, get_rm(c, i, 2, &a));
        else put_reg(c, i, i->reg, osz, sext(get_rm(c, i, 4, &a), 4));
        return;
    case 0x68:
    case 0x6a:
        if (osz == 2) {
            st16(c->r[X_RSP] - 2, (uint16_t)i->imm);
            c->r[X_RSP] -= 2;
        } else {
            push(c, i->imm);
        }
        return;
    case 0x69:
    case 0x6b:
        v = get_rm(c, i, osz, &a);
        put_reg(c, i, i->reg, osz, multiply_two(c, osz, v, i->imm));
        return;
    case 0x70 ... 0x7f:
        jump_if(c, i, cond(c, op & 15));
        return;
    case 0x80:
    case 0x81:
    case 0x83:
        alu_rm(c, i, i->reg & 7, sz, i->imm);
        return;
    case 0x84:
    case 0x85:
        v = get_rm(c, i, sz, &a) & get_reg(c, i, i->reg, sz);
        lazy(c, LF_LOGIC, sz, v, 0);
        return;
    case 0x86:
    case 0x87:
        v = get_reg(c, i, i->reg, sz);
        if (i->mod == 3) {
            old = get_reg(c, i, i->rm, sz);
            put_reg(c, i, i->rm, sz, v);
        } else {
            old = xchg_mem(x64_ea(c, i), sz, v);
        }
        put_reg(c, i, i->reg, sz, old);
        return;
    case 0x88:
    case 0x89:
        v = get_reg(c, i, i->reg, sz);
        put_rm(c, i, sz, i->mod == 3 ? 0 : x64_ea(c, i), v);
        return;
    case 0x8a:
    case 0x8b:
        put_reg(c, i, i->reg, sz, get_rm(c, i, sz, &a));
        return;
    case 0x8c: {
        static const uint16_t selector[8] = {0, 0x2b, 0x23, 0, 0, 0, 0, 0};
        if ((i->reg & 7) > 5) x64_raise(c, X_EXC_UD);
        v = selector[i->reg & 7];
        if (i->mod == 3) put_reg(c, i, i->rm, osz, v);
        else st16(x64_ea(c, i), (uint16_t)v);
        return;
    }
    case 0x8d: {
        if (i->mod == 3) x64_raise(c, X_EXC_UD);
        struct xinsn plain = *i;
        plain.seg = 0;
        put_reg(c, i, i->reg, osz, x64_ea(c, &plain));
        return;
    }
    case 0x8e:
        if ((i->reg & 7) == 1 || (i->reg & 7) > 5) x64_raise(c, X_EXC_UD);
        v = get_rm(c, i, 2, &a);
        if (v > 3 && v != 0x23) x64_raise(c, X_EXC_GP);
        return;
    case 0x8f: {
        if (i->reg & 7) x64_raise(c, X_EXC_UD);
        unsigned n = osz == 2 ? 2 : 8;
        uint64_t sp = c->r[X_RSP];
        v = get_mem(sp, n);
        c->r[X_RSP] = sp + n;
        if (i->mod == 3) {
            put_reg(c, i, i->rm, n, v);
            return;
        }
        a = x64_ea(c, i);
        c->r[X_RSP] = sp;
        put_mem(a, n, v);
        c->r[X_RSP] = sp + n;
        return;
    }
    case 0x90:
        if (!(i->rex & 1)) return;
        /* fall through */
    case 0x91 ... 0x97: {
        unsigned n = (op & 7) | (i->rex & 1) << 3;
        v = get_reg(c, i, X_RAX, osz);
        put_reg(c, i, X_RAX, osz, get_reg(c, i, n, osz));
        put_reg(c, i, n, osz, v);
        return;
    }
    case 0x98:
        put_reg(c, i, X_RAX, osz, sext(c->r[X_RAX], osz / 2));
        return;
    case 0x99:
        put_reg(c, i, X_RDX, osz, (uint64_t)((int64_t)sext(c->r[X_RAX], osz) >> 63));
        return;
    case 0x9b:
        return;
    case 0x9c:
        v = x64_flags(c) & ~(uint64_t)0x30100;
        if (osz == 2) {
            st16(c->r[X_RSP] - 2, (uint16_t)v);
            c->r[X_RSP] -= 2;
        } else {
            push(c, v);
        }
        return;
    case 0x9d:
        if (osz == 2) {
            v = (x64_flags(c) & ~0xffffull) | ld16(c->r[X_RSP]);
            c->r[X_RSP] += 2;
        } else {
            v = pop(c);
        }
        change_flags(c, v);
        return;
    case 0x9e:
        set_arith(c, (x64_flags(c) & F_OF) | (c->r[X_RAX] >> 8 & (F_ARITH & ~F_OF)));
        return;
    case 0x9f:
        ((uint8_t *)&c->r[X_RAX])[1] = (uint8_t)((x64_flags(c) & (F_ARITH & ~F_OF)) | 2);
        return;
    case 0xa0:
    case 0xa1:
        put_reg(c, i, X_RAX, sz, get_mem(x64_ea(c, i), sz));
        return;
    case 0xa2:
    case 0xa3:
        put_mem(x64_ea(c, i), sz, get_reg(c, i, X_RAX, sz));
        return;
    case 0xa4: case 0xa5: string_op(c, i, 0, sz); return;
    case 0xa6: case 0xa7: string_op(c, i, 1, sz); return;
    case 0xaa: case 0xab: string_op(c, i, 3, sz); return;
    case 0xac: case 0xad: string_op(c, i, 4, sz); return;
    case 0xae: case 0xaf: string_op(c, i, 2, sz); return;
    case 0xa8:
    case 0xa9:
        lazy(c, LF_LOGIC, sz, get_reg(c, i, X_RAX, sz) & i->imm, 0);
        return;
    case 0xb0 ... 0xb7:
        put_reg(c, i, (op & 7) | (i->rex & 1) << 3, 1, i->imm);
        return;
    case 0xb8 ... 0xbf:
        put_reg(c, i, (op & 7) | (i->rex & 1) << 3, osz, i->imm);
        return;
    case 0xc0: case 0xc1:
    case 0xd0: case 0xd1:
    case 0xd2: case 0xd3: {
        unsigned count = op < 0xd0 ? (unsigned)i->imm & 0xff : op < 0xd2 ? 1 : (unsigned)c->r[X_RCX] & 0xff;
        old = get_rm(c, i, sz, &a);
        if (i->mod != 3 && !(count & (sz == 8 ? 63 : 31))) return;
        if (i->mod != 3) may_write(a);
        put_rm(c, i, sz, a, shift(c, i->reg & 7, sz, old, count));
        return;
    }
    case 0xc2:
    case 0xc3:
        c->rip = pop(c);
        c->r[X_RSP] += op == 0xc2 ? i->imm : 0;
        return;
    case 0xc6:
    case 0xc7:
        if (i->reg & 7) x64_raise(c, X_EXC_UD);
        put_rm(c, i, sz, i->mod == 3 ? 0 : x64_ea(c, i), i->imm);
        return;
    case 0xc8: {
        unsigned size = i->imm & 0xffff, level = i->imm >> 16 & 31;
        uint64_t sp = c->r[X_RSP], bp = c->r[X_RBP], frame;
        st64(sp -= 8, bp);
        frame = sp;
        for (unsigned k = 1; k < level; ++k) st64(sp -= 8, ld64(bp -= 8));
        if (level) st64(sp -= 8, frame);
        c->r[X_RBP] = frame;
        c->r[X_RSP] = sp - size;
        return;
    }
    case 0xc9:
        v = ld64(c->r[X_RBP]);
        c->r[X_RSP] = c->r[X_RBP] + 8;
        c->r[X_RBP] = v;
        return;
    case 0xcc: x64_raise(c, X_EXC_BP);
    case 0xf1: x64_raise(c, X_EXC_DB);
    case 0xcd:
        if ((i->imm & 0xff) == 3) x64_raise(c, X_EXC_BP);
        x64_raise(c, X_EXC_GP);
    case 0xca: case 0xcb: case 0xcf:
    case 0x6c: case 0x6d: case 0x6e: case 0x6f: case 0xe4: case 0xe5: case 0xe6: case 0xe7:
    case 0xec: case 0xed: case 0xee: case 0xef: case 0xf4: case 0xfa: case 0xfb:
        x64_raise(c, X_EXC_GP);
    case 0xd7:
        v = c->r[X_RBX] + (c->r[X_RAX] & 0xff);
        if (i->pfx & PFX_67) v = (uint32_t)v;
        if (i->seg == SEG_GS) v += c->gs;
        *(uint8_t *)&c->r[X_RAX] = ld8(v);
        return;
    case 0xd8 ... 0xdf:
        x64_x87(c, i);
        return;
    case 0xe0:
    case 0xe1:
    case 0xe2:
        v = i->pfx & PFX_67 ? (uint32_t)(c->r[X_RCX] - 1) : c->r[X_RCX] - 1;
        c->r[X_RCX] = v;
        jump_if(c, i, v && (op == 0xe2 || (int)(x64_flags(c) >> 6 & 1) == (op == 0xe1)));
        return;
    case 0xe3:
        jump_if(c, i, !(i->pfx & PFX_67 ? (uint32_t)c->r[X_RCX] : c->r[X_RCX]));
        return;
    case 0xe8:
        push(c, i->next);
        /* fall through */
    case 0xe9:
    case 0xeb:
        c->rip = i->next + i->imm;
        return;
    case 0xf5: set_arith(c, (x64_flags(c) & F_ARITH) ^ F_CF); return;
    case 0xf8: set_arith(c, x64_flags(c) & (F_ARITH & ~F_CF)); return;
    case 0xf9: set_arith(c, (x64_flags(c) & F_ARITH) | F_CF); return;
    case 0xfc: c->flags &= ~(uint64_t)F_DF; return;
    case 0xfd: c->flags |= F_DF; return;
    case 0xf6:
    case 0xf7:
        switch (i->reg & 7) {
        case 0:
        case 1:
            lazy(c, LF_LOGIC, sz, get_rm(c, i, sz, &a) & i->imm & mask_of(sz), 0);
            return;
        case 2:
            CHANGE_RM(old, ~old);
            return;
        case 3:
            CHANGE_RM(old, -old);
            lazy(c, LF_SUB, sz, -old & mask_of(sz), 0);
            return;
        case 4:
        case 5:
            multiply(c, i, sz, get_rm(c, i, sz, &a), (i->reg & 7) == 5);
            return;
        default:
            divide(c, i, sz, get_rm(c, i, sz, &a), (i->reg & 7) == 7);
            return;
        }
    case 0xfe:
    case 0xff:
        switch (i->reg & 7) {
        case 0:
        case 1: {
            int down = i->reg & 1;
            unsigned cf = get_cf(c);
            CHANGE_RM(old, down ? old - 1 : old + 1);
            E(c)->lf_cin = cf;
            lazy(c, down ? LF_DEC : LF_INC, sz, (down ? old - 1 : old + 1) & mask_of(sz), old);
            return;
        }
        case 2:
            if (op == 0xfe) break;
            v = get_rm(c, i, 8, &a);
            push(c, i->next);
            c->rip = v;
            return;
        case 4:
            if (op == 0xfe) break;
            c->rip = get_rm(c, i, 8, &a);
            return;
        case 6:
            if (op == 0xfe) break;
            if (osz == 2) {
                v = get_rm(c, i, 2, &a);
                st16(c->r[X_RSP] - 2, (uint16_t)v);
                c->r[X_RSP] -= 2;
            } else {
                push(c, get_rm(c, i, 8, &a));
            }
            return;
        }
        break;
    }
    x64_raise(c, X_EXC_UD);
}

static void bit_op(struct x64_cpu *c, const struct xinsn *i, unsigned kind, uint64_t n, int string)
{
    unsigned sz = i->osz, bit = (unsigned)n & (8 * sz - 1);
    uint64_t a = 0, old, m = 1ull << bit;
    if (i->mod == 3) {
        old = c->r[i->rm];
    } else {
        a = x64_ea(c, i);
        if (string) a += (uint64_t)((int64_t)sext(n, sz) >> (sz == 8 ? 6 : sz == 4 ? 5 : 4)) * sz;
        old = get_mem(a, sz);
    }
#define CHANGED (kind == 1 ? old | m : kind == 2 ? old & ~m : old ^ m)
    if (kind && i->mod == 3) put_reg(c, i, i->rm, sz, CHANGED);
    else if (kind && (i->pfx & PFX_LOCK)) while (!cas_mem(a, sz, &old, CHANGED)) {}
    else if (kind) put_mem(a, sz, CHANGED);
#undef CHANGED
    set_arith(c, (uint32_t)(x64_flags(c) & (F_ARITH & ~F_CF)) | (old >> bit & 1));
}

static void compare_exchange_two(struct x64_cpu *c, const struct xinsn *i)
{
    uint64_t a = x64_ea(c, i), f = x64_flags(c) & ~(uint64_t)F_ZF;
    int ok;
    if (i->osz == 8) {
        if (a & 15) x64_raise(c, X_EXC_GP);
        u128 was = (u128)c->r[X_RDX] << 64 | c->r[X_RAX], to = (u128)c->r[X_RCX] << 64 | c->r[X_RBX];
        ok = __atomic_compare_exchange_n((u128 *)a, &was, to, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
        if (!ok) {
            c->r[X_RAX] = (uint64_t)was;
            c->r[X_RDX] = (uint64_t)(was >> 64);
        }
    } else {
        uint64_t was = c->r[X_RDX] << 32 | (uint32_t)c->r[X_RAX];
        ok = cas_mem(a, 8, &was, c->r[X_RCX] << 32 | (uint32_t)c->r[X_RBX]);
        if (!ok) {
            c->r[X_RAX] = (uint32_t)was;
            c->r[X_RDX] = was >> 32;
        }
    }
    c->flags = f | (ok ? F_ZF : 0);
}

static uint64_t ticks(void)
{
    return clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
}

static void two_byte(struct x64_cpu *c, const struct xinsn *i)
{
    unsigned op = i->op & 0xff, sz = op & 1 ? i->osz : 1, osz = i->osz;
    uint64_t a = 0, v, old;
    if (i->op < 0x200) switch (op) {
    case 0x05:
    case 0x34:
        x64_flags(c);
        x64_system_call(c);
        return;
    case 0x00: case 0x01: case 0x02: case 0x03:
        if (i->modrm == 0xf9 && op == 1) {
            v = ticks();
            c->r[X_RAX] = (uint32_t)v;
            c->r[X_RDX] = v >> 32;
            c->r[X_RCX] = 0;
            return;
        }
        if (op == 1 && i->modrm == 0xd0) break;
        x64_raise(c, X_EXC_GP);
    case 0x06: case 0x08: case 0x09: case 0x20: case 0x21: case 0x22: case 0x23: case 0x30: case 0x32: case 0x33: case 0x35:
        x64_raise(c, X_EXC_GP);
    case 0x0d: case 0x18 ... 0x1f:
        return;
    case 0x31:
        v = ticks();
        c->r[X_RAX] = (uint32_t)v;
        c->r[X_RDX] = v >> 32;
        return;
    case 0x40 ... 0x4f:
        v = get_rm(c, i, osz, &a);
        put_reg(c, i, i->reg, osz, cond(c, op & 15) ? v : get_reg(c, i, i->reg, osz));
        return;
    case 0x80 ... 0x8f:
        jump_if(c, i, cond(c, op & 15));
        return;
    case 0x90 ... 0x9f:
        a = i->mod == 3 ? 0 : x64_ea(c, i);
        put_rm(c, i, 1, a, (uint64_t)cond(c, op & 15));
        return;
    case 0xa0:
    case 0xa8:
        push(c, 0);
        return;
    case 0xa1:
    case 0xa9:
        pop(c);
        return;
    case 0xa2:
        cpuid(c);
        return;
    case 0xa3: bit_op(c, i, 0, c->r[i->reg], 1); return;
    case 0xab: bit_op(c, i, 1, c->r[i->reg], 1); return;
    case 0xb3: bit_op(c, i, 2, c->r[i->reg], 1); return;
    case 0xbb: bit_op(c, i, 3, c->r[i->reg], 1); return;
    case 0xba:
        if ((i->reg & 7) < 4) break;
        bit_op(c, i, i->reg & 3, i->imm, 0);
        return;
    case 0xa4: case 0xa5: case 0xac: case 0xad: {
        unsigned count = op & 1 ? (unsigned)c->r[X_RCX] & 0xff : (unsigned)i->imm & 0xff;
        old = get_rm(c, i, osz, &a);
        if (i->mod != 3) {
            if (!(count & (osz == 8 ? 63 : 31))) return;
            may_write(a);
        }
        put_rm(c, i, osz, a, shift_double(c, osz, old, get_reg(c, i, i->reg, osz), count, op >= 0xac));
        return;
    }
    case 0xaf:
        v = get_rm(c, i, osz, &a);
        put_reg(c, i, i->reg, osz, multiply_two(c, osz, get_reg(c, i, i->reg, osz), v));
        return;
    case 0xb0:
    case 0xb1: {
        uint64_t want = get_reg(c, i, X_RAX, sz), to = get_reg(c, i, i->reg, sz);
        old = want;
        if (i->mod == 3) {
            old = get_reg(c, i, i->rm, sz);
            if (old == want) put_reg(c, i, i->rm, sz, to);
            else put_reg(c, i, X_RAX, sz, old);
        } else {
            a = x64_ea(c, i);
            if (i->pfx & PFX_LOCK) {
                cas_mem(a, sz, &old, to);
            } else {
                old = get_mem(a, sz);
                put_mem(a, sz, old == want ? to : old);
            }
            if (old != want) put_reg(c, i, X_RAX, sz, old);
        }
        lazy(c, LF_SUB, sz, (want - old) & mask_of(sz), want);
        return;
    }
    case 0xb6:
    case 0xb7:
        put_reg(c, i, i->reg, osz, get_rm(c, i, op & 1 ? 2 : 1, &a));
        return;
    case 0xbe:
    case 0xbf:
        put_reg(c, i, i->reg, osz, sext(get_rm(c, i, op & 1 ? 2 : 1, &a), op & 1 ? 2 : 1));
        return;
    case 0xb8:
        if (!(i->pfx & PFX_F3)) break;
        v = get_rm(c, i, osz, &a);
        put_reg(c, i, i->reg, osz, (uint64_t)__builtin_popcountll(v));
        set_arith(c, v ? 0 : F_ZF);
        return;
    case 0xbc:
    case 0xbd:
        v = get_rm(c, i, osz, &a);
        if (v) put_reg(c, i, i->reg, osz, (uint64_t)(op & 1 ? 63 - __builtin_clzll(v) : __builtin_ctzll(v)));
        set_arith(c, (uint32_t)(x64_flags(c) & (F_ARITH & ~F_ZF)) | (v ? 0 : F_ZF));
        return;
    case 0xc0:
    case 0xc1:
        v = get_reg(c, i, i->reg, sz);
        if (i->mod == 3) {
            old = get_reg(c, i, i->rm, sz);
            put_reg(c, i, i->reg, sz, old);
            put_reg(c, i, i->rm, sz, old + v);
        } else if (i->pfx & PFX_LOCK) {
            old = add_mem(x64_ea(c, i), sz, v);
            put_reg(c, i, i->reg, sz, old);
        } else {
            old = get_rm(c, i, sz, &a);
            put_mem(a, sz, old + v);
            put_reg(c, i, i->reg, sz, old);
        }
        lazy(c, LF_ADD, sz, (old + v) & mask_of(sz), old);
        return;
    case 0xc7:
        if ((i->reg & 7) != 1 || i->mod == 3) break;
        compare_exchange_two(c, i);
        return;
    case 0xc8 ... 0xcf: {
        unsigned n = (op & 7) | (i->rex & 1) << 3;
        if (osz == 8) c->r[n] = __builtin_bswap64(c->r[n]);
        else if (osz == 4) c->r[n] = __builtin_bswap32((uint32_t)c->r[n]);
        else put_reg(c, i, n, 2, 0);
        return;
    }
    }
    if (!x64_sse(c, i)) x64_raise(c, X_EXC_UD);
}
