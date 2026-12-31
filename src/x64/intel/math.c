/* Functions with long double, which has 80 bits only on Intel; the floating-point environment; old names that only Intel has. */
#include <fenv.h>
#include <float.h>
#include <limits.h>
#include <math.h>
#include <stdint.h>

typedef long double wide;

union bits {
    wide x;
    struct {
        uint64_t m;
        uint16_t se;
    };
};

static unsigned short control(void)
{
    unsigned short cw;
    __asm__("fnstcw %0" : "=m"(cw));
    return cw;
}

static void set_control(unsigned short cw) { __asm__ volatile("fldcw %0" : : "m"(cw)); }

static inline wide to_integer(wide x)
{
    __asm__("frndint" : "+t"(x));
    return x;
}

static wide round_as(wide x, unsigned short mode)
{
    unsigned short before = control();
    set_control((unsigned short)((before & ~0xc00) | mode));
    __asm__ volatile("frndint" : "+t"(x));
    set_control(before);
    return x;
}

static inline wide scale(wide x, wide n)
{
    __asm__("fscale" : "+t"(x) : "u"(n));
    return x;
}

static inline wide power_less_one(wide x)
{
    __asm__("f2xm1" : "+t"(x));
    return x;
}

static inline wide y_log2(wide y, wide x)
{
    __asm__("fyl2x" : "+t"(x) : "u"(y) : "st(1)");
    return x;
}

static inline wide y_log2_1(wide y, wide x)
{
    __asm__("fyl2xp1" : "+t"(x) : "u"(y) : "st(1)");
    return x;
}

static inline wide angle(wide y, wide x)
{
    __asm__("fpatan" : "+t"(x) : "u"(y) : "st(1)");
    return x;
}

static inline wide root(wide x)
{
    __asm__("fsqrt" : "+t"(x));
    return x;
}

#define CONSTANT(name, what) \
    static inline wide name(void) \
    { \
        wide x; \
        __asm__(what : "=t"(x)); \
        return x; \
    }
CONSTANT(log2_of_e, "fldl2e")
CONSTANT(ln_of_2, "fldln2")
CONSTANT(log10_of_2, "fldlg2")

#define NOT_A_NUMBER(x) __builtin_isnan(x)
#define INFINITE(x) __builtin_isinf(x)
#define NEGATIVE(x) __builtin_signbitl(x)

wide fabsl(wide x) { return __builtin_fabsl(x); }
wide sqrtl(wide x) { return root(x); }
wide copysignl(wide x, wide y) { return NEGATIVE(x) == NEGATIVE(y) ? x : -x; }
wide floorl(wide x) { return round_as(x, 0x400); }
wide ceill(wide x) { return round_as(x, 0x800); }
wide truncl(wide x) { return round_as(x, 0xc00); }
wide rintl(wide x) { return to_integer(x); }
wide nearbyintl(wide x) { return to_integer(x); }
long lrintl(wide x)
{
    long n;
    __asm__ volatile("fistpll %0" : "=m"(n) : "t"(x) : "st");
    return n;
}
long long llrintl(wide x) { return lrintl(x); }
wide roundl(wide x)
{
    wide n = truncl(x);
    return __builtin_fabsl(x - n) >= 0.5L ? n + copysignl(1, x) : n;
}
long lroundl(wide x) { return (long)roundl(x); }
long long llroundl(wide x) { return (long long)roundl(x); }

wide modfl(wide x, wide *whole)
{
    *whole = truncl(x);
    return INFINITE(x) ? copysignl(0, x) : copysignl(x - *whole, x);
}

wide frexpl(wide x, int *e)
{
    union bits b = {x};
    *e = 0;
    if (!x || NOT_A_NUMBER(x) || INFINITE(x)) return x;
    if (!(b.se & 0x7fff)) {
        b.x = x * 0x1p64L;
        *e = -64;
    }
    *e += (b.se & 0x7fff) - 16382;
    b.se = (uint16_t)((b.se & 0x8000) | 16382);
    return b.x;
}

wide ldexpl(wide x, int n) { return scale(x, n); }
wide scalbnl(wide x, int n) { return scale(x, n); }
wide scalblnl(wide x, long n) { return scale(x, n); }

wide logbl(wide x)
{
    int e;
    if (NOT_A_NUMBER(x)) return x;
    if (INFINITE(x)) return INFINITY;
    if (!x) return -1 / __builtin_fabsl(x);
    frexpl(x, &e);
    return e - 1;
}

int ilogbl(wide x)
{
    int e;
    if (NOT_A_NUMBER(x)) return FP_ILOGBNAN;
    if (INFINITE(x)) return INT_MAX;
    if (!x) return FP_ILOGB0;
    frexpl(x, &e);
    return e - 1;
}

#define REMAINDER(name, how) \
    static wide name(wide x, wide y, unsigned *quotient) \
    { \
        unsigned short status; \
        do __asm__ volatile(how "\n\tfnstsw %1" : "+t"(x), "=a"(status) : "u"(y)); while (status & 0x400); \
        *quotient = (status >> 6 & 4) | (status >> 13 & 2) | (status >> 9 & 1); \
        return x; \
    }
REMAINDER(remainder_cut, "fprem")
REMAINDER(remainder_near, "fprem1")

wide fmodl(wide x, wide y)
{
    unsigned q;
    return remainder_cut(x, y, &q);
}

wide remainderl(wide x, wide y)
{
    unsigned q;
    return remainder_near(x, y, &q);
}

wide remquol(wide x, wide y, int *quotient)
{
    unsigned q;
    wide r = remainder_near(x, y, &q);
    *quotient = NEGATIVE(x) == NEGATIVE(y) ? (int)q : -(int)q;
    return r;
}

wide nextafterl(wide x, wide y)
{
    union bits b = {x};
    if (NOT_A_NUMBER(x) || NOT_A_NUMBER(y)) return x + y;
    if (x == y) return y;
    if (!x) return copysignl(LDBL_TRUE_MIN, y);
    if ((x < y) == (x > 0)) {
        if (!++b.m) b.m = 1ull << 63, ++b.se;
        else if (b.m == 1ull << 63 && !(b.se & 0x7fff)) ++b.se;
    } else {
        uint64_t m = b.m--;
        if (m == 1ull << 63 && (b.se & 0x7fff) > 0) {
            --b.se;
            if (b.se & 0x7fff) b.m = ~0ull;
        }
    }
    return b.x;
}
wide nexttowardl(wide x, wide y) { return nextafterl(x, y); }

double nexttoward(double x, wide y)
{
    if (NOT_A_NUMBER(x) || NOT_A_NUMBER(y)) return (double)(x + y);
    return x == y ? (double)y : __builtin_nextafter(x, x < y ? INFINITY : -INFINITY);
}

float nexttowardf(float x, wide y)
{
    if (NOT_A_NUMBER(x) || NOT_A_NUMBER(y)) return (float)(x + y);
    return x == y ? (float)y : __builtin_nextafterf(x, x < y ? INFINITY : -INFINITY);
}

wide fdiml(wide x, wide y) { return NOT_A_NUMBER(x) || NOT_A_NUMBER(y) ? x + y : x > y ? x - y : 0; }
wide fmaxl(wide x, wide y) { return NOT_A_NUMBER(x) ? y : NOT_A_NUMBER(y) ? x : x >= y ? x : y; }
wide fminl(wide x, wide y) { return NOT_A_NUMBER(x) ? y : NOT_A_NUMBER(y) ? x : x <= y ? x : y; }
wide nanl(const char *tag) { return nan(tag); }

wide exp2l(wide y)
{
    if (INFINITE(y)) return y < 0 ? 0 : y;
    if (NOT_A_NUMBER(y)) return y;
    if (__builtin_fabsl(y) > 20000) return scale(1, y > 0 ? 20000 : -20000);
    wide n = to_integer(y);
    return scale(power_less_one(y - n) + 1, n);
}

/* e^x = 2^n * e^r, with ln 2 in two parts so that r is exact enough */
static wide exp_parts(wide x, wide *n)
{
    *n = to_integer(x * log2_of_e());
    wide r = (x - *n * 0x1.62e42fefa39ep-1L) - *n * 0x1.e6af278ece600fcap-50L;
    return r * log2_of_e();
}

wide expl(wide x)
{
    wide n;
    if (INFINITE(x)) return x < 0 ? 0 : x;
    if (NOT_A_NUMBER(x)) return x;
    if (__builtin_fabsl(x) > 12000) return scale(1, x > 0 ? 20000 : -20000);
    wide part = power_less_one(exp_parts(x, &n));
    return scale(part + 1, n);
}

wide expm1l(wide x)
{
    wide n;
    if (INFINITE(x)) return x < 0 ? -1 : x;
    if (NOT_A_NUMBER(x) || !x) return x;
    if (__builtin_fabsl(x) > 12000) return x > 0 ? scale(1, 20000) : -1;
    wide part = power_less_one(exp_parts(x, &n));
    return n ? scale(part, n) + (scale(1, n) - 1) : part;
}

wide logl(wide x) { return y_log2(ln_of_2(), x); }
wide log2l(wide x) { return y_log2(1, x); }
wide log10l(wide x) { return y_log2(log10_of_2(), x); }
wide log1pl(wide x) { return __builtin_fabsl(x) < 0.29L ? y_log2_1(ln_of_2(), x) : y_log2(ln_of_2(), 1 + x); }

/* log2(j / 128) from j = 90, as n / 2^26 and the rest */
static const struct {
    int n;
    wide rest;
} logs[] = {
    {-34101161, -0x1.cd3e4c4c79b39ffep-28}, {-33031343, 0x1.cbccbf99ca1a3202p-28}, {-31973216, 0x1.ac754cb104aea536p-30},
    {-30926529, 0x1.50f2a1cf0ad29518p-28}, {-29891036, -0x1.6a2ff21c4aec5624p-29}, {-28866501, -0x1.ec6c1bfbf899cf2cp-28},
    {-27852695, -0x1.810a5e1817fd3b7ep-30}, {-26849395, 0x1.5a4e536435c902fep-28}, {-25856385, 0x1.5010b36665592074p-28},
    {-24873456, -0x1.67955698f89e2eb6p-29}, {-23900407, 0x1.e68dc57f2495fb80p-28}, {-22937039, -0x1.eeae0e442d6d90eap-30},
    {-21983163, -0x1.6762cc3c72742d72p-29}, {-21038593, -0x1.f0fb28a39a729fd2p-28}, {-20103150, -0x1.b8773432d124bc70p-29},
    {-19176659, 0x1.3b0ca4ecbef83f1ap-28}, {-18258949, -0x1.b1f8ac391a87c02ep-29}, {-17349857, 0x1.3502e409eab77f22p-29},
    {-16449221, -0x1.20c7c69211fdec9ep-28}, {-15556887, 0x1.8377c5a0375163ecp-28}, {-14672701, -0x1.fffd3301bc0af7b8p-29},
    {-13796518, 0x1.565afaf7f6248a98p-28}, {-12928192, -0x1.57f7a64ccd536fc6p-28}, {-12067586, 0x1.c70c0f683cc68d52p-28},
    {-11214561, -0x1.3ff5964190e41bcap-28}, {-10368987, -0x1.433794285912b1e4p-29}, {-9530734, -0x1.559a4b69691d7994p-30},
    {-8699676, -0x1.9cc0c9257490fbf6p-28}, {-7875692, 0x1.70d02a99b4c5a724p-28}, {-7058660, -0x1.ab6674e5008e37a0p-28},
    {-6248466, -0x1.6cfbb4c673b45120p-28}, {-5444996, 0x1.975077f1f5f0cc82p-32}, {-4648139, 0x1.9ffab62f339d5d6ap-28},
    {-3857786, -0x1.f1febfe04555981cp-29}, {-3073834, 0x1.b135395510d1e3f8p-28}, {-2296178, 0x1.b3a9507d6dc1f27ep-29},
    {-1524719, 0x1.e7832aa726adf27cp-28}, {-759358, 0x1.77c23362928b9ed8p-29}, {0, 0}, {753448, 0x1.6dde10a2ff1c6f60p-28},
    {1501079, -0x1.e8f4b759d6476078p-28}, {2242980, -0x1.57665f6893f5d7d8p-28}, {2979239, -0x1.4e204f19d93f21eep-30},
    {3709941, 0x1.c8555af7a7c7c350p-28}, {4435170, 0x1.fa29f9ab3cf74bacp-28}, {5155007, 0x1.d27f1c2d804d1122p-28}, {5869532, -0x1.4dbb3a60cceb1f68p-30},
    {6578822, -0x1.1b9cca5518dcdb6cp-28}, {7282953, 0x1.5b5774c7658b4dcap-33}, {7982000, 0x1.17fa5b21cbdb5d9ep-28}, {8676036, 0x1.9b4f3c72c4f78dfap-28},
    {9365133, -0x1.155a90942b7579f0p-28}, {10049359, 0x1.3c570d0fa8f9603ap-30}, {10728784, -0x1.9f022cb3b1c5afa6p-29},
    {11403474, -0x1.810a5e1817fd3b7ep-29}, {12073495, -0x1.621fb01ac7fc60a6p-28}, {12738911, -0x1.fa1f89a045bb6e24p-28},
    {13399784, 0x1.df9c37c0beb3a32ap-29}, {14056177, 0x1.b69d927dfc23d978p-28}, {14708150, 0x1.bb29bdc81c4db314p-28},
    {15355762, 0x1.864b2df91e96aca0p-28}, {15999071, 0x1.d39a9331f27cf548p-29}, {16638134, -0x1.bf65fd7715c999d6p-29},
    {17273006, -0x1.13f3fda43f396598p-28}, {17903742, -0x1.4b3d228d3da3e962p-28}, {18530395, 0x1.48f838294639c370p-29},
    {19153019, -0x1.3c7e319f6e91ad16p-28}, {19771664, -0x1.d932a8487642e13ap-29}, {20386381, -0x1.5b3213266ecc936ap-30},
    {20997220, -0x1.393eeda293432ef6p-28}, {21604229, -0x1.0cb91d406db50240p-28}, {22207456, -0x1.d9b4a641184f8cf0p-29},
    {22806948, -0x1.810a5e1817fd3b7ep-28}, {23402750, 0x1.19dee9b9489e3b72p-28}, {23994909, -0x1.317990d43956fa5ep-29},
    {24583468, -0x1.60413106e404cabcp-28}, {25168470, 0x1.8b0e2a19575b04fap-29}, {25749959, 0x1.705912d25b325264p-29},
    {26327977, -0x1.b83a3dd2d352bea6p-28}, {26902564, -0x1.b8773432d124bc70p-28}, {27473761, -0x1.6027ebd8a0efca1ap-28},
    {28041608, -0x1.a0382dc796e36aaap-28}, {28606143, 0x1.ce20a829051bbe40p-28}, {29167407, -0x1.861bf3d52ef4c738p-28},
    {29725435, -0x1.6b5254c0c08d5a88p-29}, {30280265, 0x1.1d2c3e64ae851774p-29}, {30831934, 0x1.975077f1f5f0cc82p-33},
    {31380477, 0x1.108d9313aec65846p-28}, {31925930, 0x1.e754d20c519e12f4p-30}, {32468327, 0x1.9471103e8f00d41cp-29},
    {33007703, -0x1.cd3e4c4c79b39ffep-28}, {33544090, -0x1.5f0019518ce032f4p-28},
};

wide powl(wide x, wide y)
{
    if (!y || x == 1) return 1;
    if (NOT_A_NUMBER(x) || NOT_A_NUMBER(y)) return x + y;
    int whole = INFINITE(y) || to_integer(y) == y, odd = whole && !INFINITE(y) && __builtin_fabsl(y) < 0x1p64L && fmodl(y, 2) != 0;
    wide a = __builtin_fabsl(x), sign = NEGATIVE(x) && odd ? -1 : 1;
    if (INFINITE(y)) return a == 1 ? 1 : (a > 1) == (y > 0) ? INFINITY : 0;
    if (!a || INFINITE(a)) return sign * ((a == 0) == (y > 0) ? 0 : !a ? 1 / a : INFINITY);
    if (NEGATIVE(x) && !whole) return (x - x) / (x - x);
    if (a == 1) return sign;
    if (whole && __builtin_fabsl(y) <= 1024) {
        wide result = 1, part = a;
        for (unsigned n = (unsigned)__builtin_fabsl(y); n; n >>= 1) {
            if (n & 1) result *= part;
            if (n > 1) part *= part;
        }
        if (result && !INFINITE(result)) return sign * (y < 0 ? 1 / result : result);
    }
    if (__builtin_fabsl(y) > 0x1p80L) return sign * scale(1, (a > 1) == (y > 0) ? 20000 : -20000);
    int e;
    wide m = frexpl(a, &e);
    if (m < 0.70710678118654752440L) m *= 2, --e;
    int j = (int)lrintl(m * 128);
    if (j < 90) j = 90;
    wide c = j / 128.0L, first = e + logs[j - 90].n * 0x1p-26L, second = logs[j - 90].rest + y_log2_1(1, (m - c) / c);
    int shift;
    wide y1 = frexpl(y, &shift);
    y1 = scale(truncl(y1 * 0x1p24L), shift - 24);
    wide high = y1 * first, n = to_integer(high), low = (high - n) + ((y - y1) * first + y * second);
    if (__builtin_fabsl(high + low) > 20000) return sign * scale(1, high + low > 0 ? 20000 : -20000);
    wide more = to_integer(low);
    return sign * scale(power_less_one(low - more) + 1, n + more);
}

wide hypotl(wide x, wide y)
{
    x = __builtin_fabsl(x), y = __builtin_fabsl(y);
    if (INFINITE(x) || INFINITE(y)) return INFINITY;
    if (NOT_A_NUMBER(x) || NOT_A_NUMBER(y)) return x + y;
    if (x < y) {
        wide t = x;
        x = y, y = t;
    }
    if (!y) return x;
    int e;
    x = frexpl(x, &e);
    y = scale(y, -e);
    return scale(root(x * x + y * y), e);
}

wide cbrtl(wide x)
{
    int e;
    if (!x || NOT_A_NUMBER(x) || INFINITE(x)) return x;
    wide m = frexpl(x, &e);
    int rest = ((e % 3) + 3) % 3;
    m = scale(m, rest);
    wide r = cbrt((double)m);
    r -= (r * r * r - m) / (3 * r * r);
    r -= (r * r * r - m) / (3 * r * r);
    return scale(r, (e - rest) / 3);
}

/* The part of x beyond a multiple of pi / 2, and which multiple */
static wide quarter(wide x, unsigned *n)
{
    *n = 0;
    if (__builtin_fabsl(x) <= 0.78539816339744830962L) return x;
    wide k = to_integer(x * 0.63661977236758134308L);
    *n = (unsigned)(long)k & 3;
    x -= k * 0x1.921fb544p0L;
    x -= k * 0x1.0b4611a6p-34L;
    x -= k * 0x1.3198a2ep-69L;
    return x - k * 0x1.b839a252049c1114p-104L;
}

static inline wide sine(wide x)
{
    __asm__("fsin" : "+t"(x));
    return x;
}

static inline wide cosine(wide x)
{
    __asm__("fcos" : "+t"(x));
    return x;
}

static wide circle(wide x, unsigned n)
{
    wide result = n & 1 ? cosine(x) : sine(x);
    return n & 2 ? -result : result;
}

/* Far away the functions for double are exact enough to be better: x in two parts */
static int far_away(wide *x, double *s, double *c)
{
    if (!(__builtin_fabsl(*x) > 0x1p30L)) return 0;
    double high = (double)*x, low = (double)(*x - high);
    *s = sin(high) * cos(low) + cos(high) * sin(low);
    *c = cos(high) * cos(low) - sin(high) * sin(low);
    return __builtin_fabsl(*x) <= DBL_MAX;
}

wide sinl(wide x)
{
    unsigned n;
    double s, c;
    if (INFINITE(x) || NOT_A_NUMBER(x)) return x - x;
    if (far_away(&x, &s, &c)) return s;
    x = quarter(x, &n);
    return circle(x, n);
}

wide cosl(wide x)
{
    unsigned n;
    double s, c;
    if (INFINITE(x) || NOT_A_NUMBER(x)) return x - x;
    if (far_away(&x, &s, &c)) return c;
    x = quarter(x, &n);
    return circle(x, n + 1);
}

wide tanl(wide x)
{
    unsigned n;
    double s, c;
    if (INFINITE(x) || NOT_A_NUMBER(x)) return x - x;
    if (far_away(&x, &s, &c)) return (wide)s / c;
    x = quarter(x, &n);
    return n & 1 ? -cosine(x) / sine(x) : sine(x) / cosine(x);
}

wide atanl(wide x) { return angle(x, 1); }
wide atan2l(wide y, wide x) { return angle(y, x); }
wide asinl(wide x) { return angle(x, root((1 - x) * (1 + x))); }
wide acosl(wide x) { return angle(root((1 - x) * (1 + x)), x); }

wide sinhl(wide x)
{
    wide a = __builtin_fabsl(x);
    if (a > 11300) return copysignl(0.5L * expl(a / 2) * expl(a / 2), x);
    wide t = expm1l(a);
    return copysignl(0.5L * (t + t / (t + 1)), x);
}

wide coshl(wide x)
{
    wide a = __builtin_fabsl(x);
    if (a > 11300) return 0.5L * expl(a / 2) * expl(a / 2);
    wide t = expl(a);
    return 0.5L * t + 0.5L / t;
}

wide tanhl(wide x)
{
    if (NOT_A_NUMBER(x)) return x;
    wide a = __builtin_fabsl(x);
    if (a > 24) return copysignl(1, x);
    wide t = expm1l(2 * a);
    return copysignl(t / (t + 2), x);
}

wide asinhl(wide x)
{
    wide a = __builtin_fabsl(x);
    if (INFINITE(x) || NOT_A_NUMBER(x)) return x;
    return copysignl(a > 0x1p32L ? logl(a) + ln_of_2() : log1pl(a + a * a / (1 + root(a * a + 1))), x);
}
wide acoshl(wide x) { return x > 0x1p32L ? logl(x) + ln_of_2() : log1pl((x - 1) + root((x - 1) * (x + 1))); }
wide atanhl(wide x) { return copysignl(0.5L * log1pl(2 * __builtin_fabsl(x) / (1 - __builtin_fabsl(x))), x); }

/* a * b + c with the product in two exact parts */
wide fmal(wide a, wide b, wide c)
{
    wide p = a * b;
    if (NOT_A_NUMBER(p) || INFINITE(p) || INFINITE(c) || !p || __builtin_fabsl(a) > 0x1p8000L || __builtin_fabsl(b) > 0x1p8000L) return p + c;
    wide t = a * 0x1.00000001p32L, a1 = t - (t - a), a2 = a - a1;
    t = b * 0x1.00000001p32L;
    wide b1 = t - (t - b), b2 = b - b1, rest = ((a1 * b1 - p) + a1 * b2 + a2 * b1) + a2 * b2;
    wide s = p + c, back = s - p, lost = (p - (s - back)) + (c - back);
    return s + (lost + rest);
}

/* The environment, as the header of the SDK for Intel has it */

#define EVERY 0x3f

static unsigned status(void)
{
    unsigned short sw;
    __asm__ volatile("fnstsw %0" : "=a"(sw));
    return sw;
}

static unsigned vector_state(void)
{
    unsigned value;
    __asm__ volatile("stmxcsr %0" : "=m"(value));
    return value;
}

static void set_vector_state(unsigned value) { __asm__ volatile("ldmxcsr %0" : : "m"(value)); }

struct x87 {
    unsigned short control, a, status, b, tags, c;
    unsigned more[4];
};

static void change_flags(unsigned clear, unsigned set)
{
    struct x87 e;
    __asm__ volatile("fnstenv %0" : "=m"(e));
    e.status = (unsigned short)((e.status & ~clear) | set);
    __asm__ volatile("fldenv %0" : : "m"(e));
}

const fenv_t _FE_DFL_ENV = {0x37f, 0, 0x1f80, {0}};
const fenv_t _FE_DFL_DISABLE_SSE_DENORMS_ENV = {0x37f, 0, 0x9fc0, {0}};

int fegetround(void) { return control() & 0xc00; }

int fesetround(int mode)
{
    if (mode & ~0xc00) return mode & ~0xc00;
    set_control((unsigned short)((control() & ~0xc00) | mode));
    set_vector_state((vector_state() & ~0x6000u) | (unsigned)mode << 3);
    return 0;
}

int fetestexcept(int which) { return (int)((status() | vector_state()) & (unsigned)which & EVERY); }

int feclearexcept(int which)
{
    change_flags((unsigned)which & EVERY, 0);
    set_vector_state(vector_state() & ~((unsigned)which & EVERY));
    return 0;
}

static int raise(int which)
{
    change_flags(0, (unsigned)which & EVERY);
    set_vector_state(vector_state() | ((unsigned)which & EVERY));
    return 0;
}

int feraiseexcept(int which) { return raise(which & (FE_OVERFLOW | FE_UNDERFLOW) ? which | FE_INEXACT : which); }

int fegetexceptflag(fexcept_t *out, int which)
{
    *out = (fexcept_t)fetestexcept(which);
    return 0;
}

int fesetexceptflag(const fexcept_t *from, int which)
{
    feclearexcept(which);
    return raise(*from & which);
}

int fegetenv(fenv_t *e)
{
    *e = (fenv_t){.__control = control(), .__status = (unsigned short)status(), .__mxcsr = vector_state()};
    return 0;
}

int fesetenv(const fenv_t *e)
{
    set_control(e->__control);
    change_flags(EVERY, e->__status & EVERY);
    set_vector_state(e->__mxcsr);
    return 0;
}

int feholdexcept(fenv_t *e)
{
    fegetenv(e);
    feclearexcept(EVERY);
    set_control(control() | EVERY);
    set_vector_state(vector_state() | EVERY << 7);
    return 0;
}

int feupdateenv(const fenv_t *e)
{
    int raised = fetestexcept(EVERY);
    fesetenv(e);
    return raise(raised);
}

int fegetexcept(void) { return ~control() & EVERY; }

int fesetexcept(int which)
{
    int before = fegetexcept();
    set_control((unsigned short)((control() | EVERY) & ~(which & EVERY)));
    set_vector_state((vector_state() | EVERY << 7) & ~((unsigned)(which & EVERY) << 7));
    return before;
}

/* Old names */

double drem(double x, double y) { return remainder(x, y); }
double gamma(double x) { return tgamma(x); }
double nextafterd(double x, double y) { return nextafter(x, y); }
double significand(double x)
{
    int e;
    return isfinite(x) && x ? 2 * frexp(x, &e) : x;
}
int matherr(void) { return 0; }
int finite(double x) { return isfinite(x); }
double __inf(void) { return INFINITY; }
float __inff(void) { return INFINITY; }
wide __infl(void) { return INFINITY; }
float __nan(void) { return NAN; }
int __isnan(wide x) { return NOT_A_NUMBER(x); }
int __isinf(wide x) { return INFINITE(x) != 0; }
int __isfinite(wide x) { return !NOT_A_NUMBER(x) && !INFINITE(x); }
int __isnormal(wide x) { return __isfinite(x) && __builtin_fabsl(x) >= LDBL_MIN; }
int __signbit(wide x) { return NEGATIVE(x) != 0; }
int __fpclassify(wide x) { return NOT_A_NUMBER(x) ? FP_NAN : INFINITE(x) ? FP_INFINITE : !x ? FP_ZERO : __isnormal(x) ? FP_NORMAL : FP_SUBNORMAL; }
int __fpclassifyl(wide x) { return __fpclassify(x); }
int __isnanl(wide x) { return __isnan(x); }
int __isinfl(wide x) { return __isinf(x); }
int __isfinitel(wide x) { return __isfinite(x); }
int __isnormall(wide x) { return __isnormal(x); }
int __signbitl(wide x) { return __signbit(x); }
