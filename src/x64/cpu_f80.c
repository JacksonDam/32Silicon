#include "cpu_f80.h"

typedef unsigned __int128 u128;

enum { BIAS = 16383 };

static inline int sign_of(struct f80 a) { return a.se >> 15; }
static inline struct f80 make(int sign, unsigned e, uint64_t m) { return (struct f80){m, (uint16_t)(sign << 15 | e)}; }
static inline int is_nan(enum f80_class k) { return k == F80_QNAN || k == F80_SNAN; }

static inline u128 shift_right(u128 m, uint32_t n)
{
    if (!n) return m;
    if (n >= 128) return m != 0;
    return m >> n | (m << (128 - n) != 0);
}

/* a biased exponent for a mantissa whose top bit is set */
static inline int32_t split(struct f80 a, uint64_t *m)
{
    int32_t e = a.se & 0x7fff;
    *m = a.m;
    if (!e) {
        int n = __builtin_clzll(a.m);
        *m = a.m << n;
        e = 1 - n;
    }
    return e;
}

static inline int rounds_up(unsigned rc, int sign, u128 rest, u128 half, int odd)
{
    switch (rc) {
    case 0: return rest > half || (rest == half && odd);
    case 1: return sign && rest;
    case 2: return !sign && rest;
    default: return 0;
    }
}

struct f80 f80_pack(struct f80_env *v, int sign, int32_t e, u128 m)
{
    const u128 unit = (u128)1 << (128 - v->bits), half = unit >> 1;
    int tiny = 0, up;
    if (e <= 0) {
        u128 rest = m & (unit - 1), kept = m - rest;
        tiny = e < 0 || !(rounds_up(v->rc, sign, rest, half, (kept & unit) != 0) && !(u128)(kept + unit));
        m = shift_right(m, (uint32_t)(1 - e));
        e = 0;
    }
    u128 rest = m & (unit - 1);
    m -= rest;
    up = rounds_up(v->rc, sign, rest, half, (m & unit) != 0);
    if (up) {
        m += unit;
        if (!m) {
            m = (u128)1 << 127;
            ++e;
        }
    }
    if (!e && m >> 127) e = 1;
    if (e >= 0x7fff) {
        v->flags |= X_OE | X_PE;
        if (v->rc == 0 || v->rc == (sign ? 1 : 2)) {
            v->up = 1;
            return make(sign, 0x7fff, F80_TOP);
        }
        v->up = 0;
        return make(sign, 0x7ffe, ~0ull << (64 - v->bits));
    }
    if (rest) v->flags |= tiny ? X_UE | X_PE : X_PE;
    v->up = (uint8_t)up;
    return make(sign, (unsigned)e, (uint64_t)(m >> 64));
}

/* The x87 takes the NaN with the larger mantissa, but a quiet one before one that signals. */
struct f80 f80_nan(struct f80_env *v, struct f80 a, struct f80 b)
{
    enum f80_class ka = f80_class(a), kb = f80_class(b);
    v->up = 0;
    if (ka == F80_BAD || kb == F80_BAD) {
        v->flags |= X_IE;
        return F80_INDEFINITE;
    }
    if (ka == F80_SNAN || kb == F80_SNAN) v->flags |= X_IE;
    a.m |= 1ull << 62;
    b.m |= 1ull << 62;
    if (!is_nan(ka)) return b;
    if (!is_nan(kb)) return a;
    if (ka != kb) return ka == F80_QNAN ? a : b;
    if (a.m != b.m) return a.m > b.m ? a : b;
    return a.se < b.se ? a : b;
}

static struct f80 invalid(struct f80_env *v)
{
    v->flags |= X_IE;
    v->up = 0;
    return F80_INDEFINITE;
}

static int special(enum f80_class k) { return k >= F80_INF; }

struct f80 f80_add(struct f80_env *v, struct f80 a, struct f80 b, int subtract)
{
    enum f80_class ka = f80_class(a), kb = f80_class(b);
    v->up = 0;
    if (ka > F80_INF || kb > F80_INF) return f80_nan(v, a, b);
    if (ka == F80_DENORMAL || kb == F80_DENORMAL) v->flags |= X_DE;
    int sa = sign_of(a), sb = sign_of(b) ^ subtract;
    if (ka == F80_INF) return kb == F80_INF && sa != sb ? invalid(v) : a;
    if (kb == F80_INF) return make(sb, 0x7fff, F80_TOP);
    if (ka == F80_ZERO && kb == F80_ZERO) return make(sa == sb ? sa : v->rc == 1, 0, 0);
    uint64_t ma = 0, mb = 0;
    int32_t ea = ka == F80_ZERO ? -100000 : split(a, &ma), eb = kb == F80_ZERO ? -100000 : split(b, &mb);
    if (ea < eb || (ea == eb && ma < mb)) {
        uint64_t m = ma;
        int32_t e = ea;
        int s = sa;
        ma = mb, mb = m;
        ea = eb, eb = e;
        sa = sb, sb = s;
    }
    u128 x = (u128)ma << 64, y = shift_right((u128)mb << 64, (uint32_t)(ea - eb));
    if (sa == sb) {
        u128 sum = x + y;
        if (sum < x) {
            sum = sum >> 1 | (sum & 1) | (u128)1 << 127;
            ++ea;
        }
        return f80_pack(v, sa, ea, sum);
    }
    x -= y;
    if (!x) return make(v->rc == 1, 0, 0);
    int n = x >> 64 ? __builtin_clzll((uint64_t)(x >> 64)) : 64 + __builtin_clzll((uint64_t)x);
    return f80_pack(v, sa, ea - n, x << n);
}

struct f80 f80_mul(struct f80_env *v, struct f80 a, struct f80 b)
{
    enum f80_class ka = f80_class(a), kb = f80_class(b);
    int s = sign_of(a) ^ sign_of(b);
    v->up = 0;
    if (ka > F80_INF || kb > F80_INF) return f80_nan(v, a, b);
    if (ka == F80_INF || kb == F80_INF) {
        if (ka == F80_ZERO || kb == F80_ZERO) return invalid(v);
        if (ka == F80_DENORMAL || kb == F80_DENORMAL) v->flags |= X_DE;
        return make(s, 0x7fff, F80_TOP);
    }
    if (ka == F80_DENORMAL || kb == F80_DENORMAL) v->flags |= X_DE;
    if (ka == F80_ZERO || kb == F80_ZERO) return make(s, 0, 0);
    uint64_t ma, mb;
    int32_t e = split(a, &ma);
    e += split(b, &mb) - BIAS + 1;
    u128 p = (u128)ma * mb;
    if (!(p >> 127)) {
        p <<= 1;
        --e;
    }
    return f80_pack(v, s, e, p);
}

struct f80 f80_div(struct f80_env *v, struct f80 a, struct f80 b)
{
    enum f80_class ka = f80_class(a), kb = f80_class(b);
    int s = sign_of(a) ^ sign_of(b);
    v->up = 0;
    if (ka > F80_INF || kb > F80_INF) return f80_nan(v, a, b);
    if ((ka == F80_INF && kb == F80_INF) || (ka == F80_ZERO && kb == F80_ZERO)) return invalid(v);
    if (kb == F80_ZERO && ka != F80_INF) {
        v->flags |= X_ZE;
        return make(s, 0x7fff, F80_TOP);
    }
    if (ka == F80_DENORMAL || kb == F80_DENORMAL) v->flags |= X_DE;
    if (ka == F80_INF) return make(s, 0x7fff, F80_TOP);
    if (ka == F80_ZERO || kb == F80_INF) return make(s, 0, 0);
    uint64_t ma, mb;
    int32_t e = split(a, &ma);
    e += BIAS - split(b, &mb);
    u128 n = (u128)ma << 63;
    if (ma < mb) {
        n <<= 1;
        --e;
    }
    uint64_t hi = (uint64_t)(n / mb), r = (uint64_t)(n % mb), lo = 0;
    if (r) {
        n = (u128)r << 64;
        lo = (uint64_t)(n / mb) | (n % mb != 0);
    }
    return f80_pack(v, s, e, (u128)hi << 64 | lo);
}

struct f80 f80_sqrt(struct f80_env *v, struct f80 a)
{
    enum f80_class k = f80_class(a);
    uint64_t m;
    v->up = 0;
    if (k > F80_INF) return f80_nan(v, a, a);
    if (k == F80_ZERO) return a;
    if (sign_of(a)) return invalid(v);
    if (k == F80_INF) return a;
    if (k == F80_DENORMAL) v->flags |= X_DE;
    int32_t e = split(a, &m) - BIAS;
    u128 x = (u128)m << (e & 1 ? 64 : 63), root = 0, rest = 0;
    for (int n = 126; n >= 0; n -= 2) {
        rest = rest << 2 | (x >> n & 3);
        u128 t = root << 2 | 1;
        root <<= 1;
        if (rest >= t) {
            rest -= t;
            root |= 1;
        }
    }
    uint64_t low = !rest ? 0 : rest > root ? 0xc000000000000000ull : 0x4000000000000000ull;
    return f80_pack(v, 0, (e >> 1) + BIAS, root << 64 | low);
}

struct f80 f80_round(struct f80_env *v, struct f80 a)
{
    enum f80_class k = f80_class(a);
    v->up = 0;
    if (k > F80_INF) return f80_nan(v, a, a);
    if (k == F80_INF || k == F80_ZERO) return a;
    if (k == F80_DENORMAL) v->flags |= X_DE;
    int s = sign_of(a), e = (a.se & 0x7fff) - BIAS;
    if (e >= 63) return a;
    uint64_t unit = e < 0 ? 0 : 1ull << (63 - e), rest = e < 0 ? 0 : a.m & (unit - 1), m = a.m - rest;
    int up;
    if (e < 0) {
        /* below 1: only its place among 0, 1/2 and 1 matters */
        up = rounds_up(v->rc, s, e < -1 ? 1 : a.m, F80_TOP, 0);
        v->flags |= X_PE;
        v->up = (uint8_t)up;
        return up ? make(s, BIAS, F80_TOP) : make(s, 0, 0);
    }
    if (!rest) return a;
    up = rounds_up(v->rc, s, rest, unit >> 1, (m & unit) != 0);
    v->flags |= X_PE;
    v->up = (uint8_t)up;
    if (up) {
        m += unit;
        if (!m) {
            m = F80_TOP;
            ++e;
        }
    }
    return make(s, (unsigned)(e + BIAS), m);
}

struct f80 f80_scale(struct f80_env *v, struct f80 a, struct f80 b)
{
    enum f80_class ka = f80_class(a), kb = f80_class(b);
    v->up = 0;
    if (ka > F80_INF || kb > F80_INF) return f80_nan(v, a, b);
    if (ka == F80_DENORMAL || kb == F80_DENORMAL) v->flags |= X_DE;
    if (kb == F80_INF) {
        if (sign_of(b)) return ka == F80_INF ? invalid(v) : make(sign_of(a), 0, 0);
        return ka == F80_ZERO ? invalid(v) : make(sign_of(a), 0x7fff, F80_TOP);
    }
    if (ka == F80_INF || ka == F80_ZERO || kb == F80_ZERO) return a;
    int eb = (b.se & 0x7fff) - BIAS;
    int32_t n = eb < 0 ? 0 : eb > 16 ? 0x20000 : (int32_t)(b.m >> (63 - eb));
    uint64_t m;
    int32_t e = split(a, &m);
    struct f80_env full = *v;
    full.bits = 64;
    struct f80 r = f80_pack(&full, sign_of(a), e + (sign_of(b) ? -n : n), (u128)m << 64);
    v->flags = full.flags;
    v->up = full.up;
    return r;
}

struct f80 f80_rem(struct f80_env *v, struct f80 a, struct f80 b, int nearest, int *quotient)
{
    enum f80_class ka = f80_class(a), kb = f80_class(b);
    *quotient = 0;
    v->up = 0;
    if (ka > F80_INF || kb > F80_INF) return f80_nan(v, a, b);
    if (ka == F80_INF || kb == F80_ZERO) return invalid(v);
    if (ka == F80_DENORMAL || kb == F80_DENORMAL) v->flags |= X_DE;
    if (ka == F80_ZERO || kb == F80_INF) return a;
    uint64_t ma, mb, q = 0;
    int32_t ea = split(a, &ma), eb = split(b, &mb), d = ea - eb;
    int s = sign_of(a);
    struct f80_env exact = {.bits = 64};
    if (d < -1 || (d < 0 && !nearest)) return a;
    if (d >= 64) {
        /* takes 32 to 63 off the exponents' distance */
        int n = 32 + d % 32;
        u128 r = ma;
        for (int k = 0; k <= n; ++k) {
            if (r >= mb) r -= mb;
            if (k < n) r <<= 1;
        }
        *quotient = -1;
        if (!r) return make(s, 0, 0);
        int z = r >> 64 ? 0 : 64 + __builtin_clzll((uint64_t)r);
        return f80_pack(&exact, s, ea - n - (z - 64), r << z);
    }
    u128 r = ma;
    int32_t e = eb;
    if (d < 0) {
        /* half of b at most is left of a: a stays unless it is above that half */
        if (ma > mb) {
            u128 x = ((u128)mb << 64) - ((u128)ma << 63);
            int z = x >> 64 ? __builtin_clzll((uint64_t)(x >> 64)) : 64 + __builtin_clzll((uint64_t)x);
            *quotient = 1;
            return f80_pack(&exact, !s, eb - z, x << z);
        }
        return a;
    }
    for (int k = d; k >= 0; --k) {
        q <<= 1;
        if (r >= mb) {
            r -= mb;
            q |= 1;
        }
        if (k) r <<= 1;
    }
    if (nearest) {
        u128 twice = r << 1;
        if (twice > mb || (twice == mb && (q & 1))) {
            r = mb - r;
            s = !s;
            ++q;
        }
    }
    *quotient = (int)(q & 7);
    if (!r) return make(sign_of(a), 0, 0);
    int z = 64 + __builtin_clzll((uint64_t)r);
    return f80_pack(&exact, s, e - (z - 64), r << z);
}

enum f80_order f80_compare(struct f80_env *v, struct f80 a, struct f80 b, int quiet)
{
    enum f80_class ka = f80_class(a), kb = f80_class(b);
    if (ka > F80_INF || kb > F80_INF) {
        if (!quiet || ka >= F80_SNAN || kb >= F80_SNAN) v->flags |= X_IE;
        return F80_UNORDERED;
    }
    if (ka == F80_DENORMAL || kb == F80_DENORMAL) v->flags |= X_DE;
    if (ka == F80_ZERO && kb == F80_ZERO) return F80_EQUAL;
    int sa = sign_of(a), sb = sign_of(b);
    if (sa != sb) return sa ? F80_LESS : F80_GREATER;
    unsigned ea = a.se & 0x7fff, eb = b.se & 0x7fff;
    ea += !ea && a.m >> 63;
    eb += !eb && b.m >> 63;
    if (ea == eb && a.m == b.m) return F80_EQUAL;
    int less = ea != eb ? ea < eb : a.m < b.m;
    return less != sa ? F80_LESS : F80_GREATER;
}

struct f80 f80_from_i64(int64_t a)
{
    if (!a) return make(0, 0, 0);
    uint64_t m = a < 0 ? -(uint64_t)a : (uint64_t)a;
    int n = __builtin_clzll(m);
    return make(a < 0, (unsigned)(BIAS + 63 - n), m << n);
}

struct f80 f80_from_f64(struct f80_env *v, uint64_t a)
{
    int s = (int)(a >> 63), e = (int)(a >> 52) & 0x7ff;
    uint64_t f = a << 12;
    if (e == 0x7ff) return make(s, 0x7fff, F80_TOP | f >> 1);
    if (e) return make(s, (unsigned)(e + BIAS - 1023), F80_TOP | f >> 1);
    if (!f) return make(s, 0, 0);
    int n = __builtin_clzll(f);
    v->flags |= X_DE;
    return make(s, (unsigned)(BIAS - 1023 - n), f << n);
}

struct f80 f80_from_f32(struct f80_env *v, uint32_t a)
{
    int s = (int)(a >> 31), e = (int)(a >> 23) & 0xff;
    uint64_t f = (uint64_t)a << 41;
    if (e == 0xff) return make(s, 0x7fff, F80_TOP | f >> 1);
    if (e) return make(s, (unsigned)(e + BIAS - 127), F80_TOP | f >> 1);
    if (!f) return make(s, 0, 0);
    int n = __builtin_clzll(f);
    v->flags |= X_DE;
    return make(s, (unsigned)(BIAS - 127 - n), f << n);
}

/* to a format with that many bits of mantissa, the hidden one among them, and that exponent bias */
static uint64_t narrow(struct f80_env *v, struct f80 a, unsigned bits, int bias)
{
    enum f80_class k = f80_class(a);
    unsigned drop = 64 - bits;
    uint64_t sign = (uint64_t)sign_of(a) << (bits == 53 ? 63 : 31), top = (uint64_t)(2 * bias + 1) << (bits - 1), m;
    v->up = 0;
    if (k == F80_BAD) {
        v->flags |= X_IE;
        return top | 1ull << (bits - 2) | 1ull << (bits == 53 ? 63 : 31);
    }
    if (k == F80_SNAN) v->flags |= X_IE;
    if (is_nan(k)) return sign | top | 1ull << (bits - 2) | (a.m << 1 >> 1) >> drop;
    if (k == F80_INF) return sign | top;
    if (k == F80_ZERO) return sign;
    int32_t e = split(a, &m) - BIAS + bias;
    int s = sign_of(a), tiny = 0;
    u128 x = (u128)m << 64;
    const u128 unit = (u128)1 << (64 + drop), half = unit >> 1;
    if (e <= 0) {
        u128 rest = x & (unit - 1), kept = x - rest;
        tiny = e < 0 || !(rounds_up(v->rc, s, rest, half, (kept & unit) != 0) && !(u128)(kept + unit));
        x = shift_right(x, (uint32_t)(1 - e));
        e = 0;
    }
    u128 rest = x & (unit - 1);
    x -= rest;
    int up = rounds_up(v->rc, s, rest, half, (x & unit) != 0);
    if (up) {
        x += unit;
        if (!x) {
            x = (u128)1 << 127;
            ++e;
        }
    }
    if (!e && x >> 127) e = 1;
    if (e > 2 * bias) {
        v->flags |= X_OE | X_PE;
        v->up = v->rc == 0 || v->rc == (s ? 1 : 2);
        return v->up ? sign | top : sign | (top - 1);
    }
    if (rest) v->flags |= tiny ? X_UE | X_PE : X_PE;
    v->up = (uint8_t)up;
    return sign | (uint64_t)e << (bits - 1) | ((uint64_t)(x >> 64) << 1 >> 1) >> drop;
}

uint32_t f80_to_f32(struct f80_env *v, struct f80 a) { return (uint32_t)narrow(v, a, 24, 127); }
uint64_t f80_to_f64(struct f80_env *v, struct f80 a) { return narrow(v, a, 53, 1023); }

int64_t f80_to_int(struct f80_env *v, struct f80 a, unsigned bytes)
{
    enum f80_class k = f80_class(a);
    const uint64_t least = 1ull << (8 * bytes - 1);
    v->up = 0;
    if (k == F80_ZERO) return 0;
    if (!special(k)) {
        struct f80_env w = *v;
        struct f80 r = f80_round(&w, a);
        int e = (r.se & 0x7fff) - BIAS;
        uint64_t m = !r.m ? 0 : e > 63 ? ~0ull : r.m >> (63 - e);
        if (m < least || (m == least && sign_of(a))) {
            v->flags = w.flags & ~(k == F80_DENORMAL ? X_DE : 0);
            v->up = w.up;
            return sign_of(a) ? (int64_t)-m : (int64_t)m;
        }
    }
    v->flags |= X_IE;
    return -(int64_t)(least - 1) - 1;
}

double f80_to_double(struct f80 a)
{
    struct f80_env v = {.bits = 64};
    uint64_t r = f80_to_f64(&v, a);
    double d;
    memcpy(&d, &r, 8);
    return d;
}

struct f80 f80_from_double(double d)
{
    struct f80_env v = {.bits = 64};
    uint64_t a;
    memcpy(&a, &d, 8);
    return f80_from_f64(&v, a);
}
