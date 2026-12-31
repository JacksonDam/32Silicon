// link: -fno-builtin
// Rounding and flags of the processor, by the header's names, also in the system's functions.
#include <fenv.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#pragma STDC FENV_ACCESS ON

static volatile double zero = 0, one = 1, three = 3, huge = 1e308;

static void flags(const char *when)
{
    int e = fetestexcept(FE_ALL_EXCEPT);
    printf("%s%s%s%s%s%s\n", when, e & FE_INVALID ? " invalid" : "", e & FE_DIVBYZERO ? " divide" : "", e & FE_OVERFLOW ? " overflow" : "",
           e & FE_UNDERFLOW ? " underflow" : "", e & FE_INEXACT ? " inexact" : "");
}

int main(void)
{
    const int modes[] = {FE_TONEAREST, FE_DOWNWARD, FE_UPWARD, FE_TOWARDZERO};
    printf("%d\n", fegetround());
    for (int k = 0; k < 4; ++k) {
        printf("%d %d\n", fesetround(modes[k]), fegetround() == modes[k]);
        volatile double q = one / three;
        volatile long double r = (long double)one / three;
        printf("%a %a %a\n", q, (double)(r * 0x1p20L), -one / three);
        printf("%g %g %g %g\n", rint(2.5), rint(-2.5), nearbyint(0.7), rint(-0.2));
        printf("%ld %lld %ld %g\n", lrint(2.5), llrint(-1.5), lrintf(0.5f), (double)rintl(1.5L));
        printf("%a %a\n", strtod("0.1", NULL), sqrt(2));
    }
    printf("%d\n", fesetround(12345));
    fesetround(FE_TONEAREST);

    feclearexcept(FE_ALL_EXCEPT);
    flags("none");
    volatile double x = one / zero;
    flags("1/0");
    x = zero / zero;
    flags("0/0");
    feclearexcept(FE_DIVBYZERO);
    flags("cleared");
    feclearexcept(FE_ALL_EXCEPT);
    x = huge * huge;
    flags("huge");
    fexcept_t saved;
    fegetexceptflag(&saved, FE_ALL_EXCEPT);
    feclearexcept(FE_ALL_EXCEPT);
    volatile long double l = (long double)one / zero;
    flags("x87");
    fesetexceptflag(&saved, FE_OVERFLOW);
    flags("set");
    feraiseexcept(FE_UNDERFLOW);
    flags("raised");

    fenv_t before;
    fesetround(FE_UPWARD);
    feholdexcept(&before);
    flags("held");
    x = zero / zero;
    fesetround(FE_DOWNWARD);
    feupdateenv(&before);
    flags("updated");
    printf("%d\n", fegetround() == FE_UPWARD);
    fesetenv(FE_DFL_ENV);
    flags("default");
    printf("%d\n", fegetround());
    x = 1e-310;
    printf("%d\n", x * one != 0);
    fesetenv(FE_DFL_DISABLE_SSE_DENORMS_ENV);
    printf("%d\n", x * one != 0);
    fesetenv(FE_DFL_ENV);
    printf("%d\n", x * one != 0);
    return 0;
}
