#include "bridge.h"

#include <math.h>
#include <stdlib.h>
#include <strings.h>

unsigned guest_rounding(void);
void s32_set_signgam(int sign);

#define D1(name) BRIDGE(b_##name) { RD(c, name(AD(c, 0))); }
#define D2(name) BRIDGE(b_##name) { RD(c, name(AD(c, 0), AD(c, 2))); }
#define F1(name) BRIDGE(b_##name) { RD(c, (double)name(AF(c, 0))); }
#define F2(name) BRIDGE(b_##name) { RD(c, (double)name(AF(c, 0), AF(c, 1))); }

D1(sin) D1(cos) D1(tan) D1(asin) D1(acos) D1(atan) D1(sinh) D1(cosh) D1(tanh)
D1(asinh) D1(acosh) D1(atanh) D1(exp) D1(exp2) D1(expm1) D1(log) D1(log2) D1(log10)
D1(log1p) D1(logb) D1(sqrt) D1(cbrt) D1(floor) D1(ceil) D1(round) D1(trunc)
D1(fabs) D1(erf) D1(erfc) D1(tgamma)
D2(atan2) D2(pow) D2(fmod) D2(remainder) D2(hypot) D2(copysign)
D2(fdim) D2(nextafter)
F1(sinf) F1(cosf) F1(tanf) F1(asinf) F1(acosf) F1(atanf) F1(sinhf) F1(coshf) F1(tanhf)
F1(expf) F1(exp2f) F1(expm1f) F1(logf) F1(log2f) F1(log10f) F1(log1pf) F1(sqrtf)
F1(cbrtf) F1(floorf) F1(ceilf) F1(roundf) F1(truncf) F1(fabsf)
F2(atan2f) F2(powf) F2(fmodf) F2(remainderf) F2(hypotf) F2(copysignf)
F2(fdimf) F2(nextafterf)

/* the program's rounding direction: the host's own stays at nearest */
static double rounded(double x)
{
    switch (guest_rounding()) {
    case 1: return floor(x);
    case 2: return ceil(x);
    case 3: return trunc(x);
    }
    return rint(x);
}
BRIDGE(b_rint) { RD(c, rounded(AD(c, 0))); }
BRIDGE(b_rintf) { RD(c, rounded(AF(c, 0))); }
BRIDGE(b_lgamma)
{
    double r = lgamma(AD(c, 0));
    s32_set_signgam(signgam);
    RD(c, r);
}
BRIDGE(b_lgammaf)
{
    double r = lgammaf(AF(c, 0));
    s32_set_signgam(signgam);
    RD(c, r);
}

BRIDGE(b_ldexp) { RD(c, ldexp(AD(c, 0), (int)A(c, 2))); }
BRIDGE(b_ldexpf) { RD(c, (double)ldexpf(AF(c, 0), (int)A(c, 1))); }
BRIDGE(b_scalbn) { RD(c, scalbn(AD(c, 0), (int)A(c, 2))); }
BRIDGE(b_scalbnf) { RD(c, (double)scalbnf(AF(c, 0), (int)A(c, 1))); }
BRIDGE(b_frexp)
{
    int e = 0;
    double r = frexp(AD(c, 0), &e);
    gw32(A(c, 2), (uint32_t)e);
    RD(c, r);
}
BRIDGE(b_frexpf)
{
    int e = 0;
    float r = frexpf(AF(c, 0), &e);
    gw32(A(c, 1), (uint32_t)e);
    RD(c, (double)r);
}
BRIDGE(b_modf)
{
    double whole = 0;
    double r = modf(AD(c, 0), &whole);
    memcpy(g2h(A(c, 2)), &whole, 8);
    RD(c, r);
}
BRIDGE(b_modff)
{
    float whole = 0;
    float r = modff(AF(c, 0), &whole);
    memcpy(g2h(A(c, 1)), &whole, 4);
    RD(c, (double)r);
}
BRIDGE(b_fma) { RD(c, fma(AD(c, 0), AD(c, 2), AD(c, 4))); }
BRIDGE(b_fmaf) { RD(c, (double)fmaf(AF(c, 0), AF(c, 1), AF(c, 2))); }
BRIDGE(b_fmin) { double x = AD(c, 0), y = AD(c, 2); RD(c, x < y || isnan(y) ? x : y); }
BRIDGE(b_fmax) { double x = AD(c, 0), y = AD(c, 2); RD(c, x > y || isnan(y) ? x : y); }
BRIDGE(b_fminf) { float x = AF(c, 0), y = AF(c, 1); RD(c, (double)(x < y || isnan(y) ? x : y)); }
BRIDGE(b_fmaxf) { float x = AF(c, 0), y = AF(c, 1); RD(c, (double)(x > y || isnan(y) ? x : y)); }
static uint32_t to_long(double v) { return v >= 2147483647.0 ? INT32_MAX : v > -2147483648.0 ? (uint32_t)(int32_t)v : 0x80000000u; }
static uint64_t to_longlong(double v) { return v >= 0x1p63 ? INT64_MAX : v >= -0x1p63 ? (uint64_t)(int64_t)v : 1ull << 63; }
BRIDGE(b_lround) { R32(c, to_long(round(AD(c, 0)))); }
BRIDGE(b_lroundf) { R32(c, to_long(roundf(AF(c, 0)))); }
BRIDGE(b_lrint) { R32(c, to_long(rounded(AD(c, 0)))); }
BRIDGE(b_lrintf) { R32(c, to_long(rounded(AF(c, 0)))); }
BRIDGE(b_llround) { R64(c, to_longlong(round(AD(c, 0)))); }
BRIDGE(b_llrint) { R64(c, to_longlong(rounded(AD(c, 0)))); }
BRIDGE(b_llrintf) { R64(c, to_longlong(rounded(AF(c, 0)))); }
BRIDGE(b_ilogb) { R32(c, (uint32_t)ilogb(AD(c, 0))); }
BRIDGE(b_nan) { RD(c, nan(AS(c, 0) ? AS(c, 0) : "")); }
BRIDGE(b_nanf) { RD(c, (double)nanf(AS(c, 0) ? AS(c, 0) : "")); }

/* leaves, from the bits: how denormal numbers compare depends on the program's mode */
static uint64_t bits_d(const uint32_t *a) { return (uint64_t)a[1] << 32 | a[0]; }
#define EXP_F 0x7f800000u
#define EXP_D 0x7ff0000000000000u
static uint32_t l_isnand(const uint32_t *a) { return bits_d(a) << 1 > EXP_D << 1; }
static uint32_t l_isnanf(const uint32_t *a) { return a[0] << 1 > EXP_F << 1; }
static uint32_t l_isinfd(const uint32_t *a) { return bits_d(a) << 1 == EXP_D << 1; }
static uint32_t l_isinff(const uint32_t *a) { return a[0] << 1 == EXP_F << 1; }
static uint32_t l_isfinited(const uint32_t *a) { return (bits_d(a) & EXP_D) != EXP_D; }
static uint32_t l_isfinitef(const uint32_t *a) { return (a[0] & EXP_F) != EXP_F; }
static uint32_t l_signbitd(const uint32_t *a) { return a[1] >> 31; }
static uint32_t l_signbitf(const uint32_t *a) { return a[0] >> 31; }
BRIDGE(b_isnand) { R32(c, l_isnand(c->args)); }
BRIDGE(b_isnanf) { R32(c, l_isnanf(c->args)); }
BRIDGE(b_isinfd) { R32(c, l_isinfd(c->args)); }
BRIDGE(b_isinff) { R32(c, l_isinff(c->args)); }
BRIDGE(b_isfinited) { R32(c, l_isfinited(c->args)); }
BRIDGE(b_isfinitef) { R32(c, l_isfinitef(c->args)); }
BRIDGE(b_isnormald) { R32(c, isnormal(AD(c, 0)) != 0); }
BRIDGE(b_isnormalf) { R32(c, isnormal(AF(c, 0)) != 0); }
BRIDGE(b_signbitd) { R32(c, l_signbitd(c->args)); }
BRIDGE(b_signbitf) { R32(c, l_signbitf(c->args)); }
BRIDGE(b_fpclassifyd) { R32(c, (uint32_t)fpclassify(AD(c, 0))); }
BRIDGE(b_fpclassifyf) { R32(c, (uint32_t)fpclassify(AF(c, 0))); }

BRIDGE(b_drem) { RD(c, remainder(AD(c, 0), AD(c, 2))); }
BRIDGE(b_gamma) { RD(c, tgamma(AD(c, 0))); }

static uint32_t saturate_long(double r)
{
    if (isnan(r) || r < -2147483648.0) return 0x80000000u;
    if (r >= 2147483648.0) return 0x7fffffffu;
    return (uint32_t)(int32_t)r;
}

BRIDGE(b_rinttol) { R32(c, saturate_long(rounded(AD(c, 0)))); }
BRIDGE(b_roundtol) { R32(c, saturate_long(round(AD(c, 0)))); }

BRIDGE(b_significand)
{
    double x = AD(c, 0);
    int exponent = 0;
    RD(c, x == 0 || !isfinite(x) ? x : 2 * frexp(x, &exponent));
}

BRIDGE(b_matherr) { R32(c, 0); }
BRIDGE(b_inf) { RD(c, INFINITY); }
BRIDGE(b_nan_float) { RD(c, (double)__builtin_nanf("")); }

static uint32_t long_kind(struct gcall *c)
{
    uint8_t bytes[10];
    memcpy(bytes, c->args, sizeof(bytes));
    uint64_t significand;
    memcpy(&significand, bytes, 8);
    unsigned exponent = (unsigned)(bytes[9] & 0x7f) << 8 | bytes[8];
    int integer = (significand >> 63) != 0;
    uint32_t kind;
    if (exponent == 0x7fff) kind = significand == UINT64_C(0x8000000000000000) ? 2 : 1;
    else if (exponent == 0) kind = !significand ? 3 : integer ? 4 : 5;
    else kind = integer ? 4 : 1;
    return kind;
}

BRIDGE(b_fpclassifyl) { R32(c, long_kind(c)); }
BRIDGE(b_isnanl) { R32(c, long_kind(c) == 1); }
BRIDGE(b_isinfl) { R32(c, long_kind(c) == 2); }
BRIDGE(b_isfinitel) { R32(c, long_kind(c) > 2); }
BRIDGE(b_isnormall) { R32(c, long_kind(c) == 4); }
BRIDGE(b_signbitl) { R32(c, A(c, 2) >> 15 & 1); }

/* sine and cosine at once, returned as a structure or through pointers */
static void two_doubles(struct gcall *c, void (*both)(double x, double *sine, double *cosine))
{
    double pair[2];
    both(AD(c, 1), &pair[0], &pair[1]);
    memcpy(AP(c, 0), pair, sizeof(pair));
    c->eax = A(c, 0);
    c->pop = 4;
}
static void two_floats(struct gcall *c, void (*both)(float x, float *sine, float *cosine))
{
    float pair[2];
    both(AF(c, 0), &pair[0], &pair[1]);
    memcpy(&c->eax, &pair[0], 4);
    memcpy(&c->edx, &pair[1], 4);
}
static void pi_pair(double x, double *sine, double *cosine) { __sincospi(x, sine, cosine); }
static void pi_pair_f(float x, float *sine, float *cosine) { __sincospif(x, sine, cosine); }
static void plain_pair(double x, double *sine, double *cosine) { __sincos(x, sine, cosine); }
static void plain_pair_f(float x, float *sine, float *cosine) { __sincosf(x, sine, cosine); }
BRIDGE(b_sincos_stret) { two_doubles(c, plain_pair); }
BRIDGE(b_sincospi_stret) { two_doubles(c, pi_pair); }
BRIDGE(b_sincosf_stret) { two_floats(c, plain_pair_f); }
BRIDGE(b_sincospif_stret) { two_floats(c, pi_pair_f); }
BRIDGE(b_sincos) { plain_pair(AD(c, 0), AP(c, 2), AP(c, 3)); }
BRIDGE(b_sincosf) { plain_pair_f(AF(c, 0), AP(c, 1), AP(c, 2)); }
BRIDGE(b_sincospi) { pi_pair(AD(c, 0), AP(c, 2), AP(c, 3)); }
BRIDGE(b_sincospif) { pi_pair_f(AF(c, 0), AP(c, 1), AP(c, 2)); }

static uint64_t l_divdi3(const uint32_t *args)
{
    int64_t a = (int64_t)bits_d(args), b = (int64_t)bits_d(args + 2);
    return b ? (uint64_t)(a == INT64_MIN && b == -1 ? a : a / b) : 0;
}
BRIDGE(b_divdi3) { R64(c, l_divdi3(c->args)); }
static uint64_t l_moddi3(const uint32_t *args)
{
    int64_t a = (int64_t)bits_d(args), b = (int64_t)bits_d(args + 2);
    return b ? (uint64_t)(b == -1 ? 0 : a % b) : 0;
}
BRIDGE(b_moddi3) { R64(c, l_moddi3(c->args)); }
static uint64_t l_udivdi3(const uint32_t *args) { return bits_d(args + 2) ? bits_d(args) / bits_d(args + 2) : 0; }
BRIDGE(b_udivdi3) { R64(c, l_udivdi3(c->args)); }
static uint64_t l_umoddi3(const uint32_t *args) { return bits_d(args + 2) ? bits_d(args) % bits_d(args + 2) : 0; }
BRIDGE(b_umoddi3) { R64(c, l_umoddi3(c->args)); }
BRIDGE(b_udivmoddi4)
{
    uint64_t a = (uint64_t)AQ(c, 0), b = (uint64_t)AQ(c, 2);
    uint64_t q = b ? a / b : 0, r = b ? a % b : 0;
    if (A(c, 4)) gw64(A(c, 4), r);
    R64(c, q);
}
BRIDGE(b_divmoddi4)
{
    int64_t a = AQ(c, 0), b = AQ(c, 2);
    int64_t q = b ? a / b : 0, r = b ? a % b : 0;
    if (A(c, 4)) gw64(A(c, 4), (uint64_t)r);
    R64(c, (uint64_t)q);
}
BRIDGE(b_muldi3) { R64(c, (uint64_t)AQ(c, 0) * (uint64_t)AQ(c, 2)); }
BRIDGE(b_negdi2) { R64(c, 0 - (uint64_t)AQ(c, 0)); }
BRIDGE(b_ashldi3)
{
    uint32_t n = A(c, 2) & 63;
    R64(c, (uint64_t)AQ(c, 0) << n);
}
BRIDGE(b_lshrdi3)
{
    uint32_t n = A(c, 2) & 63;
    R64(c, (uint64_t)AQ(c, 0) >> n);
}
BRIDGE(b_ashrdi3)
{
    uint32_t n = A(c, 2) & 63;
    R64(c, (uint64_t)(AQ(c, 0) >> n));
}
BRIDGE(b_cmpdi2)
{
    int64_t a = AQ(c, 0), b = AQ(c, 2);
    R32(c, a < b ? 0 : a == b ? 1 : 2);
}
BRIDGE(b_ucmpdi2)
{
    uint64_t a = (uint64_t)AQ(c, 0), b = (uint64_t)AQ(c, 2);
    R32(c, a < b ? 0 : a == b ? 1 : 2);
}

static int64_t fix_double(double v)
{
    if (isnan(v)) return 0;
    if (v >= 9223372036854775807.0) return INT64_MAX;
    if (v <= -9223372036854775808.0) return INT64_MIN;
    return (int64_t)v;
}

static uint64_t fixuns_double(double v)
{
    if (isnan(v) || v <= 0) return 0;
    if (v >= 18446744073709551615.0) return UINT64_MAX;
    return (uint64_t)v;
}

BRIDGE(b_fixdfdi) { R64(c, (uint64_t)fix_double(AD(c, 0))); }
BRIDGE(b_fixunsdfdi) { R64(c, fixuns_double(AD(c, 0))); }
BRIDGE(b_fixsfdi) { R64(c, (uint64_t)fix_double(AF(c, 0))); }
BRIDGE(b_fixunssfdi) { R64(c, fixuns_double(AF(c, 0))); }
BRIDGE(b_fixunsdfsi)
{
    double v = AD(c, 0);
    R32(c, isnan(v) || v <= 0 ? 0 : v >= 4294967295.0 ? UINT32_MAX : (uint32_t)v);
}
BRIDGE(b_fixunssfsi)
{
    float v = AF(c, 0);
    R32(c, isnan(v) || v <= 0 ? 0 : v >= 4294967295.0f ? UINT32_MAX : (uint32_t)v);
}
BRIDGE(b_floatdidf) { RD(c, (double)AQ(c, 0)); }
BRIDGE(b_floatundidf) { RD(c, (double)(uint64_t)AQ(c, 0)); }
BRIDGE(b_floatdisf) { RD(c, (double)(float)AQ(c, 0)); }
BRIDGE(b_floatundisf) { RD(c, (double)(float)(uint64_t)AQ(c, 0)); }
BRIDGE(b_powidf2) { RD(c, pow(AD(c, 0), (double)(int32_t)A(c, 2))); }
BRIDGE(b_powisf2) { RD(c, (double)powf(AF(c, 0), (float)(int32_t)A(c, 1))); }
BRIDGE(b_mulodi4)
{
    int64_t a = AQ(c, 0), b = AQ(c, 2), r = 0;
    int overflow = __builtin_mul_overflow(a, b, &r);
    if (A(c, 4)) gw32(A(c, 4), (uint32_t)overflow);
    R64(c, (uint64_t)r);
}
BRIDGE(b_popcountsi2) { R32(c, (uint32_t)__builtin_popcount(A(c, 0))); }
BRIDGE(b_popcountdi2) { R32(c, (uint32_t)__builtin_popcountll((uint64_t)AQ(c, 0))); }
BRIDGE(b_clzsi2) { R32(c, A(c, 0) ? (uint32_t)__builtin_clz(A(c, 0)) : 32); }
BRIDGE(b_ctzsi2) { R32(c, A(c, 0) ? (uint32_t)__builtin_ctz(A(c, 0)) : 32); }
BRIDGE(b_ffs) { R32(c, (uint32_t)ffs((int)A(c, 0))); }

#define M(name) BFN("_" #name, b_##name)

static const struct bridge_def defs[] = {
    M(sin), M(cos), M(tan), M(asin), M(acos), M(atan), M(sinh), M(cosh), M(tanh),
    M(asinh), M(acosh), M(atanh), M(exp), M(exp2), M(expm1), M(log), M(log2), M(log10),
    M(log1p), M(logb), M(sqrt), M(cbrt), M(floor), M(ceil), M(round), M(trunc), M(rint),
    BFN("_nearbyint", b_rint), M(fabs), M(erf), M(erfc), M(tgamma), M(lgamma),
    M(atan2), M(pow), M(fmod), M(remainder), M(hypot), M(copysign), M(fmin), M(fmax),
    M(fdim), M(nextafter),
    M(sinf), M(cosf), M(tanf), M(asinf), M(acosf), M(atanf), M(sinhf), M(coshf), M(tanhf),
    M(expf), M(exp2f), M(expm1f), M(logf), M(log2f), M(log10f), M(log1pf), M(sqrtf),
    M(cbrtf), M(floorf), M(ceilf), M(roundf), M(truncf), M(rintf), BFN("_nearbyintf", b_rintf), M(lgammaf), M(llrintf), M(fabsf),
    M(atan2f), M(powf), M(fmodf), M(remainderf), M(hypotf), M(copysignf), M(fminf),
    M(fmaxf), M(fdimf), M(nextafterf),
    M(ldexp), M(ldexpf), M(scalbn), M(scalbnf), M(frexp), M(frexpf), M(modf), M(modff),
    M(fma), M(fmaf), M(lround), M(lroundf), M(lrint), M(lrintf), M(llround), M(llrint),
    M(ilogb), M(nan), M(nanf), M(ffs),
    BFN("___isnand", b_isnand),
    BFN("___isnanf", b_isnanf),
    BFN("___isinfd", b_isinfd),
    BFN("___isinff", b_isinff),
    BFN("___isfinited", b_isfinited),
    BFN("___isfinitef", b_isfinitef),
    BFN("___isnormald", b_isnormald),
    BFN("___isnormalf", b_isnormalf),
    BFN("___signbitd", b_signbitd),
    BFN("___signbitf", b_signbitf),
    BFN("___fpclassifyd", b_fpclassifyd),
    BFN("___fpclassifyf", b_fpclassifyf),
    BFN("___fpclassify", b_fpclassifyl),
    BFN("___fpclassifyl", b_fpclassifyl),
    BFN("___isnanl", b_isnanl),
    BFN("___isinfl", b_isinfl),
    BFN("___isfinitel", b_isfinitel),
    BFN("___isnormall", b_isnormall),
    BFN("___signbitl", b_signbitl),
    BFN("___sincos_stret", b_sincos_stret),
    BFN("___sincosf_stret", b_sincosf_stret),
    BFN("___sincospi_stret", b_sincospi_stret),
    BFN("___sincospif_stret", b_sincospif_stret),
    BFN("___sincos", b_sincos),
    BFN("___sincosf", b_sincosf),
    BFN("___sincospi", b_sincospi),
    BFN("___sincospif", b_sincospif),
    BFN("___inf", b_inf),
    BFN("___inff", b_inf),
    BFN("___infl", b_inf),
    BFN("___nan", b_nan_float),
    M(drem), M(gamma), M(rinttol), M(roundtol), M(significand), M(matherr),
    BFN("___divdi3", b_divdi3),
    BFN("___moddi3", b_moddi3),
    BFN("___udivdi3", b_udivdi3),
    BFN("___umoddi3", b_umoddi3),
    BFN("___udivmoddi4", b_udivmoddi4),
    BFN("___divmoddi4", b_divmoddi4),
    BFN("___muldi3", b_muldi3),
    BFN("___negdi2", b_negdi2),
    BFN("___ashldi3", b_ashldi3),
    BFN("___lshrdi3", b_lshrdi3),
    BFN("___ashrdi3", b_ashrdi3),
    BFN("___cmpdi2", b_cmpdi2),
    BFN("___ucmpdi2", b_ucmpdi2),
    BFN("___fixdfdi", b_fixdfdi),
    BFN("___fixunsdfdi", b_fixunsdfdi),
    BFN("___fixsfdi", b_fixsfdi),
    BFN("___fixunssfdi", b_fixunssfdi),
    BFN("___fixunsdfsi", b_fixunsdfsi),
    BFN("___fixunssfsi", b_fixunssfsi),
    BFN("___floatdidf", b_floatdidf),
    BFN("___floatundidf", b_floatundidf),
    BFN("___floatdisf", b_floatdisf),
    BFN("___floatundisf", b_floatundisf),
    BFN("___powidf2", b_powidf2),
    BFN("___powisf2", b_powisf2),
    BFN("___mulodi4", b_mulodi4),
    BFN("___popcountsi2", b_popcountsi2),
    BFN("___popcountdi2", b_popcountdi2),
    BFN("___clzsi2", b_clzsi2),
    BFN("___ctzsi2", b_ctzsi2),
};

const struct bridge_leaf bridge_math_leaves[] = {
    {b_isnand, l_isnand}, {b_isnanf, l_isnanf}, {b_isinfd, l_isinfd}, {b_isinff, l_isinff}, {b_isfinited, l_isfinited},
    {b_isfinitef, l_isfinitef}, {b_signbitd, l_signbitd}, {b_signbitf, l_signbitf},
};
const unsigned bridge_math_leaf_count = sizeof(bridge_math_leaves) / sizeof(bridge_math_leaves[0]);
const struct bridge_wide_leaf bridge_math_wide_leaves[] = {
    {b_divdi3, l_divdi3}, {b_moddi3, l_moddi3}, {b_udivdi3, l_udivdi3}, {b_umoddi3, l_umoddi3},
};
const unsigned bridge_math_wide_leaf_count = sizeof(bridge_math_wide_leaves) / sizeof(bridge_math_wide_leaves[0]);

void bridge_math_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
