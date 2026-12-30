// framework: Accelerate
// target: 10.9
// LAPACK, the Fortran names of the BLAS, and what vDSP gained from Mac OS X 10.7 on.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if __LP64__
typedef long stride_t;
typedef unsigned long count_t;
#else
typedef long stride_t;
typedef unsigned long count_t;
#endif
typedef struct { float *re, *im; } split_t;

int dgesv_(int *n, int *nrhs, double *a, int *lda, int *pivots, double *b, int *ldb, int *info);
int ssyev_(char *jobz, char *uplo, int *n, float *a, int *lda, float *w, float *work, int *lwork, int *info);
int dgesvd_(char *jobu, char *jobvt, int *m, int *n, double *a, int *lda, double *s, double *u, int *ldu, double *vt, int *ldvt, double *work, int *lwork, int *info);
int dgees_(char *jobvs, char *sort, int (*choose)(double *, double *), int *n, double *a, int *lda, int *sdim, double *wr, double *wi, double *vs, int *ldvs, double *work, int *lwork, int *bwork, int *info);
double dlange_(char *norm, int *m, int *n, double *a, int *lda, double *work);
double slamch_(char *what);
int dgemm_(char *ta, char *tb, int *m, int *n, int *k, double *alpha, double *a, int *lda, double *b, int *ldb, double *beta, double *c, int *ldc);
double sdot_(int *n, float *x, int *incx, float *y, int *incy);
int isamax_(int *n, float *x, int *incx);
int idamax_(int *n, double *x, int *incx);
double dcabs1_(double *z);
int lsame_(char *a, char *b);
int disnan_(double *x);
int ilaenv_(int *what, char *name, char *options, int *n1, int *n2, int *n3, int *n4, int name_length, int options_length);
int xerbla_(char *name, int *argument);

void *vDSP_biquad_CreateSetup(const double *coefficients, count_t sections);
void vDSP_biquad_DestroySetup(void *setup);
void vDSP_biquad(const void *setup, float *delay, const float *x, stride_t ix, float *y, stride_t iy, count_t n);
void vDSP_sve_svesq(const float *a, stride_t ia, float *sum, float *squares, count_t n);
void vDSP_normalize(const float *a, stride_t ia, float *c, stride_t ic, float *mean, float *deviation, count_t n);
void vDSP_vrampmul(const float *i, stride_t is, float *start, const float *step, float *o, stride_t os, count_t n);
void vDSP_vrampmul2(const float *i0, const float *i1, stride_t is, float *start, const float *step, float *o0, float *o1, stride_t os, count_t n);
void vDSP_dotpr2(const float *a0, stride_t a0s, const float *a1, stride_t a1s, const float *b, stride_t bs, float *c0, float *c1, count_t n);
void vDSP_vaddsub(const float *i0, stride_t i0s, const float *i1, stride_t i1s, float *o0, stride_t o0s, float *o1, stride_t o1s, count_t n);
void vDSP_zvma(const split_t *a, stride_t ia, const split_t *b, stride_t ib, const split_t *c, stride_t ic, const split_t *d, stride_t id, count_t n);
void vDSP_vsmsma(const float *a, stride_t ia, const float *b, const float *c, stride_t ic, const float *d, float *e, stride_t ie, count_t n);
void *vDSP_DCT_CreateSetup(void *previous, count_t length, int type);
void vDSP_DCT_Execute(const void *setup, const float *input, float *output);
void vDSP_DFT_DestroySetup(void *setup);
void *vDSP_DFT_zop_CreateSetup(void *previous, count_t length, int direction);
void vDSP_DFT_Execute(const void *setup, const float *ir, const float *ii, float *or, float *oi);
void vDSP_vaddi(const int *a, stride_t ia, const int *b, stride_t ib, int *c, stride_t ic, count_t n);

static int asked;
static int negative(double *re, double *im)
{
    ++asked;
    return *re < 0;
}

static void show(const char *what, const float *x, int n)
{
    printf("%s", what);
    for (int k = 0; k < n; ++k) printf(" %.3f", fabsf(x[k]) < 0.0005f ? 0 : x[k]);
    printf("\n");
}

int main(void)
{
    int n = 3, one = 1, info = -1, pivots[3], lwork = 100, two = 2;
    double a[9] = {2, 1, 1, 1, 3, 2, 1, 0, 0}, b[3] = {4, 5, 6}, work[100];
    dgesv_(&n, &one, a, &n, pivots, b, &n, &info);
    printf("solved %d: %.3f %.3f %.3f, pivot %d\n", info, b[0], b[1], b[2], pivots[0]);
    float s[4] = {2, 1, 1, 2}, w[2], swork[100];
    ssyev_("V", "U", &two, s, &two, w, swork, &lwork, &info);
    printf("eigenvalues %d: %.3f %.3f\n", info, w[0], w[1]);
    double m[6] = {3, 0, 0, 0, 4, 0}, sv[2], u[9], vt[4];
    dgesvd_("A", "A", &n, &two, m, &n, sv, u, &n, vt, &two, work, &lwork, &info);
    printf("singular values %d: %.3f %.3f\n", info, sv[0], sv[1]);
    double d[9] = {1, 0, 0, 5, -2, 0, 7, 3, -4}, re[3], im[3], vs[9];
    int moved = 0, flags[3];
    dgees_("V", "S", negative, &n, d, &n, &moved, re, im, vs, &n, work, &lwork, flags, &info);
    printf("ordered %d: %d first, asked %d, %.1f %.1f %.1f\n", info, moved, asked >= 3, re[0], re[1], re[2]);
    double q[4] = {1, -2, 3, 4};
    printf("norm %.3f, machine %d\n", dlange_("1", &two, &two, q, &two, work), slamch_("E") > 0 && slamch_("E") < 1e-6);
    double alpha = 2, beta = 0, r[4] = {9, 9, 9, 9}, unit[4] = {1, 0, 0, 1};
    dgemm_("T", "N", &two, &two, &two, &alpha, q, &two, unit, &two, &beta, r, &two);
    float x[4] = {1, 2, 3, 4}, y[4] = {4, 3, 2, 1};
    int four = 4;
    printf("product %.0f %.0f %.0f %.0f, dot %.1f\n", r[0], r[1], r[2], r[3], sdot_(&four, x, &one, y, &one));

    const double coefficients[5] = {0.5, 0.5, 0, 0, 0};
    float delay[4] = {0}, in[8] = {1, 1, 2, 2, 3, 3, 4, 4}, out[32], out2[32];
    void *setup = vDSP_biquad_CreateSetup(coefficients, 1);
    vDSP_biquad(setup, delay, in, 1, out, 1, 8);
    vDSP_biquad_DestroySetup(setup);
    show("filtered", out, 8);
    float sum, squares, mean, deviation, start = 0, start2 = 1, step = 0.25f, c0, c1;
    vDSP_sve_svesq(in, 1, &sum, &squares, 8);
    vDSP_normalize(in, 1, out, 1, &mean, &deviation, 8);
    printf("sum %.1f %.1f, mean %.3f %.3f\n", sum, squares, mean, deviation);
    show("normal", out, 8);
    vDSP_vrampmul(in, 1, &start, &step, out, 1, 8);
    show("ramp", out, 8);
    vDSP_vrampmul2(in, in + 4, 1, &start2, &step, out, out2, 1, 4);
    printf("ramps end at %.2f %.2f\n", start, start2);
    show("ramp 2", out2, 4);
    vDSP_dotpr2(in, 1, in + 4, 1, x, 1, &c0, &c1, 4);
    printf("dots %.1f %.1f\n", c0, c1);
    vDSP_vaddsub(x, 1, y, 1, out, 1, out2, 1, 4);
    show("sums", out, 4);
    show("differences", out2, 4);
    split_t z = {x, y}, o = {out, out2};
    vDSP_zvma(&z, 1, &z, 1, &z, 1, &o, 1, 4);
    show("complex", out, 4);
    vDSP_vsmsma(x, 1, &step, y, 1, &start2, out, 1, 4);
    show("scaled", out, 4);
    float *ordered = calloc(4, 16 * sizeof(float));
    for (int k = 0; k < 16; ++k) ordered[k] = (float)(k % 4);
    setup = vDSP_DCT_CreateSetup(NULL, 16, 2);
    vDSP_DCT_Execute(setup, ordered, ordered + 16);
    show("cosines", ordered + 16, 8);
    vDSP_DFT_DestroySetup(setup);
    memset(ordered + 16, 0, 16 * sizeof(float));
    setup = vDSP_DFT_zop_CreateSetup(NULL, 16, 1);
    vDSP_DFT_Execute(setup, ordered, ordered + 16, ordered + 32, ordered + 48);
    show("frequencies", ordered + 32, 8);
    vDSP_DFT_DestroySetup(setup);
    free(ordered);
    int i1[3] = {1, 2, 3}, i2[3] = {10, 20, 30}, i3[3];
    vDSP_vaddi(i1, 1, i2, 1, i3, 1, 3);
    printf("integers %d %d %d\n", i3[0], i3[1], i3[2]);

    float peaks[4] = {1, 2, -9, 3};
    double deep[4] = {1, 2, -9, 3}, pair[2] = {3, -4}, not = NAN;
    int hundred = 100, unused = -1, block = 1;
    printf("largest %d %d, size %.1f\n", isamax_(&four, peaks, &one), idamax_(&four, deep, &one), dcabs1_(pair));
    printf("letters %d %d, not a number %d %d\n", lsame_("a", "A"), lsame_("a", "b"), disnan_(&not), disnan_(deep));
    printf("block %d\n", ilaenv_(&block, "DGETRF", " ", &hundred, &hundred, &unused, &unused, 6, 1) > 1);
    fflush(stdout);
    xerbla_("DGESV ", &n);
    return 0;
}
