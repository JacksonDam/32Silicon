#include "bridge.h"
#include "cf.h"
#include "handles.h"
#include "iokit.h"

#include <CoreFoundation/CoreFoundation.h>
#include <ForceFeedback/ForceFeedback.h>
#include <pthread.h>
#include <stddef.h>
#include <stdlib.h>

enum {
    G_EFFECT_SIZE = 56,
    G_EFFECT_SIZE_NO_DELAY = 52,
    G_CUSTOM_SIZE = 16,
    G_ESCAPE_SIZE = 24,
};

struct ff_effect {
    FFEffectObjectReference ref;
    int custom;
    struct ff_effect *next;
};

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct ff_effect *effects;

static void remember_effect(FFEffectObjectReference ref, int custom)
{
    struct ff_effect *e = calloc(1, sizeof(*e));
    if (!e) return;
    e->ref = ref;
    e->custom = custom;
    pthread_mutex_lock(&lock);
    e->next = effects;
    effects = e;
    pthread_mutex_unlock(&lock);
}

static int effect_is_custom(FFEffectObjectReference ref)
{
    pthread_mutex_lock(&lock);
    struct ff_effect *e = effects;
    while (e && e->ref != ref) e = e->next;
    int custom = e ? e->custom : 0;
    pthread_mutex_unlock(&lock);
    return custom;
}

static void forget_effect(FFEffectObjectReference ref)
{
    pthread_mutex_lock(&lock);
    for (struct ff_effect **p = &effects; *p; p = &(*p)->next) {
        if ((*p)->ref == ref) {
            struct ff_effect *e = *p;
            *p = e->next;
            free(e);
            break;
        }
    }
    pthread_mutex_unlock(&lock);
}

static uint32_t guest_pointer(const void *host, uint32_t previous)
{
    if (!host) return 0;
    return h_in_guest(host) ? h2g(host) : previous;
}

static DWORD host_effect_size(uint32_t guest_size)
{
    if (guest_size == G_EFFECT_SIZE) return sizeof(FFEFFECT);
    if (guest_size == G_EFFECT_SIZE_NO_DELAY) return offsetof(FFEFFECT, dwStartDelay);
    return 0;
}

static void effect_in(uint32_t g, FFEFFECT *h, FFCUSTOMFORCE *custom, int is_custom)
{
    memset(h, 0, sizeof(*h));
    uint32_t size = gr32(g);
    h->dwSize = host_effect_size(size);
    h->dwFlags = gr32(g + 4);
    h->dwDuration = gr32(g + 8);
    h->dwSamplePeriod = gr32(g + 12);
    h->dwGain = gr32(g + 16);
    h->dwTriggerButton = gr32(g + 20);
    h->dwTriggerRepeatInterval = gr32(g + 24);
    h->cAxes = gr32(g + 28);
    h->rgdwAxes = gp(gr32(g + 32));
    h->rglDirection = gp(gr32(g + 36));
    h->lpEnvelope = gp(gr32(g + 40));
    h->cbTypeSpecificParams = gr32(g + 44);
    h->lpvTypeSpecificParams = gp(gr32(g + 48));
    if (size >= G_EFFECT_SIZE) h->dwStartDelay = gr32(g + 52);
    uint32_t params = gr32(g + 48);
    if (is_custom && params && h->cbTypeSpecificParams >= G_CUSTOM_SIZE) {
        custom->cChannels = gr32(params);
        custom->dwSamplePeriod = gr32(params + 4);
        custom->cSamples = gr32(params + 8);
        custom->rglForceData = gp(gr32(params + 12));
        h->lpvTypeSpecificParams = custom;
        h->cbTypeSpecificParams = sizeof(*custom);
    }
}

static void effect_out(uint32_t g, const FFEFFECT *h, const FFCUSTOMFORCE *custom)
{
    gw32(g + 4, h->dwFlags);
    gw32(g + 8, h->dwDuration);
    gw32(g + 12, h->dwSamplePeriod);
    gw32(g + 16, h->dwGain);
    gw32(g + 20, h->dwTriggerButton);
    gw32(g + 24, h->dwTriggerRepeatInterval);
    gw32(g + 28, h->cAxes);
    gw32(g + 32, guest_pointer(h->rgdwAxes, gr32(g + 32)));
    gw32(g + 36, guest_pointer(h->rglDirection, gr32(g + 36)));
    gw32(g + 40, guest_pointer(h->lpEnvelope, gr32(g + 40)));
    uint32_t params = gr32(g + 48);
    if (h->lpvTypeSpecificParams == custom && params) {
        gw32(params, custom->cChannels);
        gw32(params + 4, custom->dwSamplePeriod);
        gw32(params + 8, custom->cSamples);
        gw32(params + 12, guest_pointer(custom->rglForceData, gr32(params + 12)));
        gw32(g + 44, h->cbTypeSpecificParams == sizeof(*custom) ? G_CUSTOM_SIZE : h->cbTypeSpecificParams);
    } else {
        gw32(g + 44, h->cbTypeSpecificParams);
        gw32(g + 48, guest_pointer(h->lpvTypeSpecificParams, params));
    }
    if (gr32(g) >= G_EFFECT_SIZE) gw32(g + 52, h->dwStartDelay);
}

static void escape_in(uint32_t g, FFEFFESCAPE *h)
{
    memset(h, 0, sizeof(*h));
    h->dwSize = gr32(g) == G_ESCAPE_SIZE ? sizeof(*h) : 0;
    h->dwCommand = gr32(g + 4);
    h->lpvInBuffer = gp(gr32(g + 8));
    h->cbInBuffer = gr32(g + 12);
    h->lpvOutBuffer = gp(gr32(g + 16));
    h->cbOutBuffer = gr32(g + 20);
}

static void escape_out(uint32_t g, const FFEFFESCAPE *h)
{
    gw32(g + 20, h->cbOutBuffer);
}

static FFDeviceObjectReference device_arg(struct gcall *c, unsigned i)
{
    return A(c, i) ? handle_host(A(c, i)) : NULL;
}

static FFEffectObjectReference effect_arg(struct gcall *c, unsigned i)
{
    return A(c, i) ? handle_host(A(c, i)) : NULL;
}

BRIDGE(b_FFCreateDevice)
{
    if (iokit_made(A(c, 0)) || (A(c, 0) && iokit_refuses_devices())) {
        R32(c, (uint32_t)FFERR_NOINTERFACE);
        return;
    }
    FFDeviceObjectReference device = NULL;
    HRESULT r = FFCreateDevice(A(c, 0), A(c, 1) ? &device : NULL);
    if (r == FF_OK && A(c, 1)) gw32(A(c, 1), handle_for_opaque(device));
    R32(c, (uint32_t)r);
}

BRIDGE(b_FFReleaseDevice)
{
    FFDeviceObjectReference device = device_arg(c, 0);
    handle_detach(A(c, 0));
    HRESULT r = FFReleaseDevice(device);
    if (r == FF_OK && device) handle_drop(A(c, 0));
    R32(c, (uint32_t)r);
}

BRIDGE(b_FFIsForceFeedback) { R32(c, (uint32_t)(iokit_made(A(c, 0)) ? FFERR_NOINTERFACE : FFIsForceFeedback(A(c, 0)))); }

BRIDGE(b_FFDeviceCreateEffect)
{
    FFDeviceObjectReference device = device_arg(c, 0);
    CFUUIDRef type = A(c, 1) ? (CFUUIDRef)s32_cf_from_guest(A(c, 1)) : NULL;
    int custom = type && CFEqual(type, kFFEffectType_CustomForce_ID);
    FFEFFECT effect;
    FFCUSTOMFORCE force = {0};
    if (A(c, 2)) effect_in(A(c, 2), &effect, &force, custom);
    FFEffectObjectReference ref = NULL;
    HRESULT r = FFDeviceCreateEffect(device, type, A(c, 2) ? &effect : NULL, A(c, 3) ? &ref : NULL);
    if (r == FF_OK && ref) remember_effect(ref, custom);
    if (A(c, 3)) gw32(A(c, 3), handle_for_opaque(ref));
    R32(c, (uint32_t)r);
}

BRIDGE(b_FFDeviceReleaseEffect)
{
    FFEffectObjectReference ref = effect_arg(c, 1);
    handle_detach(A(c, 1));
    HRESULT r = FFDeviceReleaseEffect(device_arg(c, 0), ref);
    if (r == FF_OK && ref) {
        forget_effect(ref);
        handle_drop(A(c, 1));
    }
    R32(c, (uint32_t)r);
}

BRIDGE(b_FFDeviceEscape)
{
    FFEFFESCAPE escape;
    if (A(c, 1)) escape_in(A(c, 1), &escape);
    HRESULT r = FFDeviceEscape(device_arg(c, 0), A(c, 1) ? &escape : NULL);
    if (A(c, 1)) escape_out(A(c, 1), &escape);
    R32(c, (uint32_t)r);
}

BRIDGE(b_FFDeviceGetForceFeedbackCapabilities)
{
    R32(c, (uint32_t)FFDeviceGetForceFeedbackCapabilities(device_arg(c, 0), AP(c, 1)));
}

BRIDGE(b_FFDeviceGetForceFeedbackProperty)
{
    R32(c, (uint32_t)FFDeviceGetForceFeedbackProperty(device_arg(c, 0), A(c, 1), AP(c, 2), (IOByteCount)A(c, 3)));
}

BRIDGE(b_FFDeviceSetForceFeedbackProperty)
{
    R32(c, (uint32_t)FFDeviceSetForceFeedbackProperty(device_arg(c, 0), A(c, 1), AP(c, 2)));
}

BRIDGE(b_FFDeviceGetForceFeedbackState)
{
    R32(c, (uint32_t)FFDeviceGetForceFeedbackState(device_arg(c, 0), AP(c, 1)));
}

BRIDGE(b_FFDeviceSendForceFeedbackCommand)
{
    R32(c, (uint32_t)FFDeviceSendForceFeedbackCommand(device_arg(c, 0), A(c, 1)));
}

BRIDGE(b_FFDeviceSetCooperativeLevel)
{
    R32(c, (uint32_t)FFDeviceSetCooperativeLevel(device_arg(c, 0), AP(c, 1), A(c, 2)));
}

BRIDGE(b_FFEffectDownload) { R32(c, (uint32_t)FFEffectDownload(effect_arg(c, 0))); }
BRIDGE(b_FFEffectStart) { R32(c, (uint32_t)FFEffectStart(effect_arg(c, 0), A(c, 1), A(c, 2))); }
BRIDGE(b_FFEffectStop) { R32(c, (uint32_t)FFEffectStop(effect_arg(c, 0))); }
BRIDGE(b_FFEffectUnload) { R32(c, (uint32_t)FFEffectUnload(effect_arg(c, 0))); }
BRIDGE(b_FFEffectGetEffectStatus) { R32(c, (uint32_t)FFEffectGetEffectStatus(effect_arg(c, 0), AP(c, 1))); }

BRIDGE(b_FFEffectGetParameters)
{
    FFEffectObjectReference ref = effect_arg(c, 0);
    FFEFFECT effect;
    FFCUSTOMFORCE force = {0};
    if (A(c, 1)) effect_in(A(c, 1), &effect, &force, effect_is_custom(ref));
    HRESULT r = FFEffectGetParameters(ref, A(c, 1) ? &effect : NULL, A(c, 2));
    if (A(c, 1) && (r == FF_OK || r == (HRESULT)FFERR_MOREDATA)) effect_out(A(c, 1), &effect, &force);
    R32(c, (uint32_t)r);
}

BRIDGE(b_FFEffectSetParameters)
{
    FFEffectObjectReference ref = effect_arg(c, 0);
    FFEFFECT effect;
    FFCUSTOMFORCE force = {0};
    if (A(c, 1)) effect_in(A(c, 1), &effect, &force, effect_is_custom(ref));
    R32(c, (uint32_t)FFEffectSetParameters(ref, A(c, 1) ? &effect : NULL, A(c, 2)));
}

BRIDGE(b_FFEffectEscape)
{
    FFEFFESCAPE escape;
    if (A(c, 1)) escape_in(A(c, 1), &escape);
    HRESULT r = FFEffectEscape(effect_arg(c, 0), A(c, 1) ? &escape : NULL);
    if (A(c, 1)) escape_out(A(c, 1), &escape);
    R32(c, (uint32_t)r);
}

BRIDGE(b_s32_ff_test_convert)
{
    char *out = AP(c, 2);
    uint32_t size = A(c, 3);
    if (!A(c, 1) || !out || !size) return;
    if (A(c, 0) == 2) {
        FFEFFESCAPE e;
        escape_in(A(c, 1), &e);
        snprintf(out, size, "size %u/%zu command %u in %d/%u out %d/%u", (unsigned)e.dwSize, sizeof(e), (unsigned)e.dwCommand,
                 e.lpvInBuffer == gp(gr32(A(c, 1) + 8)), (unsigned)e.cbInBuffer, e.lpvOutBuffer == gp(gr32(A(c, 1) + 16)),
                 (unsigned)e.cbOutBuffer);
        e.cbOutBuffer = 3;
        escape_out(A(c, 1), &e);
        return;
    }
    uint32_t g = A(c, 1);
    FFEFFECT e;
    FFCUSTOMFORCE force = {0};
    effect_in(g, &e, &force, A(c, 0) == 1);
    int custom = e.lpvTypeSpecificParams == &force;
    snprintf(out, size,
             "size %u/%zu flags %x duration %u period %u gain %u button %u repeat %u axes %u/%d dir %d env %d params %u/%d "
             "custom %d %u %u %u %d delay %u",
             (unsigned)e.dwSize, sizeof(e), (unsigned)e.dwFlags, (unsigned)e.dwDuration, (unsigned)e.dwSamplePeriod,
             (unsigned)e.dwGain, (unsigned)e.dwTriggerButton, (unsigned)e.dwTriggerRepeatInterval, (unsigned)e.cAxes,
             e.rgdwAxes == gp(gr32(g + 32)), e.rglDirection == gp(gr32(g + 36)), e.lpEnvelope == gp(gr32(g + 40)),
             (unsigned)e.cbTypeSpecificParams, custom || e.lpvTypeSpecificParams == gp(gr32(g + 48)), custom,
             (unsigned)force.cChannels, (unsigned)force.dwSamplePeriod, (unsigned)force.cSamples,
             custom && force.rglForceData == gp(gr32(gr32(g + 48) + 12)), (unsigned)e.dwStartDelay);
    e.dwGain += 1;
    e.lpEnvelope = NULL;
    if (custom) force.cSamples += 1;
    effect_out(g, &e, &force);
}

static const struct bridge_def defs[] = {
    BFN("_FFCreateDevice", b_FFCreateDevice),
    BFN("_FFReleaseDevice", b_FFReleaseDevice),
    BFN("_FFIsForceFeedback", b_FFIsForceFeedback),
    BFN("_FFDeviceCreateEffect", b_FFDeviceCreateEffect),
    BFN("_FFDeviceReleaseEffect", b_FFDeviceReleaseEffect),
    BFN("_FFDeviceEscape", b_FFDeviceEscape),
    BFN("_FFDeviceGetForceFeedbackCapabilities", b_FFDeviceGetForceFeedbackCapabilities),
    BFN("_FFDeviceGetForceFeedbackProperty", b_FFDeviceGetForceFeedbackProperty),
    BFN("_FFDeviceSetForceFeedbackProperty", b_FFDeviceSetForceFeedbackProperty),
    BFN("_FFDeviceGetForceFeedbackState", b_FFDeviceGetForceFeedbackState),
    BFN("_FFDeviceSendForceFeedbackCommand", b_FFDeviceSendForceFeedbackCommand),
    BFN("_FFDeviceSetCooperativeLevel", b_FFDeviceSetCooperativeLevel),
    BFN("_FFEffectDownload", b_FFEffectDownload),
    BFN("_FFEffectStart", b_FFEffectStart),
    BFN("_FFEffectStop", b_FFEffectStop),
    BFN("_FFEffectUnload", b_FFEffectUnload),
    BFN("_FFEffectGetEffectStatus", b_FFEffectGetEffectStatus),
    BFN("_FFEffectGetParameters", b_FFEffectGetParameters),
    BFN("_FFEffectSetParameters", b_FFEffectSetParameters),
    BFN("_FFEffectEscape", b_FFEffectEscape),
    BFN("_s32_ff_test_convert", b_s32_ff_test_convert),
};

void bridge_forcefeedback_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
