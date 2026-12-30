#include "bridge.h"
#include "handles.h"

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
    vDSP_destroy_fftsetup(setup);
    handle_drop(A(c, 0));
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
    vDSP_destroy_fftsetupD(setup);
    handle_drop(A(c, 0));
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
};

void bridge_accelerate_register(void)
{
    bridge_register(generated, sizeof(generated) / sizeof(generated[0]));
    bridge_register(newer, sizeof(newer) / sizeof(newer[0]));
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
