// framework: Accelerate
// target: 10.9
// vfp.h, the vForce of 10.7, filters of several channels, sums of matrices and integrals.
#include <Accelerate/Accelerate.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

typedef float four __attribute__((vector_size(16)));
typedef int ints __attribute__((vector_size(16)));

static void show(const char *what, four v)
{
    float f[4];
    memcpy(f, &v, 16);
    printf("%s %.5g %.5g %.5g %.5g\n", what, f[0], f[1], f[2], f[3]);
}

static void show_ints(const char *what, ints v)
{
    int f[4];
    memcpy(f, &v, 16);
    printf("%s %d %d %d %d\n", what, f[0], f[1], f[2], f[3]);
}

static void show_doubles(const char *what, const double *f)
{
    printf("%s %.12g %.12g %.12g\n", what, f[0], f[1], f[2]);
}

static void show_floats(const char *what, const float *f, int n)
{
    printf("%s", what);
    for (int k = 0; k < n; ++k) printf(" %.5g", f[k]);
    printf("\n");
}

static void vectors(void)
{
    const four small = {0.25f, -0.5f, 0.75f, 0.125f}, big = {1.5f, 2.5f, 7.25f, 100}, mixed = {-1.5f, 2.5f, -7.25f, 3.75f};
#define ONE(name, x) show(#name, (four)name(x));
    ONE(vceilf, mixed) ONE(vfloorf, mixed) ONE(vtruncf, mixed) ONE(vnintf, mixed) ONE(vfabf, mixed) ONE(vfabsf, mixed)
    ONE(vexpf, small) ONE(vexp2f, mixed) ONE(vexpm1f, small) ONE(vlogf, big) ONE(vlog2f, big) ONE(vlog10f, big)
    ONE(vlog1pf, big) ONE(vlogbf, big) ONE(vsinf, mixed) ONE(vcosf, mixed) ONE(vtanf, mixed) ONE(vsinpif, small)
    ONE(vcospif, small) ONE(vtanpif, ((four){0.25f, -0.25f, 0.125f, 1})) ONE(vasinf, small) ONE(vacosf, small) ONE(vatanf, small)
    ONE(vsinhf, small) ONE(vcoshf, small) ONE(vtanhf, small) ONE(vasinhf, small) ONE(vacoshf, big) ONE(vatanhf, small)
    ONE(vrecf, big) ONE(vsqrtf, big) ONE(vrsqrtf, big)
#define TWO(name, x, y) show(#name, (four)name(x, y));
    TWO(vatan2f, mixed, small) TWO(vdivf, mixed, big) TWO(vfmodf, mixed, big)
    show("vremainderf", (four)vremainderf(mixed, big) + (four){0});
    TWO(vcopysignf, big, mixed) TWO(vpowf, big, small)
    TWO(vscalbf, big, ((vSInt32){1, -1, 3, 0})) TWO(vipowf, big, ((vSInt32){2, -1, 3, 0}))
    const four next = (four)vnextafterf(big, small);
    show("vnextafterf", (next - big) * 1e6f);
    vFloat sine;
    show("vsincosf", (four)vsincosf(mixed, &sine));
    show("sine", (four)sine);
    vUInt32 quotient;
    show("vremquof", (four)vremquof(mixed, (four){1, 2, 3, -1}, &quotient));
    show_ints("quotient", (ints)quotient);
    show_ints("vsignbitf", (ints)vsignbitf(mixed));
    uint32_t table[5] = {10, 11, 12, 13, 14};
    show_ints("vtablelookup", (ints)vtablelookup((vSInt32){4, 0, 2, 1}, table));
}

static void arrays(void)
{
    const int n = 3;
    const float f[3] = {0.25f, 0.5f, 8};
    const double x[3] = {0.25, 0.5, 8}, y[3] = {3, -0.3, 2.5};
    float g[3];
    double z[3];
#define A(name) name(g, f, &n); show_floats(#name, g, 3);
    A(vvcbrtf) A(vvexp2f) A(vvlog2f) A(vvfabsf) A(vvsinpif) A(vvcospif)
#undef A
#define A(name) name(z, x, &n); show_doubles(#name, z);
    A(vvcbrt) A(vvexp2) A(vvexpm1) A(vvlog1p) A(vvlog2) A(vvlogb) A(vvfabs) A(vvsinpi) A(vvcospi)
#undef A
#define A(name) name(z, y, x, &n); show_doubles(#name, z);
    A(vvfmod) A(vvremainder) A(vvcopysign)
    vvnextafter(z, x, y, &n);
    printf("vvnextafter %d %d %d\n", z[0] > x[0], z[1] < x[1], z[2] < x[2]);
    const double power = 2;
    vvpows(z, &power, x, &n);
    show_doubles("vvpows", z);
    vvpowsf(g, &(float){3}, f, &n);
    show_floats("vvpowsf", g, 3);
    const int one = 1;
    vvtanpif(g, f, &one);
    vvtanpi(z, x, &one);
    printf("tangents %.5g %.5g\n", g[0], z[0]);
}

static void filters(void)
{
    /* two channels with one section each: a delay of one sample and half of the sample */
    const double coefficients[10] = {0, 1, 0, 0, 0, 0.5, 0, 0, 0, 0};
    float left[4] = {1, 2, 3, 4}, right[4] = {10, 20, 30, 40}, out[2][4];
    const float *in[2] = {left, right};
    float *to[2] = {out[0], out[1]};
    void *s = vDSP_biquadm_CreateSetup(coefficients, 1, 2);
    void *t = vDSP_biquadm_CreateSetup(coefficients, 1, 2);
    printf("setups %d %d\n", !!s, !!t);
    vDSP_biquadm(s, in, 1, to, 1, 4);
    show_floats("left", out[0], 4);
    show_floats("right", out[1], 4);
    vDSP_biquadm_CopyState(t, s);
    vDSP_biquadm(t, in, 1, to, 1, 4);
    show_floats("with the state of the first", out[0], 4);
    vDSP_biquadm_ResetState(s);
    vDSP_biquadm(s, in, 1, to, 1, 4);
    show_floats("after a reset", out[0], 4);
    vDSP_biquadm_SetCoefficientsDouble(s, (double[5]){3, 0, 0, 0, 0}, 0, 0, 1, 1);
    vDSP_biquadm_SetCoefficientsSingle(s, (float[5]){0.25f, 0, 0, 0, 0}, 0, 1, 1, 1);
    vDSP_biquadm(s, in, 1, to, 1, 4);
    show_floats("three times", out[0] + 1, 3);
    show_floats("a quarter", out[1] + 1, 3);
    vDSP_biquadm_SetTargetsDouble(s, (double[5]){5, 0, 0, 0, 0}, 0.0f, 0.1f, 0, 0, 1, 1);
    vDSP_biquadm_SetTargetsSingle(s, (float[5]){2, 0, 0, 0, 0}, 0.0f, 0.1f, 0, 1, 1, 1);
    for (int k = 0; k < 8; ++k) vDSP_biquadm(s, in, 1, to, 1, 4);
    show_floats("five times", out[0], 4);
    show_floats("twice", out[1], 4);
    vDSP_biquadm_SetActiveFilters(s, (_Bool[2]){0, 0});
    vDSP_biquadm(s, in, 1, to, 1, 4);
    show_floats("not filtered", out[0], 4);
    vDSP_biquadm_DestroySetup(s);
    vDSP_biquadm_DestroySetup(t);

    double dl[3] = {1, 2, 3}, dr[3] = {4, 5, 6}, dout[2][3];
    const double *din[2] = {dl, dr};
    double *dto[2] = {dout[0], dout[1]};
    void *a = vDSP_biquadm_CreateSetupD(coefficients, 1, 2), *b = vDSP_biquadm_CreateSetupD(coefficients, 1, 2);
    vDSP_biquadmD(a, din, 1, dto, 1, 3);
    show_doubles("double left", dout[0]);
    show_doubles("double right", dout[1]);
    vDSP_biquadm_CopyStateD(b, a);
    vDSP_biquadmD(b, din, 1, dto, 1, 3);
    show_doubles("copied", dout[0]);
    vDSP_biquadm_ResetStateD(b);
    vDSP_biquadmD(b, din, 1, dto, 1, 3);
    show_doubles("reset", dout[0]);
    vDSP_biquadm_DestroySetupD(a);
    vDSP_biquadm_DestroySetupD(b);
}

static int asked;
static void square(void *arg, size_t n, const double *x, double *y)
{
    ++asked;
    for (size_t k = 0; k < n; ++k) y[k] = *(double *)arg * x[k] * x[k];
}

static void bell(void *arg, size_t n, const double *x, double *y)
{
    (void)arg;
    for (size_t k = 0; k < n; ++k) y[k] = exp(-x[k] * x[k]);
}

int main(void)
{
    vectors();
    arrays();
    filters();

    const float a[6] = {1, 2, 3, 4, 5, 6}, b[6] = {10, 40, 20, 50, 30, 60};
    float sum[6];
    appleblas_sgeadd(CblasRowMajor, CblasNoTrans, CblasTrans, 2, 3, 2, a, 3, 1, b, 2, sum, 3);
    show_floats("sum", sum, 6);
    double dsum[3];
    appleblas_dgeadd(CblasRowMajor, CblasNoTrans, CblasNoTrans, 1, 3, 0.5, (double[3]){1, 2, 3}, 3, 2, (double[3]){1, 1, 1}, 3, dsum, 3);
    show_doubles("double sum", dsum);

    double factor = 3, error = -1;
    int status = 77;
    quadrature_integrate_function f = {square, &factor};
    quadrature_integrate_options options = {2, 1e-9, 1e-9, 0, 20};
    printf("%.9g", quadrature_integrate(&f, 0, 2, &options, (void *)&status, &error, 0, NULL));
    printf(" %d %d %d\n", (int)status, asked > 0, error >= 0 && error < 1e-6);
    f.fun = bell;
    printf("%.9g\n", quadrature_integrate(&f, -INFINITY, INFINITY, &options, NULL, NULL, 0, NULL));
    options.integrator = 0;
    char room[1024];
    printf("%.9g\n", quadrature_integrate(&f, 0, 1, &options, NULL, NULL, sizeof(room), room));
    return 0;
}
