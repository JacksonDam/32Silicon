// link: -fno-builtin
// Functions with long double, to 40 of its 64 bits because Rosetta is not exact, and what they say about odd values.
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void show(const char *name, long double x)
{
    int e;
    if (isnan(x)) printf("%s nan\n", name);
    else if (isinf(x) || !x) printf("%s %s%s\n", name, signbit(x) ? "-" : "", x ? "inf" : "0");
    else {
        long long m = llrintl(frexpl(x, &e) * 0x1p40L);
        if (llabs(m) >> 40) m /= 2, ++e;
        printf("%s %lld %d\n", name, m, e);
    }
}

static void exactly(const char *name, long double x)
{
    unsigned char b[16] = {0};
    memcpy(b, &x, 10);
    printf("%s ", name);
    for (int k = 9; k >= 0; --k) printf("%02x", b[k]);
    printf("\n");
}

typedef long double one(long double);
typedef long double two(long double, long double);
#define ONE(f) {#f, f}
static const struct { const char *name; one *f; } ones[] = {
    ONE(acosl), ONE(asinl), ONE(atanl), ONE(cosl), ONE(sinl), ONE(tanl), ONE(acoshl), ONE(asinhl), ONE(atanhl), ONE(coshl), ONE(sinhl), ONE(tanhl),
    ONE(expl), ONE(exp2l), ONE(expm1l), ONE(logl), ONE(log10l), ONE(log2l), ONE(log1pl), ONE(cbrtl), ONE(sqrtl)};
static const struct { const char *name; one *f; } whole[] = {
    ONE(fabsl), ONE(ceill), ONE(floorl), ONE(nearbyintl), ONE(rintl), ONE(roundl), ONE(truncl), ONE(logbl), ONE(sqrtl)};
static const struct { const char *name; two *f; } twos[] = {
    ONE(atan2l), ONE(hypotl), ONE(powl), ONE(fmodl), ONE(remainderl), ONE(copysignl), ONE(nextafterl), ONE(fdiml), ONE(fmaxl), ONE(fminl)};

int main(void)
{
    const long double values[] = {0, -0.0L, 1, -1, 0.5L, 0.3L, -0.7L, 1.5L, 2.5L, -3.5L, 10, 100.25L, 1e-5L, 1e-30L, 12345.678L, 1e18L, 3e19L, 1e300L, 1e4000L, 700, 11000,
                                  LDBL_MAX, LDBL_MIN, LDBL_TRUE_MIN, INFINITY, -INFINITY, NAN};
    const int count = sizeof(values) / sizeof(values[0]);
    char text[64];
    for (int v = 0; v < count; ++v) {
        for (unsigned f = 0; f < sizeof(ones) / sizeof(ones[0]); ++f) {
            if (ones[f].f == log1pl && values[v] && fabsl(values[v]) < 1e-20L) continue; /* and here far off */
            if ((ones[f].f == sinl || ones[f].f == cosl || ones[f].f == tanl) && fabsl(values[v]) > 1e15L && !isinf(values[v])) continue;
            snprintf(text, sizeof(text), "%s %d", ones[f].name, v);
            show(text, ones[f].f(values[v]));
        }
        for (unsigned f = 0; f < sizeof(whole) / sizeof(whole[0]); ++f) {
            snprintf(text, sizeof(text), "%s %d", whole[f].name, v);
            if (isnan(values[v])) continue;
            long double r = whole[f].f(values[v]);
            isnan(r) ? show(text, r) : exactly(text, r);
        }
        for (int w = 0; w < count; ++w)
            for (unsigned f = 0; f < sizeof(twos) / sizeof(twos[0]); ++f) {
                if (twos[f].f == remainderl && fabsl(values[v] / values[w]) > 0x1p62L && !isinf(values[v]) && values[w]) continue; /* Rosetta is wrong */
                snprintf(text, sizeof(text), "%s %d %d", twos[f].name, v, w);
                show(text, twos[f].f(values[v], values[w]));
            }
        int e = 0;
        long double part, x = values[v];
        show("frexp", frexpl(x, &e));
        printf("%d %d %d\n", isfinite(x) ? e : 0, ilogbl(x), isfinite(x) && fabsl(x) < 1e18L ? (int)(lrintl(x) % 1000 + llroundl(x) % 1000) : 0);
        show("modf", modfl(x, &part));
        show("whole", part);
        show("ldexp", ldexpl(x, -70));
        show("fma", fmal(x, 1.1L, -0.3L));
        printf("%.17g %.9g\n", nexttoward(1, x), nexttowardf(1, x));
        if (isfinite(x)) {
            int q = 0;
            show("remquo", remquol(x, 0.7L, &q));
            printf("%d\n", q & 7);
        }
        printf("%d %d %d %d\n", isnan(x), isinf(x), isnormal(x), fpclassify(x));
    }
    return 0;
}
