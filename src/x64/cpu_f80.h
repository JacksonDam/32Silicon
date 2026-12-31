#ifndef S32_X64_F80_H
#define S32_X64_F80_H

#include "cpu.h"

/* 80-bit arithmetic as the x87 does it: rounding and precision from the control word, exceptions as in the status word */

#define X_IE 0x01u
#define X_DE 0x02u
#define X_ZE 0x04u
#define X_OE 0x08u
#define X_UE 0x10u
#define X_PE 0x20u

struct f80_env {
    uint8_t rc;      /* 0 nearest, 1 down, 2 up, 3 toward zero */
    uint8_t bits;    /* of the results' mantissa: 24, 53 or 64 */
    uint8_t up;      /* the last rounding went away from zero: C1 */
    uint16_t flags;
};

enum f80_class { F80_ZERO, F80_NORMAL, F80_DENORMAL, F80_INF, F80_QNAN, F80_SNAN, F80_BAD };
enum f80_order { F80_LESS = -1, F80_EQUAL, F80_GREATER, F80_UNORDERED };

#define F80_TOP 0x8000000000000000ull
#define F80_INDEFINITE ((struct f80){0xc000000000000000ull, 0xffff})

static inline enum f80_class f80_class(struct f80 v)
{
    unsigned e = v.se & 0x7fff;
    if (!e) return !v.m ? F80_ZERO : F80_DENORMAL;
    if (!(v.m >> 63)) return F80_BAD;
    if (e != 0x7fff) return F80_NORMAL;
    return !(v.m << 1) ? F80_INF : v.m >> 62 & 1 ? F80_QNAN : F80_SNAN;
}

struct f80 f80_add(struct f80_env *v, struct f80 a, struct f80 b, int subtract);
struct f80 f80_mul(struct f80_env *v, struct f80 a, struct f80 b);
struct f80 f80_div(struct f80_env *v, struct f80 a, struct f80 b);
struct f80 f80_sqrt(struct f80_env *v, struct f80 a);
struct f80 f80_round(struct f80_env *v, struct f80 a);
struct f80 f80_scale(struct f80_env *v, struct f80 a, struct f80 b);
/* a partial remainder; *quotient gets the low bits of the quotient, or -1 when it is not done yet */
struct f80 f80_rem(struct f80_env *v, struct f80 a, struct f80 b, int nearest, int *quotient);
enum f80_order f80_compare(struct f80_env *v, struct f80 a, struct f80 b, int quiet);

/* a NaN that signals stays one */
struct f80 f80_from_f32(struct f80_env *v, uint32_t a);
struct f80 f80_from_f64(struct f80_env *v, uint64_t a);
struct f80 f80_from_i64(int64_t a);
uint32_t f80_to_f32(struct f80_env *v, struct f80 a);
uint64_t f80_to_f64(struct f80_env *v, struct f80 a);
/* bytes 2, 4 or 8; the smallest number of that size when it does not fit */
int64_t f80_to_int(struct f80_env *v, struct f80 a, unsigned bytes);

/* the transcendental ones; two values give two results */
struct f80 f80_2xm1(struct f80_env *v, struct f80 a);
struct f80 f80_yl2x(struct f80_env *v, struct f80 x, struct f80 y, int plus_one);
struct f80 f80_atan(struct f80_env *v, struct f80 y, struct f80 x);
/* 0: x is too large; what: 1 sin, 2 cos, 3 both, 4 tan */
int f80_trig(struct f80_env *v, struct f80 x, int what, struct f80 out[2]);

struct f80 f80_nan(struct f80_env *v, struct f80 a, struct f80 b);
/* sign, a biased exponent and a mantissa of 128 bits, whose top bit is set */
struct f80 f80_pack(struct f80_env *v, int sign, int32_t exponent, unsigned __int128 m);

#endif
