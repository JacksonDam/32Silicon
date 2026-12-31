#include "x64.h"

#include <arm_acle.h>
#include <errno.h>
#include <mach/mach_time.h>
#include <malloc/malloc.h>
#include <math.h>
#include <os/lock.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* Changing FPCR takes longer than most of these functions. They may keep the mode of the translated code (scalar results
   leave the rest of the register alone, NaNs have the other sign) when that makes no difference to them, which depends on
   the version of macOS: each is tried when the program first calls it. */

struct pair { double a, b; };

enum shape { ONE, ONE_FLOAT, TWO, TWO_FLOATS, PAIR };
enum { COUNT = 64, UNTRIED = 0, KEEPS, NEEDS };

static const struct {
    void *function;
    enum shape shape;
} functions[COUNT] = {
    {sin, ONE}, {cos, ONE}, {tan, ONE}, {asin, ONE}, {acos, ONE}, {atan, ONE}, {sinh, ONE}, {cosh, ONE}, {tanh, ONE},
    {exp, ONE}, {exp2, ONE}, {expm1, ONE}, {log, ONE}, {log2, ONE}, {log10, ONE}, {log1p, ONE},
    {ceil, ONE}, {floor, ONE}, {trunc, ONE}, {round, ONE}, {rint, ONE}, {nearbyint, ONE}, {sqrt, ONE}, {fabs, ONE},
    {sinf, ONE_FLOAT}, {cosf, ONE_FLOAT}, {tanf, ONE_FLOAT}, {asinf, ONE_FLOAT}, {acosf, ONE_FLOAT}, {atanf, ONE_FLOAT},
    {sinhf, ONE_FLOAT}, {coshf, ONE_FLOAT}, {tanhf, ONE_FLOAT}, {expf, ONE_FLOAT}, {exp2f, ONE_FLOAT}, {expm1f, ONE_FLOAT},
    {logf, ONE_FLOAT}, {log2f, ONE_FLOAT}, {log10f, ONE_FLOAT}, {log1pf, ONE_FLOAT},
    {ceilf, ONE_FLOAT}, {floorf, ONE_FLOAT}, {truncf, ONE_FLOAT}, {roundf, ONE_FLOAT}, {rintf, ONE_FLOAT}, {nearbyintf, ONE_FLOAT},
    {sqrtf, ONE_FLOAT}, {fabsf, ONE_FLOAT},
    {pow, TWO}, {atan2, TWO}, {fmod, TWO}, {fmin, TWO}, {fmax, TWO},
    {powf, TWO_FLOATS}, {atan2f, TWO_FLOATS}, {fmodf, TWO_FLOATS}, {fminf, TWO_FLOATS}, {fmaxf, TWO_FLOATS},
    {__sincos_stret, PAIR},
};
static uint8_t state[COUNT];

static struct pair call(void *function, enum shape shape, double a, double b)
{
    switch (shape) {
    case ONE: return (struct pair){((double (*)(double))function)(a), 0};
    case ONE_FLOAT: return (struct pair){((float (*)(float))function)((float)a), 0};
    case TWO: return (struct pair){((double (*)(double, double))function)(a, b), 0};
    case TWO_FLOATS: return (struct pair){((float (*)(float, float))function)((float)a, (float)b), 0};
    case PAIR: return ((struct pair (*)(double))function)(a);
    }
    return (struct pair){0, 0};
}

static int same(double a, double b) { return !memcmp(&a, &b, 8) || (isnan(a) && isnan(b)); }

static int keeps(void *function, enum shape shape)
{
    enum { TIMES = 32 };
    static const double some[] = {0, -0.0, 1, -1, 0.5, -0.5, 1.5, 2.5, -2.5, 1e-310, -1e-310, 1e-40, -1e-40, INFINITY, -INFINITY, NAN, -NAN,
                                  M_PI_2, -M_PI_4, 100, -100, 700.1, -740.3, 88.5, -87.4, 1e5, -1e9, 1e22, 4503599627370497.5, 1e300, -1e300, 0.999999};
    enum { SOME = sizeof(some) / sizeof(some[0]) };
    double x[SOME * TIMES], y[SOME * TIMES];
    struct pair first[SOME * TIMES], second[SOME * TIMES];
    uint64_t random = 1, before = __arm_rsr64("fpcr"), seen = __arm_rsr64("fpsr");
    for (unsigned k = 0; k < SOME * TIMES; ++k) {
        random = random * 6364136223846793005 + 1442695040888963407;
        x[k] = k < SOME * SOME ? some[k % SOME] : (double)(int64_t)random * (k & 1 ? 0x1p-60 : 0x1p-52);
        y[k] = k < SOME * SOME ? some[k / SOME] : (double)(random % 97) / 8 - 5;
    }
    for (unsigned mode = 0; mode < 2; ++mode) {
        __arm_wsr64("fpcr", mode ? 6 : 0);
        for (unsigned k = 0; k < SOME * TIMES; ++k) (mode ? second : first)[k] = call(function, shape, x[k], y[k]);
    }
    __arm_wsr64("fpcr", before);
    __arm_wsr64("fpsr", seen);
    for (unsigned k = 0; k < SOME * TIMES; ++k) if (!same(first[k].a, second[k].a) || !same(first[k].b, second[k].b)) return 0;
    return 1;
}

/* these do not calculate */
extern void __bzero(void *, size_t);
extern void *__memcpy_chk(void *, const void *, size_t, size_t), *__memmove_chk(void *, const void *, size_t, size_t), *__memset_chk(void *, int, size_t, size_t);
extern int __maskrune(int, unsigned long), __tolower(int), __toupper(int);
static void *const no_numbers[] = {
    __error, strlen, strcmp, strncmp, strchr, strrchr, strcpy, strncpy, strcat, memcpy, memmove, memset, memcmp, memchr, bzero, __bzero, __memcpy_chk, __memmove_chk,
    __memset_chk, __maskrune, __tolower, __toupper, malloc, calloc, realloc, free, malloc_size, pthread_getspecific, pthread_setspecific, pthread_self, pthread_mutex_lock,
    pthread_mutex_trylock, pthread_mutex_unlock, os_unfair_lock_lock, os_unfair_lock_trylock, os_unfair_lock_unlock, mach_absolute_time,
};

int x64_keeps_mode(uint64_t function)
{
    for (unsigned k = 0; k < sizeof(no_numbers) / sizeof(no_numbers[0]); ++k) if ((uint64_t)no_numbers[k] == function) return 1;
    for (unsigned k = 0; k < COUNT; ++k) {
        if ((uint64_t)functions[k].function != function) continue;
        if (state[k] == UNTRIED) state[k] = keeps(functions[k].function, functions[k].shape) ? KEEPS : NEEDS;
        return state[k] == KEEPS;
    }
    return 0;
}
