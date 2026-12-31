// sdk: 10.6
#include <complex.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>

extern int64_t __fixxfdi(long double);
extern uint64_t __fixunsxfdi(long double);
extern uint32_t __fixunsxfsi(long double);
extern long double __floatdixf(int64_t), __floatundixf(uint64_t), __powixf2(long double, int);
extern int __clzdi2(uint64_t), __ctzdi2(uint64_t), __ffsdi2(uint64_t), __paritysi2(uint32_t), __paritydi2(uint64_t);
extern int32_t __addvsi3(int32_t, int32_t), __subvsi3(int32_t, int32_t), __mulvsi3(int32_t, int32_t), __negvsi2(int32_t), __absvsi2(int32_t);
extern int64_t __addvdi3(int64_t, int64_t), __subvdi3(int64_t, int64_t), __mulvdi3(int64_t, int64_t), __negvdi2(int64_t), __absvdi2(int64_t);
extern float _Complex __mulsc3(float, float, float, float), __divsc3(float, float, float, float);
extern double _Complex __muldc3(double, double, double, double), __divdc3(double, double, double, double);
extern long double _Complex __mulxc3(long double, long double, long double, long double), __divxc3(long double, long double, long double, long double);

int main(void)
{
    const volatile long double numbers[] = {0, 0.875L, 1.5L, 4294967295.75L};
    const volatile long double both[] = {-1.5L, -4294967296.0L, 1099511627776.5L, 9223372036854774784.0L};
    for (unsigned i = 0; i < sizeof(numbers) / sizeof(numbers[0]); ++i)
        printf("%.2Lf: %lld %llu %u\n", numbers[i], __fixxfdi(numbers[i]), __fixunsxfdi(numbers[i]), __fixunsxfsi(numbers[i]));
    for (unsigned i = 0; i < sizeof(both) / sizeof(both[0]); ++i) printf("%.2Lf: %lld\n", both[i], __fixxfdi(both[i]));
    printf("%llu %llu\n", __fixunsxfdi(1099511627776.5L), __fixunsxfdi(18446744073709549568.0L));
    printf("%.1Lf %.1Lf %.1Lf %.1Lf\n", __floatundixf(18446744073709549568ull), __floatundixf(3), __floatdixf(INT64_MIN), __floatdixf(-7));
    printf("%.6Lf %.6Lf %.1Lf\n", __powixf2(1.5L, 7), __powixf2(2, -3), __powixf2(9, 0));
    printf("%d %d %d %d %d %d %d\n", __clzdi2(1), __clzdi2(1ull << 40), __ctzdi2(1ull << 40), __ffsdi2(0), __ffsdi2(1ull << 63), __paritysi2(7), __paritydi2(0x100000001ull));
    printf("%d %d %d %d %d\n", __addvsi3(2, 3), __subvsi3(2, 3), __mulvsi3(-4, 5), __negvsi2(6), __absvsi2(-8));
    printf("%lld %lld %lld %lld %lld\n", __addvdi3(1ll << 40, 1), __subvdi3(1, 1ll << 40), __mulvdi3(1ll << 40, -3), __negvdi2(5), __absvdi2(-(1ll << 50)));
    float _Complex f = __mulsc3(1, 2, 3, 4), fd = __divsc3(1, 2, 3, 4);
    double _Complex d = __muldc3(1, 2, 3, 4), dd = __divdc3(1e300, 2e300, 3e300, 4e300);
    long double _Complex x = __mulxc3(1, 2, 3, 4), xd = __divxc3(1, 2, 3, 4);
    printf("%g %g, %g %g\n", crealf(f), cimagf(f), crealf(fd), cimagf(fd));
    printf("%g %g, %g %g\n", creal(d), cimag(d), creal(dd), cimag(dd));
    printf("%Lg %Lg, %Lg %Lg\n", creall(x), cimagl(x), creall(xd), cimagl(xd));
    d = __muldc3(INFINITY, NAN, 1, 1), dd = __divdc3(1, 1, 0, 0);
    printf("%d %d %d\n", isinf(creal(d)) || isinf(cimag(d)), isinf(creal(dd)), isinf(cimag(dd)));
    return 0;
}
