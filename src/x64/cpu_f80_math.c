#include "cpu_f80.h"

typedef unsigned __int128 u128;

#define U128(hi, lo) ((u128)(hi) << 64 | (lo))

enum { BIAS = 16383 };

/* m / 2^127 * 2^e, the top bit of m set; or m 0. Results are right to about 120 bits and then rounded once. */
struct wide {
    int s;
    int32_t e;
    u128 m;
};

/* atan(k / 16) */
static const struct wide atans[17] = {
    {0, 0, 0},
    {0, -5, U128(0xffaaddb967ef4e36, 0xcb2792dc0e2e0d51)},
    {0, -4, U128(0xfeadd4d5617b6e32, 0xc897989f3e888ef8)},
    {0, -3, U128(0xbdcbda5e72d81134, 0x7b0b4f881c9c7488)},
    {0, -3, U128(0xfadbafc96406eb15, 0x6dc79ef5f7a217e6)},
    {0, -2, U128(0x9b13b9b83f5e5e69, 0xc5abb498d27af328)},
    {0, -2, U128(0xb7b0ca0f26f78473, 0x8aa32122dcfe4483)},
    {0, -2, U128(0xd327761e611fe5b6, 0x427c95e9001e7136)},
    {0, -2, U128(0xed63382b0dda7b45, 0x6fe445ecbc3a8d03)},
    {0, -1, U128(0x832bf4a6d9867e2a, 0x4b6a09cb61a515c1)},
    {0, -1, U128(0x8f005d5ef7f59f9b, 0x5c835e1665c43748)},
    {0, -1, U128(0x9a2f80e671bdda20, 0x4226f8e2204ff3bd)},
    {0, -1, U128(0xa4bc7d1934f70924, 0x19a87f2a457dac9f)},
    {0, -1, U128(0xaeac4c38b4d8c080, 0x14725e2f3e52070a)},
    {0, -1, U128(0xb8053e2bc2319e73, 0xcb2da55210a4443d)},
    {0, -1, U128(0xc0ce85b8ac526640, 0x89dd62c46e92fa25)},
    {0, -1, U128(0xc90fdaa22168c234, 0xc4c6628b80dc1cd1)},
};

/* ln(k / 32), k from 22 */
static const struct wide logs[24] = {
    {1, -2, U128(0xbfd7d1dec0a8df6f, 0x37eda996244bccb0)},
    {1, -2, U128(0xa9157039c51ebe70, 0x8164c759686a2209)},
    {1, -2, U128(0x934b1089a6dc93c1, 0xdf5bb3b60554e152)},
    {1, -3, U128(0xfcc8e3659d9bcbec, 0xca0cdf301431b60f)},
    {1, -3, U128(0xd49f69e456cf1b79, 0x5f53bd2e406e66e7)},
    {1, -3, U128(0xadfa035aa1ed8fdc, 0x149767e410316d2c)},
    {1, -3, U128(0x88bc74113f23def1, 0x9c5a0fe396f40f1e)},
    {1, -4, U128(0xc99af2eaca4c4570, 0xeaf51f66692844ba)},
    {1, -4, U128(0x842cc5acf1d03445, 0x1fecdfa819b96098)},
    {1, -5, U128(0x820aec4f3a222380, 0xb9e3aea6c444ef07)},
    {0, 0, 0},
    {0, -6, U128(0xfc14d873c1980267, 0xc7e09e3de453f5d6)},
    {0, -5, U128(0xf85186008b15330b, 0xe64b8b775997898d)},
    {0, -4, U128(0xb78694572b5a5cdf, 0x24cdcf68cdb20673)},
    {0, -4, U128(0xf1383b7157972f4f, 0x543fff0ff4f0aaee)},
    {0, -3, U128(0x94aa97c0ffa91a60, 0x2ee3880fb7d34428)},
    {0, -3, U128(0xaff983853c9e9e43, 0x9f105039091dd7f3)},
    {0, -3, U128(0xca92d4e7a2b5a3b2, 0x0983a9c5c4b3b133)},
    {0, -3, U128(0xe47fbe3cd4d10d61, 0x2ec0f797fdcd1257)},
    {0, -3, U128(0xfdc8c36af1f1546a, 0xaa3361bca6965049)},
    {0, -2, U128(0x8b3ae55d5d30701c, 0xe63eab883717047e)},
    {0, -2, U128(0x974715d708e984e1, 0x6648d42840d9e6f7)},
    {0, -2, U128(0xa30c5e10e2f613e8, 0x5bd9bd99e39a20af)},
    {0, -2, U128(0xae8dedfac04e5284, 0x6c707b8ffc22b3e7)},
};

static const struct wide ln_2 = {0, -1, U128(0xb17217f7d1cf79ab, 0xc9e3b39803f2f6af)};
static const struct wide log2_e = {0, 0, U128(0xb8aa3b295c17f0bb, 0xbe87fed0691d3e89)};
static const struct wide pi = {0, 1, U128(0xc90fdaa22168c234, 0xc4c6628b80dc1cd1)};
static const struct wide half_pi = {0, 0, U128(0xc90fdaa22168c234, 0xc4c6628b80dc1cd1)};
static u128 mul_high(u128 a, u128 b, u128 *low)
{
    uint64_t a1 = (uint64_t)(a >> 64), a0 = (uint64_t)a, b1 = (uint64_t)(b >> 64), b0 = (uint64_t)b;
    u128 p00 = (u128)a0 * b0, p01 = (u128)a0 * b1, p10 = (u128)a1 * b0, p11 = (u128)a1 * b1;
    u128 mid = (p00 >> 64) + (uint64_t)p01 + (uint64_t)p10;
    *low = mid << 64 | (uint64_t)p00;
    return p11 + (p01 >> 64) + (p10 >> 64) + (mid >> 64);
}

static struct wide normal(int s, int32_t e, u128 m)
{
    if (!m) return (struct wide){0, 0, 0};
    int n = m >> 64 ? __builtin_clzll((uint64_t)(m >> 64)) : 64 + __builtin_clzll((uint64_t)m);
    return (struct wide){s, e - n, m << n};
}

static struct wide mul(struct wide a, struct wide b)
{
    if (!a.m || !b.m) return (struct wide){0, 0, 0};
    u128 low, m = mul_high(a.m, b.m, &low);
    int32_t e = a.e + b.e + 1;
    if (!(m >> 127)) {
        m = m << 1 | low >> 127;
        --e;
    }
    return (struct wide){a.s ^ b.s, e, m};
}

static struct wide add(struct wide a, struct wide b)
{
    if (!a.m) return b;
    if (!b.m) return a;
    if (a.e < b.e || (a.e == b.e && a.m < b.m)) {
        struct wide t = a;
        a = b;
        b = t;
    }
    int32_t d = a.e - b.e;
    u128 y = d > 127 ? 0 : b.m >> d;
    if (a.s != b.s) return normal(a.s, a.e, a.m - y);
    u128 m = a.m + y;
    if (m >= a.m) return (struct wide){a.s, a.e, m};
    return (struct wide){a.s, a.e + 1, m >> 1 | (u128)1 << 127};
}

static struct wide negative(struct wide a)
{
    a.s ^= 1;
    return a;
}

static struct wide divide(struct wide a, struct wide b)
{
    if (!a.m) return a;
    u128 q = 0, r = a.m;
    int32_t e = a.e - b.e;
    int over = 0;
    if (r < b.m) --e, over = r >> 127, r <<= 1;
    for (int k = 0; k < 128; ++k) {
        q <<= 1;
        if (over || r >= b.m) {
            r -= b.m;
            q |= 1;
        }
        over = r >> 127;
        r <<= 1;
    }
    return (struct wide){a.s ^ b.s, e, q};
}

static struct wide of_int(int n)
{
    return normal(n < 0, 127, (u128)(n < 0 ? -(uint64_t)n : (uint64_t)n));
}

static struct wide of_f80(struct f80 a)
{
    unsigned e = a.se & 0x7fff;
    return normal(a.se >> 15, (int32_t)(e ? e : 1) - BIAS, (u128)a.m << 64);
}

static struct f80 rounded(struct f80_env *v, struct wide a)
{
    struct f80_env full = {.rc = v->rc, .bits = 64};
    v->up = 0;
    if (!a.m) return (struct f80){0, (uint16_t)(a.s << 15)};
    struct f80 r = f80_pack(&full, a.s, a.e + BIAS, a.m | 1);
    v->up = full.up;
    v->flags |= full.flags;
    return r;
}

/* below 1, as a fraction of 2^127 */
#define ONE ((u128)1 << 127)

static u128 fixed(struct wide a)
{
    return a.e < -127 ? 0 : a.m >> -a.e;
}

static u128 times(u128 a, u128 b)
{
    u128 low, m = mul_high(a, b, &low);
    return m << 1 | low >> 127;
}

/* 2^x - 1 for 0 <= x <= 1 */
static struct wide power(struct wide x)
{
    struct wide t = mul(x, ln_2);
    u128 f = fixed(t), s = ONE;
    for (unsigned k = 32; k >= 2; --k) s = ONE + times(f, s) / k;
    return mul(t, normal(0, 0, s));
}

struct f80 f80_2xm1(struct f80_env *v, struct f80 a)
{
    enum f80_class k = f80_class(a);
    v->up = 0;
    if (k > F80_INF) return f80_nan(v, a, a);
    if (k == F80_ZERO) return a;
    if (k == F80_INF) return a.se >> 15 ? (struct f80){F80_TOP, 0x8000 | BIAS} : a;
    if (k == F80_DENORMAL) v->flags |= X_DE;
    struct wide x = of_f80(a), r;
    if (x.e > 0 || (x.e == 0 && x.m > ONE)) return a; /* undefined, and unchanged on Intel's */
    if (x.e == 0) return (struct f80){F80_TOP, x.s ? 0x8000 | (BIAS - 1) : BIAS};
    int s = x.s;
    x.s = 0;
    r = power(x);
    if (s) r = negative(divide(r, add(of_int(1), r)));
    v->flags |= X_PE;
    return rounded(v, r);
}

/* log2 of 1 + x (near 1) or of x */
static struct wide log_two(struct wide x, int plus_one)
{
    struct wide one = of_int(1), top, bottom, sum;
    int32_t n = 0;
    unsigned c = 32;
    if (plus_one && x.e < -5) {
        top = x;
        bottom = add(x, of_int(2));
    } else {
        if (plus_one) x = add(x, one);
        n = x.e;
        x.e = 0;
        if (x.m > U128(0xb504f333f9de6484ull, 0)) {
            x.e = -1;
            ++n;
        }
        c = (unsigned)((x.m >> 120) + (x.e ? 4 : 2)) >> (x.e ? 3 : 2);
        struct wide by = normal(0, 122, c);
        top = add(x, negative(by));
        bottom = add(x, by);
    }
    struct wide s = divide(top, bottom);
    u128 z = fixed(mul(s, s)), t = 0;
    for (unsigned k = 23; k >= 3; k -= 2) t = times(z, ONE / k + t);
    sum = mul(s, normal(0, 1, ONE + t));
    if (c != 32) sum = add(sum, logs[c - 22]);
    return add(mul(sum, log2_e), of_int(n));
}

struct f80 f80_yl2x(struct f80_env *v, struct f80 x, struct f80 y, int plus_one)
{
    enum f80_class kx = f80_class(x), ky = f80_class(y);
    int sx = x.se >> 15, sy = y.se >> 15, s, big;
    v->up = 0;
    if (kx > F80_INF || ky > F80_INF) return f80_nan(v, x, y);
    if (kx == F80_DENORMAL || ky == F80_DENORMAL) v->flags |= X_DE;
    struct wide wx = of_f80(x), log;
    int minus_one = plus_one && sx && kx != F80_ZERO && (wx.e > 0 || (wx.e == 0 && wx.m > ONE));
    if (plus_one ? minus_one : sx && kx != F80_ZERO) goto bad;
    if (kx == F80_INF) {
        if (ky == F80_ZERO) goto bad;
        return (struct f80){F80_TOP, (uint16_t)(sy << 15 | 0x7fff)};
    }
    big = plus_one ? kx != F80_ZERO && sx && wx.e == 0 : kx == F80_ZERO;
    if (big) {
        if (ky == F80_ZERO) goto bad;
        if (ky != F80_INF) v->flags |= X_ZE;
        return (struct f80){F80_TOP, (uint16_t)(!sy << 15 | 0x7fff)};
    }
    if (kx == F80_ZERO) {
        if (ky == F80_INF) goto bad;
        return (struct f80){0, (uint16_t)((sx ^ sy) << 15)};
    }
    if (!plus_one && x.se == BIAS && x.m == F80_TOP) {
        if (ky == F80_INF) goto bad;
        return (struct f80){0, (uint16_t)(sy << 15)};
    }
    log = log_two(wx, plus_one);
    s = log.s ^ sy;
    if (ky == F80_INF) return (struct f80){F80_TOP, (uint16_t)(s << 15 | 0x7fff)};
    if (ky == F80_ZERO) return (struct f80){0, (uint16_t)(s << 15)};
    if (!plus_one && !(x.m << 1) && kx == F80_NORMAL) {
        struct f80_env full = *v;
        full.bits = 64;
        struct f80 r = f80_mul(&full, f80_from_i64((x.se & 0x7fff) - BIAS), y);
        v->flags |= full.flags;
        v->up = full.up;
        return r;
    }
    v->flags |= X_PE;
    return rounded(v, mul(log, of_f80(y)));
bad:
    v->flags |= X_IE;
    return F80_INDEFINITE;
}

/* for 0 <= t <= 1 */
static struct wide arc(struct wide t)
{
    unsigned c = t.e < -5 ? 0 : (unsigned)(((t.m >> 64) >> (59 - t.e - 1)) + 1) >> 1;
    if (c) {
        struct wide by = normal(0, 123, c);
        t = divide(add(t, negative(by)), add(of_int(1), mul(t, by)));
    }
    u128 z = fixed(mul(t, t)), s = 0;
    for (unsigned k = 25; k >= 3; k -= 2) s = times(z, ONE / k - s);
    return add(mul(t, normal(0, 0, ONE - s)), atans[c]);
}

struct f80 f80_atan(struct f80_env *v, struct f80 y, struct f80 x)
{
    enum f80_class kx = f80_class(x), ky = f80_class(y);
    int sx = x.se >> 15, sy = y.se >> 15;
    struct wide r, a, b;
    v->up = 0;
    if (kx > F80_INF || ky > F80_INF) return f80_nan(v, x, y);
    if (kx == F80_DENORMAL || ky == F80_DENORMAL) v->flags |= X_DE;
    if (ky == F80_ZERO || (kx == F80_INF && ky != F80_INF)) {
        if (!sx) return (struct f80){0, (uint16_t)(sy << 15)};
        r = pi;
    } else if (kx == F80_ZERO || ky == F80_INF) {
        r = half_pi;
        if (kx == F80_INF) {
            r.e = -1;
            if (sx) r = add(half_pi, r);
        }
    } else {
        a = of_f80(y);
        b = of_f80(x);
        a.s = b.s = 0;
        if (a.e > b.e || (a.e == b.e && a.m > b.m)) r = add(half_pi, negative(arc(divide(b, a))));
        else r = arc(divide(a, b));
        if (sx) r = add(pi, negative(r));
    }
    r.s = sy;
    v->flags |= X_PE;
    return rounded(v, r);
}

int f80_trig(struct f80_env *v, struct f80 x, int what, struct f80 out[2])
{
    enum f80_class k = f80_class(x);
    const u128 half = U128(3, 0x243f6a8885a308d3ull); /* pi / 2 in units of 2^-65: the 66 bits of pi that the x87 has */
    struct wide r = of_f80(x), s, c;
    unsigned q = 0;
    v->up = 0;
    if (k > F80_INF || k == F80_INF) {
        if (k == F80_INF) v->flags |= X_IE;
        out[0] = out[1] = k == F80_INF ? F80_INDEFINITE : f80_nan(v, x, x);
        return 1;
    }
    if (k == F80_ZERO) {
        out[0] = what == 2 ? (struct f80){F80_TOP, BIAS} : x;
        out[1] = (struct f80){F80_TOP, BIAS};
        return 1;
    }
    if (k == F80_DENORMAL) v->flags |= X_DE;
    if (r.e >= 63) return 0;
    int sign = r.s;
    r.s = 0;
    if (r.e >= -1) {
        u128 n = (r.m >> 64) << (r.e + 2), rest = n % half;
        q = (unsigned)(n / half) & 3;
        if (rest > half - rest) {
            r = normal(1, 62, half - rest);
            q = (q + 1) & 3;
        } else {
            r = normal(0, 62, rest);
        }
    }
    u128 z = fixed(mul(r, r)), a = ONE, b = ONE;
    for (unsigned n = 32; n; n -= 2) {
        a = ONE - times(z, a) / (n * (n + 1));
        b = ONE - times(z, b) / (n * (n - 1));
    }
    s = mul(r, normal(0, 0, a));
    c = normal(0, 0, b);
    if (q & 1) {
        struct wide t = s;
        s = c;
        c = t;
        c.s ^= 1;
    }
    if (q & 2) s.s ^= 1, c.s ^= 1;
    s.s ^= sign;
    v->flags |= X_PE;
    if (what == 4) {
        out[0] = rounded(v, divide(s, c));
        out[1] = (struct f80){F80_TOP, BIAS};
    } else {
        if (what != 2) out[0] = rounded(v, s);
        if (what != 1) out[what == 3] = rounded(v, c);
    }
    return 1;
}
