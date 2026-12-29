/* vDSP, vForce and CBLAS against plain loops */
#include <math.h>
#include <stdio.h>
#include <string.h>

typedef struct { float *realp, *imagp; } Split;
extern void conv(const float *, long, const float *, long, float *, long, unsigned long, unsigned long);
extern void vDSP_blkman_window(float *, unsigned long, int);
extern void vDSP_sve(const float *, long, float *, unsigned long);
extern void vDSP_sveD(const double *, long, double *, unsigned long);
extern void vDSP_maxvi(const float *, long, float *, unsigned long *, unsigned long);
extern void vDSP_vsma(const float *, long, const float *, const float *, long, float *, long, unsigned long);
extern void vDSP_vsub(const float *, long, const float *, long, float *, long, unsigned long);
extern void vDSP_zvmul(const Split *, long, const Split *, long, const Split *, long, unsigned long, int);
extern void vDSP_vfixr16(const float *, long, short *, long, unsigned long);
extern void vDSP_vgathra(const float **, long, float *, long, unsigned long);
extern void vvsqrtf(float *, const float *, const int *);
extern void vvsincos(double *, double *, const double *, const int *);
extern void vvfabf(float *, const float *, const int *);
extern float cblas_sdot(int, const float *, int, const float *, int);
extern double cblas_dnrm2(int, const double *, int);
extern int cblas_isamax(int, const float *, int);
extern void cblas_sgemm(int, int, int, int, int, int, float, const float *, int, const float *, int, float, float *, int);

static int near(double a, double b) { return fabs(a - b) < 1e-4; }

int main(void)
{
    enum { N = 64 };
    float a[N], b[N], out[N], value;
    for (int k = 0; k < N; ++k) {
        a[k] = sinf(k * 0.37f) * 5;
        b[k] = cosf(k * 0.21f) * 3;
    }

    int right = 1;
    conv(a, 1, b, 1, out, 1, 32, 16);
    for (int n = 0; n < 32; ++n) {
        double sum = 0;
        for (int p = 0; p < 16; ++p) sum += a[n + p] * b[p];
        right &= near(out[n], sum);
    }
    printf("correlation %d\n", right);
    right = 1;
    conv(a, 1, b + 15, -1, out, 1, 32, 16);
    for (int n = 0; n < 32; ++n) {
        double sum = 0;
        for (int p = 0; p < 16; ++p) sum += a[n + p] * b[15 - p];
        right &= near(out[n], sum);
    }
    printf("convolution %d\n", right);

    vDSP_blkman_window(out, 8, 0);
    printf("window");
    for (int k = 0; k < 8; ++k) printf(" %.4f", fabs(out[k]));
    printf("\n");

    double sum = 0, wide[4] = {1.5, 2.5, -8, 3}, total, sine[2], cosine[2];
    for (int k = 0; k < N; k += 2) sum += a[k];
    vDSP_sve(a, 2, &value, N / 2);
    vDSP_sveD(wide, 1, &total, 4);
    printf("sums %d %.1f\n", near(value, sum), total);

    float list[6] = {1, 9, -20, 9, 4, 2};
    unsigned long guard[3] = {7, 7, 7};
    vDSP_maxvi(list, 1, &value, &guard[1], 6);
    printf("largest %.0f at %lu, beside it %lu %lu\n", value, guard[1], guard[0], guard[2]);

    float factor = -2, one[3] = {1, 2, 3}, two[3] = {10, 20, 30}, three[3];
    vDSP_vsma(one, 1, &factor, two, 1, three, 1, 3);
    printf("multiply and add %.0f %.0f %.0f\n", three[0], three[1], three[2]);
    vDSP_vsub(one, 1, two, 1, three, 1, 3);
    printf("subtract %.0f %.0f %.0f\n", three[0], three[1], three[2]);

    float re[2] = {1, 2}, im[2] = {3, -1}, re2[2] = {2, 0}, im2[2] = {1, 5}, re3[2], im3[2];
    Split x = {re, im}, y = {re2, im2}, z = {re3, im3};
    vDSP_zvmul(&x, 1, &y, 1, &z, 1, 2, 1);
    printf("complex %.0f%+.0fi %.0f%+.0fi\n", re3[0], im3[0], re3[1], im3[1]);

    short whole[4];
    float parts[4] = {1.4f, 1.6f, -2.7f, 300.2f};
    vDSP_vfixr16(parts, 1, whole, 1, 4);
    printf("rounded %d %d %d %d\n", whole[0], whole[1], whole[2], whole[3]);

    const float *places[3] = {&two[2], &one[0], &two[1]};
    vDSP_vgathra(places, 1, three, 1, 3);
    printf("gathered %.0f %.0f %.0f\n", three[0], three[1], three[2]);

    int three_of = 3, two_of = 2;
    float squares[3] = {4, 9, 2.25f};
    vvsqrtf(three, squares, &three_of);
    printf("roots %.2f %.2f %.2f\n", three[0], three[1], three[2]);
    vvsincos(sine, cosine, wide, &two_of);
    printf("sine and cosine %d\n", near(sine[1], sin(2.5)) && near(cosine[0], cos(1.5)));
    vvfabf(parts, parts, &three_of);
    printf("absolute %.1f %.1f\n", parts[2], parts[3]);

    printf("dot %.0f, length %.4f, largest at %d\n", cblas_sdot(3, one, 1, two, 1), cblas_dnrm2(4, wide, 1), cblas_isamax(6, list, 1));
    float left[4] = {1, 2, 3, 4}, with[4] = {5, 6, 7, 8}, product[4] = {1, 1, 1, 1};
    cblas_sgemm(101, 111, 112, 2, 2, 2, 2, left, 2, with, 2, 10, product, 2);
    printf("matrix %.0f %.0f %.0f %.0f\n", product[0], product[1], product[2], product[3]);
    return 0;
}
