/* what compilers call for work with 80-bit, complex and overflow-checked numbers */
#include <complex.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>

extern void sys_icache_invalidate(void *start, size_t size);

union extended {
    long double value;
    struct {
        uint64_t mantissa;
        uint16_t top;
    };
};

static uint64_t whole(long double value, uint64_t most, int *negative)
{
    const union extended x = {.value = value};
    const int exponent = (x.top & 0x7fff) - 16383;
    *negative = x.top >> 15;
    if (exponent < 0) return 0;
    if (exponent > 63) return most;
    const uint64_t n = x.mantissa >> (63 - exponent);
    return n > most ? most : n;
}

int64_t __fixxfdi(long double value)
{
    int negative;
    const uint64_t n = whole(value, 1ull << 63, &negative);
    if (n >> 63) return negative ? INT64_MIN : INT64_MAX;
    return negative ? -(int64_t)n : (int64_t)n;
}

uint64_t __fixunsxfdi(long double value)
{
    int negative;
    const uint64_t n = whole(value, UINT64_MAX, &negative);
    return negative ? 0 : n;
}

uint32_t __fixunsxfsi(long double value)
{
    int negative;
    const uint64_t n = whole(value, UINT32_MAX, &negative);
    return negative ? 0 : (uint32_t)n;
}

long double __floatundixf(uint64_t n)
{
    union extended x = {.value = 0};
    if (!n) return x.value;
    const uint32_t high = (uint32_t)(n >> 32);
    const int zeros = high ? __builtin_clz(high) : 32 + __builtin_clz((uint32_t)n);
    x.mantissa = n << zeros;
    x.top = (uint16_t)(16383 + 63 - zeros);
    return x.value;
}

long double __floatdixf(int64_t n) { return n < 0 ? -__floatundixf(-(uint64_t)n) : __floatundixf((uint64_t)n); }

long double __powixf2(long double x, int n)
{
    long double r = 1;
    for (unsigned left = n < 0 ? -(unsigned)n : (unsigned)n; left; left >>= 1, x *= x)
        if (left & 1) r *= x;
    return n < 0 ? 1 / r : r;
}

#define INFINITE_TO_ONE(x) copysign(isinf(x) ? 1 : 0, x)
#define NAN_TO_ZERO(x) (isnan(x) ? copysign(0, x) : (x))

/* C99, annex G: infinities survive */
#define COMPLEX(suffix, real)                                                                                          \
    real _Complex __mul##suffix(real a, real b, real c, real d)                                                        \
    {                                                                                                                  \
        const real ac = a * c, bd = b * d, ad = a * d, bc = b * c;                                                     \
        real x = ac - bd, y = ad + bc;                                                                                 \
        if (isnan(x) && isnan(y)) {                                                                                    \
            int again = 0;                                                                                             \
            if (isinf(a) || isinf(b)) {                                                                                \
                a = INFINITE_TO_ONE(a), b = INFINITE_TO_ONE(b), c = NAN_TO_ZERO(c), d = NAN_TO_ZERO(d);                \
                again = 1;                                                                                             \
            }                                                                                                          \
            if (isinf(c) || isinf(d)) {                                                                                \
                c = INFINITE_TO_ONE(c), d = INFINITE_TO_ONE(d), a = NAN_TO_ZERO(a), b = NAN_TO_ZERO(b);                \
                again = 1;                                                                                             \
            }                                                                                                          \
            if (!again && (isinf(ac) || isinf(bd) || isinf(ad) || isinf(bc))) {                                        \
                a = NAN_TO_ZERO(a), b = NAN_TO_ZERO(b), c = NAN_TO_ZERO(c), d = NAN_TO_ZERO(d);                        \
                again = 1;                                                                                             \
            }                                                                                                          \
            if (again) {                                                                                               \
                x = (real)INFINITY * (a * c - b * d);                                                                  \
                y = (real)INFINITY * (a * d + b * c);                                                                  \
            }                                                                                                          \
        }                                                                                                              \
        real _Complex z;                                                                                               \
        __real__ z = x;                                                                                                \
        __imag__ z = y;                                                                                                \
        return z;                                                                                                      \
    }                                                                                                                  \
    real _Complex __div##suffix(real a, real b, real c, real d)                                                        \
    {                                                                                                                  \
        int shift = 0;                                                                                                 \
        const long double size = logbl(fmaxl(fabsl(c), fabsl(d)));                                                     \
        if (isfinite(size)) {                                                                                          \
            shift = -(int)size;                                                                                        \
            c = (real)scalbnl(c, shift), d = (real)scalbnl(d, shift);                                                  \
        }                                                                                                              \
        const real under = c * c + d * d;                                                                              \
        real x = (real)scalbnl((a * c + b * d) / under, shift), y = (real)scalbnl((b * c - a * d) / under, shift);     \
        if (isnan(x) && isnan(y)) {                                                                                    \
            if (under == 0 && (!isnan(a) || !isnan(b))) {                                                              \
                x = (real)copysign(INFINITY, c) * a;                                                                   \
                y = (real)copysign(INFINITY, c) * b;                                                                   \
            } else if ((isinf(a) || isinf(b)) && isfinite(c) && isfinite(d)) {                                         \
                a = INFINITE_TO_ONE(a), b = INFINITE_TO_ONE(b);                                                        \
                x = (real)INFINITY * (a * c + b * d);                                                                  \
                y = (real)INFINITY * (b * c - a * d);                                                                  \
            } else if (isinf(size) && size > 0 && isfinite(a) && isfinite(b)) {                                        \
                c = INFINITE_TO_ONE(c), d = INFINITE_TO_ONE(d);                                                        \
                x = 0 * (a * c + b * d);                                                                               \
                y = 0 * (b * c - a * d);                                                                               \
            }                                                                                                          \
        }                                                                                                              \
        real _Complex z;                                                                                               \
        __real__ z = x;                                                                                                \
        __imag__ z = y;                                                                                                \
        return z;                                                                                                      \
    }

COMPLEX(sc3, float)
COMPLEX(dc3, double)
COMPLEX(xc3, long double)

#define CHECKED(suffix, type)                                                                                          \
    type __addv##suffix##3(type a, type b)                                                                             \
    {                                                                                                                  \
        type r;                                                                                                        \
        if (__builtin_add_overflow(a, b, &r)) abort();                                                                 \
        return r;                                                                                                      \
    }                                                                                                                  \
    type __subv##suffix##3(type a, type b)                                                                             \
    {                                                                                                                  \
        type r;                                                                                                        \
        if (__builtin_sub_overflow(a, b, &r)) abort();                                                                 \
        return r;                                                                                                      \
    }                                                                                                                  \
    type __mulv##suffix##3(type a, type b)                                                                             \
    {                                                                                                                  \
        type r;                                                                                                        \
        if (__builtin_mul_overflow(a, b, &r)) abort();                                                                 \
        return r;                                                                                                      \
    }                                                                                                                  \
    type __negv##suffix##2(type a) { return __subv##suffix##3(0, a); }                                                 \
    type __absv##suffix##2(type a) { return a < 0 ? __negv##suffix##2(a) : a; }

CHECKED(si, int32_t)
CHECKED(di, int64_t)

int __clzdi2(uint64_t n) { return n >> 32 ? __builtin_clz((uint32_t)(n >> 32)) : 32 + __builtin_clz((uint32_t)n); }
int __ctzdi2(uint64_t n) { return (uint32_t)n ? __builtin_ctz((uint32_t)n) : 32 + __builtin_ctz((uint32_t)(n >> 32)); }
int __ffsdi2(uint64_t n) { return n ? __ctzdi2(n) + 1 : 0; }

int __paritysi2(uint32_t n)
{
    n ^= n >> 16, n ^= n >> 8, n ^= n >> 4;
    return 0x6996 >> (n & 15) & 1;
}

int __paritydi2(uint64_t n) { return __paritysi2((uint32_t)n ^ (uint32_t)(n >> 32)); }

/* 32-bit programs may run code from anywhere here */
void __enable_execute_stack(void *address) { (void)address; }
void __clear_cache(void *start, void *end) { sys_icache_invalidate(start, (size_t)((char *)end - (char *)start)); }
