#include "jit.h"

/* The integer instructions. A function that returns 0 has written nothing: the interpreter carries the instruction out.
   Nothing of the program's registers changes before the last access that may fault. */

static uint64_t mask_of(unsigned sz) { return ~0ull >> (64 - 8 * sz); }

static int is_high(const struct xinsn *i, unsigned n) { return !i->rex && (n & ~3u) == 4; }

/* a register with the value in its low bits; what is above them is anything */
static unsigned low_bits(struct jit *j, const struct xinsn *i, unsigned n, unsigned sz, unsigned t)
{
    if (sz != 1 || !is_high(i, n)) return G(n);
    o(j, a_ubfx(0, t, G(n - 4), 8, 8));
    return t;
}

/* the same with zeros above */
static unsigned extended(struct jit *j, const struct xinsn *i, unsigned n, unsigned sz, unsigned t)
{
    if (sz >= 4) return G(n);
    if (sz == 2) o(j, a_ubfx(0, t, G(n), 0, 16));
    else if (is_high(i, n)) o(j, a_ubfx(0, t, G(n - 4), 8, 8));
    else o(j, a_ubfx(0, t, G(n), 0, 8));
    return t;
}

static void put(struct jit *j, const struct xinsn *i, unsigned n, unsigned sz, unsigned from)
{
    if (sz == 1 && is_high(i, n)) o(j, a_bfi(1, rw(j, n - 4), from, 8, 8));
    else if (sz < 4) o(j, a_bfi(1, rw(j, n), from, 0, 8 * sz));
    else if (rw(j, n) != from || sz == 4) o(j, a_mov(sz == 8, G(n), from));
}

/* where a result of 4 or 8 bytes may go directly */
static unsigned target(struct jit *j, unsigned n, unsigned sz, unsigned t) { return sz >= 4 ? rw(j, n) : t; }

static void finish(struct jit *j, const struct xinsn *i, unsigned n, unsigned sz, unsigned from)
{
    if (sz < 4) put(j, i, n, sz, from);
}

struct value { int constant; uint64_t v; unsigned reg; };
static struct value in_reg(unsigned r) { return (struct value){0, 0, r}; }
static struct value constant(uint64_t v) { return (struct value){1, v, 0}; }

static unsigned to_reg(struct jit *j, struct value b, unsigned t)
{
    if (!b.constant) return b.reg;
    if (!b.v) return ZR;
    j_const(j, t, b.v);
    return t;
}

static int short_add(uint64_t v) { return v < 4096 || (!(v & 4095) && v < 1 << 24); }

/* d = a + b or a - b; NZCV follows when set is */
static void add_sub(struct jit *j, int x, int sub, int set, unsigned d, unsigned a, struct value b, unsigned t)
{
    if (b.constant && a != ZR) {
        uint64_t v = x ? b.v : (uint32_t)b.v, minus = x ? -b.v : (uint32_t)-b.v;
        int turned = !short_add(v) && short_add(minus);
        if (turned) v = minus;
        if (short_add(v)) {
            o(j, a_addi(x, turned ? !sub : sub, set, d, a, (unsigned)(v < 4096 ? v : v >> 12), v >= 4096));
            return;
        }
    }
    o(j, a_add(x, sub, set, d, a, to_reg(j, b, t), LSL, 0));
}

static void logic(struct jit *j, int x, unsigned op, unsigned d, unsigned a, struct value b, unsigned t)
{
    uint32_t mask;
    if (b.constant && (mask = a_bitmask(x, b.v))) o(j, a_logici(x, op, d, a, mask));
    else o(j, a_logic(x, op, 0, d, a, to_reg(j, b, t), LSL, 0));
}

static void keep_af(struct jit *j, unsigned from) { o(j, a_str(8, from, R_CPU, AT_J(JS_AF))); }

/* C is CF afterwards, or the other way round; the other flags stay when they are read later */
static void carry_is(struct jit *j, int inverse)
{
    if (j->fk == FK_FCMP || j->fk == FK_MUL) j_common(j, LV_ALL);
    if ((j->fk == FK_SUB) != inverse) o(j, A_CFINV);
    j->fk = inverse ? FK_SUB : FK_ADD;
}

/* before an instruction that changes CF and maybe OF alone */
static void carry_only(struct jit *j)
{
    if (j->fk == FK_FCMP || j->fk == FK_MUL) j_common(j, j_live(j));
    j->fk = FK_ADD;
}

enum { O_ADD, O_OR, O_ADC, O_SBB, O_AND, O_SUB, O_XOR, O_CMP, O_TEST };

/* The result comes to d for 4 and 8 bytes, to T0 for less, when it is wanted; d is ZR when not. b's register has
   anything above the size, constants have zeros. Uses T0 to T2. */
static unsigned arithmetic(struct jit *j, unsigned op, unsigned sz, unsigned d, unsigned a, struct value b)
{
    unsigned live = j_live(j), nzcv = live & LV_NZCV, shift = 32 - 8 * sz;
    int x = sz == 8, wanted = d != ZR;
    int logical = op == O_OR || op == O_AND || op == O_XOR || op == O_TEST;
    if (sz >= 4) {
        if ((live & LV_A) && !logical) {
            o(j, a_logic(x, L_EOR, 0, T2, a, to_reg(j, b, T0), LSL, 0));
            if (d == ZR) d = T1;
        }
        if ((live & LV_P) && d == ZR) d = T1;
        switch (op) {
        case O_ADD:
            add_sub(j, x, 0, nzcv != 0, d, a, b, T0);
            if (nzcv) j->fk = FK_ADD;
            break;
        case O_SUB:
        case O_CMP:
            if (nzcv || d != ZR) add_sub(j, x, 1, nzcv != 0, d, a, b, T0);
            if (nzcv) j->fk = FK_SUB;
            break;
        case O_ADC:
            carry_is(j, 0);
            o(j, a_adc(x, 0, nzcv != 0, d, a, to_reg(j, b, T0)));
            break;
        case O_SBB:
            carry_is(j, 1);
            o(j, a_adc(x, 1, nzcv != 0, d, a, to_reg(j, b, T0)));
            break;
        case O_AND:
        case O_TEST:
            if (!b.constant && a == b.reg) {
                if (d != ZR && (d != a || sz == 4)) o(j, a_mov(x, d, a));
                if (nzcv) o(j, a_addi(x, 1, 1, ZR, a, 0, 0));
                j->fk = nzcv ? FK_SUB : j->fk;
            } else if (nzcv) {
                logic(j, x, L_ANDS, d, a, b, T0);
                j->fk = FK_LOGIC;
            } else if (d != ZR) {
                logic(j, x, L_AND, d, a, b, T0);
            }
            break;
        default:
            if (!b.constant && a == b.reg) {
                if (op == O_XOR) o(j, a_movz(0, d, 0, 0));
                else if (d != a || sz == 4) o(j, a_mov(x, d, a));
            } else {
                logic(j, x, op == O_OR ? L_ORR : L_EOR, d, a, b, T0);
            }
            if (nzcv) {
                o(j, a_addi(x, 1, 1, ZR, d, 0, 0));
                j->fk = FK_SUB;
            }
        }
        if (live & LV_A) {
            if (!logical) o(j, a_logic(1, L_EOR, 0, T2, T2, d, LSL, 0));
            keep_af(j, logical ? ZR : T2);
        }
        if (live & LV_P) o(j, a_mov(0, R_PF, d));
        return d;
    }

    if ((live & LV_A) && !logical) o(j, a_logic(0, L_EOR, 0, T2, a, to_reg(j, b, T0), LSL, 0));
    if (logical) {
        if (op == O_TEST || op == O_AND) {
            uint32_t mask = b.constant ? a_bitmask(0, b.v) : 0;
            if (nzcv && !wanted && mask && !(live & LV_P) && (!(live & LV_S) || !(b.v >> (8 * sz - 1)))) {
                o(j, a_logici(0, L_ANDS, ZR, a, mask));
                j->fk = FK_LOGIC;
                nzcv = 0;
            } else if (nzcv && !wanted && !b.constant && b.reg == a && !(live & (LV_S | LV_P))) {
                o(j, a_logici(0, L_ANDS, ZR, a, a_bitmask(0, mask_of(sz))));
                j->fk = FK_LOGIC;
                nzcv = 0;
            } else if (!b.constant && b.reg == a) {
                o(j, a_mov(0, T0, a));
            } else {
                logic(j, 0, L_AND, T0, a, b, T0);
            }
        } else {
            logic(j, 0, op == O_OR ? L_ORR : L_EOR, T0, a, b, T0);
        }
        if (nzcv) {
            o(j, a_lsli(0, T1, T0, shift));
            o(j, a_addi(0, 1, 1, ZR, T1, 0, 0));
            j->fk = FK_SUB;
        }
        if (live & LV_A) keep_af(j, ZR);
        if (live & LV_P) o(j, a_mov(0, R_PF, T0));
        return T0;
    }
    if (op == O_ADC || op == O_SBB) {
        int sbb = op == O_SBB;
        carry_is(j, sbb);
        if (nzcv) {
            struct value high = b.constant ? constant(b.v << shift) : b, low = b.constant ? constant((uint32_t)((int32_t)high.v >> shift)) : b;
            o(j, a_sbfx(0, T1, a, 0, 8 * sz));
            if (!b.constant) o(j, a_sbfx(0, T0, b.reg, 0, 8 * sz));
            o(j, a_adc(0, sbb, 0, T1, T1, b.constant ? to_reg(j, low, T0) : T0));
            /* the carry comes in through the bits below */
            o(j, a_lsli(0, T5, a, shift));
            if (!sbb) o(j, a_logici(0, L_ORR, T5, T5, a_bitmask(0, (1u << shift) - 1)));
            if (!b.constant) o(j, a_lsli(0, T0, b.reg, shift));
            o(j, a_adc(0, sbb, 1, ZR, T5, b.constant ? to_reg(j, high, T0) : T0));
            o(j, a_setf(sz == 2, T1));
            o(j, a_mov(0, T0, T1));
        } else {
            o(j, a_adc(0, sbb, 0, T0, a, to_reg(j, b, T0)));
        }
        if (live & LV_A) {
            o(j, a_logic(1, L_EOR, 0, T2, T2, T0, LSL, 0));
            keep_af(j, T2);
        }
        if (live & LV_P) o(j, a_mov(0, R_PF, T0));
        return T0;
    }
    int sub = op != O_ADD;
    if (!nzcv) {
        if (wanted || live) add_sub(j, 0, sub, 0, T0, a, b, T0);
    } else if (sub && !wanted && !(live & (LV_S | LV_O | LV_P | LV_A))) {
        if (a != T3) {
            o(j, a_ubfx(0, T1, a, 0, 8 * sz));
            a = T1;
        }
        if (b.constant) add_sub(j, 0, 1, 1, ZR, a, b, T0);
        else o(j, a_addx(0, 1, 1, ZR, a, b.reg, sz == 1 ? 0 : 1, 0));
        j->fk = FK_SUB;
        return T0;
    } else {
        o(j, a_lsli(0, T1, a, shift));
        if (b.constant) o(j, a_add(0, sub, 1, T1, T1, to_reg(j, constant(b.v << shift), T0), LSL, 0));
        else o(j, a_add(0, sub, 1, T1, T1, b.reg, LSL, shift));
        o(j, a_lsri(0, T0, T1, shift));
        j->fk = sub ? FK_SUB : FK_ADD;
    }
    if (live & LV_A) {
        o(j, a_logic(1, L_EOR, 0, T2, T2, T0, LSL, 0));
        keep_af(j, T2);
    }
    if (live & LV_P) o(j, a_mov(0, R_PF, T0));
    return T0;
}

/* an operand in memory comes to T3, extended with zeros */
static int alu_rm(struct jit *j, const struct xinsn *i, unsigned op, unsigned sz, struct value b)
{
    unsigned live = j_live(j), a, d;
    int with_carry = op == O_ADC || op == O_SBB;
    if (i->mod == 3) {
        a = low_bits(j, i, i->rm, sz, T3);
        d = op == O_CMP || op == O_TEST ? ZR : target(j, i->rm, sz, T0);
        unsigned r = arithmetic(j, op, sz, d, a, b);
        if (d != ZR) finish(j, i, i->rm, sz, r);
        return 1;
    }
    if (i->pfx & PFX_LOCK) {
        if (with_carry || op == O_CMP || op == O_TEST) return 0;
        unsigned at = j_address(j, j_mem(j, i, sz), T5), how = AT_ADD, by = T0;
        switch (op) {
        case O_ADD: by = to_reg(j, b, T0); break;
        case O_SUB:
            if (b.constant) by = to_reg(j, constant(-b.v & mask_of(sz)), T0);
            else o(j, a_add(1, 1, 0, T0, ZR, b.reg, LSL, 0));
            break;
        case O_AND:
            if (b.constant) by = to_reg(j, constant(~b.v & mask_of(sz)), T0);
            else o(j, a_logic(1, L_ORR, 1, T0, ZR, b.reg, LSL, 0));
            how = AT_CLR;
            break;
        case O_OR: by = to_reg(j, b, T0); how = AT_SET; break;
        default: by = to_reg(j, b, T0); how = AT_EOR;
        }
        o(j, a_atomic(how, sz, by, T3, at));
        if (live) arithmetic(j, op, sz, T1, T3, b);
        return 1;
    }
    struct jmem m = j_mem(j, i, sz);
    j_load(j, sz, T3, m);
    if (op == O_CMP || op == O_TEST) {
        arithmetic(j, op, sz, ZR, T3, b);
    } else if (with_carry && (live & LV_NZCV)) {
        /* the flags stay as they are until it is written */
        carry_is(j, op == O_SBB);
        unsigned by = to_reg(j, b, T4);
        o(j, a_adc(sz == 8, op == O_SBB, 0, T1, T3, by));
        j_store(j, sz, T1, m);
        arithmetic(j, op, sz, T1, T3, in_reg(by));
    } else {
        j_store(j, sz, arithmetic(j, op, sz, T1, T3, b), m);
    }
    return 1;
}

static int alu_reg(struct jit *j, const struct xinsn *i, unsigned op, unsigned sz)
{
    unsigned a, b;
    if (i->mod == 3) {
        b = low_bits(j, i, i->rm, sz, T4);
    } else {
        j_load(j, sz, T4, j_mem(j, i, sz));
        b = T4;
    }
    a = low_bits(j, i, i->reg, sz, T3);
    unsigned d = op == O_CMP ? ZR : target(j, i->reg, sz, T0), r = arithmetic(j, op, sz, d, a, in_reg(b));
    if (d != ZR) finish(j, i, i->reg, sz, r);
    return 1;
}

static struct value small(uint64_t v, unsigned sz) { return constant(v & mask_of(sz)); }

/* the flags of a result, with CF from a bit of a register (-1: 0) and OF from another */
static void result_flags(struct jit *j, unsigned sz, unsigned result, unsigned from, int cf, unsigned of_from, int of)
{
    unsigned live = j_live(j);
    if (live & LV_NZCV) {
        unsigned r = result;
        if (sz < 4) {
            o(j, a_lsli(0, T4, result, 32 - 8 * sz));
            r = T4;
        }
        o(j, a_addi(sz == 8, 1, 1, ZR, r, 0, 0));
        j->fk = FK_SUB;
        if ((live & LV_C) && cf >= 0) {
            o(j, a_rmif(from, (unsigned)(cf - 1) & 63, 2));
            j->fk = FK_ADD;
        }
        if ((live & LV_O) && of >= 0) o(j, a_rmif(of_from, (unsigned)of, 1));
    }
    if (live & LV_P) o(j, a_mov(0, R_PF, result));
    if (live & LV_A) keep_af(j, ZR);
}

/* A count of 0 leaves the flags alone. */
static int shift_by_cl(struct jit *j, const struct xinsn *i, unsigned sz)
{
    unsigned kind = i->reg & 7, bits = 8 * sz, live = j_live(j), a, d, how = kind == 1 ? ROR : kind == 5 ? LSR : kind == 7 ? ASR : LSL, skip;
    int x = sz == 8, right = kind & 1;
    struct jmem m = {0, 0};
    if (kind == 2 || kind == 3 || (kind < 2 && sz < 4)) return 0;
    if (kind < 2) live &= LV_C | LV_O;
    if (live) j_common(j, j_live(j));
    if (i->mod == 3) {
        a = low_bits(j, i, i->rm, sz, T3);
        d = target(j, i->rm, sz, T0);
    } else {
        m = j_mem(j, i, sz);
        j_load(j, sz, a = T3, m);
        d = T0;
    }
    if (sz < 4 && right) {
        o(j, kind == 7 ? a_sbfx(0, T3, a, 0, bits) : a_ubfx(0, T3, a, 0, bits));
        a = T3;
    }
    if (live) {
        o(j, a_logici(0, L_AND, T2, G(X_RCX), a_bitmask(0, x ? 63 : 31)));
        if (a != T3) o(j, a_mov(1, T3, a));
        a = T3;
    }
    unsigned by = live ? T2 : G(X_RCX);
    if (kind == 0) {
        o(j, a_add(0, 1, 0, T1, ZR, by, LSL, 0));
        o(j, a_shift(x, ROR, d, a, T1));
    } else {
        o(j, a_shift(x, how, d, a, by));
    }
    if (i->mod != 3) j_store(j, sz, d, m);
    if (live) {
        skip = j_label(j);
        j_branch(j, a_cbz(0, 0, T2, 0), skip);
        if (live & (LV_S | LV_Z)) {
            if (sz < 4) o(j, a_lsli(0, T4, d, 32 - bits));
            o(j, a_addi(x, 1, 1, ZR, sz < 4 ? T4 : d, 0, 0));
        } else if ((live & LV_O) && kind == 7) {
            o(j, a_rmif(ZR, 0, 1));
        }
        if (live & LV_C) {
            /* bit 0 of T2: the last one that went out */
            if (kind == 0) o(j, a_mov(0, T2, d));
            else if (kind == 1) o(j, a_lsri(x, T2, d, bits - 1));
            else if (sz < 4 && !right) o(j, a_lsri(0, T2, d, bits));
            else if (right) o(j, a_addi(0, 1, 0, T2, T2, 1, 0)), o(j, a_shift(x, how, T2, T3, T2));
            else o(j, a_add(0, 1, 0, T2, ZR, T2, LSL, 0)), o(j, a_shift(x, LSR, T2, T3, T2));
            o(j, a_logici(0, L_EOR, T2, T2, a_bitmask(0, 1)));
            o(j, a_rmif(T2, 63, 2));
        }
        if ((live & LV_O) && kind != 7) {
            /* for a count of 1, others leave it undefined */
            unsigned from = T3;
            if (kind == 1) o(j, a_logic(1, L_EOR, 0, T1, d, d, LSL, 1)), from = T1;
            else if (kind != 5) o(j, a_logic(1, L_EOR, 0, T1, T3, d, LSL, 0)), from = T1;
            o(j, a_rmif(from, bits - 1, 1));
        }
        if (live & LV_P) o(j, a_mov(0, R_PF, d));
        j_place(j, skip);
    }
    if (i->mod == 3) finish(j, i, i->rm, sz, d);
    return 1;
}

static int shift(struct jit *j, const struct xinsn *i, unsigned sz, unsigned count)
{
    unsigned kind = i->reg & 7, bits = 8 * sz, live = j_live(j), a, d;
    int x = sz == 8;
    struct jmem m = {0, 0};
    count &= x ? 63 : 31;
    if (kind == 2 || kind == 3) return 0;
    if (!count) {
        if (i->mod == 3) {
            if (sz == 4) o(j, a_mov(0, rw(j, i->rm), G(i->rm)));
        } else {
            j_load(j, sz, T3, j_mem(j, i, sz));
        }
        return 1;
    }
    if (i->mod == 3) {
        a = kind == 4 || sz >= 4 ? low_bits(j, i, i->rm, sz, T3) : extended(j, i, i->rm, sz, T3);
        d = target(j, i->rm, sz, T0);
    } else {
        m = j_mem(j, i, sz);
        j_load(j, sz, a = T3, m);
        d = T0;
    }
    if (kind == 7 && sz < 4) {
        o(j, a_sbfx(0, T3, a, 0, bits));
        a = T3;
    }
    if (kind < 2) {
        unsigned right = kind ? count & (bits - 1) : -count & (bits - 1);
        if (sz >= 4) {
            o(j, a_extr(x, d, a, a, right));
        } else {
            if (sz == 1) o(j, a_logic(0, L_ORR, 0, T1, a, a, LSL, 8));
            else o(j, a_logic(0, L_ORR, 0, T1, a, a, LSL, 16));
            o(j, a_lsri(0, T0, T1, right));
        }
        if (i->mod == 3) finish(j, i, i->rm, sz, d);
        else j_store(j, sz, d, m);
        if (live & (LV_C | LV_O)) {
            carry_only(j);
            o(j, a_rmif(d, (kind ? bits - 2 : 63) & 63, 2));
            if ((live & LV_O) && count == 1) {
                /* the two bits that differ */
                o(j, kind ? a_logic(1, L_EOR, 0, T1, d, d, LSL, 1) : a_logic(1, L_EOR, 0, T1, d, d, LSL, bits - 1));
                o(j, a_rmif(T1, bits - 1, 1));
            }
        }
        return 1;
    }
    unsigned before = a;
    if ((live & (LV_C | LV_O)) && a == d) {
        o(j, a_mov(1, T3, a));
        before = T3;
    }
    unsigned r = count;
    if (sz < 4 && r > 31) r = 31;
    o(j, kind == 5 ? a_lsri(x, d, before, r) : kind == 7 ? a_asri(x, d, before, r) : a_lsli(x, d, before, r));
    if (i->mod != 3) j_store(j, sz, d, m);
    int cf = kind == 5 || kind == 7 ? (int)count - 1 : count <= bits ? (int)(bits - count) : -1;
    if (kind == 7) cf = cf > (int)bits - 1 ? (int)bits - 1 : cf;
    int of = -1;
    unsigned of_from = before;
    if ((live & LV_O) && count == 1) {
        if (kind == 5) {
            of = (int)bits - 1;
        } else if (kind != 7) {
            o(j, a_logic(1, L_EOR, 0, T1, before, before, LSL, 1));
            of_from = T1;
            of = (int)bits - 1;
        }
    }
    if (kind == 5 && cf >= (int)bits) cf = -1;
    result_flags(j, sz, d, before, cf, of_from, of);
    if (i->mod == 3) finish(j, i, i->rm, sz, d);
    return 1;
}

static int shift_double(struct jit *j, const struct xinsn *i, int right, int by_cl)
{
    unsigned sz = i->osz, bits = 8 * sz, live = j_live(j), count = (unsigned)i->imm & (bits - 1), d, a, s = G(i->reg);
    int x = sz == 8;
    if (sz == 2 || i->mod != 3 || (by_cl && live)) return 0;
    if (by_cl) {
        unsigned cl = G(X_RCX);
        a = G(i->rm);
        o(j, a_logic(0, L_ORR, 1, T1, ZR, cl, LSL, 0));
        o(j, right ? a_lsli(x, T2, s, 1) : a_lsri(x, T2, s, 1));
        o(j, a_shift(x, right ? LSL : LSR, T2, T2, T1));
        o(j, a_shift(x, right ? LSR : LSL, T0, a, cl));
        o(j, a_logic(x, L_ORR, 0, rw(j, i->rm), T0, T2, LSL, 0));
        return 1;
    }
    if (!count) {
        if (sz == 4) o(j, a_mov(0, rw(j, i->rm), G(i->rm)));
        return 1;
    }
    a = G(i->rm);
    if (live & (LV_C | LV_O)) {
        o(j, a_mov(1, T3, a));
        a = T3;
    }
    d = rw(j, i->rm);
    o(j, right ? a_extr(x, d, s, a, count) : a_extr(x, d, a, s, bits - count));
    if ((live & LV_O) && count == 1) o(j, a_logic(1, L_EOR, 0, T1, a, d, LSL, 0));
    result_flags(j, sz, d, a, (int)(right ? count - 1 : bits - count), T1, count == 1 ? (int)bits - 1 : -1);
    return 1;
}

static void multiply_flags(struct jit *j, unsigned low)
{
    unsigned live = j_live(j);
    if (live & LV_NZCV) j->fk = FK_MUL;
    if (live & LV_P) o(j, a_mov(0, R_PF, low));
    if (live & LV_A) keep_af(j, ZR);
}

/* SF, ZF and PF are not defined after it */
static int multiply_two(struct jit *j, const struct xinsn *i, unsigned a, struct value c)
{
    unsigned sz = i->osz, live = j_live(j), d, b = to_reg(j, c, T4);
    if (sz == 2) {
        o(j, a_sbfx(0, T1, a, 0, 16));
        o(j, a_sbfx(0, T2, b, 0, 16));
        o(j, a_madd(0, 0, T0, T1, T2, ZR));
        put(j, i, i->reg, 2, T0);
        if (live & (LV_C | LV_O)) o(j, a_addx(0, 1, 1, ZR, T0, T0, 5, 0));
        multiply_flags(j, T0);
        return 1;
    }
    d = rw(j, i->reg);
    if (!(live & (LV_C | LV_O))) {
        o(j, a_madd(sz == 8, 0, d, a, b, ZR));
        multiply_flags(j, d);
        return 1;
    }
    if (sz == 4) {
        o(j, a_mull(1, T0, a, b));
        o(j, a_mov(0, d, T0));
        o(j, a_addx(1, 1, 1, ZR, T0, T0, 6, 0));
    } else {
        o(j, a_mulh(1, T0, a, b));
        o(j, a_madd(1, 0, d, a, b, ZR));
        o(j, a_add(1, 1, 1, ZR, T0, d, ASR, 63));
    }
    multiply_flags(j, d);
    return 1;
}

static unsigned source(struct jit *j, const struct xinsn *i, unsigned sz)
{
    if (i->mod == 3) return low_bits(j, i, i->rm, sz, T4);
    j_load(j, sz, T4, j_mem(j, i, sz));
    return T4;
}

static int multiply(struct jit *j, const struct xinsn *i, unsigned sz, int is_signed)
{
    unsigned live = j_live(j), a = G(X_RAX), b;
    if (sz < 4) return 0;
    b = source(j, i, sz);
    if (sz == 4) {
        o(j, a_mull(is_signed, T0, a, b));
        o(j, a_mov(0, rw(j, X_RAX), T0));
        o(j, a_lsri(1, rw(j, X_RDX), T0, 32));
        if (live & (LV_C | LV_O)) o(j, is_signed ? a_addx(1, 1, 1, ZR, T0, T0, 6, 0) : a_addi(1, 1, 1, ZR, G(X_RDX), 0, 0));
    } else {
        o(j, a_mulh(is_signed, T0, a, b));
        o(j, a_madd(1, 0, rw(j, X_RAX), a, b, ZR));
        o(j, a_mov(1, rw(j, X_RDX), T0));
        if (live & (LV_C | LV_O)) o(j, is_signed ? a_add(1, 1, 1, ZR, T0, G(X_RAX), ASR, 63) : a_addi(1, 1, 1, ZR, T0, 0, 0));
    }
    multiply_flags(j, G(X_RAX));
    return 1;
}

/* a quotient that does not fit and 0 go to the interpreter, for the signal or the long division */
static int divide(struct jit *j, const struct xinsn *i, unsigned sz, int is_signed)
{
    unsigned a = G(X_RAX), h = G(X_RDX), b, slow, back;
    if (sz < 4 || (j->k && j->live[j->k - 1])) return 0; /* somebody wants to see the flags from before in a signal handler */
    b = source(j, i, sz);
    slow = j_label(j);
    back = j_label(j);
    if (sz == 4) {
        o(j, a_mov(0, T0, a));
        o(j, a_bfi(1, T0, h, 32, 32));
        if (is_signed) o(j, a_sbfx(1, T1, b, 0, 32));
        else o(j, a_mov(0, T1, b));
        j_branch(j, a_cbz(0, 0, T1, 0), slow);
        o(j, a_div(1, is_signed, T2, T0, T1));
        if (is_signed) {
            o(j, a_addx(1, 1, 1, ZR, T2, T2, 6, 0));
            j_branch(j, a_bcond(C_NE, 0), slow);
        } else {
            o(j, a_lsri(1, T3, T2, 32));
            j_branch(j, a_cbz(1, 1, T3, 0), slow);
        }
        o(j, a_madd(0, 1, rw(j, X_RDX), T2, T1, T0));
        o(j, a_mov(0, rw(j, X_RAX), T2));
    } else {
        j_branch(j, a_cbz(1, 0, b, 0), slow);
        if (is_signed) {
            o(j, a_add(1, 1, 1, ZR, h, a, ASR, 63));
            j_branch(j, a_bcond(C_NE, 0), slow);
            o(j, a_addi(1, 0, 1, ZR, b, 1, 0));
            j_branch(j, a_bcond(C_EQ, 0), slow);
        } else {
            j_branch(j, a_cbz(1, 1, h, 0), slow);
        }
        o(j, a_div(1, is_signed, T2, a, b));
        o(j, a_madd(1, 1, T3, T2, b, a));
        o(j, a_mov(1, rw(j, X_RAX), T2));
        o(j, a_mov(1, rw(j, X_RDX), T3));
    }
    j->fk = FK_SUB;
    j_interpret_cold(j, i, slow, back);
    j_place(j, back);
    return 1;
}

static int step(struct jit *j, const struct xinsn *i, unsigned sz, int down)
{
    unsigned live = j_live(j), a, d, shift = 32 - 8 * sz;
    int x = sz == 8, locked = i->mod != 3 && (i->pfx & PFX_LOCK), keep = 0;
    struct jmem m = {0, 0};
    if (i->mod == 3) {
        a = low_bits(j, i, i->rm, sz, T3);
        d = target(j, i->rm, sz, T0);
    } else if (locked) {
        unsigned at = j_address(j, j_mem(j, i, sz), T5);
        o(j, down ? a_movn(1, T4, 0, 0) : a_movz(0, T4, 1, 0));
        o(j, a_atomic(AT_ADD, sz, T4, a = T3, at));
        d = T0;
        if (!live) return 1;
    } else {
        m = j_mem(j, i, sz);
        j_load(j, sz, a = T3, m);
        d = T0;
    }
    if (live & LV_A) o(j, a_logici(0, L_EOR, T2, a, a_bitmask(0, 1)));
    if (live & LV_NZCV) {
        if (live & LV_C) {
            if (j->fk == FK_FCMP || j->fk == FK_MUL) j_common(j, LV_C);
            keep = 1;
            o(j, a_mrs_nzcv(T4));
        }
        if (sz >= 4) {
            o(j, a_addi(x, down, 1, d, a, 1, 0));
        } else {
            o(j, a_lsli(0, T1, a, shift));
            o(j, a_movz(0, T0, 1u << (shift - 16), 1));
            o(j, a_add(0, down, 1, T1, T1, T0, LSL, 0));
            o(j, a_lsri(0, T0, T1, shift));
        }
        if (keep) {
            o(j, a_rmif(T4, 28, 2));
            j->fk = j->fk == FK_SUB ? FK_SUB : FK_ADD;
        } else {
            j->fk = down ? FK_SUB : FK_ADD;
        }
    } else {
        o(j, a_addi(x, down, 0, d, a, 1, 0));
    }
    if (live & LV_A) {
        o(j, a_logic(1, L_EOR, 0, T2, T2, d, LSL, 0));
        keep_af(j, T2);
    }
    if (live & LV_P) o(j, a_mov(0, R_PF, d));
    if (i->mod == 3) finish(j, i, i->rm, sz, d);
    else if (!locked) j_store(j, sz, d, m);
    return 1;
}

static void lea(struct jit *j, const struct xinsn *i)
{
    int x = i->osz == 8;
    unsigned d = i->osz == 2 ? T0 : rw(j, i->reg);
    int64_t disp = i->disp;
    if (i->pfx & PFX_67) {
        struct xinsn plain = *i;
        plain.seg = 0;
        o(j, a_mov(x, d, j_mem(j, &plain, 8).reg));
    } else if (i->base == 0xff && i->index == 0xff) {
        j_const(j, d, x ? (uint64_t)disp : (uint32_t)disp);
    } else {
        unsigned n;
        if (i->index == 0xff) {
            n = G(i->base);
        } else {
            if (i->base == 0xff) o(j, i->scale ? a_lsli(x, d, G(i->index), i->scale) : a_mov(x, d, G(i->index)));
            else o(j, a_add(x, 0, 0, d, G(i->base), G(i->index), LSL, i->scale));
            n = d;
        }
        if (disp) add_sub(j, x, 0, 0, d, n, constant((uint64_t)disp), T1);
        else if (n != d || (!x && i->index == 0xff)) o(j, a_mov(x, d, n));
    }
    if (i->osz == 2) put(j, i, i->reg, 2, T0);
}

static int select_one(struct jit *j, const struct xinsn *i, unsigned cc)
{
    unsigned sz = i->osz, d, old = G(i->reg), v = source(j, i, sz);
    int x = sz == 8, how = j_cond(j, cc);
    d = sz == 2 ? T1 : rw(j, i->reg);
    switch (how) {
    case K_ALWAYS: o(j, a_mov(x, d, v)); break;
    case K_NEVER: o(j, a_mov(x, d, old)); break;
    case K_EQ_VS:
        o(j, a_csel(x, CSEL, T1, v, old, C_EQ));
        o(j, a_csel(x, CSEL, d, v, T1, C_VS));
        break;
    case K_NE_VC:
        o(j, a_csel(x, CSEL, T1, old, v, C_EQ));
        o(j, a_csel(x, CSEL, d, old, T1, C_VS));
        break;
    case K_REG:
        o(j, a_sbfx(1, T0, T0, 0, 1));
        o(j, a_logic(x, L_EOR, 0, T1, old, v, LSL, 0));
        o(j, a_logic(x, L_AND, 0, T1, T1, T0, LSL, 0));
        o(j, a_logic(x, L_EOR, 0, d, old, T1, LSL, 0));
        break;
    default: o(j, a_csel(x, CSEL, d, v, old, (unsigned)how));
    }
    if (sz == 2) put(j, i, i->reg, 2, d);
    return 1;
}

static int set_byte(struct jit *j, const struct xinsn *i, unsigned cc)
{
    int how = j_cond(j, cc);
    unsigned from = T1;
    switch (how) {
    case K_ALWAYS: o(j, a_movz(0, T1, 1, 0)); break;
    case K_NEVER: from = ZR; break;
    case K_EQ_VS:
        o(j, a_cset(T1, C_EQ));
        o(j, a_csel(0, CSINC, T1, T1, ZR, C_VC));
        break;
    case K_NE_VC:
        o(j, a_cset(T1, C_NE));
        o(j, a_csel(0, CSEL, T1, T1, ZR, C_VC));
        break;
    case K_REG: o(j, a_logici(0, L_AND, T1, T0, a_bitmask(0, 1))); break;
    default: o(j, a_cset(T1, (unsigned)how));
    }
    if (i->mod == 3) put(j, i, i->rm, 1, from);
    else j_store(j, 1, from, j_mem(j, i, 1));
    return 1;
}

/* kind 0: bt, 1: bts, 2: btr, 3: btc */
static int bits(struct jit *j, const struct xinsn *i, unsigned kind, int constant_bit)
{
    unsigned sz = i->osz, live = j_live(j), a, bit = (unsigned)i->imm & (8 * sz - 1), n = 0;
    int x = sz == 8;
    struct jmem m = {0, 0};
    if (i->mod != 3 && !constant_bit) return 0;
    if (!constant_bit) {
        n = G(i->reg);
        if (sz == 2) {
            o(j, a_logici(0, L_AND, T2, n, a_bitmask(0, 15)));
            n = T2;
        }
    }
    if (i->mod == 3) {
        a = G(i->rm);
    } else if (i->pfx & PFX_LOCK) {
        if (!kind) return 0;
        unsigned at = j_address(j, j_mem(j, i, sz), T5);
        j_const(j, T4, 1ull << bit);
        o(j, a_atomic(kind == 1 ? AT_SET : kind == 2 ? AT_CLR : AT_EOR, sz, T4, a = T3, at));
    } else {
        m = j_mem(j, i, sz);
        j_load(j, sz, a = T3, m);
    }
    unsigned from = a;
    if (live & LV_C) {
        if (!constant_bit) o(j, a_shift(x, LSR, from = T1, a, n));
        else if (kind) o(j, a_mov(1, from = T1, a));
    }
    if (kind && (i->mod == 3 || !(i->pfx & PFX_LOCK))) {
        unsigned d = i->mod == 3 && sz != 2 ? rw(j, i->rm) : T0, op = kind == 1 ? L_ORR : kind == 2 ? L_AND : L_EOR;
        if (constant_bit) {
            uint64_t v = 1ull << bit;
            o(j, a_logici(x, op, d, a, a_bitmask(x, kind == 2 ? ~v : v)));
        } else {
            o(j, a_movz(0, T4, 1, 0));
            o(j, a_shift(x, LSL, T4, T4, n));
            o(j, a_logic(x, op, kind == 2, d, a, T4, LSL, 0));
        }
        if (i->mod != 3) j_store(j, sz, T0, m);
        else if (sz == 2) put(j, i, i->rm, 2, T0);
    }
    if (live & LV_C) {
        carry_only(j);
        o(j, a_rmif(from, constant_bit ? (bit - 1) & 63 : 63, 2));
    }
    return 1;
}

static int find_bit(struct jit *j, const struct xinsn *i, int last)
{
    unsigned sz = i->osz, v;
    int x = sz == 8;
    if (sz == 2) return 0;
    v = source(j, i, sz);
    if (!last) o(j, a_rbit(x, T0, v));
    o(j, a_clz(x, T0, last ? v : T0));
    if (last) o(j, a_logici(0, L_EOR, T0, T0, a_bitmask(0, x ? 63 : 31)));
    o(j, a_addi(x, 1, 1, ZR, v, 0, 0));
    o(j, a_csel(1, CSEL, rw(j, i->reg), G(i->reg), T0, C_EQ));
    j->fk = FK_SUB;
    return 1;
}

static int count_bits(struct jit *j, const struct xinsn *i)
{
    unsigned sz = i->osz, live = j_live(j), v = source(j, i, sz), d = target(j, i->reg, sz, T0);
    if (sz == 2) {
        o(j, a_ubfx(0, T1, v, 0, 16));
        v = T1;
    }
    o(j, a_fmov_to(sz == 8, V0, v));
    o(j, 0x0e205800u | V0 << 5 | V0); /* cnt v.8b */
    o(j, 0x0e31b800u | V0 << 5 | V0); /* addv b */
    o(j, a_fmov_from(0, d, V0));
    if (live & LV_NZCV) {
        o(j, a_addi(0, 1, 1, ZR, d, 0, 0));
        j->fk = FK_SUB;
    }
    if (live & LV_P) o(j, a_movz(0, R_PF, 1, 0));
    if (live & LV_A) keep_af(j, ZR);
    finish(j, i, i->reg, sz, d);
    return 1;
}

static int compare_exchange(struct jit *j, const struct xinsn *i, unsigned sz)
{
    unsigned live = j_live(j), v, at, shift = 32 - 8 * sz;
    int x = sz == 8;
    if (i->mod == 3 || (live & (LV_P | LV_A))) return 0;
    v = low_bits(j, i, i->reg, sz, T4);
    at = j_address(j, j_mem(j, i, sz), T5);
    o(j, a_mov(1, T3, G(X_RAX)));
    o(j, a_casal(sz, T3, v, at));
    if (sz >= 4) {
        o(j, a_add(x, 1, 1, ZR, G(X_RAX), T3, LSL, 0));
        o(j, a_csel(1, CSEL, rw(j, X_RAX), G(X_RAX), T3, C_EQ));
    } else {
        o(j, a_lsli(0, T0, G(X_RAX), shift));
        o(j, a_add(0, 1, 1, ZR, T0, T3, LSL, shift));
        o(j, a_bfi(1, rw(j, X_RAX), T3, 0, 8 * sz));
    }
    j->fk = FK_SUB;
    return 1;
}

static int compare_exchange_16(struct jit *j, const struct xinsn *i)
{
    if (i->osz != 8 || (j_live(j) & ~(unsigned)LV_Z)) return 0;
    unsigned at = j_address(j, j_mem(j, i, 8), T5);
    o(j, a_mov(1, T1, G(X_RAX)));
    o(j, a_mov(1, T2, G(X_RDX)));
    o(j, a_mov(1, T3, G(X_RBX)));
    o(j, a_mov(1, T4, G(X_RCX)));
    o(j, a_caspal(T1, T3, at));
    o(j, a_logic(1, L_EOR, 0, T3, T1, G(X_RAX), LSL, 0));
    o(j, a_logic(1, L_EOR, 0, T4, T2, G(X_RDX), LSL, 0));
    o(j, a_logic(1, L_ORR, 0, T3, T3, T4, LSL, 0));
    o(j, a_addi(1, 1, 1, ZR, T3, 0, 0));
    o(j, a_mov(1, rw(j, X_RAX), T1));
    o(j, a_mov(1, rw(j, X_RDX), T2));
    j->fk = FK_SUB;
    return 1;
}

static int exchange_add(struct jit *j, const struct xinsn *i, unsigned sz)
{
    unsigned v = low_bits(j, i, i->reg, sz, T4);
    if (sz < 4 && i->mod == 3) return 0;
    if (i->mod == 3) {
        o(j, a_mov(1, T4, v));
        o(j, a_mov(sz == 8, T3, G(i->rm)));
        if (sz == 4) o(j, a_mov(0, rw(j, i->reg), T3));
        else o(j, a_mov(1, rw(j, i->reg), T3));
        arithmetic(j, O_ADD, sz, rw(j, i->rm), T3, in_reg(T4));
        return 1;
    }
    unsigned at = j_address(j, j_mem(j, i, sz), T5);
    o(j, a_atomic(AT_ADD, sz, v, T3, at));
    if (j_live(j)) arithmetic(j, O_ADD, sz, T1, T3, in_reg(v));
    put(j, i, i->reg, sz, T3);
    return 1;
}

static int exchange(struct jit *j, const struct xinsn *i, unsigned sz)
{
    if (i->mod != 3) {
        unsigned v = low_bits(j, i, i->reg, sz, T4), at = j_address(j, j_mem(j, i, sz), T5);
        o(j, a_atomic(AT_SWP, sz, v, T3, at));
        put(j, i, i->reg, sz, T3);
        return 1;
    }
    unsigned a = extended(j, i, i->reg, sz, T3), b = extended(j, i, i->rm, sz, T4);
    if (a != T3) o(j, a_mov(1, T3, a));
    put(j, i, i->reg, sz, b);
    put(j, i, i->rm, sz, T3);
    return 1;
}

static void push(struct jit *j, unsigned from)
{
    if (from == G(X_RSP)) {
        o(j, a_mov(1, T0, from));
        from = T0;
    }
    o(j, a_str_pre(from, rw(j, X_RSP), -8));
}

static int two_byte(struct jit *j, const struct xinsn *i)
{
    unsigned op = i->op & 0xff, sz = op & 1 ? i->osz : 1, osz = i->osz;
    if ((i->pfx & PFX_LOCK) && !(op == 0xba || op == 0xb0 || op == 0xb1 || op == 0xc0 || op == 0xc1 || op == 0xc7)) return 0;
    switch (op) {
    case 0x0d: case 0x18 ... 0x1f: return 1;
    case 0x40 ... 0x4f: return select_one(j, i, op & 15);
    case 0x90 ... 0x9f: return set_byte(j, i, op & 15);
    case 0xa3: return bits(j, i, 0, 0);
    case 0xab: return bits(j, i, 1, 0);
    case 0xb3: return bits(j, i, 2, 0);
    case 0xbb: return bits(j, i, 3, 0);
    case 0xba: return (i->reg & 7) >= 4 ? bits(j, i, i->reg & 3, 1) : 0;
    case 0xa4: case 0xa5: return shift_double(j, i, 0, op & 1);
    case 0xac: case 0xad: return shift_double(j, i, 1, op & 1);
    case 0xae:
        if (i->mod != 3 || (i->reg & 7) < 5 || i->pfx & (PFX_66 | PFX_F2 | PFX_F3)) return 0;
        o(j, (i->reg & 7) == 5 ? A_DMB_ISHLD : A_DMB_ISH);
        return 1;
    case 0xaf: return multiply_two(j, i, G(i->reg), in_reg(source(j, i, osz)));
    case 0xb0: case 0xb1: return compare_exchange(j, i, sz);
    case 0xb6: case 0xb7: {
        unsigned from = op & 1 ? 2 : 1;
        if (i->mod == 3) {
            unsigned n = i->rm, h = from == 1 && is_high(i, n);
            o(j, a_ubfx(0, osz == 2 ? T0 : rw(j, i->reg), G(h ? n - 4 : n), h ? 8 : 0, 8 * from));
        } else {
            j_load(j, from, osz == 2 ? T0 : rw(j, i->reg), j_mem(j, i, from));
        }
        if (osz == 2) put(j, i, i->reg, 2, T0);
        return 1;
    }
    case 0xbe: case 0xbf: {
        unsigned from = op & 1 ? 2 : 1, d = osz == 2 ? T0 : rw(j, i->reg);
        if (i->mod == 3) {
            unsigned n = i->rm, h = from == 1 && is_high(i, n);
            o(j, a_sbfx(osz == 8, d, G(h ? n - 4 : n), h ? 8 : 0, 8 * from));
        } else {
            struct jmem m = j_mem(j, i, from);
            j_access(j, a_loads_ordered(from, osz == 8, d, m.reg, m.disp));
        }
        if (osz == 2) put(j, i, i->reg, 2, T0);
        return 1;
    }
    case 0xb8: return i->pfx & PFX_F3 ? count_bits(j, i) : 0;
    case 0xbc: return find_bit(j, i, 0);
    case 0xbd: return find_bit(j, i, 1);
    case 0xc0: case 0xc1: return exchange_add(j, i, sz);
    case 0xc3:
        if (i->mod == 3) return 0;
        j_store(j, osz, G(i->reg), j_mem(j, i, osz));
        return 1;
    case 0xc7: return i->mod != 3 && (i->reg & 7) == 1 ? compare_exchange_16(j, i) : 0;
    case 0xc8 ... 0xcf: {
        unsigned n = (op & 7) | (i->rex & 1) << 3;
        if (osz == 2) return 0;
        o(j, a_rev(osz == 8, rw(j, n), G(n)));
        return 1;
    }
    }
    return 0;
}

int j_int(struct jit *j, const struct xinsn *i)
{
    unsigned op = i->op, sz = op & 1 ? i->osz : 1, osz = i->osz, d;
    if (op >= 0x100) {
        if (op < 0x200) return two_byte(j, i);
        if ((op == 0x2f0 || op == 0x2f1) && (i->pfx & PFX_F2)) {
            unsigned from = op & 1 ? osz : 1, v = source(j, i, from);
            d = rw(j, i->reg);
            o(j, a_crc32c(from, d, G(i->reg), v));
            return 1;
        }
        return 0;
    }
    if (op < 0x40) {
        unsigned k = op >> 3;
        switch (op & 7) {
        case 0: case 1:
            if (k == O_CMP && (i->pfx & PFX_LOCK)) return 0;
            return alu_rm(j, i, k, sz, in_reg(low_bits(j, i, i->reg, sz, T4)));
        case 2: case 3: return i->pfx & PFX_LOCK ? 0 : alu_reg(j, i, k, sz);
        default: {
            struct xinsn r = *i;
            r.mod = 3;
            r.rm = X_RAX;
            return alu_rm(j, &r, k, sz, small(i->imm, sz));
        }
        }
    }
    switch (op) {
    case 0x80: case 0x81: case 0x83:
        if ((i->pfx & PFX_LOCK) && ((i->reg & 7) == O_CMP || i->mod == 3)) return 0;
        return alu_rm(j, i, i->reg & 7, sz, small(i->imm, sz));
    case 0x86: case 0x87: return exchange(j, i, sz);
    case 0xd9: case 0xdf: return j_x87(j, i);
    case 0xf6: case 0xf7:
        if (i->pfx & PFX_LOCK) return 0;
        break;
    case 0xfe: case 0xff:
        if ((i->reg & 7) < 2) return step(j, i, sz, i->reg & 1);
        break;
    }
    if (i->pfx & PFX_LOCK) return 0;
    switch (op) {
    case 0x50 ... 0x57:
        if (osz == 2) return 0;
        push(j, G((op & 7) | (i->rex & 1) << 3));
        return 1;
    case 0x58 ... 0x5f:
        if (osz == 2) return 0;
        d = (op & 7) | (i->rex & 1) << 3;
        if (d == X_RSP) o(j, a_ldur(8, rw(j, X_RSP), G(X_RSP), 0));
        else o(j, a_ldr_post(rw(j, d), rw(j, X_RSP), 8));
        return 1;
    case 0x63:
        if (osz != 8) return 0;
        if (i->mod == 3) {
            o(j, a_sbfx(1, rw(j, i->reg), G(i->rm), 0, 32));
        } else {
            struct jmem m = j_mem(j, i, 4);
            j_access(j, a_loads_ordered(4, 1, rw(j, i->reg), m.reg, m.disp));
        }
        return 1;
    case 0x68: case 0x6a:
        if (osz == 2) return 0;
        push(j, to_reg(j, constant(i->imm), T0));
        return 1;
    case 0x69: case 0x6b: {
        unsigned a = source(j, i, osz);
        if (a == T4) {
            o(j, a_mov(1, T3, T4));
            a = T3;
        }
        return multiply_two(j, i, a, constant(osz == 8 ? i->imm : (uint32_t)i->imm));
    }
    case 0x84: case 0x85: return alu_rm(j, i, O_TEST, sz, in_reg(low_bits(j, i, i->reg, sz, T4)));
    case 0x88: case 0x89:
        if (i->mod == 3) {
            put(j, i, i->rm, sz, low_bits(j, i, i->reg, sz, T0));
        } else {
            unsigned v = low_bits(j, i, i->reg, sz, T0);
            j_store(j, sz, v, j_mem(j, i, sz));
        }
        return 1;
    case 0x8a: case 0x8b:
        if (i->mod == 3) {
            put(j, i, i->reg, sz, low_bits(j, i, i->rm, sz, T0));
        } else {
            struct jmem m = j_mem(j, i, sz);
            d = target(j, i->reg, sz, T0);
            j_load(j, sz, d, m);
            finish(j, i, i->reg, sz, d);
        }
        return 1;
    case 0x8d:
        if (i->mod == 3) return 0;
        lea(j, i);
        return 1;
    case 0x90 ... 0x97:
        if (op == 0x90 && !(i->rex & 1)) return 1;
        d = (op & 7) | (i->rex & 1) << 3;
        if (osz == 2) return 0;
        o(j, a_mov(osz == 8, T0, G(X_RAX)));
        o(j, a_mov(osz == 8, rw(j, X_RAX), G(d)));
        o(j, a_mov(osz == 8, rw(j, d), T0));
        return 1;
    case 0x98:
        o(j, a_sbfx(osz == 8, osz == 2 ? T0 : rw(j, X_RAX), G(X_RAX), 0, 4 * osz));
        if (osz == 2) o(j, a_bfi(1, rw(j, X_RAX), T0, 0, 16));
        return 1;
    case 0x99:
        if (osz == 2) return 0;
        o(j, a_asri(osz == 8, rw(j, X_RDX), G(X_RAX), 8 * osz - 1));
        return 1;
    case 0x9b: return 1;
    case 0xa0: case 0xa1:
        d = target(j, X_RAX, sz, T0);
        j_load(j, sz, d, j_mem(j, i, sz));
        if (sz < 4) o(j, a_bfi(1, rw(j, X_RAX), T0, 0, 8 * sz));
        return 1;
    case 0xa2: case 0xa3:
        j_store(j, sz, G(X_RAX), j_mem(j, i, sz));
        return 1;
    case 0xa8: case 0xa9: {
        struct xinsn r = *i;
        r.mod = 3;
        r.rm = X_RAX;
        return alu_rm(j, &r, O_TEST, sz, small(i->imm, sz));
    }
    case 0xb0 ... 0xb7:
        j_const(j, T0, i->imm & 0xff);
        put(j, i, (op & 7) | (i->rex & 1) << 3, 1, T0);
        return 1;
    case 0xb8 ... 0xbf:
        d = (op & 7) | (i->rex & 1) << 3;
        j_const(j, osz == 2 ? T0 : rw(j, d), i->imm & mask_of(osz));
        if (osz == 2) put(j, i, d, 2, T0);
        return 1;
    case 0xc0: case 0xc1: return shift(j, i, sz, (unsigned)i->imm & 0xff);
    case 0xd0: case 0xd1: return shift(j, i, sz, 1);
    case 0xd2: case 0xd3: return shift_by_cl(j, i, sz);
    case 0xc6: case 0xc7:
        if (i->reg & 7) return 0;
        if (i->mod == 3) {
            j_const(j, sz < 4 ? T0 : rw(j, i->rm), i->imm & mask_of(sz));
            if (sz < 4) put(j, i, i->rm, sz, T0);
        } else {
            unsigned v = to_reg(j, small(i->imm, sz), T0);
            j_store(j, sz, v, j_mem(j, i, sz));
        }
        return 1;
    case 0xc9:
        if (osz == 2) return 0;
        o(j, a_ldur(8, T0, G(X_RBP), 0));
        o(j, a_addi(1, 0, 0, rw(j, X_RSP), G(X_RBP), 8, 0));
        o(j, a_mov(1, rw(j, X_RBP), T0));
        return 1;
    case 0xf5:
        if (j->fk == FK_FCMP || j->fk == FK_MUL) j_common(j, LV_ALL);
        if (j->fk == FK_LOGIC) j->fk = FK_ADD;
        o(j, A_CFINV);
        return 1;
    case 0xf8:
        carry_only(j);
        o(j, a_rmif(ZR, 0, 2));
        return 1;
    case 0xf9:
        carry_only(j);
        o(j, a_movz(0, T0, 2, 0));
        o(j, a_rmif(T0, 0, 2));
        return 1;
    case 0xf6: case 0xf7: {
        unsigned g = i->reg & 7;
        if (g < 2) return alu_rm(j, i, O_TEST, sz, small(i->imm, sz));
        if (g == 4 || g == 5) return multiply(j, i, sz, g == 5);
        if (g > 5) return divide(j, i, sz, g == 7);
        struct jmem m = {0, 0};
        unsigned a;
        if (i->mod == 3) {
            a = low_bits(j, i, i->rm, sz, T4);
            d = target(j, i->rm, sz, T1);
        } else {
            m = j_mem(j, i, sz);
            j_load(j, sz, a = T4, m);
            d = T1;
        }
        if (g == 2) o(j, a_logic(sz == 8, L_ORR, 1, d, ZR, a, LSL, 0));
        else d = arithmetic(j, O_SUB, sz, d, ZR, in_reg(a));
        if (i->mod == 3) finish(j, i, i->rm, sz, d);
        else j_store(j, sz, d, m);
        return 1;
    }
    case 0xff:
        if ((i->reg & 7) != 6 || osz == 2) return 0;
        if (i->mod == 3) {
            push(j, G(i->rm));
        } else {
            j_load(j, 8, T0, j_mem(j, i, 8));
            push(j, T0);
        }
        return 1;
    }
    return 0;
}
