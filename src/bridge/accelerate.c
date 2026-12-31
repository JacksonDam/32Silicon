#include "bridge.h"
#include "handles.h"
#include "../log.h"

#include <Accelerate/Accelerate.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

static DSPSplitComplex split(uint32_t guest)
{
    DSPSplitComplex s = {gp(gr32(guest)), gp(gr32(guest + 4))};
    return s;
}

static DSPDoubleSplitComplex split_double(uint32_t guest)
{
    DSPDoubleSplitComplex s = {gp(gr32(guest)), gp(gr32(guest + 4))};
    return s;
}

static vDSP_Stride stride(uint32_t value)
{
    return (vDSP_Stride)(int32_t)value;
}

BRIDGE(b_create_fftsetup)
{
    FFTSetup setup = vDSP_create_fftsetup(A(c, 0), (FFTRadix)(int32_t)A(c, 1));
    R32(c, setup ? handle_for_opaque(setup) : 0);
}

BRIDGE(b_destroy_fftsetup)
{
    FFTSetup setup = handle_host(A(c, 0));
    if (!setup) return;
    handle_drop(A(c, 0));
    vDSP_destroy_fftsetup(setup);
}

BRIDGE(b_create_fftsetupD)
{
    FFTSetupD setup = vDSP_create_fftsetupD(A(c, 0), (FFTRadix)(int32_t)A(c, 1));
    R32(c, setup ? handle_for_opaque(setup) : 0);
}

BRIDGE(b_destroy_fftsetupD)
{
    FFTSetupD setup = handle_host(A(c, 0));
    if (!setup) return;
    handle_drop(A(c, 0));
    vDSP_destroy_fftsetupD(setup);
}

BRIDGE(b_vgathra)
{
    for (uint32_t k = 0; k < A(c, 4); ++k)
        gw32(A(c, 2) + k * A(c, 3) * 4, gr32(gr32(A(c, 0) + k * A(c, 1) * 4)));
}

BRIDGE(b_vgathraD)
{
    for (uint32_t k = 0; k < A(c, 4); ++k)
        gw64(A(c, 2) + k * A(c, 3) * 8, gr64(gr32(A(c, 0) + k * A(c, 1) * 4)));
}

BRIDGE(b_vvfabf) { vvfabsf(gp(A(c, 0)), gp(A(c, 1)), gp(A(c, 2))); }

/* filters for several channels at once: the arrays of channels hold the program's pointers */
struct biquads {
    vDSP_biquadm_Setup one;
    vDSP_biquadm_SetupD two;
    uint32_t channels;
};

static struct biquads *biquads(uint32_t handle) { return handle_is_opaque(handle) ? handle_host(handle) : NULL; }

static void biquads_made(struct gcall *c, vDSP_biquadm_Setup one, vDSP_biquadm_SetupD two)
{
    struct biquads *b = one || two ? calloc(1, sizeof(*b)) : NULL;
    if (b) *b = (struct biquads){one, two, A(c, 2)};
    R32(c, b ? handle_for_opaque(b) : 0);
}

BRIDGE(b_vDSP_biquadm_CreateSetup) { biquads_made(c, vDSP_biquadm_CreateSetup(gp(A(c, 0)), A(c, 1), A(c, 2)), NULL); }
BRIDGE(b_vDSP_biquadm_CreateSetupD) { biquads_made(c, NULL, vDSP_biquadm_CreateSetupD(gp(A(c, 0)), A(c, 1), A(c, 2))); }

BRIDGE(b_vDSP_biquadm_DestroySetup)
{
    struct biquads *b = biquads(A(c, 0));
    if (!b) return;
    handle_drop(A(c, 0));
    if (b->one) vDSP_biquadm_DestroySetup(b->one);
    if (b->two) vDSP_biquadm_DestroySetupD(b->two);
    free(b);
}

BRIDGE(b_vDSP_biquadm_CopyState)
{
    struct biquads *to = biquads(A(c, 0)), *from = biquads(A(c, 1));
    if (!to || !from) return;
    if (to->one && from->one) vDSP_biquadm_CopyState(to->one, from->one);
    if (to->two && from->two) vDSP_biquadm_CopyStateD(to->two, from->two);
}

BRIDGE(b_vDSP_biquadm_ResetState)
{
    struct biquads *b = biquads(A(c, 0));
    if (b && b->one) vDSP_biquadm_ResetState(b->one);
    if (b && b->two) vDSP_biquadm_ResetStateD(b->two);
}

BRIDGE(b_vDSP_biquadm)
{
    struct biquads *b = biquads(A(c, 0));
    if (!b || !b->channels || b->channels > 4096) return;
    void *in[b->channels], *out[b->channels];
    for (uint32_t k = 0; k < b->channels; ++k) {
        in[k] = gp(gr32(A(c, 1) + 4 * k));
        out[k] = gp(gr32(A(c, 3) + 4 * k));
    }
    if (b->one) vDSP_biquadm(b->one, (const float **)in, stride(A(c, 2)), (float **)out, stride(A(c, 4)), A(c, 5));
    if (b->two) vDSP_biquadmD(b->two, (const double **)in, stride(A(c, 2)), (double **)out, stride(A(c, 4)), A(c, 5));
}

BRIDGE(b_vDSP_biquadm_SetCoefficientsDouble)
{
    struct biquads *b = biquads(A(c, 0));
    if (b && b->one) vDSP_biquadm_SetCoefficientsDouble(b->one, gp(A(c, 1)), A(c, 2), A(c, 3), A(c, 4), A(c, 5));
}
BRIDGE(b_vDSP_biquadm_SetCoefficientsSingle)
{
    struct biquads *b = biquads(A(c, 0));
    if (b && b->one) vDSP_biquadm_SetCoefficientsSingle(b->one, gp(A(c, 1)), A(c, 2), A(c, 3), A(c, 4), A(c, 5));
}
BRIDGE(b_vDSP_biquadm_SetTargetsDouble)
{
    struct biquads *b = biquads(A(c, 0));
    if (b && b->one) vDSP_biquadm_SetTargetsDouble(b->one, gp(A(c, 1)), AF(c, 2), AF(c, 3), A(c, 4), A(c, 5), A(c, 6), A(c, 7));
}
BRIDGE(b_vDSP_biquadm_SetTargetsSingle)
{
    struct biquads *b = biquads(A(c, 0));
    if (b && b->one) vDSP_biquadm_SetTargetsSingle(b->one, gp(A(c, 1)), AF(c, 2), AF(c, 3), A(c, 4), A(c, 5), A(c, 6), A(c, 7));
}
BRIDGE(b_vDSP_biquadm_SetActiveFilters)
{
    struct biquads *b = biquads(A(c, 0));
    if (b && b->one) vDSP_biquadm_SetActiveFilters(b->one, gp(A(c, 1)));
}

struct integrand {
    uint32_t function, arg, room, buffer;
};

static void integrand(void *opaque, size_t n, const double *x, double *y)
{
    struct integrand *f = opaque;
    const uint32_t half = (uint32_t)n * 8;
    if (f->room < 2 * half) {
        if (f->buffer) gfree(f->buffer);
        f->buffer = gmalloc(f->room = 2 * half);
    }
    if (!f->buffer) s32_fatal("out of memory in quadrature_integrate");
    memcpy(g2h(f->buffer), x, half);
    const uint32_t args[4] = {f->arg, (uint32_t)n, f->buffer, f->buffer + half};
    cpu_call(f->function, args, 4);
    memcpy(y, g2h(f->buffer + half), half);
}

BRIDGE(b_quadrature_integrate)
{
    const uint32_t f = A(c, 0), o = A(c, 5);
    struct integrand guest = {gr32(f), gr32(f + 4), 0, 0};
    const quadrature_integrate_function function = {integrand, &guest};
    quadrature_integrate_options options = {gr32(o), 0, 0, gr32(o + 20), gr32(o + 24)};
    memcpy(&options.abs_tolerance, g2h(o + 4), 8);
    memcpy(&options.rel_tolerance, g2h(o + 12), 8);
    RD(c, quadrature_integrate(&function, AD(c, 1), AD(c, 3), &options, AP(c, 6), AP(c, 7), A(c, 8), AP(c, 9)));
    if (guest.buffer) gfree(guest.buffer);
}

BRIDGE(b_appleblas_sgeadd)
{
    appleblas_sgeadd(A(c, 0), A(c, 1), A(c, 2), (int)A(c, 3), (int)A(c, 4), AF(c, 5), AP(c, 6), (int)A(c, 7), AF(c, 8), AP(c, 9), (int)A(c, 10),
                     AP(c, 11), (int)A(c, 12));
}
BRIDGE(b_appleblas_dgeadd)
{
    appleblas_dgeadd(A(c, 0), A(c, 1), A(c, 2), (int)A(c, 3), (int)A(c, 4), AD(c, 5), AP(c, 7), (int)A(c, 8), AD(c, 9), AP(c, 11), (int)A(c, 12),
                     AP(c, 13), (int)A(c, 14));
}

#include "veclib_generated.h"
#include "veclib_newer.h"

static const struct bridge_def defs[] = {
    BFN("_create_fftsetup", b_create_fftsetup),
    BFN("_vDSP_create_fftsetup", b_create_fftsetup),
    BFN("_destroy_fftsetup", b_destroy_fftsetup),
    BFN("_vDSP_destroy_fftsetup", b_destroy_fftsetup),
    BFN("_create_fftsetupD", b_create_fftsetupD),
    BFN("_vDSP_create_fftsetupD", b_create_fftsetupD),
    BFN("_destroy_fftsetupD", b_destroy_fftsetupD),
    BFN("_vDSP_destroy_fftsetupD", b_destroy_fftsetupD),
    BFN("_vDSP_vgathra", b_vgathra),
    BFN("_vDSP_vgathraD", b_vgathraD),
    BFN("_vvfabf", b_vvfabf),
#define D(name) BFN("_" #name, b_##name)
    D(vDSP_biquadm_CreateSetup), D(vDSP_biquadm_CreateSetupD), D(vDSP_biquadm_DestroySetup), D(vDSP_biquadm_CopyState),
    D(vDSP_biquadm_ResetState), D(vDSP_biquadm), D(vDSP_biquadm_SetCoefficientsDouble), D(vDSP_biquadm_SetCoefficientsSingle),
    D(vDSP_biquadm_SetTargetsDouble), D(vDSP_biquadm_SetTargetsSingle), D(vDSP_biquadm_SetActiveFilters),
    D(quadrature_integrate), D(appleblas_sgeadd), D(appleblas_dgeadd),
    BFN("_vDSP_biquadm_DestroySetupD", b_vDSP_biquadm_DestroySetup), BFN("_vDSP_biquadm_CopyStateD", b_vDSP_biquadm_CopyState),
    BFN("_vDSP_biquadm_ResetStateD", b_vDSP_biquadm_ResetState), BFN("_vDSP_biquadmD", b_vDSP_biquadm),
};

void bridge_accelerate_register(void)
{
    bridge_register(generated, sizeof(generated) / sizeof(generated[0]));
    bridge_register(newer, sizeof(newer) / sizeof(newer[0]));
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
