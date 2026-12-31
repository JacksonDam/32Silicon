#pragma STDC FENV_ACCESS ON
#pragma STDC FP_CONTRACT OFF

#include <arm_acle.h>
#include <fenv.h>
#include <math.h>
#include <stdint.h>
#include <string.h>

#include "cpu.h"

#define SIGN32 0x80000000u
#define EXP32 0x7f800000u
#define QNAN32 0x00400000u
#define DNAN32 0xffc00000u
#define MIN32 0x00800000u
#define SIGN64 0x8000000000000000ull
#define EXP64 0x7ff0000000000000ull
#define QNAN64 0x0008000000000000ull
#define DNAN64 0xfff8000000000000ull
#define MIN64 0x0010000000000000ull
#define INDEF32 0x80000000u

#define MX_DAZ 0x0040u
#define MX_FTZ 0x8000u
#define MX_MASK 0xffffu

#define MM(c, n) (E(c)->st[(n) & 7].m)

enum { P_NONE, P_66, P_F2, P_F3 };
enum { OP_ADD, OP_SUB, OP_MUL, OP_DIV, OP_MIN, OP_MAX, OP_SQRT, OP_RSQRT, OP_RCP };

static inline float u2f(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static inline uint32_t f2u(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static inline double u2d(uint64_t u) { double d; memcpy(&d, &u, 8); return d; }
static inline uint64_t d2u(double d) { uint64_t u; memcpy(&u, &d, 8); return u; }
static inline int nan32(uint32_t u) { return (u & ~SIGN32) > EXP32; }
static inline int nan64(uint64_t u) { return (u & ~SIGN64) > EXP64; }

static inline uint32_t daz32(uint32_t a, uint32_t mx)
{
    return ((mx & MX_DAZ) && !(a & EXP32)) ? a & SIGN32 : a;
}

static inline uint64_t daz64(uint64_t a, uint32_t mx)
{
    return ((mx & MX_DAZ) && !(a & EXP64)) ? a & SIGN64 : a;
}

static const int host_rc[4] = { FE_TONEAREST, FE_DOWNWARD, FE_UPWARD, FE_TOWARDZERO };

static inline unsigned rc_enter(uint32_t mx)
{
    unsigned rc = (mx >> 13) & 3;
    if (rc) fesetround(host_rc[rc]);
    return rc;
}

static inline void rc_leave(unsigned rc)
{
    if (rc) fesetround(FE_TONEAREST);
}

/* x86 detects tininess after rounding: a result that rounds to the smallest
   normal can still be tiny if the unbounded-exponent rounding falls below it. */
static uint32_t ftz32(uint32_t u, int op, float x, float y)
{
    uint32_t m = u & ~SIGN32;
    if (m > MIN32) return u;
    if (m == MIN32) {
        if (op != OP_MUL && op != OP_DIV) return u;
        double p = op == OP_MUL ? (double)x * (double)y : (double)x / (double)y;
        if (fabsf((float)(p * 0x1p64)) >= 0x1p-62f) return u;
    }
    return u & SIGN32;
}

static uint64_t ftz64(uint64_t u, int op, double x, double y)
{
    uint64_t m = u & ~SIGN64;
    if (m > MIN64) return u;
    if (m == MIN64) {
        if (op != OP_MUL && op != OP_DIV) return u;
        double s = x * 0x1p64;
        double p = op == OP_MUL ? s * y : s / y;
        if (fabs(p) >= 0x1p-958) return u;
    }
    return u & SIGN64;
}

static uint32_t f32_bin(int op, uint32_t a, uint32_t b, uint32_t mx)
{
    if (nan32(a)) return a | QNAN32;
    if (nan32(b)) return b | QNAN32;
    a = daz32(a, mx);
    b = daz32(b, mx);
    float x = u2f(a), y = u2f(b), r;
    switch (op) {
    case OP_ADD: r = x + y; break;
    case OP_SUB: r = x - y; break;
    case OP_MUL: r = x * y; break;
    default: r = x / y; break;
    }
    uint32_t u = f2u(r);
    if (nan32(u)) return DNAN32;
    return (mx & MX_FTZ) ? ftz32(u, op, x, y) : u;
}

static uint64_t f64_bin(int op, uint64_t a, uint64_t b, uint32_t mx)
{
    if (nan64(a)) return a | QNAN64;
    if (nan64(b)) return b | QNAN64;
    a = daz64(a, mx);
    b = daz64(b, mx);
    double x = u2d(a), y = u2d(b), r;
    switch (op) {
    case OP_ADD: r = x + y; break;
    case OP_SUB: r = x - y; break;
    case OP_MUL: r = x * y; break;
    default: r = x / y; break;
    }
    uint64_t u = d2u(r);
    if (nan64(u)) return DNAN64;
    return (mx & MX_FTZ) ? ftz64(u, op, x, y) : u;
}

static uint32_t f32_sqrt(uint32_t a, uint32_t mx)
{
    if (nan32(a)) return a | QNAN32;
    a = daz32(a, mx);
    if ((a & SIGN32) && (a & ~SIGN32)) return DNAN32;
    return f2u(sqrtf(u2f(a)));
}

static uint64_t f64_sqrt(uint64_t a, uint32_t mx)
{
    if (nan64(a)) return a | QNAN64;
    a = daz64(a, mx);
    if ((a & SIGN64) && (a & ~SIGN64)) return DNAN64;
    return d2u(sqrt(u2d(a)));
}

/* RCPPS/RSQRTPS approximation, bit-exact with Intel/Rosetta (rcp(1.0) is
   0x3f7ff000): the 12-bit rounded value at the midpoint of the input's top 11
   (rcp) or 10 + exponent parity (rsqrt) mantissa bits; denormal inputs count
   as zero and tiny results flush. */
uint16_t x64_rcp_table[2048], x64_rsqrt_table[2048];

/* The 12-bit approximations depend only on 11 bits of the input, so they are tabulated once. */
__attribute__((constructor)) static void approx_tables(void)
{
    for (uint32_t k = 0; k < 2048; k++) {
        uint32_t den = 4097 + 2 * k;
        x64_rcp_table[k] = (uint16_t)(((1u << 26) + den) / (2 * den) - 4096);
        int odd = (int)(k >> 10);
        double m = (1.0 + ((double)(k & 0x3ff) + 0.5) / 1024.0) * (odd ? 2.0 : 1.0);
        x64_rsqrt_table[k] = (uint16_t)((uint32_t)floor(8192.0 / sqrt(m) + 0.5) - 4096);
    }
}

static uint32_t f32_rcp(uint32_t a)
{
    uint32_t s = a & SIGN32, e = (a >> 23) & 0xff;
    if (nan32(a)) return a | QNAN32;
    if (e == 0) return s | EXP32;
    if (e >= 253) return s;
    return s | ((253 - e) << 23) | ((uint32_t)x64_rcp_table[(a >> 12) & 0x7ff] << 11);
}

static uint32_t f32_rsqrt(uint32_t a)
{
    uint32_t e = (a >> 23) & 0xff;
    if (nan32(a)) return a | QNAN32;
    if (e == 0) return (a & SIGN32) | EXP32;
    if (a & SIGN32) return DNAN32;
    if (e == 0xff) return 0;
    int odd = !(e & 1);
    int ex = 126 - ((int)e - 127 - odd) / 2;
    return ((uint32_t)ex << 23) | ((uint32_t)x64_rsqrt_table[(uint32_t)odd << 10 | ((a >> 13) & 0x3ff)] << 11);
}

static uint32_t f32_op(int op, uint32_t a, uint32_t b, uint32_t mx)
{
    switch (op) {
    case OP_MIN: a = daz32(a, mx); b = daz32(b, mx); return u2f(a) < u2f(b) ? a : b;
    case OP_MAX: a = daz32(a, mx); b = daz32(b, mx); return u2f(a) > u2f(b) ? a : b;
    case OP_SQRT: return f32_sqrt(b, mx);
    case OP_RSQRT: return f32_rsqrt(b);
    case OP_RCP: return f32_rcp(b);
    default: return f32_bin(op, a, b, mx);
    }
}

static uint64_t f64_op(int op, uint64_t a, uint64_t b, uint32_t mx)
{
    switch (op) {
    case OP_MIN: a = daz64(a, mx); b = daz64(b, mx); return u2d(a) < u2d(b) ? a : b;
    case OP_MAX: a = daz64(a, mx); b = daz64(b, mx); return u2d(a) > u2d(b) ? a : b;
    case OP_SQRT: return f64_sqrt(b, mx);
    default: return f64_bin(op, a, b, mx);
    }
}

static uint32_t to_i32(double x, int trunc_)
{
    double r = trunc_ ? trunc(x) : nearbyint(x);
    return (r >= -0x1p31 && r < 0x1p31) ? (uint32_t)(int32_t)r : INDEF32;
}

static uint64_t to_i64(double x, int trunc_)
{
    double r = trunc_ ? trunc(x) : nearbyint(x);
    return r >= -0x1p63 && r < 0x1p63 ? (uint64_t)(int64_t)r : SIGN64;
}

static uint32_t cvt_f32_i32(uint32_t a, uint32_t mx, int t) { return to_i32(u2f(daz32(a, mx)), t); }
static uint32_t cvt_f64_i32(uint64_t a, uint32_t mx, int t) { return to_i32(u2d(daz64(a, mx)), t); }
static uint64_t cvt_f32_i64(uint32_t a, uint32_t mx, int t) { return to_i64(u2f(daz32(a, mx)), t); }
static uint64_t cvt_f64_i64(uint64_t a, uint32_t mx, int t) { return to_i64(u2d(daz64(a, mx)), t); }
static uint32_t cvt_i32_f32(uint32_t v) { return f2u((float)(int32_t)v); }
static uint64_t cvt_i32_f64(uint32_t v) { return d2u((double)(int32_t)v); }

static uint64_t cvt_f32_f64(uint32_t a, uint32_t mx)
{
    if (nan32(a))
        return ((uint64_t)(a & SIGN32) << 32) | EXP64 | QNAN64 | ((uint64_t)(a & 0x007fffffu) << 29);
    return d2u((double)u2f(daz32(a, mx)));
}

static uint32_t cvt_f64_f32(uint64_t a, uint32_t mx)
{
    if (nan64(a))
        return ((uint32_t)(a >> 32) & SIGN32) | EXP32 | QNAN32 | ((uint32_t)(a >> 29) & 0x003fffffu);
    double x = u2d(daz64(a, mx));
    uint32_t u = f2u((float)x);
    if (mx & MX_FTZ) {
        uint32_t m = u & ~SIGN32;
        if (m < MIN32 || (m == MIN32 && fabsf((float)(x * 0x1p64)) < 0x1p-62f)) u &= SIGN32;
    }
    return u;
}

static int fcmp(unsigned pred, double x, double y)
{
    switch (pred & 7) {
    case 0: return x == y;
    case 1: return x < y;
    case 2: return x <= y;
    case 3: return isnan(x) || isnan(y);
    case 4: return !(x == y);
    case 5: return !(x < y);
    case 6: return !(x <= y);
    default: return !isnan(x) && !isnan(y);
    }
}

static void comis(struct x64_cpu *c, double x, double y)
{
    uint32_t f;
    if (isnan(x) || isnan(y)) f = F_ZF | F_PF | F_CF;
    else if (x < y) f = F_CF;
    else if (x == y) f = F_ZF;
    else f = 0;
    set_arith(c, f);
}

static void load(struct x64_cpu *c, const struct xinsn *i, xvec *v)
{
    if (i->mod == 3) *v = (*XMM(c, i->rm));
    else ld128(x64_ea(c, i), v);
}

static void store(struct x64_cpu *c, const struct xinsn *i, const xvec *v)
{
    if (i->mod == 3) (*XMM(c, i->rm)) = *v;
    else st128(x64_ea(c, i), v);
}

static uint64_t ld64x(struct x64_cpu *c, const struct xinsn *i)
{
    return i->mod == 3 ? XMM(c, i->rm)->q[0] : ld64(x64_ea(c, i));
}

static uint32_t ld32x(struct x64_cpu *c, const struct xinsn *i)
{
    return i->mod == 3 ? XMM(c, i->rm)->d[0] : ld32(x64_ea(c, i));
}

static uint64_t ld64m(struct x64_cpu *c, const struct xinsn *i)
{
    return i->mod == 3 ? MM(c, i->rm) : ld64(x64_ea(c, i));
}

static uint32_t ld32r(struct x64_cpu *c, const struct xinsn *i)
{
    return i->mod == 3 ? (uint32_t)c->r[i->rm] : ld32(x64_ea(c, i));
}

static uint64_t ld64r(struct x64_cpu *c, const struct xinsn *i)
{
    return i->mod == 3 ? c->r[i->rm] : ld64(x64_ea(c, i));
}

static inline void mmx_enter(struct x64_cpu *c)
{
    E(c)->top = 0;
    E(c)->empty = 0;
}

static inline void mm_set(struct x64_cpu *c, unsigned k, uint64_t v)
{
    MM(c, k) = v;
    E(c)->st[k & 7].se = 0xffff;
}

typedef void vop_fn(xvec *d, const xvec *s, int n);

#define FOR_B for (int k = 0; k < n; k++)
#define FOR_W for (int k = 0; k < n / 2; k++)
#define FOR_D for (int k = 0; k < n / 4; k++)
#define FOR_Q for (int k = 0; k < n / 8; k++)

static inline uint8_t sat_ub(int v) { return v < 0 ? 0 : v > 255 ? 255 : (uint8_t)v; }
static inline int8_t sat_sb(int v) { return v < -128 ? -128 : v > 127 ? 127 : (int8_t)v; }
static inline uint16_t sat_uw(int v) { return v < 0 ? 0 : v > 65535 ? 65535 : (uint16_t)v; }
static inline int16_t sat_sw(int v) { return v < -32768 ? -32768 : v > 32767 ? 32767 : (int16_t)v; }

static void v_paddb(xvec *d, const xvec *s, int n) { FOR_B d->b[k] = (uint8_t)(d->b[k] + s->b[k]); }
static void v_paddw(xvec *d, const xvec *s, int n) { FOR_W d->w[k] = (uint16_t)(d->w[k] + s->w[k]); }
static void v_paddd(xvec *d, const xvec *s, int n) { FOR_D d->d[k] += s->d[k]; }
static void v_paddq(xvec *d, const xvec *s, int n) { FOR_Q d->q[k] += s->q[k]; }
static void v_psubb(xvec *d, const xvec *s, int n) { FOR_B d->b[k] = (uint8_t)(d->b[k] - s->b[k]); }
static void v_psubw(xvec *d, const xvec *s, int n) { FOR_W d->w[k] = (uint16_t)(d->w[k] - s->w[k]); }
static void v_psubd(xvec *d, const xvec *s, int n) { FOR_D d->d[k] -= s->d[k]; }
static void v_psubq(xvec *d, const xvec *s, int n) { FOR_Q d->q[k] -= s->q[k]; }
static void v_paddsb(xvec *d, const xvec *s, int n) { FOR_B d->sb[k] = sat_sb(d->sb[k] + s->sb[k]); }
static void v_paddsw(xvec *d, const xvec *s, int n) { FOR_W d->sw[k] = sat_sw(d->sw[k] + s->sw[k]); }
static void v_psubsb(xvec *d, const xvec *s, int n) { FOR_B d->sb[k] = sat_sb(d->sb[k] - s->sb[k]); }
static void v_psubsw(xvec *d, const xvec *s, int n) { FOR_W d->sw[k] = sat_sw(d->sw[k] - s->sw[k]); }
static void v_paddusb(xvec *d, const xvec *s, int n) { FOR_B d->b[k] = sat_ub(d->b[k] + s->b[k]); }
static void v_paddusw(xvec *d, const xvec *s, int n) { FOR_W d->w[k] = sat_uw(d->w[k] + s->w[k]); }
static void v_psubusb(xvec *d, const xvec *s, int n) { FOR_B d->b[k] = sat_ub(d->b[k] - s->b[k]); }
static void v_psubusw(xvec *d, const xvec *s, int n) { FOR_W d->w[k] = sat_uw(d->w[k] - s->w[k]); }

static void v_pmullw(xvec *d, const xvec *s, int n) { FOR_W d->w[k] = (uint16_t)(d->sw[k] * s->sw[k]); }
static void v_pmulhw(xvec *d, const xvec *s, int n) { FOR_W d->w[k] = (uint16_t)((d->sw[k] * s->sw[k]) >> 16); }
static void v_pmulhuw(xvec *d, const xvec *s, int n) { FOR_W d->w[k] = (uint16_t)(((uint32_t)d->w[k] * s->w[k]) >> 16); }
static void v_pmuludq(xvec *d, const xvec *s, int n) { FOR_Q d->q[k] = (uint64_t)d->d[2 * k] * s->d[2 * k]; }

static void v_pmaddwd(xvec *d, const xvec *s, int n)
{
    FOR_D d->d[k] = (uint32_t)((int64_t)d->sw[2 * k] * s->sw[2 * k] + (int64_t)d->sw[2 * k + 1] * s->sw[2 * k + 1]);
}

static void v_psadbw(xvec *d, const xvec *s, int n)
{
    FOR_Q {
        unsigned sum = 0;
        for (int j = 0; j < 8; j++) {
            int t = d->b[8 * k + j] - s->b[8 * k + j];
            sum += (unsigned)(t < 0 ? -t : t);
        }
        d->q[k] = sum;
    }
}

static void v_pavgb(xvec *d, const xvec *s, int n) { FOR_B d->b[k] = (uint8_t)((d->b[k] + s->b[k] + 1) >> 1); }
static void v_pavgw(xvec *d, const xvec *s, int n) { FOR_W d->w[k] = (uint16_t)((d->w[k] + s->w[k] + 1) >> 1); }
static void v_pminub(xvec *d, const xvec *s, int n) { FOR_B if (s->b[k] < d->b[k]) d->b[k] = s->b[k]; }
static void v_pmaxub(xvec *d, const xvec *s, int n) { FOR_B if (s->b[k] > d->b[k]) d->b[k] = s->b[k]; }
static void v_pminsw(xvec *d, const xvec *s, int n) { FOR_W if (s->sw[k] < d->sw[k]) d->sw[k] = s->sw[k]; }
static void v_pmaxsw(xvec *d, const xvec *s, int n) { FOR_W if (s->sw[k] > d->sw[k]) d->sw[k] = s->sw[k]; }

static void v_pand(xvec *d, const xvec *s, int n) { FOR_Q d->q[k] &= s->q[k]; }
static void v_pandn(xvec *d, const xvec *s, int n) { FOR_Q d->q[k] = ~d->q[k] & s->q[k]; }
static void v_por(xvec *d, const xvec *s, int n) { FOR_Q d->q[k] |= s->q[k]; }
static void v_pxor(xvec *d, const xvec *s, int n) { FOR_Q d->q[k] ^= s->q[k]; }

static void v_pcmpeqb(xvec *d, const xvec *s, int n) { FOR_B d->b[k] = d->b[k] == s->b[k] ? 0xff : 0; }
static void v_pcmpeqw(xvec *d, const xvec *s, int n) { FOR_W d->w[k] = d->w[k] == s->w[k] ? 0xffff : 0; }
static void v_pcmpeqd(xvec *d, const xvec *s, int n) { FOR_D d->d[k] = d->d[k] == s->d[k] ? ~0u : 0; }
static void v_pcmpgtb(xvec *d, const xvec *s, int n) { FOR_B d->b[k] = d->sb[k] > s->sb[k] ? 0xff : 0; }
static void v_pcmpgtw(xvec *d, const xvec *s, int n) { FOR_W d->w[k] = d->sw[k] > s->sw[k] ? 0xffff : 0; }
static void v_pcmpgtd(xvec *d, const xvec *s, int n) { FOR_D d->d[k] = d->sd[k] > s->sd[k] ? ~0u : 0; }

static void v_punpcklbw(xvec *d, const xvec *s, int n)
{
    xvec r;
    for (int k = 0; k < n / 2; k++) { r.b[2 * k] = d->b[k]; r.b[2 * k + 1] = s->b[k]; }
    memcpy(d, &r, (size_t)n);
}

static void v_punpckhbw(xvec *d, const xvec *s, int n)
{
    xvec r;
    for (int k = 0; k < n / 2; k++) { r.b[2 * k] = d->b[n / 2 + k]; r.b[2 * k + 1] = s->b[n / 2 + k]; }
    memcpy(d, &r, (size_t)n);
}

static void v_punpcklwd(xvec *d, const xvec *s, int n)
{
    xvec r;
    for (int k = 0; k < n / 4; k++) { r.w[2 * k] = d->w[k]; r.w[2 * k + 1] = s->w[k]; }
    memcpy(d, &r, (size_t)n);
}

static void v_punpckhwd(xvec *d, const xvec *s, int n)
{
    xvec r;
    for (int k = 0; k < n / 4; k++) { r.w[2 * k] = d->w[n / 4 + k]; r.w[2 * k + 1] = s->w[n / 4 + k]; }
    memcpy(d, &r, (size_t)n);
}

static void v_punpckldq(xvec *d, const xvec *s, int n)
{
    xvec r;
    for (int k = 0; k < n / 8; k++) { r.d[2 * k] = d->d[k]; r.d[2 * k + 1] = s->d[k]; }
    memcpy(d, &r, (size_t)n);
}

static void v_punpckhdq(xvec *d, const xvec *s, int n)
{
    xvec r;
    for (int k = 0; k < n / 8; k++) { r.d[2 * k] = d->d[n / 8 + k]; r.d[2 * k + 1] = s->d[n / 8 + k]; }
    memcpy(d, &r, (size_t)n);
}

static void v_punpcklqdq(xvec *d, const xvec *s, int n) { (void)n; d->q[1] = s->q[0]; }
static void v_punpckhqdq(xvec *d, const xvec *s, int n) { (void)n; d->q[0] = d->q[1]; d->q[1] = s->q[1]; }

static void v_packsswb(xvec *d, const xvec *s, int n)
{
    xvec r;
    int h = n / 2;
    for (int k = 0; k < h; k++) { r.sb[k] = sat_sb(d->sw[k]); r.sb[h + k] = sat_sb(s->sw[k]); }
    memcpy(d, &r, (size_t)n);
}

static void v_packuswb(xvec *d, const xvec *s, int n)
{
    xvec r;
    int h = n / 2;
    for (int k = 0; k < h; k++) { r.b[k] = sat_ub(d->sw[k]); r.b[h + k] = sat_ub(s->sw[k]); }
    memcpy(d, &r, (size_t)n);
}

static void v_packssdw(xvec *d, const xvec *s, int n)
{
    xvec r;
    int h = n / 4;
    for (int k = 0; k < h; k++) { r.sw[k] = sat_sw(d->sd[k]); r.sw[h + k] = sat_sw(s->sd[k]); }
    memcpy(d, &r, (size_t)n);
}

static void sh_w(xvec *d, uint64_t c, int n, int kind)
{
    FOR_W {
        if (kind == 0) d->w[k] = c > 15 ? 0 : (uint16_t)(d->w[k] >> c);
        else if (kind == 1) d->sw[k] = (int16_t)(d->sw[k] >> (c > 15 ? 15 : c));
        else d->w[k] = c > 15 ? 0 : (uint16_t)(d->w[k] << c);
    }
}

static void sh_d(xvec *d, uint64_t c, int n, int kind)
{
    FOR_D {
        if (kind == 0) d->d[k] = c > 31 ? 0 : d->d[k] >> c;
        else if (kind == 1) d->sd[k] = d->sd[k] >> (c > 31 ? 31 : c);
        else d->d[k] = c > 31 ? 0 : d->d[k] << c;
    }
}

static void sh_q(xvec *d, uint64_t c, int n, int left)
{
    FOR_Q d->q[k] = c > 63 ? 0 : left ? d->q[k] << c : d->q[k] >> c;
}

static void sh_dq(xvec *d, unsigned c, int left)
{
    xvec r;
    memset(&r, 0, sizeof r);
    if (c < 16) {
        if (left) memcpy(r.b + c, d->b, 16 - c);
        else memcpy(r.b, d->b + c, 16 - c);
    }
    *d = r;
}

static void v_psrlw(xvec *d, const xvec *s, int n) { sh_w(d, s->q[0], n, 0); }
static void v_psraw(xvec *d, const xvec *s, int n) { sh_w(d, s->q[0], n, 1); }
static void v_psllw(xvec *d, const xvec *s, int n) { sh_w(d, s->q[0], n, 2); }
static void v_psrld(xvec *d, const xvec *s, int n) { sh_d(d, s->q[0], n, 0); }
static void v_psrad(xvec *d, const xvec *s, int n) { sh_d(d, s->q[0], n, 1); }
static void v_pslld(xvec *d, const xvec *s, int n) { sh_d(d, s->q[0], n, 2); }
static void v_psrlq(xvec *d, const xvec *s, int n) { sh_q(d, s->q[0], n, 0); }
static void v_psllq(xvec *d, const xvec *s, int n) { sh_q(d, s->q[0], n, 1); }

static void v_pshufb(xvec *d, const xvec *s, int n)
{
    xvec r;
    FOR_B r.b[k] = (s->b[k] & 0x80) ? 0 : d->b[s->b[k] & (n - 1)];
    memcpy(d, &r, (size_t)n);
}

static void hw(xvec *d, const xvec *s, int n, int sub, int sat)
{
    xvec r;
    int h = n / 4;
    for (int k = 0; k < 2 * h; k++) {
        const xvec *v = k < h ? d : s;
        int j = k < h ? k : k - h;
        int a = v->sw[2 * j], b = v->sw[2 * j + 1];
        int x = sub ? a - b : a + b;
        r.sw[k] = sat ? sat_sw(x) : (int16_t)(uint16_t)x;
    }
    memcpy(d, &r, (size_t)n);
}

static void hd(xvec *d, const xvec *s, int n, int sub)
{
    xvec r;
    int h = n / 8;
    for (int k = 0; k < 2 * h; k++) {
        const xvec *v = k < h ? d : s;
        int j = k < h ? k : k - h;
        r.d[k] = sub ? v->d[2 * j] - v->d[2 * j + 1] : v->d[2 * j] + v->d[2 * j + 1];
    }
    memcpy(d, &r, (size_t)n);
}

static void v_phaddw(xvec *d, const xvec *s, int n) { hw(d, s, n, 0, 0); }
static void v_phaddsw(xvec *d, const xvec *s, int n) { hw(d, s, n, 0, 1); }
static void v_phsubw(xvec *d, const xvec *s, int n) { hw(d, s, n, 1, 0); }
static void v_phsubsw(xvec *d, const xvec *s, int n) { hw(d, s, n, 1, 1); }
static void v_phaddd(xvec *d, const xvec *s, int n) { hd(d, s, n, 0); }
static void v_phsubd(xvec *d, const xvec *s, int n) { hd(d, s, n, 1); }

static void v_pmaddubsw(xvec *d, const xvec *s, int n)
{
    FOR_W d->sw[k] = sat_sw(d->b[2 * k] * s->sb[2 * k] + d->b[2 * k + 1] * s->sb[2 * k + 1]);
}

static void v_pmulhrsw(xvec *d, const xvec *s, int n)
{
    FOR_W d->w[k] = (uint16_t)((((d->sw[k] * s->sw[k]) >> 14) + 1) >> 1);
}

static void v_psignb(xvec *d, const xvec *s, int n)
{
    FOR_B d->b[k] = s->sb[k] < 0 ? (uint8_t)(0 - d->b[k]) : s->b[k] ? d->b[k] : 0;
}

static void v_psignw(xvec *d, const xvec *s, int n)
{
    FOR_W d->w[k] = s->sw[k] < 0 ? (uint16_t)(0 - d->w[k]) : s->w[k] ? d->w[k] : 0;
}

static void v_psignd(xvec *d, const xvec *s, int n)
{
    FOR_D d->d[k] = s->sd[k] < 0 ? 0 - d->d[k] : s->d[k] ? d->d[k] : 0;
}

static void v_pabsb(xvec *d, const xvec *s, int n) { FOR_B d->b[k] = s->sb[k] < 0 ? (uint8_t)(0 - s->b[k]) : s->b[k]; }
static void v_pabsw(xvec *d, const xvec *s, int n) { FOR_W d->w[k] = s->sw[k] < 0 ? (uint16_t)(0 - s->w[k]) : s->w[k]; }
static void v_pabsd(xvec *d, const xvec *s, int n) { FOR_D d->d[k] = s->sd[k] < 0 ? 0 - s->d[k] : s->d[k]; }

static vop_fn *const int_ops[256] = {
    [0x60] = v_punpcklbw, [0x61] = v_punpcklwd, [0x62] = v_punpckldq, [0x63] = v_packsswb,
    [0x64] = v_pcmpgtb, [0x65] = v_pcmpgtw, [0x66] = v_pcmpgtd, [0x67] = v_packuswb,
    [0x68] = v_punpckhbw, [0x69] = v_punpckhwd, [0x6a] = v_punpckhdq, [0x6b] = v_packssdw,
    [0x6c] = v_punpcklqdq, [0x6d] = v_punpckhqdq,
    [0x74] = v_pcmpeqb, [0x75] = v_pcmpeqw, [0x76] = v_pcmpeqd,
    [0xd1] = v_psrlw, [0xd2] = v_psrld, [0xd3] = v_psrlq, [0xd4] = v_paddq, [0xd5] = v_pmullw,
    [0xd8] = v_psubusb, [0xd9] = v_psubusw, [0xda] = v_pminub, [0xdb] = v_pand,
    [0xdc] = v_paddusb, [0xdd] = v_paddusw, [0xde] = v_pmaxub, [0xdf] = v_pandn,
    [0xe0] = v_pavgb, [0xe1] = v_psraw, [0xe2] = v_psrad, [0xe3] = v_pavgw,
    [0xe4] = v_pmulhuw, [0xe5] = v_pmulhw,
    [0xe8] = v_psubsb, [0xe9] = v_psubsw, [0xea] = v_pminsw, [0xeb] = v_por,
    [0xec] = v_paddsb, [0xed] = v_paddsw, [0xee] = v_pmaxsw, [0xef] = v_pxor,
    [0xf1] = v_psllw, [0xf2] = v_pslld, [0xf3] = v_psllq, [0xf4] = v_pmuludq,
    [0xf5] = v_pmaddwd, [0xf6] = v_psadbw,
    [0xf8] = v_psubb, [0xf9] = v_psubw, [0xfa] = v_psubd, [0xfb] = v_psubq,
    [0xfc] = v_paddb, [0xfd] = v_paddw, [0xfe] = v_paddd,
};

static vop_fn *const ssse3_ops[32] = {
    [0x00] = v_pshufb, [0x01] = v_phaddw, [0x02] = v_phaddd, [0x03] = v_phaddsw,
    [0x04] = v_pmaddubsw, [0x05] = v_phsubw, [0x06] = v_phsubd, [0x07] = v_phsubsw,
    [0x08] = v_psignb, [0x09] = v_psignw, [0x0a] = v_psignd, [0x0b] = v_pmulhrsw,
    [0x1c] = v_pabsb, [0x1d] = v_pabsw, [0x1e] = v_pabsd,
};

static void v_pmuldq(xvec *d, const xvec *s, int n) { FOR_Q d->q[k] = (uint64_t)((int64_t)d->sd[2 * k] * s->sd[2 * k]); }
static void v_pcmpeqq(xvec *d, const xvec *s, int n) { FOR_Q d->q[k] = d->q[k] == s->q[k] ? ~0ull : 0; }
static void v_pcmpgtq(xvec *d, const xvec *s, int n) { FOR_Q d->q[k] = d->sq[k] > s->sq[k] ? ~0ull : 0; }
static void v_pminsb(xvec *d, const xvec *s, int n) { FOR_B if (s->sb[k] < d->sb[k]) d->sb[k] = s->sb[k]; }
static void v_pminsd(xvec *d, const xvec *s, int n) { FOR_D if (s->sd[k] < d->sd[k]) d->sd[k] = s->sd[k]; }
static void v_pminuw(xvec *d, const xvec *s, int n) { FOR_W if (s->w[k] < d->w[k]) d->w[k] = s->w[k]; }
static void v_pminud(xvec *d, const xvec *s, int n) { FOR_D if (s->d[k] < d->d[k]) d->d[k] = s->d[k]; }
static void v_pmaxsb(xvec *d, const xvec *s, int n) { FOR_B if (s->sb[k] > d->sb[k]) d->sb[k] = s->sb[k]; }
static void v_pmaxsd(xvec *d, const xvec *s, int n) { FOR_D if (s->sd[k] > d->sd[k]) d->sd[k] = s->sd[k]; }
static void v_pmaxuw(xvec *d, const xvec *s, int n) { FOR_W if (s->w[k] > d->w[k]) d->w[k] = s->w[k]; }
static void v_pmaxud(xvec *d, const xvec *s, int n) { FOR_D if (s->d[k] > d->d[k]) d->d[k] = s->d[k]; }
static void v_pmulld(xvec *d, const xvec *s, int n) { FOR_D d->d[k] *= s->d[k]; }

static void v_packusdw(xvec *d, const xvec *s, int n)
{
    xvec r;
    int h = n / 4;
    for (int k = 0; k < h; k++) { r.w[k] = sat_uw(d->sd[k]); r.w[h + k] = sat_uw(s->sd[k]); }
    memcpy(d, &r, (size_t)n);
}

static void v_phminposuw(xvec *d, const xvec *s, int n)
{
    unsigned m = s->w[0], at = 0;
    (void)n;
    for (unsigned k = 1; k < 8; k++)
        if (s->w[k] < m) { m = s->w[k]; at = k; }
    memset(d, 0, 16);
    d->w[0] = (uint16_t)m;
    d->w[1] = (uint16_t)at;
}

static vop_fn *const sse41_ops[0x42] = {
    [0x28] = v_pmuldq, [0x29] = v_pcmpeqq, [0x2b] = v_packusdw, [0x37] = v_pcmpgtq,
    [0x38] = v_pminsb, [0x39] = v_pminsd, [0x3a] = v_pminuw, [0x3b] = v_pminud,
    [0x3c] = v_pmaxsb, [0x3d] = v_pmaxsd, [0x3e] = v_pmaxuw, [0x3f] = v_pmaxud,
    [0x40] = v_pmulld, [0x41] = v_phminposuw,
};

static int vint(struct x64_cpu *c, const struct xinsn *i, int p, vop_fn *f, int m32)
{
    xvec s;
    if (p == P_NONE) {
        xvec d;
        if (i->mod == 3) s.q[0] = MM(c, i->rm);
        else s.q[0] = m32 ? ld32(x64_ea(c, i)) : ld64(x64_ea(c, i));
        s.q[1] = 0;
        d.q[0] = MM(c, i->reg);
        d.q[1] = 0;
        f(&d, &s, 8);
        mmx_enter(c);
        mm_set(c, i->reg, d.q[0]);
        return 1;
    }
    if (p != P_66) return 0;
    load(c, i, &s);
    f(XMM(c, i->reg), &s, 16);
    return 1;
}

static int palignr(struct x64_cpu *c, const struct xinsn *i, int p)
{
    unsigned imm = i->imm & 0xff;
    uint8_t t[32];
    if (p == P_NONE) {
        uint64_t s = ld64m(c, i), d = MM(c, i->reg), o = 0;
        memcpy(t, &s, 8);
        memcpy(t + 8, &d, 8);
        for (unsigned k = 0; k < 8; k++)
            if (imm + k < 16) o |= (uint64_t)t[imm + k] << (8 * k);
        mmx_enter(c);
        mm_set(c, i->reg, o);
        return 1;
    }
    if (p != P_66) return 0;
    xvec s, r;
    load(c, i, &s);
    memcpy(t, &s, 16);
    memcpy(t + 16, XMM(c, i->reg), 16);
    for (unsigned k = 0; k < 16; k++) r.b[k] = imm + k < 32 ? t[imm + k] : 0;
    (*XMM(c, i->reg)) = r;
    return 1;
}

static uint32_t f32_round(uint32_t a, unsigned imm, uint32_t mx)
{
    if (nan32(a)) return a | QNAN32;
    a = daz32(a, mx);
    if ((a & EXP32) >= (150u << 23)) return a;
    float x = u2f(a), t = truncf(x), f;
    switch ((imm & 4) ? (mx >> 13) & 3 : imm & 3) {
    case 0:
        f = fabsf(x - t);
        if (f > 0.5f || (f == 0.5f && fmodf(t, 2.0f) != 0.0f)) t += copysignf(1.0f, x);
        break;
    case 1: if (t > x) t -= 1.0f; break;
    case 2: if (t < x) t += 1.0f; break;
    }
    return f2u(t);
}

static uint64_t f64_round(uint64_t a, unsigned imm, uint32_t mx)
{
    if (nan64(a)) return a | QNAN64;
    a = daz64(a, mx);
    if ((a & EXP64) >= (1075ull << 52)) return a;
    double x = u2d(a), t = trunc(x), f;
    switch ((imm & 4) ? (mx >> 13) & 3 : imm & 3) {
    case 0:
        f = fabs(x - t);
        if (f > 0.5 || (f == 0.5 && fmod(t, 2.0) != 0.0)) t += copysign(1.0, x);
        break;
    case 1: if (t > x) t -= 1.0; break;
    case 2: if (t < x) t += 1.0; break;
    }
    return d2u(t);
}

static uint32_t crc32c(uint32_t crc, uint32_t v, unsigned bits)
{
    crc ^= v;
    for (unsigned k = 0; k < bits; k++) crc = (crc >> 1) ^ (0x82f63b78u & (0u - (crc & 1)));
    return crc;
}

static void pmovx(struct x64_cpu *c, const struct xinsn *i, unsigned b)
{
    static const uint8_t from[6] = {1, 1, 1, 2, 2, 4}, to[6] = {2, 4, 8, 4, 8, 8};
    unsigned fs = from[b & 7], ts = to[b & 7], n = 16 / ts, bytes = n * fs;
    uint64_t raw;
    if (i->mod == 3) {
        raw = XMM(c, i->rm)->q[0];
    } else {
        uint64_t a = x64_ea(c, i);
        raw = bytes == 8 ? ld64(a) : bytes == 4 ? ld32(a) : ld16(a);
    }
    xvec r;
    for (unsigned e = 0; e < n; e++) {
        unsigned sh = 64 - 8 * fs;
        uint64_t v = (raw >> (8 * fs * e)) << sh;
        v = b < 0x30 ? (uint64_t)((int64_t)v >> sh) : v >> sh;
        memcpy(r.b + e * ts, &v, ts);
    }
    (*XMM(c, i->reg)) = r;
}

static int exec_0f38(struct x64_cpu *c, const struct xinsn *i, unsigned b, int p)
{
    xvec s, r, *d = XMM(c, i->reg);
    int reg = i->mod == 3;
    if (b == 0xf0 || b == 0xf1) {
        if (p != P_F2) return 0;
        unsigned bits = b == 0xf0 ? 8 : i->osz * 8;
        uint64_t v;
        if (!reg) {
            uint64_t a = x64_ea(c, i);
            v = bits == 8 ? ld8(a) : bits == 16 ? ld16(a) : bits == 32 ? ld32(a) : ld64(a);
        } else {
            v = bits == 8 && !i->rex && i->rm > 3 ? c->r[i->rm - 4] >> 8 : c->r[i->rm];
        }
        uint32_t crc = crc32c((uint32_t)c->r[i->reg], (uint32_t)v & (bits < 32 ? (1u << bits) - 1 : ~0u), bits < 32 ? bits : 32);
        if (bits == 64) crc = crc32c(crc, (uint32_t)(v >> 32), 32);
        c->r[i->reg] = crc;
        return 1;
    }
    if (p != P_66) return 0;
    if (b < sizeof(sse41_ops) / sizeof(sse41_ops[0]) && sse41_ops[b]) return vint(c, i, p, sse41_ops[b], 0);
    switch (b) {
    case 0x10:
    case 0x14:
    case 0x15: {
        xvec m = (*XMM(c, 0));
        load(c, i, &s);
        r = *d;
        if (b == 0x10) {
            for (int k = 0; k < 16; k++) if (m.b[k] & 0x80) r.b[k] = s.b[k];
        } else if (b == 0x14) {
            for (int k = 0; k < 4; k++) if (m.d[k] >> 31) r.d[k] = s.d[k];
        } else {
            for (int k = 0; k < 2; k++) if (m.q[k] >> 63) r.q[k] = s.q[k];
        }
        *d = r;
        return 1;
    }
    case 0x17: {
        load(c, i, &s);
        uint64_t z = (s.q[0] & d->q[0]) | (s.q[1] & d->q[1]);
        uint64_t cf = (s.q[0] & ~d->q[0]) | (s.q[1] & ~d->q[1]);
        set_arith(c, (z ? 0 : F_ZF) | (cf ? 0 : F_CF));
        return 1;
    }
    case 0x20: case 0x21: case 0x22: case 0x23: case 0x24: case 0x25:
    case 0x30: case 0x31: case 0x32: case 0x33: case 0x34: case 0x35:
        pmovx(c, i, b);
        return 1;
    case 0x2a:
        if (reg) return 0;
        ld128(x64_ea(c, i), d);
        return 1;
    }
    return 0;
}

static int str_elem(const xvec *v, unsigned imm, int k)
{
    switch (imm & 3) {
    case 0: return v->b[k];
    case 1: return v->w[k];
    case 2: return v->sb[k];
    default: return v->sw[k];
    }
}

static int str_len(const xvec *v, unsigned imm, int n, int explicit_, int64_t l)
{
    if (explicit_) {
        return l > n || l < -n ? n : (int)(l < 0 ? -l : l);
    }
    for (int k = 0; k < n; k++)
        if (!str_elem(v, imm, k)) return k;
    return n;
}

static void pcmpstr(struct x64_cpu *c, const struct xinsn *i, unsigned b, unsigned imm)
{
    xvec s, *a = XMM(c, i->reg);
    if (i->mod == 3) s = (*XMM(c, i->rm));
    else ld128(x64_ea(c, i), &s);
    int n = (imm & 1) ? 8 : 16, ex = b <= 0x61;
    int64_t ra = (int64_t)c->r[X_RAX], rd = (int64_t)c->r[X_RDX];
    if (i->osz != 8) ra = (int32_t)ra, rd = (int32_t)rd;
    int la = str_len(a, imm, n, ex, ra), lb = str_len(&s, imm, n, ex, rd);
    unsigned res = 0;
    for (int j = 0; j < n; j++) {
        int bit = 0, y = str_elem(&s, imm, j);
        switch ((imm >> 2) & 3) {
        case 0:
            for (int k = 0; k < la && j < lb && !bit; k++) bit = str_elem(a, imm, k) == y;
            break;
        case 1:
            for (int k = 0; k + 1 < la && j < lb && !bit; k += 2)
                bit = str_elem(a, imm, k) <= y && y <= str_elem(a, imm, k + 1);
            break;
        case 2:
            bit = j >= la || j >= lb ? j >= la && j >= lb : str_elem(a, imm, j) == y;
            break;
        default:
            bit = 1;
            for (int k = 0; k < n - j && bit; k++)
                bit = k >= la || (j + k < lb && str_elem(a, imm, k) == str_elem(&s, imm, j + k));
            break;
        }
        res |= (unsigned)bit << j;
    }
    if (((imm >> 4) & 3) == 1) res ^= (1u << n) - 1;
    else if (((imm >> 4) & 3) == 3) res ^= (1u << lb) - 1;
    if (b & 1) {
        c->r[X_RCX] = !res ? (unsigned)n : (imm & 0x40) ? 31u - (unsigned)__builtin_clz(res) : (unsigned)__builtin_ctz(res);
    } else if (imm & 0x40) {
        xvec m;
        for (int k = 0; k < n; k++) {
            if (n == 8) m.w[k] = (res >> k) & 1 ? 0xffff : 0;
            else m.b[k] = (res >> k) & 1 ? 0xff : 0;
        }
        (*XMM(c, 0)) = m;
    } else {
        XMM(c, 0)->q[0] = res;
        XMM(c, 0)->q[1] = 0;
    }
    set_arith(c, (res ? F_CF : 0) | (lb < n ? F_ZF : 0) | (la < n ? F_SF : 0) | ((res & 1) ? F_OF : 0));
}

static int exec_0f3a(struct x64_cpu *c, const struct xinsn *i, unsigned b, int p)
{
    if (b == 0x0f) return palignr(c, i, p);
    if (p != P_66) return 0;
    xvec s, r, *d = XMM(c, i->reg);
    uint32_t mx = c->mxcsr, v;
    unsigned imm = i->imm & 0xff, rc;
    int reg = i->mod == 3;
    switch (b) {
    case 0x08:
        load(c, i, &s);
        for (int k = 0; k < 4; k++) d->d[k] = f32_round(s.d[k], imm, mx);
        return 1;
    case 0x09:
        load(c, i, &s);
        for (int k = 0; k < 2; k++) d->q[k] = f64_round(s.q[k], imm, mx);
        return 1;
    case 0x0a:
        d->d[0] = f32_round(ld32x(c, i), imm, mx);
        return 1;
    case 0x0b:
        d->q[0] = f64_round(ld64x(c, i), imm, mx);
        return 1;
    case 0x0c:
        load(c, i, &s);
        for (int k = 0; k < 4; k++) if ((imm >> k) & 1) d->d[k] = s.d[k];
        return 1;
    case 0x0d:
        load(c, i, &s);
        for (int k = 0; k < 2; k++) if ((imm >> k) & 1) d->q[k] = s.q[k];
        return 1;
    case 0x0e:
        load(c, i, &s);
        for (int k = 0; k < 8; k++) if ((imm >> k) & 1) d->w[k] = s.w[k];
        return 1;
    case 0x14:
    case 0x15:
    case 0x16:
    case 0x17:
        if (b == 0x16 && i->osz == 8) {
            if (reg) c->r[i->rm] = d->q[imm & 1];
            else st64(x64_ea(c, i), d->q[imm & 1]);
            return 1;
        }
        v = b == 0x14 ? d->b[imm & 15] : b == 0x15 ? d->w[imm & 7] : d->d[imm & 3];
        if (reg) c->r[i->rm] = v;
        else if (b == 0x14) st8(x64_ea(c, i), (uint8_t)v);
        else if (b == 0x15) st16(x64_ea(c, i), (uint16_t)v);
        else st32(x64_ea(c, i), v);
        return 1;
    case 0x20:
        d->b[imm & 15] = reg ? (uint8_t)c->r[i->rm] : ld8(x64_ea(c, i));
        return 1;
    case 0x21:
        v = reg ? XMM(c, i->rm)->d[(imm >> 6) & 3] : ld32(x64_ea(c, i));
        d->d[(imm >> 4) & 3] = v;
        for (int k = 0; k < 4; k++) if ((imm >> k) & 1) d->d[k] = 0;
        return 1;
    case 0x22:
        if (i->osz == 8) d->q[imm & 1] = ld64r(c, i);
        else d->d[imm & 3] = ld32r(c, i);
        return 1;
    case 0x40: {
        uint32_t t[4];
        load(c, i, &s);
        rc = rc_enter(mx);
        for (int k = 0; k < 4; k++) t[k] = (imm >> (4 + k)) & 1 ? f32_bin(OP_MUL, d->d[k], s.d[k], mx) : 0;
        v = f32_bin(OP_ADD, f32_bin(OP_ADD, t[0], t[1], mx), f32_bin(OP_ADD, t[2], t[3], mx), mx);
        rc_leave(rc);
        for (int k = 0; k < 4; k++) d->d[k] = (imm >> k) & 1 ? v : 0;
        return 1;
    }
    case 0x41: {
        load(c, i, &s);
        rc = rc_enter(mx);
        uint64_t t0 = imm & 0x10 ? f64_bin(OP_MUL, d->q[0], s.q[0], mx) : 0;
        uint64_t t1 = imm & 0x20 ? f64_bin(OP_MUL, d->q[1], s.q[1], mx) : 0;
        uint64_t sum = f64_bin(OP_ADD, t0, t1, mx);
        rc_leave(rc);
        d->q[0] = imm & 1 ? sum : 0;
        d->q[1] = imm & 2 ? sum : 0;
        return 1;
    }
    case 0x60: case 0x61: case 0x62: case 0x63:
        pcmpstr(c, i, b, imm);
        return 1;
    case 0x42: {
        unsigned so = (imm & 3) * 4, o = imm & 4;
        load(c, i, &s);
        for (unsigned k = 0; k < 8; k++) {
            unsigned sum = 0;
            for (unsigned j = 0; j < 4; j++) {
                int t = d->b[o + k + j] - s.b[so + j];
                sum += (unsigned)(t < 0 ? -t : t);
            }
            r.w[k] = (uint16_t)sum;
        }
        *d = r;
        return 1;
    }
    }
    return 0;
}

static int farith(struct x64_cpu *c, const struct xinsn *i, int p, int op)
{
    xvec s, *d = XMM(c, i->reg);
    uint32_t mx = c->mxcsr;
    if ((p == P_66 || p == P_F2) && op >= OP_RSQRT) return 0;
    if (p == P_NONE || p == P_66) load(c, i, &s);
    else if (p == P_F3) s.d[0] = ld32x(c, i);
    else s.q[0] = ld64x(c, i);
    unsigned rc = rc_enter(mx);
    switch (p) {
    case P_NONE:
        for (int k = 0; k < 4; k++) d->d[k] = f32_op(op, d->d[k], s.d[k], mx);
        break;
    case P_66:
        for (int k = 0; k < 2; k++) d->q[k] = f64_op(op, d->q[k], s.q[k], mx);
        break;
    case P_F3:
        d->d[0] = f32_op(op, d->d[0], s.d[0], mx);
        break;
    default:
        d->q[0] = f64_op(op, d->q[0], s.q[0], mx);
        break;
    }
    rc_leave(rc);
    return 1;
}

/* The flags of what happened are the host's until they are read or set. */
static uint32_t flags_of_host(void)
{
    uint64_t f = __arm_rsr64("fpsr");
    return (uint32_t)((f & 1) | (f << 1 & 0x3c) | (f >> 6 & 2));
}

static void set_mxcsr(struct x64_cpu *c, uint32_t v)
{
    c->mxcsr = v;
    __arm_wsr64("fpsr", 0);
}

static void put16(uint8_t *p, uint16_t v) { memcpy(p, &v, 2); }
static void put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }

void x64_fxsave(struct x64_cpu *c, uint8_t img[512], int wide)
{
    struct xengine *e = E(c);
    memset(img, 0, 512);
    put16(img, e->cw);
    put16(img + 2, (uint16_t)((e->sw & ~0x3800u) | (e->top & 7u) << 11));
    img[4] = (uint8_t)~e->empty;
    put16(img + 6, e->fop);
    memcpy(img + 8, &e->fip, wide ? 8 : 4);
    memcpy(img + 16, &e->fdp, wide ? 8 : 4);
    put32(img + 24, c->mxcsr | flags_of_host());
    put32(img + 28, MX_MASK);
    for (unsigned j = 0; j < 8; j++) memcpy(img + 32 + 16 * j, &e->st[(e->top + j) & 7], 10);
    memcpy(img + 160, c->x, 256);
}

int x64_fxrstor(struct x64_cpu *c, const uint8_t img[512], int wide)
{
    struct xengine *e = E(c);
    uint32_t mx;
    uint16_t sw;
    memcpy(&mx, img + 24, 4);
    if (mx & ~MX_MASK) return 0;
    memcpy(&e->cw, img, 2);
    memcpy(&sw, img + 2, 2);
    e->cw = X87_CONTROL(e->cw);
    e->sw = sw & ~0x3800u;
    e->top = sw >> 11 & 7;
    e->empty = (uint8_t)~img[4];
    memcpy(&e->fop, img + 6, 2);
    e->fip = e->fdp = 0;
    memcpy(&e->fip, img + 8, wide ? 8 : 4);
    memcpy(&e->fdp, img + 16, wide ? 8 : 4);
    for (unsigned j = 0; j < 8; j++) memcpy(&e->st[(e->top + j) & 7], img + 32 + 16 * j, 10);
    memcpy(c->x, img + 160, 256);
    set_mxcsr(c, mx);
    return 1;
}

/* the last 96 bytes belong to the program */
static void fxsave(struct x64_cpu *c, uint64_t a, int wide)
{
    uint8_t img[512];
    if (a & 15) x64_raise(c, X_EXC_GP);
    x64_fxsave(c, img, wide);
    for (unsigned k = 0; k < 416; k += 16) st128(a + k, (const xvec *)(img + k));
}

static void fxrstor(struct x64_cpu *c, uint64_t a, int wide)
{
    uint8_t img[512];
    if (a & 15) x64_raise(c, X_EXC_GP);
    for (unsigned k = 0; k < 416; k += 16) ld128(a + k, (xvec *)(img + k));
    if (!x64_fxrstor(c, img, wide)) x64_raise(c, X_EXC_GP);
}

static int grp15(struct x64_cpu *c, const struct xinsn *i, int p)
{
    unsigned n = i->reg & 7;
    if (p != P_NONE) return 0;
    if (i->mod == 3) {
        if (n < 5) return 0;
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        return 1;
    }
    uint64_t a = x64_ea(c, i);
    uint32_t v;
    switch (n) {
    case 0: fxsave(c, a, i->osz == 8); return 1;
    case 1: fxrstor(c, a, i->osz == 8); return 1;
    case 2:
        v = ld32(a);
        if (v & ~MX_MASK) x64_raise(c, X_EXC_GP);
        set_mxcsr(c, v);
        return 1;
    case 3: st32(a, c->mxcsr | flags_of_host()); return 1;
    case 7: return 1;
    }
    return 0;
}

static int shift_imm(struct x64_cpu *c, const struct xinsn *i, unsigned b, int p)
{
    if (i->mod != 3 || p > P_66) return 0;
    unsigned g = i->reg & 7, imm = i->imm & 0xff;
    int kind = g == 2 ? 0 : g == 4 ? 1 : g == 6 ? 2 : -1;
    xvec t, *v = p == P_66 ? XMM(c, i->rm) : &t;
    int n = p == P_66 ? 16 : 8;
    t.q[0] = MM(c, i->rm);
    t.q[1] = 0;
    if (b == 0x71 && kind >= 0) sh_w(v, imm, n, kind);
    else if (b == 0x72 && kind >= 0) sh_d(v, imm, n, kind);
    else if (b == 0x73 && (g == 2 || g == 6)) sh_q(v, imm, n, g == 6);
    else if (b == 0x73 && p == P_66 && (g == 3 || g == 7)) sh_dq(v, imm, g == 7);
    else return 0;
    if (p == P_NONE) {
        mmx_enter(c);
        mm_set(c, i->rm, t.q[0]);
    }
    return 1;
}

static int exec_0f(struct x64_cpu *c, const struct xinsn *i, unsigned b, int p)
{
    xvec s, r, *d = XMM(c, i->reg);
    uint32_t mx = c->mxcsr;
    unsigned imm = i->imm & 0xff, rc;
    int reg = i->mod == 3, t;

    if (int_ops[b]) {
        if (p == P_NONE && (b == 0x6c || b == 0x6d)) return 0;
        return vint(c, i, p, int_ops[b], b >= 0x60 && b <= 0x62);
    }

    switch (b) {
    case 0x0d:
        return !reg;
    case 0x18:
        return 1;

    case 0x10:
        if (p <= P_66) {
            load(c, i, &s);
            *d = s;
        } else if (p == P_F3) {
            if (reg) d->d[0] = XMM(c, i->rm)->d[0];
            else { uint32_t v = ld32(x64_ea(c, i)); memset(d, 0, 16); d->d[0] = v; }
        } else {
            if (reg) d->q[0] = XMM(c, i->rm)->q[0];
            else { uint64_t v = ld64(x64_ea(c, i)); d->q[0] = v; d->q[1] = 0; }
        }
        return 1;

    case 0x11:
        if (p <= P_66) store(c, i, d);
        else if (p == P_F3) { if (reg) XMM(c, i->rm)->d[0] = d->d[0]; else st32(x64_ea(c, i), d->d[0]); }
        else { if (reg) XMM(c, i->rm)->q[0] = d->q[0]; else st64(x64_ea(c, i), d->q[0]); }
        return 1;

    case 0x12:
        switch (p) {
        case P_NONE: d->q[0] = reg ? XMM(c, i->rm)->q[1] : ld64(x64_ea(c, i)); return 1;
        case P_66: if (reg) return 0; d->q[0] = ld64(x64_ea(c, i)); return 1;
        case P_F2: { uint64_t v = ld64x(c, i); d->q[0] = d->q[1] = v; return 1; }
        default:
            load(c, i, &s);
            r.d[0] = r.d[1] = s.d[0];
            r.d[2] = r.d[3] = s.d[2];
            *d = r;
            return 1;
        }

    case 0x13:
    case 0x17:
        if (reg || p > P_66) return 0;
        st64(x64_ea(c, i), d->q[b == 0x17]);
        return 1;

    case 0x14:
    case 0x15:
        if (p > P_66) return 0;
        load(c, i, &s);
        if (p == P_NONE) {
            int h = b == 0x15 ? 2 : 0;
            r.d[0] = d->d[h]; r.d[1] = s.d[h]; r.d[2] = d->d[h + 1]; r.d[3] = s.d[h + 1];
        } else {
            int h = b == 0x15;
            r.q[0] = d->q[h]; r.q[1] = s.q[h];
        }
        *d = r;
        return 1;

    case 0x16:
        switch (p) {
        case P_NONE: d->q[1] = reg ? XMM(c, i->rm)->q[0] : ld64(x64_ea(c, i)); return 1;
        case P_66: if (reg) return 0; d->q[1] = ld64(x64_ea(c, i)); return 1;
        case P_F3:
            load(c, i, &s);
            r.d[0] = r.d[1] = s.d[1];
            r.d[2] = r.d[3] = s.d[3];
            *d = r;
            return 1;
        default: return 0;
        }

    case 0x28:
        if (p > P_66) return 0;
        load(c, i, &s);
        *d = s;
        return 1;

    case 0x29:
        if (p > P_66) return 0;
        store(c, i, d);
        return 1;

    case 0x2a:
        if (p <= P_66) {
            uint64_t v;
            if (reg) { v = MM(c, i->rm); mmx_enter(c); }
            else v = ld64(x64_ea(c, i));
            if (p == P_NONE) {
                rc = rc_enter(mx);
                d->d[0] = cvt_i32_f32((uint32_t)v);
                d->d[1] = cvt_i32_f32((uint32_t)(v >> 32));
                rc_leave(rc);
            } else {
                d->q[0] = cvt_i32_f64((uint32_t)v);
                d->q[1] = cvt_i32_f64((uint32_t)(v >> 32));
            }
        } else {
            int64_t v = i->osz == 8 ? (int64_t)ld64r(c, i) : (int32_t)ld32r(c, i);
            rc = rc_enter(mx);
            if (p == P_F3) d->d[0] = f2u((float)v);
            else d->q[0] = d2u((double)v);
            rc_leave(rc);
        }
        return 1;

    case 0x2b:
        if (reg || p > P_66) return 0;
        st128(x64_ea(c, i), d);
        return 1;

    case 0x2c:
    case 0x2d: {
        uint32_t lo, hi;
        t = b == 0x2c;
        switch (p) {
        case P_NONE: {
            uint64_t v = ld64x(c, i);
            rc = t ? 0 : rc_enter(mx);
            lo = cvt_f32_i32((uint32_t)v, mx, t);
            hi = cvt_f32_i32((uint32_t)(v >> 32), mx, t);
            rc_leave(rc);
            mmx_enter(c);
            mm_set(c, i->reg, lo | (uint64_t)hi << 32);
            return 1;
        }
        case P_66:
            load(c, i, &s);
            rc = t ? 0 : rc_enter(mx);
            lo = cvt_f64_i32(s.q[0], mx, t);
            hi = cvt_f64_i32(s.q[1], mx, t);
            rc_leave(rc);
            mmx_enter(c);
            mm_set(c, i->reg, lo | (uint64_t)hi << 32);
            return 1;
        case P_F3: {
            uint32_t v = ld32x(c, i);
            rc = t ? 0 : rc_enter(mx);
            uint64_t n = i->osz == 8 ? cvt_f32_i64(v, mx, t) : cvt_f32_i32(v, mx, t);
            rc_leave(rc);
            c->r[i->reg] = n;
            return 1;
        }
        default: {
            uint64_t v = ld64x(c, i);
            rc = t ? 0 : rc_enter(mx);
            uint64_t n = i->osz == 8 ? cvt_f64_i64(v, mx, t) : cvt_f64_i32(v, mx, t);
            rc_leave(rc);
            c->r[i->reg] = n;
            return 1;
        }
        }
    }

    case 0x2e:
    case 0x2f:
        if (p == P_NONE) {
            uint32_t y = ld32x(c, i);
            comis(c, u2f(daz32(d->d[0], mx)), u2f(daz32(y, mx)));
            return 1;
        }
        if (p == P_66) {
            uint64_t y = ld64x(c, i);
            comis(c, u2d(daz64(d->q[0], mx)), u2d(daz64(y, mx)));
            return 1;
        }
        return 0;

    case 0x50:
        if (!reg || p > P_66) return 0;
        s = (*XMM(c, i->rm));
        if (p == P_66) c->r[i->reg] = (uint32_t)(s.q[0] >> 63) | (uint32_t)(s.q[1] >> 63) << 1;
        else c->r[i->reg] = (s.d[0] >> 31) | (s.d[1] >> 31) << 1 | (s.d[2] >> 31) << 2 | (s.d[3] >> 31) << 3;
        return 1;

    case 0x51: return farith(c, i, p, OP_SQRT);
    case 0x52: return farith(c, i, p, OP_RSQRT);
    case 0x53: return farith(c, i, p, OP_RCP);
    case 0x58: return farith(c, i, p, OP_ADD);
    case 0x59: return farith(c, i, p, OP_MUL);
    case 0x5c: return farith(c, i, p, OP_SUB);
    case 0x5d: return farith(c, i, p, OP_MIN);
    case 0x5e: return farith(c, i, p, OP_DIV);
    case 0x5f: return farith(c, i, p, OP_MAX);

    case 0x54:
    case 0x55:
    case 0x56:
    case 0x57:
        if (p > P_66) return 0;
        load(c, i, &s);
        for (int k = 0; k < 2; k++) {
            uint64_t x = d->q[k], y = s.q[k];
            d->q[k] = b == 0x54 ? x & y : b == 0x55 ? ~x & y : b == 0x56 ? x | y : x ^ y;
        }
        return 1;

    case 0x5a:
        switch (p) {
        case P_NONE: {
            uint64_t v = ld64x(c, i);
            r.q[0] = cvt_f32_f64((uint32_t)v, mx);
            r.q[1] = cvt_f32_f64((uint32_t)(v >> 32), mx);
            *d = r;
            return 1;
        }
        case P_66:
            load(c, i, &s);
            rc = rc_enter(mx);
            r.d[0] = cvt_f64_f32(s.q[0], mx);
            r.d[1] = cvt_f64_f32(s.q[1], mx);
            rc_leave(rc);
            r.q[1] = 0;
            *d = r;
            return 1;
        case P_F3:
            d->q[0] = cvt_f32_f64(ld32x(c, i), mx);
            return 1;
        default: {
            uint64_t v = ld64x(c, i);
            rc = rc_enter(mx);
            d->d[0] = cvt_f64_f32(v, mx);
            rc_leave(rc);
            return 1;
        }
        }

    case 0x5b:
        if (p == P_F2) return 0;
        load(c, i, &s);
        rc = p == P_F3 ? 0 : rc_enter(mx);
        for (int k = 0; k < 4; k++)
            r.d[k] = p == P_NONE ? cvt_i32_f32(s.d[k]) : cvt_f32_i32(s.d[k], mx, p == P_F3);
        rc_leave(rc);
        *d = r;
        return 1;

    case 0x6e:
        if (p == P_NONE) {
            uint64_t v = i->osz == 8 ? ld64r(c, i) : ld32r(c, i);
            mmx_enter(c);
            mm_set(c, i->reg, v);
            return 1;
        }
        if (p == P_66) {
            uint64_t v = i->osz == 8 ? ld64r(c, i) : ld32r(c, i);
            d->q[0] = v;
            d->q[1] = 0;
            return 1;
        }
        return 0;

    case 0x6f:
        if (p == P_NONE) {
            uint64_t v = ld64m(c, i);
            mmx_enter(c);
            mm_set(c, i->reg, v);
            return 1;
        }
        if (p == P_F2) return 0;
        load(c, i, &s);
        *d = s;
        return 1;

    case 0x70:
        if (p == P_NONE) {
            uint64_t v = ld64m(c, i), o = 0;
            for (unsigned k = 0; k < 4; k++) o |= ((v >> (((imm >> (2 * k)) & 3) * 16)) & 0xffff) << (16 * k);
            mmx_enter(c);
            mm_set(c, i->reg, o);
            return 1;
        }
        load(c, i, &s);
        r = s;
        if (p == P_66) for (unsigned k = 0; k < 4; k++) r.d[k] = s.d[(imm >> (2 * k)) & 3];
        else if (p == P_F2) for (unsigned k = 0; k < 4; k++) r.w[k] = s.w[(imm >> (2 * k)) & 3];
        else for (unsigned k = 0; k < 4; k++) r.w[4 + k] = s.w[4 + ((imm >> (2 * k)) & 3)];
        *d = r;
        return 1;

    case 0x71:
    case 0x72:
    case 0x73:
        return shift_imm(c, i, b, p);

    case 0x77:
        if (p != P_NONE) return 0;
        E(c)->empty = 0xff;
        return 1;

    case 0x7c:
    case 0x7d: {
        int op = b == 0x7c ? OP_ADD : OP_SUB;
        if (p != P_66 && p != P_F2) return 0;
        load(c, i, &s);
        rc = rc_enter(mx);
        if (p == P_66) {
            r.q[0] = f64_bin(op, d->q[0], d->q[1], mx);
            r.q[1] = f64_bin(op, s.q[0], s.q[1], mx);
        } else {
            r.d[0] = f32_bin(op, d->d[0], d->d[1], mx);
            r.d[1] = f32_bin(op, d->d[2], d->d[3], mx);
            r.d[2] = f32_bin(op, s.d[0], s.d[1], mx);
            r.d[3] = f32_bin(op, s.d[2], s.d[3], mx);
        }
        rc_leave(rc);
        *d = r;
        return 1;
    }

    case 0x7e:
        if (p == P_NONE) {
            uint64_t v = MM(c, i->reg);
            if (i->osz != 8) v = (uint32_t)v;
            if (reg) c->r[i->rm] = v;
            else if (i->osz == 8) st64(x64_ea(c, i), v);
            else st32(x64_ea(c, i), (uint32_t)v);
            mmx_enter(c);
            return 1;
        }
        if (p == P_66) {
            if (reg) c->r[i->rm] = i->osz == 8 ? d->q[0] : d->d[0];
            else if (i->osz == 8) st64(x64_ea(c, i), d->q[0]);
            else st32(x64_ea(c, i), d->d[0]);
            return 1;
        }
        if (p == P_F3) {
            uint64_t v = ld64x(c, i);
            d->q[0] = v;
            d->q[1] = 0;
            return 1;
        }
        return 0;

    case 0x7f:
        if (p == P_NONE) {
            uint64_t v = MM(c, i->reg);
            if (reg) mm_set(c, i->rm, v);
            else st64(x64_ea(c, i), v);
            mmx_enter(c);
            return 1;
        }
        if (p == P_F2) return 0;
        store(c, i, d);
        return 1;

    case 0xae:
        return grp15(c, i, p);

    case 0xc2: {
        unsigned pr = imm & 7;
        switch (p) {
        case P_NONE:
            load(c, i, &s);
            for (int k = 0; k < 4; k++)
                d->d[k] = fcmp(pr, u2f(daz32(d->d[k], mx)), u2f(daz32(s.d[k], mx))) ? ~0u : 0;
            return 1;
        case P_66:
            load(c, i, &s);
            for (int k = 0; k < 2; k++)
                d->q[k] = fcmp(pr, u2d(daz64(d->q[k], mx)), u2d(daz64(s.q[k], mx))) ? ~0ull : 0;
            return 1;
        case P_F3: {
            uint32_t y = ld32x(c, i);
            d->d[0] = fcmp(pr, u2f(daz32(d->d[0], mx)), u2f(daz32(y, mx))) ? ~0u : 0;
            return 1;
        }
        default: {
            uint64_t y = ld64x(c, i);
            d->q[0] = fcmp(pr, u2d(daz64(d->q[0], mx)), u2d(daz64(y, mx))) ? ~0ull : 0;
            return 1;
        }
        }
    }

    case 0xc3:
        if (reg || p != P_NONE) return 0;
        if (i->osz == 8) st64(x64_ea(c, i), c->r[i->reg]);
        else st32(x64_ea(c, i), (uint32_t)c->r[i->reg]);
        return 1;

    case 0xc4: {
        if (p > P_66) return 0;
        uint16_t v = reg ? (uint16_t)c->r[i->rm] : ld16(x64_ea(c, i));
        if (p == P_NONE) {
            unsigned sh = (imm & 3) * 16;
            uint64_t m = (MM(c, i->reg) & ~(0xffffull << sh)) | (uint64_t)v << sh;
            mmx_enter(c);
            mm_set(c, i->reg, m);
        } else {
            d->w[imm & 7] = v;
        }
        return 1;
    }

    case 0xc5:
        if (!reg || p > P_66) return 0;
        if (p == P_NONE) {
            c->r[i->reg] = (uint16_t)(MM(c, i->rm) >> ((imm & 3) * 16));
            mmx_enter(c);
        } else {
            c->r[i->reg] = XMM(c, i->rm)->w[imm & 7];
        }
        return 1;

    case 0xc6:
        if (p > P_66) return 0;
        load(c, i, &s);
        if (p == P_NONE) {
            r.d[0] = d->d[imm & 3];
            r.d[1] = d->d[(imm >> 2) & 3];
            r.d[2] = s.d[(imm >> 4) & 3];
            r.d[3] = s.d[(imm >> 6) & 3];
        } else {
            r.q[0] = d->q[imm & 1];
            r.q[1] = s.q[(imm >> 1) & 1];
        }
        *d = r;
        return 1;

    case 0xd0:
        if (p != P_66 && p != P_F2) return 0;
        load(c, i, &s);
        rc = rc_enter(mx);
        if (p == P_66) {
            d->q[0] = f64_bin(OP_SUB, d->q[0], s.q[0], mx);
            d->q[1] = f64_bin(OP_ADD, d->q[1], s.q[1], mx);
        } else {
            for (int k = 0; k < 4; k++) d->d[k] = f32_bin(k & 1 ? OP_ADD : OP_SUB, d->d[k], s.d[k], mx);
        }
        rc_leave(rc);
        return 1;

    case 0xd6:
        if (p == P_66) {
            uint64_t v = d->q[0];
            if (reg) { XMM(c, i->rm)->q[0] = v; XMM(c, i->rm)->q[1] = 0; }
            else st64(x64_ea(c, i), v);
            return 1;
        }
        if (!reg) return 0;
        if (p == P_F3) {
            d->q[0] = MM(c, i->rm);
            d->q[1] = 0;
            mmx_enter(c);
            return 1;
        }
        if (p == P_F2) {
            uint64_t v = XMM(c, i->rm)->q[0];
            mmx_enter(c);
            mm_set(c, i->reg, v);
            return 1;
        }
        return 0;

    case 0xd7: {
        unsigned m = 0;
        if (!reg || p > P_66) return 0;
        if (p == P_NONE) {
            uint64_t v = MM(c, i->rm);
            for (unsigned k = 0; k < 8; k++) m |= (unsigned)((v >> (8 * k + 7)) & 1) << k;
            mmx_enter(c);
        } else {
            for (unsigned k = 0; k < 16; k++) m |= (unsigned)(XMM(c, i->rm)->b[k] >> 7) << k;
        }
        c->r[i->reg] = m;
        return 1;
    }

    case 0xe6:
        if (p == P_F3) {
            uint64_t v = ld64x(c, i);
            r.q[0] = cvt_i32_f64((uint32_t)v);
            r.q[1] = cvt_i32_f64((uint32_t)(v >> 32));
            *d = r;
            return 1;
        }
        if (p == P_NONE) return 0;
        load(c, i, &s);
        t = p == P_66;
        rc = t ? 0 : rc_enter(mx);
        r.d[0] = cvt_f64_i32(s.q[0], mx, t);
        r.d[1] = cvt_f64_i32(s.q[1], mx, t);
        rc_leave(rc);
        r.q[1] = 0;
        *d = r;
        return 1;

    case 0xe7:
        if (reg) return 0;
        if (p == P_NONE) {
            st64(x64_ea(c, i), MM(c, i->reg));
            mmx_enter(c);
            return 1;
        }
        if (p != P_66) return 0;
        st128(x64_ea(c, i), d);
        return 1;

    case 0xf0:
        if (reg || p != P_F2) return 0;
        ld128(x64_ea(c, i), &s);
        *d = s;
        return 1;

    case 0xf7: {
        if (!reg || p > P_66) return 0;
        uint64_t a = c->r[X_RDI];
        if (i->pfx & PFX_67) a = (uint32_t)a;
        if (i->seg == SEG_GS) a += c->gs;
        if (p == P_NONE) {
            uint64_t v = MM(c, i->reg), m = MM(c, i->rm);
            for (unsigned k = 0; k < 8; k++)
                if ((m >> (8 * k + 7)) & 1) st8(a + k, (uint8_t)(v >> (8 * k)));
            mmx_enter(c);
        } else {
            for (unsigned k = 0; k < 16; k++)
                if (XMM(c, i->rm)->b[k] & 0x80) st8(a + k, d->b[k]);
        }
        return 1;
    }
    }
    return 0;
}

int x64_sse(struct x64_cpu *c, const struct xinsn *i)
{
    if (i->pfx & PFX_LOCK) return 0;
    int p = (i->pfx & PFX_F3) ? P_F3 : (i->pfx & PFX_F2) ? P_F2 : (i->pfx & PFX_66) ? P_66 : P_NONE;
    unsigned b = i->op & 0xff;
    switch (i->op >> 8) {
    case 1:
        return exec_0f(c, i, b, p);
    case 2:
        if (b < 32 && ssse3_ops[b]) return p <= P_66 && vint(c, i, p, ssse3_ops[b], 0);
        return exec_0f38(c, i, b, p);
    case 3:
        return exec_0f3a(c, i, b, p);
    }
    return 0;
}
