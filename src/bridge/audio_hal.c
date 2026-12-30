#include "audio.h"
#include "cfm.h"
#include "handles.h"
#include "../log.h"

#include <Block.h>
#include <stdlib.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

#define FOURCC(a, b, c, d) (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | ((uint32_t)(c) << 8) | (uint32_t)(d))

enum value_kind { V_PLAIN, V_CF, V_ABL, V_TRANSLATION, V_STREAM_USAGE };

enum api { API_SYSTEM, API_DEVICE, API_STREAM, API_OBJECT, API_SERVICE };

struct target {
    enum api api;
    AudioObjectID object;
    UInt32 channel;
    Boolean input;
    AudioObjectPropertyAddress address;
    UInt32 qualifier_size;
    const void *qualifier;
};

static const uint32_t cf_properties[] = {
    FOURCC('l', 'n', 'a', 'm'), FOURCC('l', 'm', 'o', 'd'), FOURCC('l', 'm', 'a', 'k'), FOURCC('l', 'c', 'h', 'n'),
    FOURCC('l', 'c', 'c', 'n'), FOURCC('l', 'c', 'n', 'n'), FOURCC('s', 'n', 'u', 'm'), FOURCC('f', 'w', 'v', 'n'),
    FOURCC('u', 'i', 'd', ' '), FOURCC('m', 'u', 'i', 'd'), FOURCC('c', 'a', 'p', 'p'), FOURCC('i', 'c', 'o', 'n'),
    FOURCC('a', 'p', 'c', 'd'), FOURCC('p', 'i', 'i', 'd'), FOURCC('b', 'u', 'i', 'd'), FOURCC('r', 'n', 'l', 'p'),
    FOURCC('a', 'c', 'o', 'm'), FOURCC('g', 'r', 'u', 'p'), FOURCC('t', 'u', 'i', 'd'),
};

static const uint32_t cf_in_translations[] = {
    FOURCC('d', 'u', 'i', 'd'), FOURCC('p', 'i', 'b', 'i'), FOURCC('b', 'x', 'u', 'i'), FOURCC('c', 'd', 'u', 'u'),
    FOURCC('u', 'i', 'd', 't'), FOURCC('u', 'i', 'd', 'd'), FOURCC('u', 'i', 'd', 'b'), FOURCC('u', 'i', 'd', 'c'),
    FOURCC('b', 'i', 'd', 'p'), FOURCC('t', 'm', 'b', 'i'),
};

static const uint32_t cf_out_translations[] = {
    FOURCC('l', 's', 'c', 'n'), FOURCC('l', 'c', 's', 'n'), FOURCC('m', 'd', 'd', 'c'), FOURCC('l', 'c', 'n', 'l'),
    FOURCC('h', 'i', 'p', 'l'),
};

static const uint32_t plain_translations[] = {
    FOURCC('s', 's', 'c', 'n'), FOURCC('c', 's', 'c', 'n'), FOURCC('c', 's', 'c', 'k'),
};

static int listed(const uint32_t *list, size_t count, uint32_t id)
{
    for (size_t k = 0; k < count; ++k) {
        if (list[k] == id) return 1;
    }
    return 0;
}

#define LISTED(list, id) listed(list, sizeof(list) / sizeof(list[0]), id)

static enum value_kind kind_of(uint32_t id)
{
    if (LISTED(cf_properties, id)) return V_CF;
    if (id == kAudioDevicePropertyStreamConfiguration) return V_ABL;
    if (id == kAudioDevicePropertyIOProcStreamUsage) return V_STREAM_USAGE;
    if (LISTED(cf_in_translations, id) || LISTED(cf_out_translations, id) || LISTED(plain_translations, id)) {
        return V_TRANSLATION;
    }
    return V_PLAIN;
}

static int qualifier_is_cf(uint32_t id)
{
    return LISTED(cf_in_translations, id);
}

static OSStatus host_size(const struct target *t, UInt32 *size, Boolean *writable)
{
    switch (t->api) {
    case API_SYSTEM:
        return AudioHardwareGetPropertyInfo(t->address.mSelector, size, writable);
    case API_DEVICE:
        return AudioDeviceGetPropertyInfo(t->object, t->channel, t->input, t->address.mSelector, size, writable);
    case API_STREAM:
        return AudioStreamGetPropertyInfo(t->object, t->channel, t->address.mSelector, size, writable);
    case API_OBJECT:
        if (writable) {
            OSStatus s = AudioObjectIsPropertySettable(t->object, &t->address, writable);
            if (s) return s;
        }
        if (!size) return noErr;
        return AudioObjectGetPropertyDataSize(t->object, &t->address, t->qualifier_size, t->qualifier, size);
    case API_SERVICE:
        if (writable) {
            OSStatus s = AudioHardwareServiceIsPropertySettable(t->object, &t->address, writable);
            if (s) return s;
        }
        if (!size) return noErr;
        return AudioHardwareServiceGetPropertyDataSize(t->object, &t->address, t->qualifier_size, t->qualifier, size);
    }
    return kAudioHardwareUnspecifiedError;
}

static OSStatus host_get(const struct target *t, UInt32 *size, void *data)
{
    switch (t->api) {
    case API_SYSTEM:
        return AudioHardwareGetProperty(t->address.mSelector, size, data);
    case API_DEVICE:
        return AudioDeviceGetProperty(t->object, t->channel, t->input, t->address.mSelector, size, data);
    case API_STREAM:
        return AudioStreamGetProperty(t->object, t->channel, t->address.mSelector, size, data);
    case API_OBJECT:
        return AudioObjectGetPropertyData(t->object, &t->address, t->qualifier_size, t->qualifier, size, data);
    case API_SERVICE:
        return AudioHardwareServiceGetPropertyData(t->object, &t->address, t->qualifier_size, t->qualifier, size,
                                                   data);
    }
    return kAudioHardwareUnspecifiedError;
}

static OSStatus host_set(const struct target *t, const AudioTimeStamp *when, UInt32 size, const void *data)
{
    switch (t->api) {
    case API_SYSTEM:
        return AudioHardwareSetProperty(t->address.mSelector, size, data);
    case API_DEVICE:
        return AudioDeviceSetProperty(t->object, when, t->channel, t->input, t->address.mSelector, size, data);
    case API_STREAM:
        return AudioStreamSetProperty(t->object, when, t->channel, t->address.mSelector, size, data);
    case API_OBJECT:
        return AudioObjectSetPropertyData(t->object, &t->address, t->qualifier_size, t->qualifier, size, data);
    case API_SERVICE:
        return AudioHardwareServiceSetPropertyData(t->object, &t->address, t->qualifier_size, t->qualifier, size,
                                                   data);
    }
    return kAudioHardwareUnspecifiedError;
}

struct ioproc {
    AudioDeviceID device;
    uint32_t guest_proc;
    uint32_t guest_client;
    uint32_t block;
    uint32_t handle;
    int legacy;
    int dead;
    int running;
    AudioDeviceIOProcID host_id;
    struct audio_tap *tap;
    uint32_t bits;
    uint32_t times;
    uint32_t empty_list;
    struct gabl in;
    struct gabl out;
    struct ioproc *next;
};

static pthread_mutex_t procs_lock = PTHREAD_MUTEX_INITIALIZER;
static struct ioproc *procs;

static struct ioproc *find_proc_locked(AudioDeviceID device, uint32_t guest)
{
    for (struct ioproc *p = procs; p; p = p->next) {
        if (p->dead || p->device != device) continue;
        if (p->handle == guest || (p->legacy && p->guest_proc == guest)) return p;
    }
    return NULL;
}

static uint32_t usage_host_size(UInt32 guest_size)
{
    uint32_t streams = guest_size >= 8 ? (guest_size - 8) / 4 : 0;
    return (uint32_t)(offsetof(AudioHardwareIOProcStreamUsage, mStreamIsOn) + streams * 4);
}

static OSStatus translation(const struct target *t, uint32_t guest, const AudioTimeStamp *when, int set,
                            UInt32 guest_size)
{
    if (guest_size < 16) return kAudioHardwareBadPropertySizeError;
    uint32_t id = t->address.mSelector;
    uint32_t in = gr32(guest), in_size = gr32(guest + 4), out = gr32(guest + 8), out_size = gr32(guest + 12);
    CFTypeRef in_cf = NULL, out_cf = NULL;
    AudioValueTranslation v;
    if (LISTED(cf_in_translations, id)) {
        in_cf = in ? audio_host_cf(gr32(in)) : NULL;
        v.mInputData = &in_cf;
        v.mInputDataSize = sizeof(in_cf);
    } else {
        v.mInputData = gp(in);
        v.mInputDataSize = in_size;
    }
    if (LISTED(cf_out_translations, id)) {
        v.mOutputData = &out_cf;
        v.mOutputDataSize = sizeof(out_cf);
    } else {
        v.mOutputData = gp(out);
        v.mOutputDataSize = out_size;
    }
    UInt32 size = sizeof(v);
    OSStatus s = set ? host_set(t, when, size, &v) : host_get(t, &size, &v);
    if (s) return s;
    if (LISTED(cf_out_translations, id)) {
        if (out && out_size >= 4) gw32(out, audio_guest_cf(out_cf));
        gw32(guest + 12, 4);
    } else {
        gw32(guest + 12, v.mOutputDataSize);
    }
    return noErr;
}

static AudioObjectID first_input_device(void)
{
    AudioObjectPropertyAddress all = {kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal,
                                      kAudioObjectPropertyElementMain};
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &all, 0, NULL, &size) || !size) return 0;
    AudioObjectID *ids = malloc(size);
    if (!ids) return 0;
    AudioObjectID found = 0;
    if (!AudioObjectGetPropertyData(kAudioObjectSystemObject, &all, 0, NULL, &size, ids)) {
        AudioObjectPropertyAddress streams = {kAudioDevicePropertyStreams, kAudioDevicePropertyScopeInput,
                                              kAudioObjectPropertyElementMain};
        for (UInt32 k = 0; k < size / sizeof(*ids) && !found; ++k) {
            UInt32 n = 0;
            if (!AudioObjectGetPropertyDataSize(ids[k], &streams, 0, NULL, &n) && n) found = ids[k];
        }
    }
    free(ids);
    return found;
}

static int is_default_input(const struct target *t)
{
    return t->object == kAudioObjectSystemObject && t->api != API_DEVICE && t->api != API_STREAM &&
           t->address.mSelector == kAudioHardwarePropertyDefaultInputDevice;
}

static OSStatus read_value(const struct target *t, uint32_t size_ptr, uint32_t out)
{
    uint32_t id = t->address.mSelector;
    UInt32 guest_size = size_ptr ? gr32(size_ptr) : 0;
    OSStatus s;
    switch (kind_of(id)) {
    case V_PLAIN: {
        UInt32 size = guest_size;
        s = host_get(t, &size, gp(out));
        if (!s && size >= 4 && is_default_input(t) && gr32(out) == kAudioObjectUnknown)
            gw32(out, first_input_device());
        if (!s && size_ptr) gw32(size_ptr, size);
        return s;
    }
    case V_CF: {
        if (guest_size < 4) return kAudioHardwareBadPropertySizeError;
        CFTypeRef value = NULL;
        UInt32 size = sizeof(value);
        s = host_get(t, &size, &value);
        if (s) return s;
        gw32(out, audio_guest_cf(value));
        gw32(size_ptr, 4);
        return noErr;
    }
    case V_ABL: {
        UInt32 size = 0;
        s = host_size(t, &size, NULL);
        if (s) return s;
        AudioBufferList *list = calloc(1, size + sizeof(AudioBuffer));
        if (!list) return kAudioHardwareUnspecifiedError;
        s = host_get(t, &size, list);
        if (!s) {
            uint32_t count = list->mNumberBuffers;
            if (guest_size < g_abl_size(count)) {
                s = kAudioHardwareBadPropertySizeError;
            } else {
                gw32(out, count);
                for (uint32_t k = 0; k < count; ++k) {
                    struct g_audio_buffer gb = {list->mBuffers[k].mNumberChannels, list->mBuffers[k].mDataByteSize, 0};
                    memcpy(g2h(out + G_ABL_HEADER + k * 12), &gb, sizeof(gb));
                }
                gw32(size_ptr, g_abl_size(count));
            }
        }
        free(list);
        return s;
    }
    case V_TRANSLATION:
        return translation(t, out, NULL, 0, guest_size);
    case V_STREAM_USAGE: {
        if (guest_size < 8) return kAudioHardwareBadPropertySizeError;
        UInt32 size = usage_host_size(guest_size);
        AudioHardwareIOProcStreamUsage *usage = calloc(1, size);
        if (!usage) return kAudioHardwareUnspecifiedError;
        pthread_mutex_lock(&procs_lock);
        struct ioproc *p = find_proc_locked(t->object, gr32(out));
        usage->mIOProc = p ? (void *)p->host_id : NULL;
        pthread_mutex_unlock(&procs_lock);
        usage->mNumberStreams = gr32(out + 4);
        s = host_get(t, &size, usage);
        if (!s) {
            gw32(out + 4, usage->mNumberStreams);
            for (UInt32 k = 0; k < usage->mNumberStreams && 8 + k * 4 + 4 <= guest_size; ++k) {
                gw32(out + 8 + k * 4, usage->mStreamIsOn[k]);
            }
            gw32(size_ptr, 8 + usage->mNumberStreams * 4);
        }
        free(usage);
        return s;
    }
    }
    return kAudioHardwareUnknownPropertyError;
}

static OSStatus get_value(const struct target *t, uint32_t size_ptr, uint32_t out)
{
    OSStatus s = read_value(t, size_ptr, out);
    if (s && size_ptr) gw32(size_ptr, 0);
    return s;
}

static OSStatus get_size(const struct target *t, uint32_t size_ptr, uint32_t writable_ptr)
{
    UInt32 size = 0;
    Boolean writable = 0;
    OSStatus s = host_size(t, size_ptr ? &size : NULL, writable_ptr ? &writable : NULL);
    if (s) return s;
    switch (kind_of(t->address.mSelector)) {
    case V_PLAIN:
        break;
    case V_CF:
        size = 4;
        break;
    case V_ABL:
        size = size >= offsetof(AudioBufferList, mBuffers) ?
            g_abl_size((uint32_t)((size - offsetof(AudioBufferList, mBuffers)) / sizeof(AudioBuffer))) : 4;
        break;
    case V_TRANSLATION:
        size = 16;
        break;
    case V_STREAM_USAGE: {
        size_t head = offsetof(AudioHardwareIOProcStreamUsage, mStreamIsOn);
        size = size >= head ? (UInt32)(8 + (size - head) / 4 * 4) : 8;
        break;
    }
    }
    if (size_ptr) gw32(size_ptr, size);
    if (writable_ptr) gw8(writable_ptr, writable);
    return noErr;
}

static OSStatus set_value(const struct target *t, const AudioTimeStamp *when, UInt32 guest_size, uint32_t data)
{
    switch (kind_of(t->address.mSelector)) {
    case V_PLAIN: {
        UInt32 size = 0;
        if (guest_size < 8 && !host_size(t, &size, NULL) && size <= 8 && guest_size < size)
            return kAudioHardwareBadPropertySizeError;
        return host_set(t, when, guest_size, gp(data));
    }
    case V_CF: {
        if (guest_size < 4) return kAudioHardwareBadPropertySizeError;
        CFTypeRef value = audio_host_cf(gr32(data));
        return host_set(t, when, sizeof(value), &value);
    }
    case V_ABL:
        return kAudioHardwareIllegalOperationError;
    case V_TRANSLATION:
        return translation(t, data, when, 1, guest_size);
    case V_STREAM_USAGE: {
        if (guest_size < 8) return kAudioHardwareBadPropertySizeError;
        UInt32 size = usage_host_size(guest_size);
        AudioHardwareIOProcStreamUsage *usage = calloc(1, size);
        if (!usage) return kAudioHardwareUnspecifiedError;
        pthread_mutex_lock(&procs_lock);
        struct ioproc *p = find_proc_locked(t->object, gr32(data));
        usage->mIOProc = p ? (void *)p->host_id : NULL;
        pthread_mutex_unlock(&procs_lock);
        usage->mNumberStreams = gr32(data + 4);
        for (UInt32 k = 0; k < usage->mNumberStreams && 8 + k * 4 + 4 <= guest_size; ++k) {
            usage->mStreamIsOn[k] = gr32(data + 8 + k * 4);
        }
        OSStatus s = host_set(t, when, size, usage);
        free(usage);
        return s;
    }
    }
    return kAudioHardwareUnknownPropertyError;
}

static void trace_result(const char *what, const struct target *t, OSStatus s)
{
    if (!audio_trace()) return;
    char id[16], err[16];
    audio_log("%s object=%u selector=%s scope=%u element=%u -> %s", what, t->object,
              audio_fourcc(t->address.mSelector, id), t->address.mScope, t->address.mElement,
              s ? audio_fourcc((uint32_t)s, err) : "ok");
}

static struct target system_target(uint32_t id)
{
    struct target t = {API_SYSTEM, kAudioObjectSystemObject, 0, 0,
                       {id, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain}, 0, NULL};
    return t;
}

static struct target device_target(uint32_t device, uint32_t channel, uint32_t input, uint32_t id)
{
    struct target t = {API_DEVICE, device, channel, (Boolean)(input & 0xff),
                       {id, (input & 0xff) ? kAudioDevicePropertyScopeInput : kAudioDevicePropertyScopeOutput, channel},
                       0, NULL};
    return t;
}

static struct target stream_target(uint32_t stream, uint32_t channel, uint32_t id)
{
    struct target t = {API_STREAM, stream, channel, 0, {id, kAudioObjectPropertyScopeGlobal, channel}, 0, NULL};
    return t;
}

struct object_target {
    struct target t;
    CFTypeRef qualifier_cf;
};

static void object_target(struct object_target *o, uint32_t object, uint32_t address, uint32_t qualifier_size,
                          uint32_t qualifier)
{
    memset(o, 0, sizeof(*o));
    o->t.api = API_OBJECT;
    o->t.object = object;
    if (address) memcpy(&o->t.address, g2h(address), sizeof(o->t.address));
    if (qualifier_is_cf(o->t.address.mSelector) && qualifier && qualifier_size == 4) {
        o->qualifier_cf = audio_host_cf(gr32(qualifier));
        o->t.qualifier = &o->qualifier_cf;
        o->t.qualifier_size = sizeof(o->qualifier_cf);
    } else {
        o->t.qualifier = gp(qualifier);
        o->t.qualifier_size = qualifier_size;
    }
}

BRIDGE(b_AudioGetCurrentHostTime) { R64(c, s32_time_to_guest(AudioGetCurrentHostTime())); }
BRIDGE(b_AudioGetHostClockFrequency) { RD(c, s32_time_is_host() ? AudioGetHostClockFrequency() : 1e9); }
BRIDGE(b_AudioGetHostClockMinimumTimeDelta) { R32(c, (uint32_t)s32_time_to_guest(AudioGetHostClockMinimumTimeDelta())); }
BRIDGE(b_AudioConvertHostTimeToNanos) { R64(c, s32_time_is_host() ? AudioConvertHostTimeToNanos((UInt64)AQ(c, 0)) : (UInt64)AQ(c, 0)); }
BRIDGE(b_AudioConvertNanosToHostTime) { R64(c, s32_time_is_host() ? AudioConvertNanosToHostTime((UInt64)AQ(c, 0)) : (UInt64)AQ(c, 0)); }

BRIDGE(b_AudioHardwareGetProperty)
{
    struct target t = system_target(A(c, 0));
    OSStatus s = get_value(&t, A(c, 1), A(c, 2));
    trace_result("AudioHardwareGetProperty", &t, s);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioHardwareGetPropertyInfo)
{
    struct target t = system_target(A(c, 0));
    OSStatus s = get_size(&t, A(c, 1), A(c, 2));
    trace_result("AudioHardwareGetPropertyInfo", &t, s);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioHardwareSetProperty)
{
    struct target t = system_target(A(c, 0));
    OSStatus s = set_value(&t, NULL, A(c, 1), A(c, 2));
    trace_result("AudioHardwareSetProperty", &t, s);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioDeviceGetProperty)
{
    struct target t = device_target(A(c, 0), A(c, 1), A(c, 2), A(c, 3));
    OSStatus s = get_value(&t, A(c, 4), A(c, 5));
    trace_result("AudioDeviceGetProperty", &t, s);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioDeviceGetPropertyInfo)
{
    struct target t = device_target(A(c, 0), A(c, 1), A(c, 2), A(c, 3));
    OSStatus s = get_size(&t, A(c, 4), A(c, 5));
    trace_result("AudioDeviceGetPropertyInfo", &t, s);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioDeviceSetProperty)
{
    struct target t = device_target(A(c, 0), A(c, 2), A(c, 3), A(c, 4));
    OSStatus s = set_value(&t, AP(c, 1), A(c, 5), A(c, 6));
    trace_result("AudioDeviceSetProperty", &t, s);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioStreamGetProperty)
{
    struct target t = stream_target(A(c, 0), A(c, 1), A(c, 2));
    R32(c, (uint32_t)get_value(&t, A(c, 3), A(c, 4)));
}

BRIDGE(b_AudioStreamGetPropertyInfo)
{
    struct target t = stream_target(A(c, 0), A(c, 1), A(c, 2));
    R32(c, (uint32_t)get_size(&t, A(c, 3), A(c, 4)));
}

BRIDGE(b_AudioStreamSetProperty)
{
    struct target t = stream_target(A(c, 0), A(c, 2), A(c, 3));
    R32(c, (uint32_t)set_value(&t, AP(c, 1), A(c, 4), A(c, 5)));
}

BRIDGE(b_AudioObjectHasProperty)
{
    AudioObjectPropertyAddress address;
    memcpy(&address, AP(c, 1), sizeof(address));
    R32(c, AudioObjectHasProperty(A(c, 0), &address));
}

BRIDGE(b_AudioObjectIsPropertySettable)
{
    struct object_target o;
    object_target(&o, A(c, 0), A(c, 1), 0, 0);
    Boolean settable = 0;
    OSStatus s = AudioObjectIsPropertySettable(o.t.object, &o.t.address, &settable);
    if (!s && A(c, 2)) gw8(A(c, 2), settable);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioObjectGetPropertyDataSize)
{
    struct object_target o;
    object_target(&o, A(c, 0), A(c, 1), A(c, 2), A(c, 3));
    OSStatus s = get_size(&o.t, A(c, 4), 0);
    trace_result("AudioObjectGetPropertyDataSize", &o.t, s);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioObjectGetPropertyData)
{
    struct object_target o;
    object_target(&o, A(c, 0), A(c, 1), A(c, 2), A(c, 3));
    OSStatus s = get_value(&o.t, A(c, 4), A(c, 5));
    trace_result("AudioObjectGetPropertyData", &o.t, s);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioObjectSetPropertyData)
{
    struct object_target o;
    object_target(&o, A(c, 0), A(c, 1), A(c, 2), A(c, 3));
    OSStatus s = set_value(&o.t, NULL, A(c, 4), A(c, 5));
    trace_result("AudioObjectSetPropertyData", &o.t, s);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioHardwareServiceHasProperty)
{
    AudioObjectPropertyAddress address;
    memcpy(&address, AP(c, 1), sizeof(address));
    R32(c, AudioHardwareServiceHasProperty(A(c, 0), &address));
}

BRIDGE(b_AudioHardwareServiceIsPropertySettable)
{
    struct object_target o;
    object_target(&o, A(c, 0), A(c, 1), 0, 0);
    Boolean settable = 0;
    OSStatus s = AudioHardwareServiceIsPropertySettable(o.t.object, &o.t.address, &settable);
    if (!s && A(c, 2)) gw8(A(c, 2), settable);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioHardwareServiceGetPropertyDataSize)
{
    struct object_target o;
    object_target(&o, A(c, 0), A(c, 1), A(c, 2), A(c, 3));
    o.t.api = API_SERVICE;
    OSStatus s = get_size(&o.t, A(c, 4), 0);
    trace_result("AudioHardwareServiceGetPropertyDataSize", &o.t, s);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioHardwareServiceGetPropertyData)
{
    struct object_target o;
    object_target(&o, A(c, 0), A(c, 1), A(c, 2), A(c, 3));
    o.t.api = API_SERVICE;
    OSStatus s = get_value(&o.t, A(c, 4), A(c, 5));
    trace_result("AudioHardwareServiceGetPropertyData", &o.t, s);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioHardwareServiceSetPropertyData)
{
    struct object_target o;
    object_target(&o, A(c, 0), A(c, 1), A(c, 2), A(c, 3));
    o.t.api = API_SERVICE;
    OSStatus s = set_value(&o.t, NULL, A(c, 4), A(c, 5));
    trace_result("AudioHardwareServiceSetPropertyData", &o.t, s);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioDeviceRead)
{
    AudioTimeStamp when;
    memset(&when, 0, sizeof(when));
    if (A(c, 1)) memcpy(&when, AP(c, 1), sizeof(when));
    s32_time_field_to_host(&when, 8);
    struct habl h;
    AudioBufferList *list = habl_from_guest(&h, A(c, 2));
    OSStatus s = list ? AudioDeviceRead(A(c, 0), &when, list) : (OSStatus)kAudioHardwareIllegalOperationError;
    if (list) habl_to_guest(&h, A(c, 2), NULL);
    habl_free(&h);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioObjectShow) { AudioObjectShow(A(c, 0)); }
BRIDGE(b_AudioHardwareUnload) { R32(c, (uint32_t)AudioHardwareUnload()); }

enum listener_kind { L_SYSTEM, L_DEVICE, L_STREAM, L_OBJECT, L_SERVICE };

enum { ANY_PROPERTY = FOURCC('*', '*', '*', '*'), ANY_CHANNEL = 0xffffffffu, ANY_SECTION = 0xff, MAX_CALLS = 32 };

struct listener {
    enum listener_kind kind;
    AudioObjectID object;
    AudioObjectPropertyAddress address;
    UInt32 channel;
    Boolean input;
    uint32_t proc;
    uint32_t client;
    int dead;
    struct listener *next;
};

static pthread_mutex_t listeners_lock = PTHREAD_MUTEX_INITIALIZER;
static struct listener *listeners;

struct watched {
    enum listener_kind kind;
    AudioObjectID object;
    struct watched *next;
};

static struct watched *watches;

static const AudioObjectPropertyAddress everything = {ANY_PROPERTY, ANY_PROPERTY, ANY_CHANNEL};

static int same_listener(const struct listener *a, const struct listener *b)
{
    if (a->kind != b->kind || a->object != b->object || a->proc != b->proc || a->channel != b->channel ||
        a->input != b->input || memcmp(&a->address, &b->address, sizeof(a->address)))
        return 0;
    return (a->kind != L_OBJECT && a->kind != L_SERVICE) || a->client == b->client;
}

static struct listener *find_listener(const struct listener *wanted)
{
    struct listener *l = listeners;
    while (l && (l->dead || !same_listener(l, wanted))) l = l->next;
    return l;
}

static int hears(const struct listener *l, const AudioObjectPropertyAddress *address, Boolean input)
{
    if (l->address.mSelector != address->mSelector && l->address.mSelector != ANY_PROPERTY) return 0;
    if (l->kind == L_SYSTEM) return 1;
    if (l->channel != address->mElement && l->channel != ANY_CHANNEL) return 0;
    return l->kind == L_STREAM || l->input == input || l->input == ANY_SECTION;
}

static struct listener *proc_listener(const struct listener *like)
{
    struct listener *l = listeners;
    while (l && (l->dead || l->kind != like->kind || l->object != like->object || l->proc != like->proc)) l = l->next;
    return l;
}

struct call {
    uint32_t proc, client, channel, id;
    Boolean input;
};

static OSStatus watch_listener(AudioObjectID object, UInt32 count, const AudioObjectPropertyAddress *addresses,
                               void *client)
{
    enum listener_kind kind = ((struct watched *)client)->kind;
    struct call calls[MAX_CALLS];
    unsigned n = 0;
    pthread_mutex_lock(&listeners_lock);
    for (struct listener *first = listeners; first; first = first->next) {
        if (first->dead || first->kind != kind || first->object != object || first != proc_listener(first)) continue;
        for (UInt32 k = 0; k < count; ++k) {
            for (int input = kind == L_DEVICE; input >= 0 && n < MAX_CALLS; --input) {
                AudioObjectPropertyScope scope = addresses[k].mScope;
                if (kind == L_DEVICE && scope == (input ? kAudioDevicePropertyScopeOutput : kAudioDevicePropertyScopeInput))
                    continue;
                struct listener *l = first;
                while (l && (l->dead || l->kind != kind || l->object != object || l->proc != first->proc ||
                             !hears(l, &addresses[k], (Boolean)input)))
                    l = l->next;
                if (l)
                    calls[n++] = (struct call){l->proc, l->client, addresses[k].mElement, addresses[k].mSelector,
                                               (Boolean)input};
            }
        }
    }
    pthread_mutex_unlock(&listeners_lock);
    for (unsigned k = 0; k < n; ++k) {
        const struct call *a = &calls[k];
        uint32_t system[2] = {a->id, a->client};
        uint32_t device[5] = {object, a->channel, a->input, a->id, a->client};
        uint32_t stream[4] = {object, a->channel, a->id, a->client};
        audio_guest_call(a->proc, kind == L_SYSTEM ? system : kind == L_DEVICE ? device : stream,
                         kind == L_SYSTEM ? 2 : kind == L_DEVICE ? 5 : 4);
    }
    return noErr;
}

static OSStatus watch(enum listener_kind kind, AudioObjectID object)
{
    pthread_mutex_lock(&listeners_lock);
    struct watched *w = watches;
    while (w && (w->kind != kind || w->object != object)) w = w->next;
    struct watched *added = w ? NULL : calloc(1, sizeof(*added));
    pthread_mutex_unlock(&listeners_lock);
    if (w) return noErr;
    if (!added) return kAudioHardwareUnspecifiedError;
    added->kind = kind;
    added->object = object;
    OSStatus s = AudioObjectAddPropertyListener(object, &everything, watch_listener, added);
    if (s) {
        free(added);
        if (s == kAudioHardwareBadObjectError)
            s = kind == L_DEVICE ? kAudioHardwareBadDeviceError : kind == L_STREAM ? kAudioHardwareBadStreamError : s;
        return s;
    }
    pthread_mutex_lock(&listeners_lock);
    added->next = watches;
    watches = added;
    pthread_mutex_unlock(&listeners_lock);
    return noErr;
}

static OSStatus object_listener(AudioObjectID object, UInt32 count, const AudioObjectPropertyAddress *addresses,
                                void *client)
{
    struct listener *l = client;
    if (l->dead) return noErr;
    uint32_t list = gmalloc(count * sizeof(*addresses) + 4);
    if (!list) return kAudioHardwareUnspecifiedError;
    memcpy(g2h(list), addresses, count * sizeof(*addresses));
    uint32_t args[4] = {object, count, list, l->client};
    OSStatus s = (OSStatus)audio_guest_call(l->proc, args, 4);
    gfree(list);
    return s;
}

static OSStatus add_listener(const struct listener *wanted)
{
    struct listener *l = malloc(sizeof(*l));
    if (!l) return kAudioHardwareUnspecifiedError;
    *l = *wanted;
    pthread_mutex_lock(&listeners_lock);
    int taken = find_listener(wanted) != NULL;
    struct listener *earlier = l->kind == L_DEVICE ? proc_listener(l) : NULL;
    if (earlier) l->client = earlier->client;
    pthread_mutex_unlock(&listeners_lock);
    OSStatus s = taken ? kAudioHardwareIllegalOperationError
        : l->kind == L_OBJECT ? AudioObjectAddPropertyListener(l->object, &l->address, object_listener, l)
        : l->kind == L_SERVICE ? AudioHardwareServiceAddPropertyListener(l->object, &l->address, object_listener, l)
        : watch(l->kind, l->object);
    if (s) {
        free(l);
        return s;
    }
    pthread_mutex_lock(&listeners_lock);
    struct listener **end = &listeners;
    while (*end) end = &(*end)->next;
    *end = l;
    pthread_mutex_unlock(&listeners_lock);
    return noErr;
}

static OSStatus remove_listener(const struct listener *wanted)
{
    pthread_mutex_lock(&listeners_lock);
    struct listener *l = find_listener(wanted);
    if (l) l->dead = 1;
    pthread_mutex_unlock(&listeners_lock);
    if (l && l->kind == L_OBJECT) return AudioObjectRemovePropertyListener(l->object, &l->address, object_listener, l);
    if (l && l->kind == L_SERVICE)
        return AudioHardwareServiceRemovePropertyListener(l->object, &l->address, object_listener, l);
    return noErr;
}

static struct listener system_listener(struct gcall *c)
{
    struct listener l = {L_SYSTEM, kAudioObjectSystemObject, {A(c, 0), 0, 0}, 0, 0, A(c, 1), 0, 0, NULL};
    return l;
}

static struct listener device_listener(struct gcall *c)
{
    struct listener l = {L_DEVICE, A(c, 0), {A(c, 3), 0, 0}, A(c, 1), (Boolean)A(c, 2), A(c, 4), 0, 0, NULL};
    return l;
}

static struct listener stream_listener(struct gcall *c)
{
    struct listener l = {L_STREAM, A(c, 0), {A(c, 2), 0, 0}, A(c, 1), 0, A(c, 3), 0, 0, NULL};
    return l;
}

static struct listener address_listener(struct gcall *c, enum listener_kind kind)
{
    struct listener l = {kind, A(c, 0), {0, 0, 0}, 0, 0, A(c, 2), A(c, 3), 0, NULL};
    if (A(c, 1)) memcpy(&l.address, AP(c, 1), sizeof(l.address));
    return l;
}

static void add(struct gcall *c, struct listener l, uint32_t client)
{
    l.client = client;
    OSStatus s = l.proc ? add_listener(&l) : kAudioHardwareIllegalOperationError;
    if (audio_trace()) {
        char id[16];
        audio_log("listener on object %u for %s -> %d", l.object, audio_fourcc(l.address.mSelector, id), (int)s);
    }
    R32(c, (uint32_t)s);
}

static void take(struct gcall *c, struct listener l) { R32(c, (uint32_t)remove_listener(&l)); }

BRIDGE(b_AudioHardwareAddPropertyListener) { add(c, system_listener(c), A(c, 2)); }
BRIDGE(b_AudioHardwareRemovePropertyListener) { take(c, system_listener(c)); }
BRIDGE(b_AudioDeviceAddPropertyListener) { add(c, device_listener(c), A(c, 5)); }
BRIDGE(b_AudioDeviceRemovePropertyListener) { take(c, device_listener(c)); }
BRIDGE(b_AudioStreamAddPropertyListener) { add(c, stream_listener(c), A(c, 4)); }
BRIDGE(b_AudioStreamRemovePropertyListener) { take(c, stream_listener(c)); }
BRIDGE(b_AudioObjectAddPropertyListener) { add(c, address_listener(c, L_OBJECT), A(c, 3)); }
BRIDGE(b_AudioObjectRemovePropertyListener) { take(c, address_listener(c, L_OBJECT)); }
BRIDGE(b_AudioHardwareServiceAddPropertyListener) { add(c, address_listener(c, L_SERVICE), A(c, 3)); }
BRIDGE(b_AudioHardwareServiceRemovePropertyListener) { take(c, address_listener(c, L_SERVICE)); }

/* Listeners that are blocks, called on a queue of the program's choice. */
struct block_listener {
    AudioObjectID object;
    AudioObjectPropertyAddress address;
    uint32_t queue, block, copy;
    AudioObjectPropertyListenerBlock host;
    struct block_listener *next;
};

static struct block_listener *block_listeners;

static void run_listener(const void *block, UInt32 count, const AudioObjectPropertyAddress *addresses)
{
    const uint32_t guest = s32_host_block_guest(block), list = gmalloc(count * sizeof(*addresses) + 4);
    if (!list) return;
    memcpy(g2h(list), addresses, count * sizeof(*addresses));
    const uint32_t args[3] = {guest, count, list};
    audio_guest_call(gr32(guest + 12), args, 3);
    gfree(list);
}

BRIDGE(b_AudioObjectAddPropertyListenerBlock)
{
    if (!A(c, 1) || !A(c, 3)) {
        R32(c, (uint32_t)kAudioHardwareIllegalOperationError);
        return;
    }
    struct block_listener *l = calloc(1, sizeof(*l));
    l->object = A(c, 0);
    memcpy(&l->address, AP(c, 1), sizeof(l->address));
    l->queue = A(c, 2);
    l->block = A(c, 3);
    l->host = s32_host_block(l->block, run_listener);
    l->copy = s32_host_block_guest(l->host);
    const OSStatus s = AudioObjectAddPropertyListenerBlock(l->object, &l->address, s32_dispatch_queue_host(l->queue), l->host);
    if (s) {
        _Block_release(l->host);
        free(l);
    } else {
        pthread_mutex_lock(&listeners_lock);
        l->next = block_listeners;
        block_listeners = l;
        pthread_mutex_unlock(&listeners_lock);
    }
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioObjectRemovePropertyListenerBlock)
{
    AudioObjectPropertyAddress address = {0, 0, 0};
    if (A(c, 1)) memcpy(&address, AP(c, 1), sizeof(address));
    pthread_mutex_lock(&listeners_lock);
    struct block_listener **link = &block_listeners, *l;
    while ((l = *link) && (l->object != A(c, 0) || l->queue != A(c, 2) || (l->block != A(c, 3) && l->copy != A(c, 3)) ||
                           memcmp(&l->address, &address, sizeof(address))))
        link = &l->next;
    if (l) *link = l->next;
    pthread_mutex_unlock(&listeners_lock);
    OSStatus s = noErr;
    if (l) {
        s = AudioObjectRemovePropertyListenerBlock(l->object, &l->address, s32_dispatch_queue_host(l->queue), l->host);
        _Block_release(l->host);
        free(l);
    }
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioHardwareCreateAggregateDevice)
{
    CFTypeRef description = s32_cf_from_guest(A(c, 0));
    AudioObjectID made = 0;
    OSStatus s = AudioHardwareCreateAggregateDevice(description, &made);
    if (description) CFRelease(description);
    if (A(c, 1)) gw32(A(c, 1), made);
    R32(c, (uint32_t)s);
}
BRIDGE(b_AudioHardwareDestroyAggregateDevice) { R32(c, (uint32_t)AudioHardwareDestroyAggregateDevice(A(c, 0))); }

static UInt32 frames_of(const struct ioproc *p, const AudioBufferList *out)
{
    if (!out || !out->mNumberBuffers) return 0;
    const AudioBuffer *b = &out->mBuffers[0];
    uint32_t per = (p->bits ? p->bits / 8 : 4) * (b->mNumberChannels ? b->mNumberChannels : 1);
    return per ? b->mDataByteSize / per : 0;
}

static void put_time(uint32_t guest, const AudioTimeStamp *t)
{
    if (t) {
        memcpy(g2h(guest), t, sizeof(*t));
        s32_time_field_to_guest(g2h(guest), 8);
    } else {
        memset(g2h(guest), 0, sizeof(*t));
    }
}

static OSStatus ioproc_trampoline(AudioObjectID device, const AudioTimeStamp *now, const AudioBufferList *in,
                                  const AudioTimeStamp *in_time, AudioBufferList *out,
                                  const AudioTimeStamp *out_time, void *client)
{
    struct ioproc *p = client;
    OSStatus status = noErr;
    if (!p->dead) {
        put_time(p->times, now);
        put_time(p->times + 64, in_time);
        put_time(p->times + 128, out_time);
        uint32_t gin = in && in->mNumberBuffers ? gabl_from_host(&p->in, in, 1) : p->empty_list;
        uint32_t gout = out && out->mNumberBuffers ? gabl_from_host(&p->out, out, 0) : p->empty_list;
        uint32_t args[7] = {device, now ? p->times : 0, gin, in_time ? p->times + 64 : 0, gout,
                            out_time ? p->times + 128 : 0, p->guest_client};
        if (p->block) args[0] = p->block;
        status = (OSStatus)audio_guest_call(p->block ? gr32(p->block + 12) : p->guest_proc, args, p->block ? 6 : 7);
        if (out && out->mNumberBuffers && gout) gabl_to_host(&p->out, out);
    } else if (out) {
        for (UInt32 k = 0; k < out->mNumberBuffers; ++k) {
            if (out->mBuffers[k].mData) memset(out->mBuffers[k].mData, 0, out->mBuffers[k].mDataByteSize);
        }
    }
    if (out) audio_tap_process(p->tap, out, frames_of(p, out));
    return status;
}

static OSStatus create_with_block(struct ioproc *p, uint32_t queue)
{
    return AudioDeviceCreateIOProcIDWithBlock(&p->host_id, p->device, s32_dispatch_queue_host(queue),
        ^(const AudioTimeStamp *now, const AudioBufferList *in, const AudioTimeStamp *in_time, AudioBufferList *out,
          const AudioTimeStamp *out_time) { ioproc_trampoline(p->device, now, in, in_time, out, out_time, p); });
}

static struct ioproc *add_any(AudioDeviceID device, uint32_t proc, uint32_t client, int legacy, uint32_t block,
                              uint32_t queue, OSStatus *status)
{
    pthread_mutex_lock(&procs_lock);
    struct ioproc *p = block ? NULL : procs;
    while (p && (p->dead || p->device != device || p->block || p->guest_proc != proc)) p = p->next;
    pthread_mutex_unlock(&procs_lock);
    if (p || (!proc && !block)) {
        *status = kAudioHardwareIllegalOperationError;
        return NULL;
    }
    p = calloc(1, sizeof(*p));
    if (!p) {
        *status = kAudioHardwareUnspecifiedError;
        return NULL;
    }
    p->device = device;
    p->guest_proc = proc;
    p->guest_client = client;
    p->legacy = legacy;
    p->times = gcalloc(1, 3 * G_TIMESTAMP_SIZE);
    p->empty_list = gcalloc(1, g_abl_size(1));
    p->tap = audio_tap_new("ioproc");
    p->block = s32_block_copy(block);
    *status = block ? create_with_block(p, queue) : AudioDeviceCreateIOProcID(device, ioproc_trampoline, p, &p->host_id);
    if (*status) {
        s32_block_release(p->block);
        free(p);
        return NULL;
    }
    p->handle = handle_for_opaque(p);
    pthread_mutex_lock(&procs_lock);
    p->next = procs;
    procs = p;
    pthread_mutex_unlock(&procs_lock);
    if (audio_trace()) audio_log("ioproc 0x%08x added on device %u (guest proc 0x%08x)", p->handle, device, proc);
    return p;
}

static struct ioproc *add_proc(AudioDeviceID device, uint32_t proc, uint32_t client, int legacy, OSStatus *status)
{
    return add_any(device, proc, client, legacy, 0, 0, status);
}

static void update_format(struct ioproc *p)
{
    AudioStreamBasicDescription format;
    UInt32 size = sizeof(format);
    if (AudioDeviceGetProperty(p->device, 0, 0, kAudioDevicePropertyStreamFormat, &size, &format) == noErr) {
        p->bits = format.mBitsPerChannel;
        audio_tap_set_format(p->tap, &format);
    }
}

static OSStatus remove_proc(AudioDeviceID device, uint32_t guest)
{
    pthread_mutex_lock(&procs_lock);
    struct ioproc *p = find_proc_locked(device, guest);
    if (p) p->dead = 1;
    pthread_mutex_unlock(&procs_lock);
    if (!p) return kAudioHardwareIllegalOperationError;
    if (p->running) AudioDeviceStop(device, p->host_id);
    OSStatus s = AudioDeviceDestroyIOProcID(device, p->host_id);
    audio_tap_flush(p->tap);
    handle_drop(p->handle);
    return s;
}

BRIDGE(b_AudioDeviceAddIOProc)
{
    OSStatus s;
    add_proc(A(c, 0), A(c, 1), A(c, 2), 1, &s);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioDeviceRemoveIOProc) { R32(c, (uint32_t)remove_proc(A(c, 0), A(c, 1))); }

BRIDGE(b_AudioDeviceCreateIOProcID)
{
    OSStatus s;
    struct ioproc *p = add_proc(A(c, 0), A(c, 1), A(c, 2), 0, &s);
    if (A(c, 3)) gw32(A(c, 3), p ? p->handle : 0);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioDeviceCreateIOProcIDWithBlock)
{
    OSStatus s;
    struct ioproc *p = add_any(A(c, 1), 0, 0, 0, A(c, 3), A(c, 2), &s);
    if (A(c, 0)) gw32(A(c, 0), p ? p->handle : 0);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioDeviceDestroyIOProcID) { R32(c, A(c, 1) ? (uint32_t)remove_proc(A(c, 0), A(c, 1)) : 0); }

static OSStatus start_proc(AudioDeviceID device, uint32_t guest, AudioTimeStamp *when, UInt32 flags, int at_time)
{
    if (!guest) return at_time ? AudioDeviceStartAtTime(device, NULL, when, flags) : AudioDeviceStart(device, NULL);
    pthread_mutex_lock(&procs_lock);
    struct ioproc *p = find_proc_locked(device, guest);
    pthread_mutex_unlock(&procs_lock);
    if (!p) return kAudioHardwareIllegalOperationError;
    update_format(p);
    OSStatus s = at_time ? AudioDeviceStartAtTime(device, p->host_id, when, flags) : AudioDeviceStart(device, p->host_id);
    if (!s) p->running = 1;
    if (audio_trace()) audio_log("AudioDeviceStart device=%u proc=0x%08x -> %d", device, guest, (int)s);
    return s;
}

BRIDGE(b_AudioDeviceStart) { R32(c, (uint32_t)start_proc(A(c, 0), A(c, 1), NULL, 0, 0)); }
BRIDGE(b_AudioDeviceStartAtTime)
{
    AudioTimeStamp when;
    memcpy(&when, AP(c, 2), sizeof(when));
    s32_time_field_to_host(&when, 8);
    OSStatus s = start_proc(A(c, 0), A(c, 1), &when, A(c, 3), 1);
    s32_time_field_to_guest(&when, 8);
    memcpy(AP(c, 2), &when, sizeof(when));
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioDeviceStop)
{
    AudioDeviceID device = A(c, 0);
    if (!A(c, 1)) {
        R32(c, (uint32_t)AudioDeviceStop(device, NULL));
        return;
    }
    pthread_mutex_lock(&procs_lock);
    struct ioproc *p = find_proc_locked(device, A(c, 1));
    pthread_mutex_unlock(&procs_lock);
    if (!p) {
        R32(c, (uint32_t)kAudioHardwareIllegalOperationError);
        return;
    }
    OSStatus s = AudioDeviceStop(device, p->host_id);
    p->running = 0;
    audio_tap_flush(p->tap);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioDeviceGetCurrentTime)
{
    AudioTimeStamp t;
    OSStatus s = AudioDeviceGetCurrentTime(A(c, 0), &t);
    s32_time_field_to_guest(&t, 8);
    if (!s) memcpy(AP(c, 1), &t, sizeof(t));
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioDeviceTranslateTime)
{
    AudioTimeStamp in, out;
    memcpy(&in, AP(c, 1), sizeof(in));
    memcpy(&out, AP(c, 2), sizeof(out));
    s32_time_field_to_host(&in, 8);
    OSStatus s = AudioDeviceTranslateTime(A(c, 0), &in, &out);
    s32_time_field_to_guest(&out, 8);
    if (!s) memcpy(AP(c, 2), &out, sizeof(out));
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioDeviceGetNearestStartTime)
{
    AudioTimeStamp t;
    memcpy(&t, AP(c, 1), sizeof(t));
    s32_time_field_to_host(&t, 8);
    OSStatus s = AudioDeviceGetNearestStartTime(A(c, 0), &t, A(c, 2));
    s32_time_field_to_guest(&t, 8);
    if (!s) memcpy(AP(c, 1), &t, sizeof(t));
    R32(c, (uint32_t)s);
}

/* only a driver plug-in that the system itself has loaded owns audio objects; any other caller is refused */
BRIDGE(b_plugin_only) { R32(c, kAudioHardwareIllegalOperationError); }

static void plugin_new_object(struct gcall *c, uint32_t out)
{
    if (out) gw32(out, 0);
    R32(c, kAudioHardwareIllegalOperationError);
}

BRIDGE(b_plugin_new_object_1) { plugin_new_object(c, A(c, 1)); }
BRIDGE(b_plugin_new_object_2) { plugin_new_object(c, A(c, 2)); }
BRIDGE(b_plugin_new_object_3) { plugin_new_object(c, A(c, 3)); }

static const struct bridge_def defs[] = {
    BFN("_AudioGetCurrentHostTime", b_AudioGetCurrentHostTime),
    BFN("_AudioGetHostClockFrequency", b_AudioGetHostClockFrequency),
    BFN("_AudioGetHostClockMinimumTimeDelta", b_AudioGetHostClockMinimumTimeDelta),
    BFN("_AudioConvertHostTimeToNanos", b_AudioConvertHostTimeToNanos),
    BFN("_AudioConvertNanosToHostTime", b_AudioConvertNanosToHostTime),
    BFN("_AudioHardwareClaimAudioDeviceID", b_plugin_new_object_1),
    BFN("_AudioHardwareClaimAudioStreamID", b_plugin_new_object_2),
    BFN("_AudioObjectCreate", b_plugin_new_object_3),
    BFN("_AudioHardwareDevicesCreated", b_plugin_only),
    BFN("_AudioHardwareDevicesDied", b_plugin_only),
    BFN("_AudioHardwareDevicePropertyChanged", b_plugin_only),
    BFN("_AudioHardwareStreamsCreated", b_plugin_only),
    BFN("_AudioHardwareStreamsDied", b_plugin_only),
    BFN("_AudioHardwareStreamPropertyChanged", b_plugin_only),
    BFN("_AudioObjectPropertiesChanged", b_plugin_only),
    BFN("_AudioObjectsPublishedAndDied", b_plugin_only),
    BFN("_AudioHardwareGetProperty", b_AudioHardwareGetProperty),
    BFN("_AudioHardwareGetPropertyInfo", b_AudioHardwareGetPropertyInfo),
    BFN("_AudioHardwareSetProperty", b_AudioHardwareSetProperty),
    BFN("_AudioHardwareAddPropertyListener", b_AudioHardwareAddPropertyListener),
    BFN("_AudioHardwareRemovePropertyListener", b_AudioHardwareRemovePropertyListener),
    BFN("_AudioHardwareUnload", b_AudioHardwareUnload),
    BFN("_AudioDeviceGetProperty", b_AudioDeviceGetProperty),
    BFN("_AudioDeviceGetPropertyInfo", b_AudioDeviceGetPropertyInfo),
    BFN("_AudioDeviceSetProperty", b_AudioDeviceSetProperty),
    BFN("_AudioDeviceAddPropertyListener", b_AudioDeviceAddPropertyListener),
    BFN("_AudioDeviceRemovePropertyListener", b_AudioDeviceRemovePropertyListener),
    BFN("_AudioDeviceAddIOProc", b_AudioDeviceAddIOProc),
    BFN("_AudioDeviceRemoveIOProc", b_AudioDeviceRemoveIOProc),
    BFN("_AudioDeviceCreateIOProcID", b_AudioDeviceCreateIOProcID),
    BFN("_AudioDeviceDestroyIOProcID", b_AudioDeviceDestroyIOProcID),
    BFN("_AudioDeviceCreateIOProcIDWithBlock", b_AudioDeviceCreateIOProcIDWithBlock),
    BFN("_AudioObjectAddPropertyListenerBlock", b_AudioObjectAddPropertyListenerBlock),
    BFN("_AudioObjectRemovePropertyListenerBlock", b_AudioObjectRemovePropertyListenerBlock),
    BFN("_AudioHardwareCreateAggregateDevice", b_AudioHardwareCreateAggregateDevice),
    BFN("_AudioHardwareDestroyAggregateDevice", b_AudioHardwareDestroyAggregateDevice),
    BFN("_AudioDeviceStart", b_AudioDeviceStart),
    BFN("_AudioDeviceStartAtTime", b_AudioDeviceStartAtTime),
    BFN("_AudioDeviceStop", b_AudioDeviceStop),
    BFN("_AudioDeviceGetCurrentTime", b_AudioDeviceGetCurrentTime),
    BFN("_AudioDeviceTranslateTime", b_AudioDeviceTranslateTime),
    BFN("_AudioDeviceGetNearestStartTime", b_AudioDeviceGetNearestStartTime),
    BFN("_AudioStreamGetProperty", b_AudioStreamGetProperty),
    BFN("_AudioStreamGetPropertyInfo", b_AudioStreamGetPropertyInfo),
    BFN("_AudioStreamSetProperty", b_AudioStreamSetProperty),
    BFN("_AudioStreamAddPropertyListener", b_AudioStreamAddPropertyListener),
    BFN("_AudioStreamRemovePropertyListener", b_AudioStreamRemovePropertyListener),
    BFN("_AudioObjectShow", b_AudioObjectShow),
    BFN("_AudioObjectHasProperty", b_AudioObjectHasProperty),
    BFN("_AudioObjectIsPropertySettable", b_AudioObjectIsPropertySettable),
    BFN("_AudioObjectGetPropertyDataSize", b_AudioObjectGetPropertyDataSize),
    BFN("_AudioObjectGetPropertyData", b_AudioObjectGetPropertyData),
    BFN("_AudioObjectSetPropertyData", b_AudioObjectSetPropertyData),
    BFN("_AudioObjectAddPropertyListener", b_AudioObjectAddPropertyListener),
    BFN("_AudioObjectRemovePropertyListener", b_AudioObjectRemovePropertyListener),
    BFN("_AudioHardwareServiceHasProperty", b_AudioHardwareServiceHasProperty),
    BFN("_AudioHardwareServiceIsPropertySettable", b_AudioHardwareServiceIsPropertySettable),
    BFN("_AudioHardwareServiceGetPropertyDataSize", b_AudioHardwareServiceGetPropertyDataSize),
    BFN("_AudioHardwareServiceGetPropertyData", b_AudioHardwareServiceGetPropertyData),
    BFN("_AudioHardwareServiceSetPropertyData", b_AudioHardwareServiceSetPropertyData),
    BFN("_AudioHardwareServiceAddPropertyListener", b_AudioHardwareServiceAddPropertyListener),
    BFN("_AudioHardwareServiceRemovePropertyListener", b_AudioHardwareServiceRemovePropertyListener),
    BFN("_AudioDeviceRead", b_AudioDeviceRead),
};

void bridge_audio_hal_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
