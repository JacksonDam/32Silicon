#include "cpu_f80.h"

#define SW_SF 0x0040u
#define SW_ES 0x0080u
#define SW_B 0x8000u
#define C0 0x0100u
#define C1 0x0200u
#define C2 0x0400u
#define C3 0x4000u
#define SW_CC (C0 | C1 | C2 | C3)

static const struct f80 one = {F80_TOP, 0x3fff}, zero = {0, 0};

static inline unsigned at(const struct xengine *e, unsigned n) { return (e->top + n) & 7; }
static inline int empty(const struct xengine *e, unsigned n) { return e->empty >> at(e, n) & 1; }

static inline struct f80_env begin(const struct xengine *e)
{
    static const uint8_t bits[4] = {24, 64, 53, 64};
    return (struct f80_env){.rc = e->cw >> 10 & 3, .bits = bits[e->cw >> 8 & 3]};
}

static void summary(struct xengine *e)
{
    if (e->sw & ~e->cw & 0x3f) e->sw |= SW_ES | SW_B;
    else e->sw &= ~(SW_ES | SW_B);
}

static void finish(struct xengine *e, const struct f80_env *v)
{
    e->sw = (uint16_t)((e->sw & ~C1) | v->flags | (v->up ? C1 : 0));
    summary(e);
}

static void stack_fault(struct xengine *e, int over)
{
    e->sw = (uint16_t)((e->sw & ~C1) | X_IE | SW_SF | (over ? C1 : 0));
    summary(e);
}

static inline void set(struct xengine *e, unsigned n, struct f80 v)
{
    e->st[at(e, n)] = v;
    e->empty &= (uint8_t)~(1u << at(e, n));
}

static inline void drop(struct xengine *e)
{
    e->empty |= (uint8_t)(1u << e->top);
    e->top = (e->top + 1) & 7;
}

/* 1: the stack is full, and the default NaN is there instead */
static int push(struct xengine *e, struct f80 v)
{
    int full = !(e->empty >> ((e->top - 1) & 7) & 1);
    e->top = (e->top - 1) & 7;
    set(e, 0, full ? F80_INDEFINITE : v);
    if (full) stack_fault(e, 1);
    else e->sw &= ~C1;
    return full;
}

void x87_push(struct xengine *e, struct f80 v) { push(e, v); }

struct f80 x87_pop(struct xengine *e)
{
    struct f80 v = e->st[e->top];
    drop(e);
    return v;
}

void x87_reset(struct xengine *e)
{
    e->cw = 0x37f;
    e->sw = 0;
    e->top = 0;
    e->empty = 0xff;
    e->fip = e->fdp = 0;
    e->fop = 0;
}

static void arith(struct xengine *e, unsigned op, unsigned to, struct f80 a, struct f80 b, struct f80_env *v)
{
    struct f80 r;
    switch (op) {
    case 0: r = f80_add(v, a, b, 0); break;
    case 1: r = f80_mul(v, a, b); break;
    case 4: r = f80_add(v, a, b, 1); break;
    case 5: r = f80_add(v, b, a, 1); break;
    case 6: r = f80_div(v, a, b); break;
    default: r = f80_div(v, b, a); break;
    }
    set(e, to, r);
    finish(e, v);
}

static uint16_t order_bits(enum f80_order o)
{
    return o == F80_UNORDERED ? C0 | C2 | C3 : o == F80_LESS ? C0 : o == F80_EQUAL ? C3 : 0;
}

static void compare(struct xengine *e, struct f80 b, int valid, int quiet, struct f80_env *v)
{
    enum f80_order o = F80_UNORDERED;
    if (empty(e, 0) || !valid) stack_fault(e, 0);
    else o = f80_compare(v, e->st[at(e, 0)], b, quiet);
    e->sw = (uint16_t)((e->sw & ~SW_CC) | v->flags | order_bits(o));
    summary(e);
}

static void compare_flags(struct x64_cpu *c, unsigned n, int quiet)
{
    struct xengine *e = E(c);
    struct f80_env v = begin(e);
    enum f80_order o = F80_UNORDERED;
    x64_flags(c);
    if (empty(e, 0) || empty(e, n)) stack_fault(e, 0);
    else o = f80_compare(&v, e->st[at(e, 0)], e->st[at(e, n)], quiet);
    e->sw = (uint16_t)((e->sw & ~C1) | v.flags);
    summary(e);
    set_arith(c, o == F80_UNORDERED ? F_ZF | F_PF | F_CF : o == F80_LESS ? F_CF : o == F80_EQUAL ? F_ZF : 0);
}

/* one of the memory operands of d8, da, dc and de, or of fld and fild */
static struct f80 number(uint64_t a, unsigned kind, struct f80_env *v)
{
    switch (kind) {
    case 0: return f80_from_f32(v, ld32(a));
    case 1: return f80_from_i64((int32_t)ld32(a));
    case 2: return f80_from_f64(v, ld64(a));
    default: return f80_from_i64((int16_t)ld16(a));
    }
}

static void arith_memory(struct x64_cpu *c, const struct xinsn *i, unsigned kind)
{
    struct xengine *e = E(c);
    struct f80_env v = begin(e);
    struct f80 b = number(x64_ea(c, i), kind, &v);
    unsigned op = i->reg & 7;
    if (op == 2 || op == 3) {
        if (f80_class(e->st[at(e, 0)]) > F80_INF) v.flags &= ~X_DE;
        compare(e, b, 1, 0, &v);
        if (op == 3) drop(e);
        return;
    }
    if (empty(e, 0)) {
        stack_fault(e, 0);
        set(e, 0, F80_INDEFINITE);
        return;
    }
    if (f80_class(e->st[at(e, 0)]) > F80_INF) v.flags &= ~X_DE;
    arith(e, op, 0, e->st[at(e, 0)], b, &v);
}

static void arith_registers(struct xengine *e, unsigned op, unsigned to, unsigned from, int pop)
{
    struct f80_env v = begin(e);
    if (empty(e, to) || empty(e, from)) {
        stack_fault(e, 0);
        set(e, to, F80_INDEFINITE);
    } else {
        arith(e, op, to, e->st[at(e, to)], e->st[at(e, from)], &v);
    }
    if (pop) drop(e);
}

static void load(struct x64_cpu *c, struct f80 b, struct f80_env *v)
{
    struct xengine *e = E(c);
    if (f80_class(b) == F80_SNAN) b = f80_nan(v, b, b);
    if (push(e, b)) return;
    e->sw |= v->flags;
    summary(e);
}

static struct f80 source(struct xengine *e, struct f80_env *v)
{
    *v = begin(e);
    if (!empty(e, 0)) return e->st[at(e, 0)];
    v->flags = X_IE | SW_SF;
    return F80_INDEFINITE;
}

static void store_number(struct x64_cpu *c, const struct xinsn *i, unsigned kind, int pop, int truncate)
{
    struct xengine *e = E(c);
    struct f80_env v;
    struct f80 a = source(e, &v);
    uint64_t to = x64_ea(c, i);
    if (truncate) v.rc = 3;
    switch (kind) {
    case 0: st32(to, f80_to_f32(&v, a)); break;
    case 1: st32(to, (uint32_t)f80_to_int(&v, a, 4)); break;
    case 2: st64(to, f80_to_f64(&v, a)); break;
    case 3: st16(to, (uint16_t)f80_to_int(&v, a, 2)); break;
    default: st64(to, (uint64_t)f80_to_int(&v, a, 8)); break;
    }
    finish(e, &v);
    if (pop) drop(e);
}

static void store_register(struct xengine *e, unsigned to, int pop)
{
    if (empty(e, 0)) {
        stack_fault(e, 0);
        set(e, to, F80_INDEFINITE);
    } else {
        set(e, to, e->st[at(e, 0)]);
        e->sw &= ~C1;
    }
    if (pop) drop(e);
}

static unsigned tags(const struct xengine *e)
{
    unsigned t = 0;
    for (unsigned k = 0; k < 8; ++k) {
        enum f80_class f = f80_class(e->st[k]);
        t |= (e->empty >> k & 1 ? 3u : f == F80_NORMAL ? 0u : f == F80_ZERO ? 1u : 2u) << (2 * k);
    }
    return t;
}

static unsigned status(const struct xengine *e) { return (e->sw & ~0x3800u) | (unsigned)e->top << 11; }

static void set_status(struct xengine *e, unsigned sw)
{
    e->sw = (uint16_t)(sw & ~0x3800u);
    e->top = sw >> 11 & 7;
}

static unsigned store_environment(struct x64_cpu *c, uint64_t a, unsigned osz)
{
    struct xengine *e = E(c);
    if (osz == 2) {
        const uint16_t w[7] = {e->cw, (uint16_t)status(e), (uint16_t)tags(e), (uint16_t)e->fip, 0, (uint16_t)e->fdp, 0};
        for (unsigned k = 0; k < 7; ++k) st16(a + 2 * k, w[k]);
        return 14;
    }
    const uint32_t w[7] = {0xffff0000u | e->cw, 0xffff0000u | status(e), 0xffff0000u | tags(e), (uint32_t)e->fip,
                           (uint32_t)e->fop << 16, (uint32_t)e->fdp, 0xffff0000u};
    for (unsigned k = 0; k < 7; ++k) st32(a + 4 * k, w[k]);
    return 28;
}

static unsigned load_environment(struct x64_cpu *c, uint64_t a, unsigned osz)
{
    struct xengine *e = E(c);
    uint32_t w[7];
    unsigned step = osz == 2 ? 2 : 4;
    for (unsigned k = 0; k < 7; ++k) w[k] = step == 2 ? ld16(a + 2 * k) : ld32(a + 4 * k);
    e->cw = X87_CONTROL(w[0]);
    set_status(e, w[1]);
    e->empty = 0;
    for (unsigned k = 0; k < 8; ++k)
        if ((w[2] >> (2 * k) & 3) == 3) e->empty |= (uint8_t)(1u << k);
    e->fip = w[3];
    e->fdp = w[5];
    summary(e);
    return 7 * step;
}

static void load_decimal(struct x64_cpu *c, uint64_t a)
{
    struct f80_env v = begin(E(c));
    uint64_t low = ld64(a), n = 0;
    unsigned high = ld16(a + 8);
    n = (high >> 4 & 15) * 10 + (high & 15);
    for (int k = 15; k >= 0; --k) n = n * 10 + (low >> (4 * k) & 15);
    struct f80 r = f80_from_i64((int64_t)n);
    r.se |= high & 0x8000;
    load(c, r, &v);
}

static void store_decimal(struct x64_cpu *c, uint64_t a)
{
    struct xengine *e = E(c);
    struct f80_env v;
    struct f80 s = source(e, &v);
    int64_t n = f80_to_int(&v, s, 8);
    uint64_t m = n < 0 ? -(uint64_t)n : (uint64_t)n, low = 0;
    unsigned high = 0;
    if ((v.flags & X_IE) || m > 999999999999999999ull) {
        v.flags = (v.flags & SW_SF) | X_IE;
        v.up = 0;
        low = 0xc000000000000000ull;
        high = 0xffff;
    } else {
        for (int k = 0; k < 16; ++k, m /= 10) low |= m % 10 << (4 * k);
        high = (unsigned)(m % 10 | m / 10 << 4) | (s.se & 0x8000);
    }
    st64(a, low);
    st16(a + 8, (uint16_t)high);
    finish(e, &v);
    drop(e);
}

static void examine(struct xengine *e)
{
    struct f80 a = e->st[at(e, 0)];
    unsigned cc = a.se >> 15 ? C1 : 0;
    if (empty(e, 0)) {
        cc |= C3 | C0;
    } else {
        switch (f80_class(a)) {
        case F80_BAD: break;
        case F80_QNAN:
        case F80_SNAN: cc |= C0; break;
        case F80_NORMAL: cc |= C2; break;
        case F80_INF: cc |= C2 | C0; break;
        case F80_ZERO: cc |= C3; break;
        case F80_DENORMAL: cc |= C3 | C2; break;
        }
    }
    e->sw = (uint16_t)((e->sw & ~SW_CC) | cc);
}

static void two_sources_pop(struct xengine *e, unsigned op)
{
    struct f80_env v = begin(e);
    struct f80 r = F80_INDEFINITE;
    if (empty(e, 0) || empty(e, 1)) {
        stack_fault(e, 0);
    } else {
        struct f80 a = e->st[at(e, 0)], b = e->st[at(e, 1)];
        r = op == 0xf3 ? f80_atan(&v, b, a) : f80_yl2x(&v, a, b, op == 0xf9);
        finish(e, &v);
    }
    set(e, 1, r);
    drop(e);
}

static void remainder_step(struct xengine *e, int nearest)
{
    struct f80_env v = begin(e);
    int q = 0;
    if (empty(e, 0) || empty(e, 1)) {
        stack_fault(e, 0);
        set(e, 0, F80_INDEFINITE);
        e->sw &= ~C2;
        return;
    }
    set(e, 0, f80_rem(&v, e->st[at(e, 0)], e->st[at(e, 1)], nearest, &q));
    finish(e, &v);
    e->sw &= ~SW_CC;
    if (q < 0) e->sw |= C2;
    else e->sw |= (uint16_t)((q & 4 ? C0 : 0) | (q & 2 ? C3 : 0) | (q & 1 ? C1 : 0));
}

static void extract(struct xengine *e)
{
    struct f80 a = e->st[at(e, 0)], power;
    enum f80_class k = f80_class(a);
    struct f80_env v = begin(e);
    if (empty(e, 0) || !empty(e, 7)) {
        int over = !empty(e, 0);
        set(e, 0, F80_INDEFINITE);
        push(e, F80_INDEFINITE);
        stack_fault(e, over);
        return;
    }
    if (k > F80_INF) {
        a = power = f80_nan(&v, a, a);
    } else if (k == F80_INF) {
        power = (struct f80){F80_TOP, 0x7fff};
    } else if (k == F80_ZERO) {
        v.flags |= X_ZE;
        power = (struct f80){F80_TOP, 0xffff};
    } else {
        int n = __builtin_clzll(a.m), x = (a.se & 0x7fff) - 16383 - n;
        if (k == F80_DENORMAL) {
            v.flags |= X_DE;
            ++x;
        }
        power = f80_from_i64(x);
        a.m <<= n;
        a.se = (uint16_t)((a.se & 0x8000) | 0x3fff);
    }
    set(e, 0, power);
    push(e, a);
    e->sw |= v.flags;
    summary(e);
}

static void trig(struct xengine *e, int what)
{
    struct f80_env v = begin(e);
    struct f80 out[2] = {F80_INDEFINITE, F80_INDEFINITE};
    if (empty(e, 0) || (what > 2 && !empty(e, 7))) {
        int over = !empty(e, 0);
        set(e, 0, out[0]);
        if (what > 2) push(e, out[1]);
        stack_fault(e, over);
        e->sw &= ~C2;
        return;
    }
    if (!f80_trig(&v, e->st[at(e, 0)], what, out)) {
        e->sw = (uint16_t)((e->sw & ~C1) | C2);
        return;
    }
    set(e, 0, out[0]);
    if (what > 2) push(e, out[1]);
    finish(e, &v);
    e->sw &= ~C2;
}

static void one_operand(struct xengine *e, unsigned op)
{
    struct f80_env v = begin(e);
    struct f80 a = e->st[at(e, 0)], r;
    if (empty(e, 0) || (op == 0xfd && empty(e, 1))) {
        stack_fault(e, 0);
        set(e, 0, F80_INDEFINITE);
        return;
    }
    switch (op) {
    case 0xf0: r = f80_2xm1(&v, a); break;
    case 0xfa: r = f80_sqrt(&v, a); break;
    case 0xfc: r = f80_round(&v, a); break;
    default: r = f80_scale(&v, a, e->st[at(e, 1)]); break;
    }
    set(e, 0, r);
    finish(e, &v);
}

static void constants_and_functions(struct x64_cpu *c, unsigned op)
{
    struct xengine *e = E(c);
    static const struct f80 constant[3] = {{0xd49a784bcd1b8afeull, 0x4000}, {0xb8aa3b295c17f0bcull, 0x3fff}, {0xc90fdaa22168c235ull, 0x4000}};
    static const struct f80 small[2] = {{0x9a209a84fbcff799ull, 0x3ffd}, {0xb17217f7d1cf79acull, 0x3ffe}};
    unsigned rc = e->cw >> 10 & 3;
    struct f80 a;
    struct f80_env v = begin(e);
    switch (op) {
    case 0xe0:
    case 0xe1:
        if (empty(e, 0)) {
            stack_fault(e, 0);
            set(e, 0, F80_INDEFINITE);
            return;
        }
        a = e->st[at(e, 0)];
        a.se = op == 0xe0 ? a.se ^ 0x8000 : a.se & 0x7fff;
        set(e, 0, a);
        e->sw &= ~C1;
        return;
    case 0xe4: compare(e, zero, 1, 0, &v); return;
    case 0xe5: examine(e); return;
    case 0xe8: push(e, one); return;
    /* rounded as the control word says: log2 10, log2 e, pi, lg 2 and ln 2 */
    case 0xe9: a = constant[0]; a.m += rc == 2; push(e, a); return;
    case 0xea: a = constant[1]; a.m -= rc == 1 || rc == 3; push(e, a); return;
    case 0xeb: a = constant[2]; a.m -= rc == 1 || rc == 3; push(e, a); return;
    case 0xec: a = small[0]; a.m -= rc == 1 || rc == 3; push(e, a); return;
    case 0xed: a = small[1]; a.m -= rc == 1 || rc == 3; push(e, a); return;
    case 0xee: push(e, zero); return;
    case 0xf0: case 0xfa: case 0xfc: case 0xfd: one_operand(e, op); return;
    case 0xf1: case 0xf3: case 0xf9: two_sources_pop(e, op); return;
    case 0xf2: trig(e, 4); return;
    case 0xf4: extract(e); return;
    case 0xf5: remainder_step(e, 1); return;
    case 0xf6: e->top = (e->top - 1) & 7; e->sw &= ~C1; return;
    case 0xf7: e->top = (e->top + 1) & 7; e->sw &= ~C1; return;
    case 0xf8: remainder_step(e, 0); return;
    case 0xfb:
        trig(e, 3);
        return;
    case 0xfe: trig(e, 1); return;
    case 0xff: trig(e, 2); return;
    }
    x64_raise(c, X_EXC_UD);
}

static void memory_form(struct x64_cpu *c, const struct xinsn *i)
{
    struct xengine *e = E(c);
    unsigned op = i->op & 7, n = i->reg & 7, bytes;
    struct f80_env v = begin(e);
    uint64_t a = x64_ea(c, i);
    struct f80 b;
    if (!(op & 1)) {
        arith_memory(c, i, op >> 1);
        return;
    }
    switch (op << 4 | n) {
    case 0x10: case 0x30: case 0x50: case 0x70:
        b = number(a, op >> 1, &v);
        load(c, b, &v);
        return;
    case 0x31: case 0x71:
        store_number(c, i, op >> 1, 1, 1);
        return;
    case 0x51:
        store_number(c, i, 4, 1, 1);
        return;
    case 0x12: case 0x13: case 0x32: case 0x33: case 0x52: case 0x53: case 0x72: case 0x73:
        store_number(c, i, op >> 1, n == 3, 0);
        return;
    case 0x14:
        load_environment(c, a, i->osz);
        return;
    case 0x15:
        e->cw = X87_CONTROL(ld16(a));
        summary(e);
        return;
    case 0x16:
        store_environment(c, a, i->osz);
        e->cw |= 0x3f;
        summary(e);
        return;
    case 0x17:
        st16(a, e->cw);
        return;
    case 0x35:
        b.m = ld64(a);
        b.se = ld16(a + 8);
        push(e, b);
        return;
    case 0x37:
        b = source(e, &v);
        may_write_all(a, 10);
        st64(a, b.m);
        st16(a + 8, b.se);
        if (v.flags) stack_fault(e, 0);
        else e->sw &= ~C1;
        drop(e);
        return;
    case 0x54:
        bytes = i->osz == 2 ? 14 : 28;
        for (unsigned k = 0; k < 8; ++k) {
            b.m = ld64(a + bytes + 10 * k);
            b.se = ld16(a + bytes + 10 * k + 8);
            e->st[((ld16(a + bytes / 7) >> 11) + k) & 7] = b;
        }
        load_environment(c, a, i->osz);
        return;
    case 0x56:
        may_write_all(a, i->osz == 2 ? 94 : 108);
        bytes = store_environment(c, a, i->osz);
        for (unsigned k = 0; k < 8; ++k) {
            st64(a + bytes + 10 * k, e->st[at(e, k)].m);
            st16(a + bytes + 10 * k + 8, e->st[at(e, k)].se);
        }
        x87_reset(e);
        return;
    case 0x57:
        st16(a, (uint16_t)status(e));
        return;
    case 0x74:
        load_decimal(c, a);
        return;
    case 0x75:
        load(c, f80_from_i64((int64_t)ld64(a)), &v);
        return;
    case 0x76:
        store_decimal(c, a);
        return;
    case 0x77:
        store_number(c, i, 4, 1, 0);
        return;
    }
    x64_raise(c, X_EXC_UD);
}

static void register_form(struct x64_cpu *c, const struct xinsn *i)
{
    struct xengine *e = E(c);
    unsigned op = i->op & 7, n = i->reg & 7, k = i->rm & 7;
    struct f80_env v = begin(e);
    struct f80 t;
    static const uint8_t reversed[8] = {0, 1, 2, 3, 5, 4, 7, 6};
    switch (op) {
    case 0:
        if (n == 2 || n == 3) {
            compare(e, e->st[at(e, k)], !empty(e, k), 0, &v);
            if (n == 3) drop(e);
        } else {
            arith_registers(e, n, 0, k, 0);
        }
        return;
    case 1:
        if (n == 0) {
            if (empty(e, k)) {
                push(e, F80_INDEFINITE);
                stack_fault(e, 0);
            } else {
                push(e, e->st[at(e, k)]);
            }
            return;
        }
        if (n == 1) {
        exchange:
            t = empty(e, 0) ? F80_INDEFINITE : e->st[at(e, 0)];
            struct f80 u = empty(e, k) ? F80_INDEFINITE : e->st[at(e, k)];
            int fault = empty(e, 0) || empty(e, k);
            set(e, 0, u);
            set(e, k, t);
            if (fault) stack_fault(e, 0);
            else e->sw &= ~C1;
            return;
        }
        if (n == 2 && k == 0) return;
        if (n == 3) {
            store_register(e, k, 1);
            return;
        }
        if (n == 2) break;
        constants_and_functions(c, i->modrm);
        return;
    case 2:
    case 3:
        if (n < 4) {
            static const uint32_t flag[4] = {F_CF, F_ZF, F_CF | F_ZF, F_PF};
            int fault = empty(e, 0) || empty(e, k);
            int moves = ((x64_flags(c) & flag[n]) != 0) == (op == 2);
            if (fault) {
                stack_fault(e, 0);
                set(e, 0, F80_INDEFINITE);
            } else {
                if (moves) set(e, 0, e->st[at(e, k)]);
                e->sw &= ~C1;
            }
            return;
        }
        if (op == 2 && i->modrm == 0xe9) {
            compare(e, e->st[at(e, 1)], !empty(e, 1), 1, &v);
            drop(e);
            drop(e);
            return;
        }
        if (op == 2) break;
        switch (i->modrm) {
        case 0xe0: case 0xe1: case 0xe4: return;
        case 0xe2: e->sw &= ~(0xffu | SW_B); return;
        case 0xe3: x87_reset(e); return;
        }
        if (n == 5 || n == 6) {
            compare_flags(c, k, n == 5);
            return;
        }
        break;
    case 4:
        if (n == 2 || n == 3) {
            compare(e, e->st[at(e, k)], !empty(e, k), 0, &v);
            if (n == 3) drop(e);
        } else {
            arith_registers(e, reversed[n], k, 0, 0);
        }
        return;
    case 5:
        if (n == 0) {
            e->empty |= (uint8_t)(1u << at(e, k));
            return;
        }
        if (n == 1) goto exchange;
        if (n == 2 || n == 3) {
            store_register(e, k, n == 3);
            return;
        }
        if (n == 4 || n == 5) {
            compare(e, e->st[at(e, k)], !empty(e, k), 1, &v);
            if (n == 5) drop(e);
            return;
        }
        break;
    case 6:
        if (n == 2 || (n == 3 && k != 1)) break;
        if (n == 3) {
            compare(e, e->st[at(e, 1)], !empty(e, 1), 0, &v);
            drop(e);
            drop(e);
            return;
        }
        arith_registers(e, reversed[n], k, 0, 1);
        return;
    case 7:
        if (n == 0) {
            e->empty |= (uint8_t)(1u << at(e, k));
            e->top = (e->top + 1) & 7;
            return;
        }
        if (n == 4 && k == 0) {
            memcpy(&c->r[X_RAX], &(uint16_t){(uint16_t)status(e)}, 2);
            return;
        }
        if (n == 5 || n == 6) {
            compare_flags(c, k, n == 5);
            drop(e);
            return;
        }
        break;
    }
    x64_raise(c, X_EXC_UD);
}

void x64_x87(struct x64_cpu *c, const struct xinsn *i)
{
    if (i->mod == 3) register_form(c, i);
    else memory_form(c, i);
}
