/* vfp.h of Accelerate: one function of four floats at a time. The arrays of vForce do the work. */
#include <math.h>
#include <stdint.h>
#include <xmmintrin.h>

typedef __m128 vFloat;
typedef __m128i vSInt32, vUInt32;

union four {
    vFloat v;
    vUInt32 u;
    float f[4];
    int32_t i[4];
    uint32_t w[4];
};

static const int four = 4;

#define ONE(name, array) \
    void array(float *, const float *, const int *); \
    vFloat name(vFloat x) \
    { \
        union four in = {x}, out; \
        array(out.f, in.f, &four); \
        return out.v; \
    }
#define TWO(name, array, first, second) \
    void array(float *, const float *, const float *, const int *); \
    vFloat name(vFloat x, vFloat y) \
    { \
        union four a = {x}, b = {y}, out; \
        array(out.f, first.f, second.f, &four); \
        return out.v; \
    }

ONE(vceilf, vvceilf)
ONE(vfloorf, vvfloorf)
ONE(vtruncf, vvintf)
ONE(vnintf, vvnintf)
ONE(vexpf, vvexpf)
ONE(vexp2f, vvexp2f)
ONE(vexpm1f, vvexpm1f)
ONE(vlogf, vvlogf)
ONE(vlog2f, vvlog2f)
ONE(vlog10f, vvlog10f)
ONE(vlog1pf, vvlog1pf)
ONE(vlogbf, vvlogbf)
ONE(vsinf, vvsinf)
ONE(vcosf, vvcosf)
ONE(vtanf, vvtanf)
ONE(vsinpif, vvsinpif)
ONE(vcospif, vvcospif)
ONE(vtanpif, vvtanpif)
ONE(vasinf, vvasinf)
ONE(vacosf, vvacosf)
ONE(vatanf, vvatanf)
ONE(vsinhf, vvsinhf)
ONE(vcoshf, vvcoshf)
ONE(vtanhf, vvtanhf)
ONE(vasinhf, vvasinhf)
ONE(vacoshf, vvacoshf)
ONE(vatanhf, vvatanhf)
ONE(vrecf, vvrecf)
ONE(vsqrtf, vvsqrtf)
ONE(vrsqrtf, vvrsqrtf)
TWO(vatan2f, vvatan2f, a, b)
TWO(vdivf, vvdivf, a, b)
TWO(vfmodf, vvfmodf, a, b)
TWO(vremainderf, vvremainderf, a, b)
TWO(vcopysignf, vvcopysignf, a, b)
TWO(vnextafterf, vvnextafterf, a, b)
TWO(vpowf, vvpowf, b, a) /* the exponents come first there */

vFloat vfabsf(vFloat x)
{
    union four v = {x};
    for (int k = 0; k < 4; ++k) v.w[k] &= 0x7fffffff;
    return v.v;
}

vFloat vfabf(vFloat x) { return vfabsf(x); }

vFloat vsincosf(vFloat x, vFloat *sine)
{
    *sine = vsinf(x);
    return vcosf(x);
}

vFloat vscalbf(vFloat x, vSInt32 powers)
{
    union four v = {x}, n;
    n.u = powers;
    for (int k = 0; k < 4; ++k) v.f[k] = scalbnf(v.f[k], n.i[k]);
    return v.v;
}

vFloat vipowf(vFloat x, vSInt32 powers)
{
    union four v = {x}, n;
    n.u = powers;
    for (int k = 0; k < 4; ++k) v.f[k] = (float)pow(v.f[k], n.i[k]);
    return v.v;
}

/* the quotient's sign and its last seven bits */
vFloat vremquof(vFloat x, vFloat y, vUInt32 *quotients)
{
    union four a = {x}, b = {y}, q;
    for (int k = 0; k < 4; ++k) {
        int whole;
        a.f[k] = remquof(a.f[k], b.f[k], &whole);
        q.i[k] = whole < 0 ? -(-whole & 127) : whole & 127;
    }
    *quotients = q.u;
    return a.v;
}

vUInt32 vsignbitf(vFloat x)
{
    union four v = {x};
    for (int k = 0; k < 4; ++k) v.w[k] >>= 31;
    return v.u;
}

vUInt32 vclassifyf(vFloat x)
{
    union four v = {x};
    for (int k = 0; k < 4; ++k) v.i[k] = fpclassify(v.f[k]);
    return v.u;
}

vUInt32 vtablelookup(vSInt32 indexes, uint32_t *table)
{
    union four v;
    v.u = indexes;
    for (int k = 0; k < 4; ++k) v.w[k] = table[v.i[k]];
    return v.u;
}
