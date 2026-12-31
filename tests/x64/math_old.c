// link: -fno-builtin -w
// Names that only the system for Intel has.
#include <math.h>
#include <stdio.h>
extern double gamma(double), drem(double, double), significand(double), nextafterd(double, double), __inf(void);
extern float __inff(void);
extern long double __infl(void);
extern int __isnan(long double), __isinf(long double), __isfinite(long double), __isnormal(long double), __signbit(long double), __fpclassify(long double);
extern __int128 __divti3(__int128, __int128) __asm("___divti3"), __modti3(__int128, __int128), __fixdfti(double), __fixxfti(long double);
extern double __floattidf(__int128), __powidf2(double, int);
extern int __popcountdi2(long), __clzdi2(long), __paritysi2(int);

static void wide(__int128 x) { printf("%016llx%016llx\n", (unsigned long long)(x >> 64), (unsigned long long)x); }

int main(void)
{
    printf("%.12g %.12g %.12g\n", gamma(5), gamma(0.5), gamma(-1.5));
    printf("%g %g %g %.17g %g %g %g\n", drem(5, 3), significand(20), significand(0.3), nextafterd(1, 2), __inf(), __inff(), (double)__infl());
    const long double v[] = {0, -0.0L, 1, -2, 1e-4940L, INFINITY, -INFINITY, NAN};
    for (int k = 0; k < 8; ++k) printf("%d %d %d %d %d %d\n", __isnan(v[k]), __isinf(v[k]), __isfinite(v[k]), __isnormal(v[k]), __signbit(v[k]) != 0, __fpclassify(v[k]));
    volatile __int128 a = ((__int128)123456789012345 << 60) + 77, b = 987654321012345;
    wide(__divti3(a, -b));
    wide(__modti3(-a, b));
    wide(__fixdfti(-1e30));
    wide(__fixxfti(1e25L));
    printf("%.17g %.17g %d %d %d\n", __floattidf(a), __powidf2(1.1, 20), __popcountdi2(0xff00ff), __clzdi2(1), __paritysi2(7));
    return 0;
}
