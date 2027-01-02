#include <float.h>
#include <math.h>
#include <stdint.h>
#include <string.h>

#include "interp.h"

#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#endif

#define SW_IE 0x0001u
#define SW_ZE 0x0004u
#define SW_SF 0x0040u
#define SW_ES 0x0080u
#define SW_B 0x8000u
#define SW_TOP 0x3800u
#define SW_CC (X87_C0 | X87_C1 | X87_C2 | X87_C3)

#define D_SIGN UINT64_C(0x8000000000000000)
#define D_EXP UINT64_C(0x7ff0000000000000)
#define D_FRAC UINT64_C(0x000fffffffffffff)
#define D_QUIET UINT64_C(0x0008000000000000)
#define D_INDEF UINT64_C(0xfff8000000000000)

#define TWO53 9007199254740992.0
#define TWO63 9223372036854775808.0
#define LN2 0x1.62e42fefa39efp-1
#define LN2_LO 0x1.abc9e3b39803fp-56
#define LG2 0x1.34413509f79ffp-2
#define LOG2E 0x1.71547652b82fep+0
#define LOG2E_LO 0x1.777d0ffda0d24p-56
#define PI66_2_HI 0x1.921fb54442d18p+0
#define PI66_2_LO 0x1.1a6p-54
#define PI_2_LO 0x1.1a62633145c07p-54
#define TWO_OVER_PI 0x1.45f306dc9c883p-1
#define PI_4 0x1.921fb54442d18p-1

static inline uint64_t dbits(double d)
{
    uint64_t u;
    memcpy(&u, &d, sizeof u);
    return u;
}

static inline double bitsd(uint64_t u)
{
    double d;
    memcpy(&d, &u, sizeof d);
    return d;
}

static inline double indef(void) { return bitsd(D_INDEF); }
static inline double quiet(double d) { return bitsd(dbits(d) | D_QUIET); }
static inline int sgn(double d) { return (d > 0) - (d < 0); }
static inline unsigned rc_of(const struct x87_state *f) { return f->cw >> 10 & 3; }

static inline int is_snan(double d)
{
    uint64_t u = dbits(d);
    return (u & D_EXP) == D_EXP && (u & D_FRAC) && !(u & D_QUIET);
}

static inline unsigned ph(const struct x87_state *f, unsigned i) { return (f->top + i) & 7; }
static inline int is_empty(const struct x87_state *f, unsigned i) { return f->empty >> ph(f, i) & 1; }
static inline double get(const struct x87_state *f, unsigned i) { return f->st[ph(f, i)]; }

static inline void put(struct x87_state *f, unsigned i, double v)
{
    unsigned p = ph(f, i);
    f->st[p] = v;
    f->empty &= (uint8_t)~(1u << p);
}

static inline void underflow(struct x87_state *f) { f->sw = (uint16_t)((f->sw & ~X87_C1) | SW_IE | SW_SF); }
static inline void overflow(struct x87_state *f) { f->sw |= SW_IE | SW_SF | X87_C1; }
static inline void clear_c1(struct x87_state *f) { f->sw &= (uint16_t)~X87_C1; }

static inline void push(struct x87_state *f, double v)
{
    unsigned p = (f->top - 1u) & 7;
    f->top = (uint8_t)p;
    if (!(f->empty >> p & 1)) {
        overflow(f);
        v = indef();
    }
    f->st[p] = v;
    f->empty &= (uint8_t)~(1u << p);
}

static inline void pop(struct x87_state *f)
{
    f->empty |= (uint8_t)(1u << f->top);
    f->top = (f->top + 1) & 7;
}

static void finit(struct x87_state *f)
{
    f->cw = 0x037f;
    f->sw = 0;
    f->top = 0;
    f->empty = 0xff;
}

void x87_reset(struct x87_state *f)
{
    memset(f, 0, sizeof *f);
    finit(f);
}

/* x87 picks the QNaN over an SNaN, else the larger significand (positive on a tie). */
static double nan_result(struct x87_state *f, double a, double b)
{
    int an = isnan(a), bn = isnan(b);
    if (!an && !bn) {
        f->sw |= SW_IE;
        return indef();
    }
    int as = an && is_snan(a), bs = bn && is_snan(b);
    if (as || bs) f->sw |= SW_IE;
    if (!an || !bn) return quiet(an ? a : b);
    if (as != bs) return quiet(as ? b : a);
    uint64_t ua = dbits(a) | D_QUIET, ub = dbits(b) | D_QUIET;
    uint64_t ma = ua & ~D_SIGN, mb = ub & ~D_SIGN;
    if (ma != mb) return bitsd(ma > mb ? ua : ub);
    return bitsd(ua < ub ? ua : ub);
}

static double round_dir(double r, int dir, unsigned rc, int single)
{
    if (isinf(r)) return dir && (rc == 3 || (rc == 1 && r > 0) || (rc == 2 && r < 0)) ? copysign(DBL_MAX, r) : r;
    if (!single) {
        if (!dir) return r;
        switch (rc) {
        case 1: return dir < 0 ? nextafter(r, -INFINITY) : r;
        case 2: return dir > 0 ? nextafter(r, INFINITY) : r;
        case 3: return (r > 0 && dir < 0) || (r < 0 && dir > 0) ? nextafter(r, 0.0) : r;
        default: return r;
        }
    }
    if (r == 0) return (rc == 1 && dir < 0) || (rc == 2 && dir > 0) ? nextafter(r, dir) : r;
    int e = ilogb(r), s = sgn(r);
    double m = ldexp(r, 23 - e), t = trunc(m), fr = fabs(m - t), res;
    if (fr != 0) {
        int away;
        switch (rc) {
        case 0: away = fr > 0.5 || (fr == 0.5 && (dir * s > 0 || (dir == 0 && fmod(t, 2.0) != 0))); break;
        case 1: away = s < 0; break;
        case 2: away = s > 0; break;
        default: away = 0; break;
        }
        res = away ? t + s : t;
    } else {
        int mv = 0;
        if (rc == 1 && dir < 0) mv = -1;
        else if (rc == 2 && dir > 0) mv = 1;
        else if (rc == 3 && dir * s < 0) mv = -s;
        if (!mv) return r;
        res = t + mv * (mv == -s && fabs(t) == 8388608.0 ? 0.5 : 1.0);
    }
    return ldexp(res, e - 23);
}

static int residual_dir(unsigned op, double a, double b, double r)
{
    if (op == 8) {
        if (a == 0 || isinf(a)) return 0;
        int k = ilogb(a) & ~1;
        double as = ldexp(a, -k), rs = ldexp(r, -k / 2);
        return sgn(fma(-rs, rs, as));
    }
    if (a == 0 || b == 0 || isinf(a) || isinf(b)) return 0;
    int ea = ilogb(a), eb = ilogb(b);
    double as = ldexp(a, -ea), bs = ldexp(b, -eb);
    if (op == 1) return sgn(fma(as, bs, -ldexp(r, -ea - eb)));
    if (op == 6) return sgn(fma(-ldexp(r, eb - ea), bs, as)) * sgn(b);
    return sgn(fma(-ldexp(r, ea - eb), as, bs)) * sgn(a);
}

/* Slow path for RC != nearest or PC == single: dir is the sign of (exact - r). */
static double fixup(struct x87_state *f, unsigned op, double a, double b, double r)
{
    unsigned rc = rc_of(f);
    int dir;
    if (isinf(r)) {
        if (isinf(a) || isinf(b) || (op == 6 && b == 0) || (op == 7 && a == 0)) return r;
        dir = -sgn(r);
    } else if (op == 0 || op == 4 || op == 5) {
        double x = op == 5 ? b : a, y = op == 0 ? b : op == 4 ? -b : -a, t;
        if (r == 0 && rc == 1 && signbit(x) != signbit(y)) return -0.0;
        t = r - x;
        dir = sgn((x - (r - t)) + (y - t));
    } else {
        dir = residual_dir(op, a, b, r);
    }
    return round_dir(r, dir, rc, !(f->cw & 0x300));
}

static inline double arith(struct x87_state *f, unsigned op, double a, double b)
{
    double r;
    switch (op) {
    case 0: r = a + b; break;
    case 1: r = a * b; break;
    case 4: r = a - b; break;
    case 5: r = b - a; break;
    case 6: r = a / b; break;
    default: r = b / a; break;
    }
    if (isnan(r)) return nan_result(f, a, b);
    if ((op == 6 && b == 0 && !isinf(a)) || (op == 7 && a == 0 && !isinf(b))) f->sw |= SW_ZE;
    if ((f->cw & 0xe00) != 0x200) r = fixup(f, op, a, b, r);
    return r;
}

static void compare(struct x87_state *f, double a, double b, int unordered_ok)
{
    unsigned cc;
    if (a > b) cc = 0;
    else if (a < b) cc = X87_C0;
    else if (a == b) cc = X87_C3;
    else {
        cc = X87_C0 | X87_C2 | X87_C3;
        if (!unordered_ok || is_snan(a) || is_snan(b)) f->sw |= SW_IE;
    }
    f->sw = (uint16_t)((f->sw & ~SW_CC) | cc);
}

static void compare_empty(struct x87_state *f)
{
    underflow(f);
    f->sw |= X87_C0 | X87_C2 | X87_C3;
}

static double round_int(double x, unsigned rc)
{
    switch (rc) {
    case 0: return nearbyint(x);
    case 1: return floor(x);
    case 2: return ceil(x);
    default: return trunc(x);
    }
}

static double overflow_value(int neg, unsigned rc)
{
    int inf = rc == 0 || (rc == 1 && neg) || (rc == 2 && !neg);
    return bitsd((uint64_t)neg << 63 | (inf ? D_EXP : D_EXP - 1));
}

static double f80_rc(const uint8_t *b, unsigned rc)
{
    uint64_t m = 0;
    for (int k = 7; k >= 0; k--) m = m << 8 | b[k];
    unsigned se = (unsigned)b[8] | (unsigned)b[9] << 8;
    int neg = se >> 15, e = se & 0x7fff;
    uint64_t sign = (uint64_t)neg << 63;
    if (e == 0x7fff) {
        if (!(m >> 63)) return indef();
        if (!(m << 1)) return bitsd(sign | D_EXP);
        uint64_t frac = m >> 11 & D_FRAC;
        return bitsd(sign | D_EXP | (frac ? frac : D_QUIET));
    }
    if (!m) return bitsd(sign);
    if (e && !(m >> 63)) return indef();
    int x = (e ? e : 1) - 16383;
    while (!(m >> 63)) {
        m <<= 1;
        x--;
    }
    if (x > 1023) return overflow_value(neg, rc);
    int shift = x >= -1022 ? 11 : 11 + (-1022 - x);
    uint64_t q = 0, rem = m;
    int cmp = -1;
    if (shift < 64) {
        q = m >> shift;
        rem = m & ((UINT64_C(1) << shift) - 1);
        uint64_t half = UINT64_C(1) << (shift - 1);
        cmp = rem > half ? 1 : rem == half ? 0 : -1;
    } else if (shift == 64) {
        cmp = m > D_SIGN ? 1 : m == D_SIGN ? 0 : -1;
    }
    int inc = 0;
    if (rem) {
        switch (rc) {
        case 0: inc = cmp > 0 || (cmp == 0 && (q & 1)); break;
        case 1: inc = neg; break;
        case 2: inc = !neg; break;
        default: break;
        }
    }
    q += (uint64_t)inc;
    if (x < -1022) return bitsd(sign | q);
    if (q >> 53) {
        q >>= 1;
        if (++x > 1023) return bitsd(sign | D_EXP);
    }
    return bitsd(sign | (uint64_t)(x + 1023) << 52 | (q & D_FRAC));
}

double f80_to_double(const uint8_t bytes[10]) { return f80_rc(bytes, 0); }

void double_to_f80(double value, uint8_t bytes[10])
{
    uint64_t u = dbits(value), frac = u & D_FRAC, m;
    unsigned e = (unsigned)(u >> 52) & 0x7ff, se = (unsigned)(u >> 63) << 15;
    if (e == 0x7ff) {
        m = D_SIGN | frac << 11;
        se |= 0x7fff;
    } else if (e) {
        m = D_SIGN | frac << 11;
        se |= e + 15360;
    } else if (frac) {
        unsigned s = 0;
        m = frac;
        while (!(m >> 63)) {
            m <<= 1;
            s++;
        }
        se |= 15372 - s;
    } else {
        m = 0;
    }
    for (int k = 0; k < 8; k++) bytes[k] = (uint8_t)(m >> (8 * k));
    bytes[8] = (uint8_t)se;
    bytes[9] = (uint8_t)(se >> 8);
}

static double from_f32(uint32_t u)
{
    if ((u & 0x7f800000u) == 0x7f800000u && (u & 0x7fffffu))
        return bitsd((uint64_t)(u >> 31) << 63 | D_EXP | (uint64_t)(u & 0x7fffffu) << 29);
    float v;
    memcpy(&v, &u, sizeof v);
    return v;
}

static uint32_t to_f32(struct x87_state *f, double v)
{
    uint64_t u = dbits(v);
    if (isnan(v)) {
        if (!(u & D_QUIET)) f->sw |= SW_IE;
        return (uint32_t)(u >> 32 & 0x80000000u) | 0x7fc00000u | (uint32_t)(u >> 29 & 0x3fffffu);
    }
    float r = (float)v;
    unsigned rc = rc_of(f);
    if (rc && (double)r != v) {
        int fix = rc == 1 ? (double)r > v : rc == 2 ? (double)r < v : fabs((double)r) > fabs(v);
        if (fix) r = nextafterf(r, rc == 1 ? -INFINITY : rc == 2 ? INFINITY : 0.0f);
    }
    if (fabs((double)r) > fabs(v)) f->sw |= X87_C1;
    uint32_t out;
    memcpy(&out, &r, sizeof out);
    return out;
}

static double load_fp(struct x87_state *f, double v)
{
    if (is_snan(v)) {
        f->sw |= SW_IE;
        v = quiet(v);
    }
    return v;
}

static double from_i64(int64_t x, unsigned rc)
{
    double d = (double)x;
    if (rc && (x > (INT64_C(1) << 53) || x < -(INT64_C(1) << 53))) {
        int dir = d >= TWO63 ? -1 : x > (int64_t)d ? 1 : x < (int64_t)d ? -1 : 0;
        d = round_dir(d, dir, rc, 0);
    }
    return d;
}

static int64_t whole_of(const struct x87_state *f, double x)
{
    for (unsigned k = 0; k < 8; ++k) {
        int64_t whole = f->whole[ph(f, k)];
        for (unsigned rc = 0; whole && rc < 4; ++rc) {
            if (from_i64(whole, rc) == x) return whole;
        }
    }
    return 0;
}

static void store_int(struct x87_state *f, uint32_t a, unsigned bytes, int chop, int popit)
{
    uint64_t v = UINT64_C(1) << (bytes * 8 - 1);
    clear_c1(f);
    if (is_empty(f, 0)) {
        underflow(f);
    } else {
        double x = get(f, 0), r = chop ? trunc(x) : round_int(x, rc_of(f));
        double lim = bytes == 2 ? 32768.0 : bytes == 4 ? 2147483648.0 : TWO63;
        int64_t whole = bytes == 8 && fabs(x) >= TWO53 ? whole_of(f, x) : 0;
        if (whole) {
            v = (uint64_t)whole;
        } else if (r >= -lim && r < lim) {
            v = (uint64_t)(int64_t)r;
            if (fabs(r) > fabs(x)) f->sw |= X87_C1;
        } else {
            f->sw |= SW_IE;
        }
    }
    if (bytes == 2) mw16(a, (uint16_t)v);
    else if (bytes == 4) mw32(a, (uint32_t)v);
    else mw64(a, v);
    if (popit) pop(f);
}

static void fbld(struct x87_state *f, uint32_t a)
{
    const uint8_t *b = g2h(a);
    uint64_t v = 0;
    for (int k = 8; k >= 0; k--) v = v * 100 + (uint64_t)(b[k] >> 4) * 10 + (b[k] & 15);
    int neg = b[9] >> 7;
    double d = from_i64(neg ? -(int64_t)v : (int64_t)v, rc_of(f));
    clear_c1(f);
    push(f, neg && !v ? -0.0 : d);
}

static void fbstp(struct x87_state *f, uint32_t a)
{
    uint8_t b[10] = {0, 0, 0, 0, 0, 0, 0, 0xc0, 0xff, 0xff};
    clear_c1(f);
    if (is_empty(f, 0)) {
        underflow(f);
    } else {
        double x = get(f, 0), r = round_int(x, rc_of(f));
        if (fabs(r) < 1e18) {
            uint64_t v = (uint64_t)fabs(r);
            for (int k = 0; k < 9; k++) {
                b[k] = (uint8_t)(v % 10);
                v /= 10;
                b[k] |= (uint8_t)(v % 10 << 4);
                v /= 10;
            }
            b[9] = signbit(x) ? 0x80 : 0;
            if (fabs(r) > fabs(x)) f->sw |= X87_C1;
        } else {
            f->sw |= SW_IE;
        }
    }
    memcpy(g2h(a), b, 10);
    pop(f);
}

static uint16_t status_word(const struct x87_state *f)
{
    unsigned sw = f->sw & ~(SW_TOP | SW_ES | SW_B);
    if (sw & ~f->cw & 0x3f) sw |= SW_ES | SW_B;
    return (uint16_t)(sw | (unsigned)f->top << 11);
}

static uint16_t tag_word(const struct x87_state *f)
{
    unsigned tw = 0;
    for (unsigned p = 0; p < 8; p++) {
        unsigned t;
        double v = f->st[p];
        if (f->empty >> p & 1) t = 3;
        else if (v == 0) t = 1;
        else t = isfinite(v) ? 0 : 2;
        tw |= t << (2 * p);
    }
    return (uint16_t)tw;
}

struct x87_pointers x87_pointers(const struct icpu *c)
{
    struct x87_pointers p = {c->x87_ip, c->x87_data, 0, 0, 0};
    if (p.ip) p.cs = c->seg_sel[S_CS];
    if (p.data) p.ds = c->seg_sel[S_DS];
    if (p.ip && gmem_is_mapped(p.ip, 16)) {
        const uint8_t *code = g2code(p.ip);
        unsigned k = 0;
        while (k < 13 && (code[k] & 0xf8) != 0xd8) ++k;
        if ((code[k] & 0xf8) == 0xd8) p.op = (uint16_t)((code[k] & 7) << 8 | code[k + 1]);
    }
    return p;
}

static uint32_t store_env(struct icpu *c, uint32_t a, int small)
{
    struct x87_state *f = &c->fpu;
    struct x87_pointers p = x87_pointers(c);
    uint16_t cw = f->cw, sw = status_word(f), tw = tag_word(f);
    if (small) {
        mw16(a, cw);
        mw16(a + 2, sw);
        mw16(a + 4, tw);
        mw16(a + 6, (uint16_t)p.ip);
        mw16(a + 8, p.cs);
        mw16(a + 10, (uint16_t)p.data);
        mw16(a + 12, p.ds);
        return 14;
    }
    mw32(a, 0xffff0000u | cw);
    mw32(a + 4, 0xffff0000u | sw);
    mw32(a + 8, 0xffff0000u | tw);
    mw32(a + 12, p.ip);
    mw32(a + 16, (uint32_t)p.op << 16 | p.cs);
    mw32(a + 20, p.data);
    mw32(a + 24, 0xffff0000u | p.ds);
    return 28;
}

static uint32_t load_env(struct icpu *c, uint32_t a, int small)
{
    struct x87_state *f = &c->fpu;
    uint32_t k = small ? 2 : 4;
    unsigned sw = mr16(a + k), tw = mr16(a + 2 * k);
    f->cw = (uint16_t)((mr16(a) & 0x1f3f) | 0x40);
    f->top = sw >> 11 & 7;
    f->sw = (uint16_t)(sw & ~SW_TOP);
    f->empty = 0;
    for (unsigned p = 0; p < 8; p++)
        if ((tw >> (2 * p) & 3) == 3) f->empty |= (uint8_t)(1u << p);
    c->x87_ip = small ? mr16(a + 6) : mr32(a + 12);
    c->x87_data = small ? mr16(a + 10) : mr32(a + 20);
    return small ? 14 : 28;
}

static void fnsave(struct icpu *c, uint32_t a, int small)
{
    struct x87_state *f = &c->fpu;
    uint32_t q = a + store_env(c, a, small);
    for (unsigned k = 0; k < 8; k++) double_to_f80(get(f, k), g2h(q + 10 * k));
    finit(f);
    c->x87_ip = c->x87_data = 0;
}

static void frstor(struct icpu *c, uint32_t a, int small)
{
    struct x87_state *f = &c->fpu;
    uint32_t q = a + load_env(c, a, small);
    for (unsigned k = 0; k < 8; k++) f->st[ph(f, k)] = f80_rc(g2h(q + 10 * k), rc_of(f));
}

static void arith_mem(struct x87_state *f, unsigned reg, double b)
{
    clear_c1(f);
    if (is_empty(f, 0)) {
        if (reg == 2 || reg == 3) {
            compare_empty(f);
            if (reg == 3) pop(f);
        } else {
            underflow(f);
            put(f, 0, indef());
        }
        return;
    }
    double a = get(f, 0);
    if (reg == 2 || reg == 3) {
        compare(f, a, b, 0);
        if (reg == 3) pop(f);
        return;
    }
    f->st[ph(f, 0)] = arith(f, reg, a, b);
}

static void arith_reg(struct x87_state *f, unsigned op, unsigned rm, unsigned dst, int popit)
{
    clear_c1(f);
    if (is_empty(f, 0) || is_empty(f, rm)) {
        underflow(f);
        put(f, dst, indef());
    } else {
        f->st[ph(f, dst)] = arith(f, op, get(f, 0), get(f, rm));
    }
    if (popit) pop(f);
}

static void fcom_reg(struct x87_state *f, unsigned rm, int unordered_ok, int pops)
{
    clear_c1(f);
    if (is_empty(f, 0) || is_empty(f, rm)) compare_empty(f);
    else compare(f, get(f, 0), get(f, rm), unordered_ok);
    while (pops--) pop(f);
}

static void fcomi(struct icpu *c, unsigned rm, int unordered_ok, int popit)
{
    struct x87_state *f = &c->fpu;
    uint32_t fl;
    clear_c1(f);
    if (is_empty(f, 0) || is_empty(f, rm)) {
        underflow(f);
        fl = F_ZF | F_PF | F_CF;
    } else {
        double a = get(f, 0), b = get(f, rm);
        if (a > b) fl = 0;
        else if (a < b) fl = F_CF;
        else if (a == b) fl = F_ZF;
        else {
            fl = F_ZF | F_PF | F_CF;
            if (!unordered_ok || is_snan(a) || is_snan(b)) f->sw |= SW_IE;
        }
    }
    interp_set_arith_flags(c, fl);
    if (popit) pop(f);
}

static void fcmov(struct icpu *c, unsigned cond, int negate, unsigned rm)
{
    struct x87_state *f = &c->fpu;
    uint32_t fl = interp_flags(c);
    int t;
    switch (cond) {
    case 0: t = !!(fl & F_CF); break;
    case 1: t = !!(fl & F_ZF); break;
    case 2: t = !!(fl & (F_CF | F_ZF)); break;
    default: t = !!(fl & F_PF); break;
    }
    clear_c1(f);
    if (is_empty(f, 0) || is_empty(f, rm)) {
        underflow(f);
        put(f, 0, indef());
    } else if (t != negate) {
        put(f, 0, get(f, rm));
    }
}

static void fxch(struct x87_state *f, unsigned rm)
{
    unsigned p0 = ph(f, 0), pi = ph(f, rm);
    double a = f->st[p0], b = f->st[pi];
    clear_c1(f);
    if ((f->empty >> p0 | f->empty >> pi) & 1) {
        underflow(f);
        if (f->empty >> p0 & 1) a = indef();
        if (f->empty >> pi & 1) b = indef();
        f->empty &= (uint8_t)~(1u << p0 | 1u << pi);
    }
    f->st[p0] = b;
    f->st[pi] = a;
}

static void fst_reg(struct x87_state *f, unsigned rm, int popit)
{
    clear_c1(f);
    if (is_empty(f, 0)) {
        underflow(f);
        put(f, rm, indef());
    } else {
        put(f, rm, get(f, 0));
    }
    if (popit) pop(f);
}

static int unary_begin(struct x87_state *f, double *v)
{
    clear_c1(f);
    if (is_empty(f, 0)) {
        underflow(f);
        put(f, 0, indef());
        return 0;
    }
    *v = get(f, 0);
    if (isnan(*v)) {
        f->st[ph(f, 0)] = load_fp(f, *v);
        return 0;
    }
    return 1;
}

static int binary_begin(struct x87_state *f, double *x, double *y)
{
    clear_c1(f);
    if (is_empty(f, 0) || is_empty(f, 1)) {
        underflow(f);
        put(f, 1, indef());
        pop(f);
        return 0;
    }
    *x = get(f, 0);
    *y = get(f, 1);
    if (isnan(*x) || isnan(*y)) {
        f->st[ph(f, 1)] = nan_result(f, *x, *y);
        pop(f);
        return 0;
    }
    return 1;
}

/*
 * The x87 reduces trig arguments with a 66-bit pi (0xC90FDAA22168C234C p-66),
 * so e.g. fsin(M_PI) is 1.2246063538223773e-16, not libm's ...467991...e-16.
 * Reduce the same way, carrying the remainder as a double-double.
 */
static unsigned reduce_pi66(double x, double *rh, double *rl)
{
    double h = x, l = 0;
    unsigned q = 0;
    for (int pass = 0; pass < 2 && fabs(h) > PI_4; pass++) {
        double k = nearbyint(h * TWO_OVER_PI);
        double p1 = k * PI66_2_HI, e1 = fma(k, PI66_2_HI, -p1);
        double p2 = k * PI66_2_LO, e2 = fma(k, PI66_2_LO, -p2);
        double t = h - p1, s = t - p2, z = s - t, err = (t - (s - z)) - (p2 + z);
        double u = s - e1, w = u - s, err2 = (s - (u - w)) - (e1 + w);
        double lo = ((l + err) + err2) - e2;
        h = u + lo;
        l = lo - (h - u);
        q += (unsigned)(int)fmod(k, 4.0);
    }
    *rh = h;
    *rl = l;
    return q & 3;
}

static double neg_cot(double h, double l)
{
    if (fabs(h) < 0x1p-20) {
        double inv = 1 / h, e = fma(-inv, h, 1);
        return -inv + (h / 3 - (e - inv * l) / h);
    }
    double ph = copysign(PI66_2_HI, h), pl = copysign(PI_2_LO, h);
    double s = h - ph, z = s - h, err = (h - (s - z)) - (ph + z);
    double lo = err + (l - pl), a = s + lo, al = lo - (a - s), t = tan(a);
    return t + al * (1 + t * t);
}

static void trig_reduced(double v, unsigned kind, double *r0, double *r1)
{
    double h, l;
    unsigned q = reduce_pi66(v, &h, &l);
    if (kind == 2) {
        if (q & 1) {
            *r0 = neg_cot(h, l);
        } else {
            double t = tan(h);
            *r0 = t + l * (1 + t * t);
        }
        return;
    }
    double s0 = sin(h), c0 = cos(h), sn = s0 + l * c0, cs = c0 - l * s0;
    double s = (q & 1) ? cs : sn, c = (q & 1) ? -sn : cs;
    if (q & 2) {
        s = -s;
        c = -c;
    }
    *r0 = kind == 1 ? c : s;
    *r1 = c;
}

static void trig(struct x87_state *f, unsigned kind)
{
    int pushes = kind >= 2;
    f->sw &= (uint16_t)~(X87_C1 | X87_C2);
    if (is_empty(f, 0) || (pushes && !is_empty(f, 7))) {
        if (is_empty(f, 0)) underflow(f);
        else overflow(f);
        put(f, 0, indef());
        if (pushes) push(f, indef());
        return;
    }
    double v = get(f, 0), r0, r1 = 1.0;
    if (isnan(v)) {
        r0 = r1 = load_fp(f, v);
    } else if (isinf(v)) {
        f->sw |= SW_IE;
        r0 = r1 = indef();
    } else if (fabs(v) >= TWO63) {
        f->sw |= X87_C2;
        return;
    } else if (fabs(v) <= PI_4) {
        switch (kind) {
        case 0: r0 = sin(v); break;
        case 1: r0 = cos(v); break;
        case 2: r0 = tan(v); break;
        default:
            r0 = sin(v);
            r1 = cos(v);
            break;
        }
    } else {
        double c;
        trig_reduced(v, kind, &r0, &c);
        if (kind == 3) r1 = c;
    }
    put(f, 0, r0);
    if (pushes) push(f, r1);
}

static void fxtract(struct x87_state *f)
{
    clear_c1(f);
    if (is_empty(f, 0) || !is_empty(f, 7)) {
        if (is_empty(f, 0)) underflow(f);
        else overflow(f);
        put(f, 0, indef());
        push(f, indef());
        return;
    }
    double v = get(f, 0), e, s;
    if (isnan(v)) {
        e = s = load_fp(f, v);
    } else if (v == 0) {
        f->sw |= SW_ZE;
        e = -INFINITY;
        s = v;
    } else if (isinf(v)) {
        e = INFINITY;
        s = v;
    } else {
        int x;
        s = frexp(v, &x) * 2;
        e = x - 1;
    }
    put(f, 0, e);
    push(f, s);
}

static void fprem(struct x87_state *f, int ieee)
{
    f->sw &= (uint16_t)~SW_CC;
    if (is_empty(f, 0) || is_empty(f, 1)) {
        underflow(f);
        put(f, 0, indef());
        return;
    }
    double a = get(f, 0), b = get(f, 1);
    if (isnan(a) || isnan(b)) {
        put(f, 0, nan_result(f, a, b));
        return;
    }
    if (isinf(a) || b == 0) {
        f->sw |= SW_IE;
        put(f, 0, indef());
        return;
    }
    if (isinf(b) || a == 0) return;
    int d = ilogb(a) - ilogb(b);
    if (d >= 64) {
        put(f, 0, fmod(a, ldexp(b, d - (32 + (d & 31)))));
        f->sw |= X87_C2;
        return;
    }
    double ab = fabs(a), bb = fabs(b), r = fmod(ab, bb), b8 = bb * 8;
    double r8 = isinf(b8) ? ab : fmod(ab, b8);
    unsigned q = (unsigned)nearbyint((r8 - r) / bb);
    if (ieee && remainder(ab, bb) != r) q++;
    put(f, 0, ieee ? remainder(a, b) : fmod(a, b));
    if (q & 1) f->sw |= X87_C1;
    if (q & 2) f->sw |= X87_C3;
    if (q & 4) f->sw |= X87_C0;
}

static void fscale(struct x87_state *f)
{
    clear_c1(f);
    if (is_empty(f, 0) || is_empty(f, 1)) {
        underflow(f);
        put(f, 0, indef());
        return;
    }
    double a = get(f, 0), b = get(f, 1), r;
    if (isnan(a) || isnan(b)) {
        r = nan_result(f, a, b);
    } else if (isinf(b)) {
        if (b > 0 ? a == 0 : isinf(a)) r = nan_result(f, a, b);
        else r = b > 0 ? copysign(INFINITY, a) : copysign(0.0, a);
    } else if (a == 0 || isinf(a)) {
        r = a;
    } else {
        double n = trunc(b);
        if (n > 100000) n = 100000;
        if (n < -100000) n = -100000;
        r = ldexp(a, (int)n);
        if (isinf(r)) f->sw |= X87_C1;
    }
    put(f, 0, r);
}

static void f2xm1(struct x87_state *f)
{
    double v, r;
    if (!unary_begin(f, &v)) return;
    if (isinf(v)) {
        r = v > 0 ? v : -1.0;
    } else if (v == 0) {
        r = v;
    } else if (fabs(v) <= 1) {
        double p = v * LN2, e = fma(v, LN2, -p) + v * LN2_LO;
        r = expm1(p);
        r += e * (r + 1);
    } else {
        r = exp2(v) - 1;
    }
    put(f, 0, r);
}

static void fyl2x(struct x87_state *f, int plus1)
{
    double x, y, r;
    if (!binary_begin(f, &x, &y)) return;
    if (plus1) {
        double t = log1p(x), p = t * LOG2E, pe = fma(t, LOG2E, -p) + t * LOG2E_LO;
        r = y == LN2 ? t : isfinite(p) && t != 0 ? fma(y, p, y * pe) : y * p;
    } else {
        if (y == 1) r = log2(x);
        else if (y == LN2) r = log(x);
        else if (y == LG2) r = log10(x);
        else r = y * log2(x);
        if (x == 0 && y != 0 && isfinite(y)) f->sw |= SW_ZE;
    }
    if (isnan(r)) r = nan_result(f, x, y);
    put(f, 1, r);
    pop(f);
}

static void fpatan(struct x87_state *f)
{
    double x, y;
    if (!binary_begin(f, &x, &y)) return;
    put(f, 1, atan2(y, x));
    pop(f);
}

static void fsqrt(struct x87_state *f)
{
    double v, r;
    if (!unary_begin(f, &v)) return;
    r = sqrt(v);
    if (isnan(r)) r = nan_result(f, v, v);
    else if ((f->cw & 0xe00) != 0x200) r = fixup(f, 8, v, v, r);
    put(f, 0, r);
}

static void frndint(struct x87_state *f)
{
    double v, r;
    if (!unary_begin(f, &v)) return;
    r = round_int(v, rc_of(f));
    if (fabs(r) > fabs(v)) f->sw |= X87_C1;
    put(f, 0, r);
}

static void fxam(struct x87_state *f)
{
    double v = get(f, 0);
    unsigned cc;
    if (is_empty(f, 0)) cc = X87_C3 | X87_C0;
    else if (isnan(v)) cc = X87_C0;
    else if (isinf(v)) cc = X87_C2 | X87_C0;
    else if (v == 0) cc = X87_C3;
    else cc = X87_C2;
    if (signbit(v)) cc |= X87_C1;
    f->sw = (uint16_t)((f->sw & ~SW_CC) | cc);
}

static const uint64_t consts[7][4] = {
    {0x3ff0000000000000, 0x3ff0000000000000, 0x3ff0000000000000, 0x3ff0000000000000},
    {0x400a934f0979a371, 0x400a934f0979a371, 0x400a934f0979a372, 0x400a934f0979a371},
    {0x3ff71547652b82fe, 0x3ff71547652b82fe, 0x3ff71547652b82ff, 0x3ff71547652b82fe},
    {0x400921fb54442d18, 0x400921fb54442d18, 0x400921fb54442d19, 0x400921fb54442d18},
    {0x3fd34413509f79ff, 0x3fd34413509f79fe, 0x3fd34413509f79ff, 0x3fd34413509f79fe},
    {0x3fe62e42fefa39ef, 0x3fe62e42fefa39ef, 0x3fe62e42fefa39f0, 0x3fe62e42fefa39ef},
    {0, 0, 0, 0},
};

static _Noreturn void ud(struct icpu *c) { interp_raise(c, EXC_UD, 0); }

static void exec_mem(struct icpu *c, const struct insn *i)
{
    struct x87_state *f = &c->fpu;
    uint32_t a = insn_ea(c, i);
    unsigned reg = i->reg;
    int small = !!(i->pfx & PFX_66);
    switch (i->op) {
    case 0xd8: arith_mem(f, reg, from_f32(mr32(a))); return;
    case 0xdc: arith_mem(f, reg, bitsd(mr64(a))); return;
    case 0xda: arith_mem(f, reg, (int32_t)mr32(a)); return;
    case 0xde: arith_mem(f, reg, (int16_t)mr16(a)); return;
    case 0xd9:
        switch (reg) {
        case 0: {
            double v = from_f32(mr32(a));
            clear_c1(f);
            push(f, load_fp(f, v));
            return;
        }
        case 2:
        case 3:
            clear_c1(f);
            if (is_empty(f, 0)) {
                underflow(f);
                mw32(a, 0xffc00000u);
            } else {
                mw32(a, to_f32(f, get(f, 0)));
            }
            if (reg == 3) pop(f);
            return;
        case 4: load_env(c, a, small); return;
        case 5: f->cw = (uint16_t)((mr16(a) & 0x1f3f) | 0x40); return;
        case 6:
            store_env(c, a, small);
            f->cw |= 0x3f;
            return;
        case 7: mw16(a, f->cw); return;
        default: ud(c);
        }
    case 0xdb:
        switch (reg) {
        case 0: {
            double v = (int32_t)mr32(a);
            clear_c1(f);
            push(f, v);
            return;
        }
        case 1: store_int(f, a, 4, 1, 1); return;
        case 2: store_int(f, a, 4, 0, 0); return;
        case 3: store_int(f, a, 4, 0, 1); return;
        case 5: {
            uint8_t bytes[10];
            uint64_t mantissa = mr64(a);
            uint16_t exponent = mr16(a + 8);
            memcpy(bytes, &mantissa, 8);
            memcpy(bytes + 8, &exponent, 2);
            double v = f80_rc(bytes, rc_of(f));
            clear_c1(f);
            push(f, v);
            return;
        }
        case 7:
            clear_c1(f);
            if (is_empty(f, 0)) {
                underflow(f);
                double_to_f80(indef(), g2h(a));
            } else {
                double_to_f80(get(f, 0), g2h(a));
            }
            pop(f);
            return;
        default: ud(c);
        }
    case 0xdd:
        switch (reg) {
        case 0: {
            double v = bitsd(mr64(a));
            clear_c1(f);
            push(f, load_fp(f, v));
            return;
        }
        case 1: store_int(f, a, 8, 1, 1); return;
        case 2:
        case 3:
            clear_c1(f);
            if (is_empty(f, 0)) {
                underflow(f);
                mw64(a, D_INDEF);
            } else {
                double v = get(f, 0);
                if (is_snan(v)) {
                    f->sw |= SW_IE;
                    v = quiet(v);
                }
                mw64(a, dbits(v));
            }
            if (reg == 3) pop(f);
            return;
        case 4: frstor(c, a, small); return;
        case 6: fnsave(c, a, small); return;
        case 7: mw16(a, status_word(f)); return;
        default: ud(c);
        }
    case 0xdf:
        switch (reg) {
        case 0: {
            double v = (int16_t)mr16(a);
            clear_c1(f);
            push(f, v);
            return;
        }
        case 1: store_int(f, a, 2, 1, 1); return;
        case 2: store_int(f, a, 2, 0, 0); return;
        case 3: store_int(f, a, 2, 0, 1); return;
        case 4: fbld(f, a); return;
        case 5: {
            int64_t whole = (int64_t)mr64(a);
            double v = from_i64(whole, rc_of(f));
            clear_c1(f);
            push(f, v);
            f->whole[ph(f, 0)] = fabs(v) >= TWO53 ? whole : 0;
            return;
        }
        case 6: fbstp(f, a); return;
        default: store_int(f, a, 8, 0, 1); return;
        }
    default: ud(c);
    }
}

static void exec_d9(struct icpu *c, unsigned reg, unsigned rm)
{
    struct x87_state *f = &c->fpu;
    double v;
    switch (reg) {
    case 0:
        clear_c1(f);
        if (is_empty(f, rm)) {
            underflow(f);
            v = indef();
        } else {
            v = get(f, rm);
        }
        push(f, v);
        return;
    case 1: fxch(f, rm); return;
    case 2:
        if (rm) ud(c);
        return;
    case 3: fst_reg(f, rm, 1); return;
    case 4:
        switch (rm) {
        case 0:
        case 1:
            clear_c1(f);
            if (is_empty(f, 0)) {
                underflow(f);
                put(f, 0, indef());
            } else {
                uint64_t u = dbits(get(f, 0));
                f->st[ph(f, 0)] = bitsd(rm ? u & ~D_SIGN : u ^ D_SIGN);
            }
            return;
        case 4:
            clear_c1(f);
            if (is_empty(f, 0)) compare_empty(f);
            else compare(f, get(f, 0), 0.0, 0);
            return;
        case 5: fxam(f); return;
        default: ud(c);
        }
    case 5:
        if (rm == 7) ud(c);
        clear_c1(f);
        push(f, bitsd(consts[rm][rc_of(f)]));
        return;
    case 6:
        switch (rm) {
        case 0: f2xm1(f); return;
        case 1: fyl2x(f, 0); return;
        case 2: trig(f, 2); return;
        case 3: fpatan(f); return;
        case 4: fxtract(f); return;
        case 5: fprem(f, 1); return;
        case 6:
            clear_c1(f);
            f->top = (f->top - 1) & 7;
            return;
        default:
            clear_c1(f);
            f->top = (f->top + 1) & 7;
            return;
        }
    default:
        switch (rm) {
        case 0: fprem(f, 0); return;
        case 1: fyl2x(f, 1); return;
        case 2: fsqrt(f); return;
        case 3: trig(f, 3); return;
        case 4: frndint(f); return;
        case 5: fscale(f); return;
        case 6: trig(f, 0); return;
        default: trig(f, 1); return;
        }
    }
}

static void exec_reg(struct icpu *c, const struct insn *i)
{
    struct x87_state *f = &c->fpu;
    unsigned reg = i->reg, rm = i->rm;
    switch (i->op) {
    case 0xd8:
        if (reg == 2 || reg == 3) fcom_reg(f, rm, 0, reg == 3);
        else arith_reg(f, reg, rm, 0, 0);
        return;
    case 0xd9: exec_d9(c, reg, rm); return;
    case 0xda:
        if (reg < 4) fcmov(c, reg, 0, rm);
        else if (reg == 5 && rm == 1) fcom_reg(f, 1, 1, 2);
        else ud(c);
        return;
    case 0xdb:
        if (reg < 4) {
            fcmov(c, reg, 1, rm);
        } else if (reg == 4) {
            if (rm == 2) f->sw &= 0x4700;
            else if (rm == 3) {
                finit(f);
                c->x87_ip = c->x87_data = 0;
            }
            else if (rm != 0 && rm != 1 && rm != 4) ud(c);
        } else if (reg == 5 || reg == 6) {
            fcomi(c, rm, reg == 5, 0);
        } else {
            ud(c);
        }
        return;
    case 0xdc:
        if (reg == 2 || reg == 3) fcom_reg(f, rm, 0, reg == 3);
        else arith_reg(f, reg, rm, rm, 0);
        return;
    case 0xdd:
        switch (reg) {
        case 0: f->empty |= (uint8_t)(1u << ph(f, rm)); return;
        case 1: fxch(f, rm); return;
        case 2: fst_reg(f, rm, 0); return;
        case 3: fst_reg(f, rm, 1); return;
        case 4: fcom_reg(f, rm, 1, 0); return;
        case 5: fcom_reg(f, rm, 1, 1); return;
        default: ud(c);
        }
    case 0xde:
        if (reg == 2) fcom_reg(f, rm, 0, 1);
        else if (reg == 3) {
            if (rm != 1) ud(c);
            fcom_reg(f, 1, 0, 2);
        } else {
            arith_reg(f, reg, rm, rm, 1);
        }
        return;
    case 0xdf:
        switch (reg) {
        case 0:
            f->empty |= (uint8_t)(1u << ph(f, rm));
            pop(f);
            return;
        case 1: fxch(f, rm); return;
        case 2:
        case 3: fst_reg(f, rm, 1); return;
        case 4:
            if (rm) ud(c);
            c->r[R_EAX] = (c->r[R_EAX] & 0xffff0000u) | status_word(f);
            return;
        case 5:
        case 6: fcomi(c, rm, reg == 5, 1); return;
        default: ud(c);
        }
    default: ud(c);
    }
}

void x87_exec(struct icpu *c, const struct insn *i)
{
    if (!x87_controls(i)) {
        c->x87_ip = i->next - i->len;
        if (i->mod != 3) c->x87_data = insn_ea(c, i);
    }
    if (i->mod != 3) exec_mem(c, i);
    else exec_reg(c, i);
}

void x87_push(struct icpu *c, double value) { push(&c->fpu, value); }

double x87_pop(struct icpu *c)
{
    struct x87_state *f = &c->fpu;
    double v = get(f, 0);
    if (is_empty(f, 0)) {
        underflow(f);
        v = indef();
    }
    pop(f);
    return v;
}

double x87_st0(const struct icpu *c)
{
    return is_empty(&c->fpu, 0) ? indef() : get(&c->fpu, 0);
}
