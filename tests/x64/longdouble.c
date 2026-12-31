#include <complex.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

static void say(const char *format, ...)
{
    va_list list;
    va_start(list, format);
    vprintf(format, list);
    va_end(list);
}

/* macOS has no more than a double for these on Apple silicon: numbers that are exact in a double, or few digits */
int main(void)
{
    volatile long double x = 2.25L, y = 3, zero = 0;
    printf("%Lf %.3Lf %Lg %Le %d %Lf\n", x, y / 7, x * y, x, 5, x);
    say("%d %Lf %d %d %d %d %d %d %Lf %f %s\n", 1, x, 2, 3, 4, 5, 6, 7, y, 1.5, "end");
    printf("%.4f %.4f %.4f\n", (double)sinl(x), (double)powl(x, y), (double)sqrtl(x));
    printf("%.4f %.4f %d\n", (double)fmodl(10, y), (double)hypotl(3, 4), isinf(1 / zero) != 0);
    printf("%.4f %ld\n", (double)strtold("1234.5", NULL), lrintl(x * 100));
    long double read = 0;
    int n = sscanf("17.5 3", "%Lf %d", &read, &(int){0});
    printf("%d %.2f\n", n, (double)read);
    int e = 0;
    printf("%.4f %d\n", (double)frexpl(x, &e), e);
    double complex z = cexp(I * M_PI / 4) * 2;
    float complex w = csqrtf(3 + 4 * I);
    printf("%.4f %.4f %.4f %.4f %.4f\n", creal(z), cimag(z), crealf(w), cimagf(w), cabs(3 + 4 * I));
    long double complex v = csqrtl(3 + 4 * I);
    printf("%.4f %.4f %.4f\n", (double)creall(v), (double)cimagl(v), (double)cabsl(v));
    return 0;
}
