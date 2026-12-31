/* Calculations between calls of the system: the translator may choose other code for them after a while, and the
   results must stay the same, in other modes of MXCSR too. */
#include <dispatch/dispatch.h>
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xmmintrin.h>
#include <emmintrin.h>
#include <pmmintrin.h>

static uint64_t bits(double d) { uint64_t v; memcpy(&v, &d, 8); return v; }
static double number(uint64_t v) { double d; memcpy(&d, &v, 8); return d; }

struct result { uint64_t sum, product, quotient, root, least, most, converted, rest, single, both[2], wide, after; int64_t rounded; int less; };

__attribute__((noinline)) static struct result calculate(double a, double b, __m128d pair)
{
    struct result r;
    volatile double x = a, y = b;
    volatile float f = (float)a, g = (float)b;
    x = fabs(x) * 0 + a;
    labs(-3);
    r.sum = bits(x + y);
    labs(-3);
    r.product = bits(x * y);
    labs(-3);
    r.quotient = bits(x / y);
    labs(-3);
    r.root = bits(sqrt(y));
    __m128d v = _mm_set_sd(x), w = _mm_set_sd(y);
    r.least = bits(_mm_cvtsd_f64(_mm_min_sd(v, w)));
    r.most = bits(_mm_cvtsd_f64(_mm_max_sd(v, w)));
    labs(-3);
    r.rounded = _mm_cvtsd_si64(w);
    __m128d kept = _mm_add_sd(pair, w);
    r.rest = bits(_mm_cvtsd_f64(_mm_unpackhi_pd(kept, kept)));
    labs(-3);
    f = f * g;
    uint32_t t;
    float copy = f;
    memcpy(&t, &copy, 4);
    r.single = t;
    r.converted = bits((double)copy);
    labs(-3);
    _mm_storeu_pd((double *)r.both, _mm_mul_pd(pair, w));
    r.less = x < y;
    long double e = (long double)x * 3; /* x87 between the others */
    e = e / 7 + y;
    r.wide = bits((double)e);
    r.after = bits(x * 3 + y);
    return r;
}

static void show(const char *name, struct result r)
{
    printf("%s: %llx %llx %llx %llx %llx %llx %llx %llx %llx %llx %llx %llx %llx %lld %d\n", name, r.sum, r.product, r.quotient, r.root, r.least, r.most, r.converted, r.rest, r.single,
           r.both[0], r.both[1], r.wide, r.after, r.rounded, r.less);
}

static void all(const char *when)
{
    static const uint64_t values[][2] = {
        {0x3ff8000000000000, 0x4004000000000000}, {0x0008000000000000, 0x3fe0000000000000}, {0x0010000000000000, 0x3fefffffffffffff}, {0, 0}, {0x8000000000000000, 0},
        {0x7ff0000000000000, 0xfff0000000000000}, {0x7ff8000000000123, 0xfff8000000000456}, {0x3ff0000000000000, 0x7ff0000000000789}, {0x3810000000000000, 0x3fe0000000000001},
        {0xbff0000000000000, 0xc008000000000000}, {0x7fefffffffffffff, 0x7fefffffffffffff}, {0x4330000000000001, 0x3fe0000000000000},
    };
    printf("%s\n", when);
    for (size_t k = 0; k < sizeof(values) / sizeof(values[0]); ++k) {
        char name[20];
        snprintf(name, sizeof(name), "%zu", k);
        show(name, calculate(number(values[k][0]), number(values[k][1]), _mm_set_pd(number(0x7ff8000000000fff), 3)));
    }
}

static int by_value(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : x > y;
}

/* the parity of a number after a comparison of two others */
__attribute__((noinline)) static int parities(double a, double b, unsigned v)
{
    uint8_t first, second;
    __asm__("ucomisd %2, %1\n testb %b3, %b3\n setp %0\n orl $0, %3" : "=&q"(first) : "x"(a), "x"(b), "q"(v) : "cc");
    __asm__("ucomisd %2, %1\n setp %0\n addl $1, %3" : "=&q"(second) : "x"(a), "x"(b), "r"(v) : "cc");
    return first << 1 | second;
}

static void *with_modes(void *unused)
{
    _mm_setcsr(0x9fc0);
    all("another thread that wants zeros");
    return NULL;
}

int main(void)
{
    double sum = 0;
    all("at first");
    for (int k = 0; k < 60000; ++k) sum += number(calculate(k, 1.5, _mm_set_pd(1, 2)).product);
    printf("%.1f\n", sum);
    all("after many");
    _mm_setcsr(0x9fc0);
    all("zeros for the smallest");
    _mm_setcsr(0x5f80);
    all("rounding up");
    _mm_setcsr(0x3f80);
    all("rounding down");
    _mm_setcsr(0x1f80);
    all("as usual again");
    pthread_t thread;
    pthread_create(&thread, NULL, with_modes, NULL);
    pthread_join(thread, NULL);
    all("the first thread");
    enum { N = 20000 };
    double *list = malloc(N * sizeof(*list));
    uint32_t seed = 1;
    for (int k = 0; k < N; ++k) list[k] = (seed = seed * 1103515245 + 12345) / 65536.0 - 32768;
    for (int round = 0; round < 3; ++round) {
        qsort(list, N, sizeof(*list), by_value);
        int wrong = 0;
        for (int k = 1; k < N; ++k) wrong += list[k - 1] > list[k];
        printf("%d wrong, %.4f to %.4f\n", wrong, list[0], list[N - 1]);
        for (int k = 0; k < N; ++k) list[k] = -list[k] / 1.25;
    }
    _mm_setcsr(0x1f80);
    int seen = 0;
    for (unsigned k = 0; k < 100; ++k) seen = seen * 7 + parities(k & 1 ? NAN : 1, k & 2 ? NAN : 2, k);
    printf("parities %d\n", seen);
    volatile double three = 3;
    three = 1 / three;
    printf("inexact %d, ", _mm_getcsr() >> 5 & 1);
    volatile double none = 0;
    none = none / none;
    printf("invalid %d\n", _mm_getcsr() & 1);
    return 0;
}
