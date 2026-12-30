#include "audio.h"
#include "cf.h"
#include "handles.h"
#include "window.h"
#include "../log.h"

#include <stdatomic.h>
#include <stdlib.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

#define badComponentInstance ((OSStatus)0x80008001)
#define memFullErr ((OSStatus)-108)
#define unimpErr ((OSStatus)-4)

enum {
    UNIT_MAGIC = 0x756e6974,
    GRAPH_MAGIC = 0x67726170,
    COMPONENT_MAGIC = 0x636f6d70,
    V1_COMPONENT_TYPE = 0x61756e74,
    MAX_NOTIFIES = 16,
    V1_INPUT_CALLBACK = 7,
    PROP_CPU_LOAD = 6,
    PROP_RATE_CONVERSION = 9,
    PROP_PARAMETER_VALUE_FROM_STRING = 38,
    G_HOST_CALLBACKS = 16,
    G_START_TIME = 68,
};

enum callback_kind { CB_RENDER, CB_NOTIFY, CB_INPUT, CB_V1 };

struct unit;

struct callback {
    struct unit *unit;
    enum callback_kind kind;
    _Atomic uint64_t target;
    AudioUnitScope scope;
    AudioUnitElement element;
    uint32_t cells;
    UInt32 singles;
    uint32_t turn;
    struct gabl abl;
    struct callback *next;
};

struct listener {
    struct unit *unit;
    AudioUnitPropertyID id;
    uint32_t proc;
    uint32_t refcon;
    int dead;
    struct listener *next;
};

struct stored_layout {
    int used;
    AudioUnitScope scope;
    AudioUnitElement element;
    UInt32 size;
    uint8_t bytes[64];
};

struct unit {
    uint32_t magic;
    AudioComponentInstance host;
    uint32_t handle;
    AudioComponentDescription desc;
    int graph_owned;
    int notify_installed;
    struct audio_tap *tap;
    pthread_mutex_t lock;
    struct callback *callbacks;
    struct callback *_Atomic notifies[MAX_NOTIFIES];
    struct listener *listeners;
    struct gabl render_scratch;
    struct stored_layout layouts[4];
    int v1_alias;
    uint32_t rate_conversion;
    uint32_t host_callbacks[G_HOST_CALLBACKS / 4];
    struct unit *next;
};

static pthread_mutex_t units_lock = PTHREAD_MUTEX_INITIALIZER;
static struct unit *units;

static uint64_t pack(uint32_t proc, uint32_t refcon)
{
    return (uint64_t)proc | ((uint64_t)refcon << 32);
}

static struct unit *unit_of(uint32_t handle)
{
    struct unit *u = handle_host(handle);
    return u && u->magic == UNIT_MAGIC ? u : NULL;
}

static AudioComponentInstance host_of(uint32_t handle)
{
    struct unit *u = unit_of(handle);
    return u ? u->host : NULL;
}

static int is_device_output(const AudioComponentDescription *d)
{
    return d->componentType == kAudioUnitType_Output && d->componentSubType != kAudioUnitSubType_GenericOutput;
}

static void trace_status(const char *what, const struct unit *u, uint32_t id, uint32_t scope, uint32_t element,
                         OSStatus s)
{
    if (!audio_trace()) return;
    char sub[16], err[16];
    audio_log("%s unit=0x%08x (%s) id=%u scope=%u element=%u -> %s", what, u ? u->handle : 0,
              u ? audio_fourcc(u->desc.componentSubType, sub) : "?", id, scope, element,
              s ? audio_fourcc((uint32_t)s, err) : "ok");
}

static void call_guest_render(struct callback *cb, AudioUnitRenderActionFlags *flags, const AudioTimeStamp *time,
                              UInt32 bus, UInt32 frames, AudioBufferList *io, OSStatus *status)
{
    uint64_t target = atomic_load_explicit(&cb->target, memory_order_acquire);
    uint32_t proc = (uint32_t)target, refcon = (uint32_t)(target >> 32);
    if (!proc) {
        if (cb->kind == CB_RENDER && io) {
            for (UInt32 k = 0; k < io->mNumberBuffers; ++k) {
                if (io->mBuffers[k].mData) memset(io->mBuffers[k].mData, 0, io->mBuffers[k].mDataByteSize);
            }
        }
        return;
    }
    gw32(cb->cells, flags ? *flags : 0);
    if (time) {
        memcpy(g2h(cb->cells + 4), time, sizeof(*time));
        s32_time_field_to_guest(g2h(cb->cells + 4), 8);
    } else {
        memset(g2h(cb->cells + 4), 0, sizeof(*time));
    }
    uint32_t list = io ? gabl_from_host(&cb->abl, io, cb->kind == CB_NOTIFY) : 0;
    uint32_t args[6] = {refcon, cb->cells, time ? cb->cells + 4 : 0, bus, frames, list};
    OSStatus s = (OSStatus)audio_guest_call(proc, args, 6);
    if (flags) *flags = gr32(cb->cells);
    if (io && list) gabl_to_host(&cb->abl, io);
    if (status) *status = s;
}

static __thread uint32_t render_turn; /* the program's call of AudioUnitRender that runs, 0 when the device asks */

/* Apple's converter unit can ask for one more frame without an end; an empty answer ends its request */
static int stalls(struct callback *cb, UInt32 frames, AudioBufferList *io)
{
    if (frames != 1 || cb->turn != render_turn) {
        cb->turn = render_turn;
        cb->singles = 1;
        return 0;
    }
    if (!cb->singles || ++cb->singles < 10 || !io) return 0;
    cb->singles = 0;
    for (UInt32 k = 0; k < io->mNumberBuffers; ++k) io->mBuffers[k].mDataByteSize = 0;
    return 1;
}

static OSStatus render_trampoline(void *refcon, AudioUnitRenderActionFlags *flags, const AudioTimeStamp *time,
                                  UInt32 bus, UInt32 frames, AudioBufferList *io)
{
    OSStatus status = noErr;
    if (stalls(refcon, frames, io)) return noErr;
    call_guest_render(refcon, flags, time, bus, frames, io, &status);
    return status;
}

static OSStatus v1_trampoline(void *refcon, AudioUnitRenderActionFlags *flags, const AudioTimeStamp *time,
                              UInt32 bus, UInt32 frames, AudioBufferList *io)
{
    struct callback *cb = refcon;
    uint64_t target = atomic_load_explicit(&cb->target, memory_order_acquire);
    uint32_t proc = (uint32_t)target, guest_refcon = (uint32_t)(target >> 32);
    if (!io || !io->mNumberBuffers || stalls(cb, frames, io)) return noErr;
    for (UInt32 k = 1; k < io->mNumberBuffers; ++k) {
        if (io->mBuffers[k].mData) memset(io->mBuffers[k].mData, 0, io->mBuffers[k].mDataByteSize);
    }
    if (!proc) {
        if (io->mBuffers[0].mData) memset(io->mBuffers[0].mData, 0, io->mBuffers[0].mDataByteSize);
        return noErr;
    }
    AudioBufferList one = {1, {io->mBuffers[0]}};
    uint32_t list = gabl_from_host(&cb->abl, &one, 0);
    if (time) {
        memcpy(g2h(cb->cells + 4), time, sizeof(*time));
        s32_time_field_to_guest(g2h(cb->cells + 4), 8);
    }
    uint32_t args[5] = {guest_refcon, flags ? *flags : 0, cb->cells + 4, bus, list + G_ABL_HEADER};
    OSStatus s = (OSStatus)audio_guest_call(proc, args, 5);
    gabl_to_host(&cb->abl, &one);
    io->mBuffers[0] = one.mBuffers[0];
    return s;
}

static OSStatus unit_notify(void *refcon, AudioUnitRenderActionFlags *flags, const AudioTimeStamp *time, UInt32 bus,
                            UInt32 frames, AudioBufferList *io)
{
    struct unit *u = refcon;
    for (int k = 0; k < MAX_NOTIFIES; ++k) {
        struct callback *cb = atomic_load_explicit(&u->notifies[k], memory_order_acquire);
        if (cb) call_guest_render(cb, flags, time, bus, frames, io, NULL);
    }
    if (u->tap && (*flags & kAudioUnitRenderAction_PostRender) && bus == 0 && io) audio_tap_process(u->tap, io, frames);
    return noErr;
}

static struct callback *new_callback(struct unit *u, enum callback_kind kind, AudioUnitScope scope,
                                     AudioUnitElement element)
{
    struct callback *cb = calloc(1, sizeof(*cb));
    if (!cb) return NULL;
    cb->unit = u;
    cb->kind = kind;
    cb->scope = scope;
    cb->element = element;
    cb->cells = gcalloc(1, 4 + G_TIMESTAMP_SIZE);
    if (!cb->cells) {
        free(cb);
        return NULL;
    }
    pthread_mutex_lock(&u->lock);
    cb->next = u->callbacks;
    u->callbacks = cb;
    pthread_mutex_unlock(&u->lock);
    return cb;
}

static struct callback *find_callback(struct unit *u, enum callback_kind kind, AudioUnitScope scope,
                                      AudioUnitElement element)
{
    pthread_mutex_lock(&u->lock);
    struct callback *found = NULL;
    for (struct callback *cb = u->callbacks; cb; cb = cb->next) {
        if (cb->kind == kind && cb->scope == scope && cb->element == element) {
            found = cb;
            break;
        }
    }
    pthread_mutex_unlock(&u->lock);
    return found;
}

static OSStatus install_notify(struct unit *u)
{
    if (u->notify_installed) return noErr;
    OSStatus s = AudioUnitAddRenderNotify(u->host, unit_notify, u);
    if (!s) u->notify_installed = 1;
    return s;
}

static void refresh_tap_format(struct unit *u)
{
    if (!u->tap) return;
    AudioStreamBasicDescription format;
    UInt32 size = sizeof(format);
    if (!AudioUnitGetProperty(u->host, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Output, 0, &format, &size))
        audio_tap_set_format(u->tap, &format);
}

static int guard_output(struct unit *u)
{
    if (!is_device_output(&u->desc)) return 1;
    if (!u->tap) u->tap = audio_tap_new("unit");
    if (install_notify(u) == noErr) return 1;
    s32_warn("audio: could not install the output tap on unit 0x%08x%s", u->handle,
             s32_muted() ? "; it will not start while muted" : "");
    return !s32_muted();
}

static struct unit *wrap(AudioComponentInstance host, int graph_owned)
{
    if (!host) return NULL;
    pthread_mutex_lock(&units_lock);
    for (struct unit *u = units; u; u = u->next) {
        if (u->host == host) {
            pthread_mutex_unlock(&units_lock);
            return u;
        }
    }
    struct unit *u = calloc(1, sizeof(*u));
    if (!u) {
        pthread_mutex_unlock(&units_lock);
        return NULL;
    }
    u->magic = UNIT_MAGIC;
    u->host = host;
    u->graph_owned = graph_owned;
    pthread_mutex_init(&u->lock, NULL);
    AudioComponentGetDescription(AudioComponentInstanceGetComponent(host), &u->desc);
    u->handle = handle_for_opaque(u);
    u->next = units;
    units = u;
    pthread_mutex_unlock(&units_lock);
    guard_output(u);
    if (audio_trace()) {
        char type[16], sub[16];
        audio_log("unit 0x%08x is %s/%s%s", u->handle, audio_fourcc(u->desc.componentType, type),
                  audio_fourcc(u->desc.componentSubType, sub), u->tap ? " (device output, tapped)" : "");
    }
    return u;
}

static void retire(struct unit *u)
{
    if (!u) return;
    pthread_mutex_lock(&units_lock);
    for (struct unit **p = &units; *p; p = &(*p)->next) {
        if (*p == u) {
            *p = u->next;
            break;
        }
    }
    pthread_mutex_unlock(&units_lock);
    audio_tap_flush(u->tap);
    handle_drop(u->handle);
    u->magic = 0;
}

static void release(struct unit *u)
{
    struct callback *cb = u->callbacks;
    while (cb) {
        struct callback *next = cb->next;
        gabl_free(&cb->abl);
        gfree(cb->cells);
        free(cb);
        cb = next;
    }
    struct listener *l = u->listeners;
    while (l) {
        struct listener *next = l->next;
        free(l);
        l = next;
    }
    gabl_free(&u->render_scratch);
    pthread_mutex_destroy(&u->lock);
    free(u);
}

struct component {
    uint32_t magic;
    AudioComponent host;
    uint32_t handle;
    int alias;
    AudioComponentDescription v1;
    struct component *next;
};

static struct component *components;

static const uint32_t v1_types[][2] = {
    {0x6f757420, kAudioUnitType_Output}, {0x6d757365, kAudioUnitType_MusicDevice},
    {0x666d7463, kAudioUnitType_FormatConverter}, {0x73726376, kAudioUnitType_FormatConverter},
    {0x65666374, kAudioUnitType_Effect}, {0x6d697872, kAudioUnitType_Mixer},
};

static int v1_to_v2(const AudioComponentDescription *in, AudioComponentDescription *out)
{
    if (in->componentType != V1_COMPONENT_TYPE) return 0;
    *out = *in;
    out->componentType = 0;
    for (size_t k = 0; k < sizeof(v1_types) / sizeof(v1_types[0]); ++k) {
        if (v1_types[k][0] == in->componentSubType) out->componentType = v1_types[k][1];
    }
    if (in->componentSubType && !out->componentType) return 0;
    out->componentSubType = in->componentManufacturer;
    out->componentManufacturer = in->componentManufacturer ? kAudioUnitManufacturer_Apple : 0;
    return 1;
}

static AudioComponentDescription v2_to_v1(AudioComponentDescription in)
{
    AudioComponentDescription out = in;
    out.componentType = V1_COMPONENT_TYPE;
    out.componentSubType = 0;
    for (size_t k = 0; k < sizeof(v1_types) / sizeof(v1_types[0]); ++k) {
        if (v1_types[k][1] == in.componentType && !out.componentSubType) out.componentSubType = v1_types[k][0];
    }
    out.componentManufacturer = in.componentSubType;
    return out;
}

static uint32_t component_handle_as(AudioComponent comp, int alias)
{
    if (!comp) return 0;
    pthread_mutex_lock(&units_lock);
    struct component *k = components;
    while (k && (k->host != comp || k->alias != alias)) k = k->next;
    if (!k && (k = calloc(1, sizeof(*k)))) {
        k->magic = COMPONENT_MAGIC;
        k->host = comp;
        k->alias = alias;
        if (alias) {
            AudioComponentDescription d;
            AudioComponentGetDescription(comp, &d);
            k->v1 = v2_to_v1(d);
        }
        k->handle = handle_for_opaque(k);
        k->next = components;
        components = k;
    }
    pthread_mutex_unlock(&units_lock);
    return k ? k->handle : 0;
}

static uint32_t component_handle(AudioComponent comp)
{
    return component_handle_as(comp, 0);
}

static struct component *component_record(uint32_t handle)
{
    struct component *k = handle_host(handle);
    return k && k->magic == COMPONENT_MAGIC ? k : NULL;
}

static AudioComponent component_of(uint32_t handle)
{
    struct unit *u = unit_of(handle);
    if (u) return AudioComponentInstanceGetComponent(u->host);
    struct component *k = component_record(handle);
    return k ? k->host : NULL;
}

static uint32_t find_next(uint32_t previous, uint32_t description)
{
    AudioComponentDescription d, v2;
    memcpy(&d, g2h(description), sizeof(d));
    AudioComponent prev = previous ? component_of(previous) : NULL;
    if (v1_to_v2(&d, &v2)) return component_handle_as(AudioComponentFindNext(prev, &v2), 1);
    return component_handle(AudioComponentFindNext(prev, &d));
}

/* the callback of a version 1 unit fills a single buffer */
static void interleave_input(AudioComponentInstance host)
{
    AudioStreamBasicDescription f;
    UInt32 size = sizeof(f);
    if (AudioUnitGetProperty(host, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &f, &size)) return;
    if (f.mFormatID != kAudioFormatLinearPCM || !(f.mFormatFlags & kAudioFormatFlagIsNonInterleaved)) return;
    f.mFormatFlags &= ~(UInt32)kAudioFormatFlagIsNonInterleaved;
    f.mBytesPerFrame *= f.mChannelsPerFrame;
    f.mBytesPerPacket = f.mBytesPerFrame * f.mFramesPerPacket;
    AudioUnitSetProperty(host, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &f, sizeof(f));
}

static OSStatus new_instance(uint32_t component, uint32_t *out)
{
    AudioComponent comp = component_of(component);
    if (!comp) return badComponentInstance;
    AudioComponentInstance host = NULL;
    OSStatus s = AudioComponentInstanceNew(comp, &host);
    struct unit *u = s ? NULL : wrap(host, 0);
    struct component *record = component_record(component);
    if (u && record && record->alias) {
        u->v1_alias = 1;
        if (is_device_output(&u->desc)) interleave_input(host);
    }
    if (!s && !u) {
        AudioComponentInstanceDispose(host);
        s = memFullErr;
    }
    *out = u ? u->handle : 0;
    if (audio_trace()) audio_log("instance of component 0x%08x -> 0x%08x (%d)", component, *out, (int)s);
    return s;
}

static OSStatus dispose_instance(uint32_t handle)
{
    struct unit *u = unit_of(handle);
    if (!u) return badComponentInstance;
    AudioComponentInstance host = u->host;
    retire(u);
    OSStatus s = AudioComponentInstanceDispose(host);
    audio_player_forget(host);
    release(u);
    return s;
}

int s32_au_kind(uint32_t handle)
{
    if (unit_of(handle)) return 2;
    return component_record(handle) ? 1 : 0;
}

uint32_t s32_au_find_next(uint32_t previous, uint32_t description) { return find_next(previous, description); }

static void *prewarm_main(void *unused)
{
    (void)unused;
    AudioComponentDescription d = {0};
    AudioComponentFindNext(NULL, &d);
    return NULL;
}

void s32_au_prewarm(void)
{
    pthread_t thread;
    if (pthread_create(&thread, NULL, prewarm_main, NULL) == 0) pthread_detach(thread);
}

uint32_t s32_au_count(uint32_t description)
{
    AudioComponentDescription d = {0}, v2;
    if (description) memcpy(&d, g2h(description), sizeof(d));
    return AudioComponentCount(v1_to_v2(&d, &v2) ? &v2 : &d);
}

static void set_pascal_handle(uint32_t handle, CFStringRef text)
{
    if (!handle) return;
    char buffer[256] = {0};
    if (text) CFStringGetCString(text, buffer + 1, sizeof(buffer) - 1, kCFStringEncodingMacRoman);
    size_t length = strlen(buffer + 1);
    buffer[0] = (char)length;
    uint32_t resize = bridge_lookup("_SetHandleSize");
    if (resize) {
        uint32_t args[2] = {handle, (uint32_t)length + 1};
        cpu_call(resize, args, 2);
    }
    uint32_t block = gr32(handle);
    if (block) memcpy(g2h(block), buffer, length + 1);
}

int32_t s32_au_info(uint32_t component, uint32_t cd, uint32_t name_handle, uint32_t info_handle)
{
    AudioComponent comp = component_of(component);
    if (!comp) return badComponentInstance;
    AudioComponentDescription d;
    AudioComponentGetDescription(comp, &d);
    struct component *record = component_record(component);
    struct unit *instance = unit_of(component);
    if ((record && record->alias) || (instance && instance->v1_alias)) d = v2_to_v1(d);
    if (cd) memcpy(g2h(cd), &d, sizeof(d));
    CFStringRef name = NULL;
    if ((name_handle || info_handle) && AudioComponentCopyName(comp, &name) != noErr) name = NULL;
    set_pascal_handle(name_handle, name);
    set_pascal_handle(info_handle, name);
    if (name) CFRelease(name);
    return 0;
}

int32_t s32_au_open(uint32_t component, uint32_t *instance) { return new_instance(component, instance); }
int32_t s32_au_close(uint32_t instance) { return dispose_instance(instance); }

uint32_t s32_au_version(uint32_t handle)
{
    AudioComponent comp = component_of(handle);
    UInt32 version = 0;
    if (comp) AudioComponentGetVersion(comp, &version);
    return version;
}

uint32_t s32_au_instance_component(uint32_t instance)
{
    struct unit *u = unit_of(instance);
    if (!u) return 0;
    return component_handle_as(AudioComponentInstanceGetComponent(u->host), u->v1_alias);
}

BRIDGE(b_AudioComponentFindNext) { R32(c, find_next(A(c, 0), A(c, 1))); }

BRIDGE(b_AudioComponentCount)
{
    AudioComponentDescription d;
    memcpy(&d, AP(c, 0), sizeof(d));
    R32(c, AudioComponentCount(&d));
}

BRIDGE(b_AudioComponentCopyName)
{
    AudioComponent comp = component_of(A(c, 0));
    CFStringRef name = NULL;
    OSStatus s = comp ? AudioComponentCopyName(comp, &name) : (OSStatus)badComponentInstance;
    if (A(c, 1)) gw32(A(c, 1), s ? 0 : audio_guest_cf(name));
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioComponentGetDescription)
{
    AudioComponent comp = component_of(A(c, 0));
    AudioComponentDescription d;
    OSStatus s = comp ? AudioComponentGetDescription(comp, &d) : (OSStatus)badComponentInstance;
    if (!s) memcpy(AP(c, 1), &d, sizeof(d));
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioComponentGetVersion)
{
    AudioComponent comp = component_of(A(c, 0));
    UInt32 version = 0;
    OSStatus s = comp ? AudioComponentGetVersion(comp, &version) : (OSStatus)badComponentInstance;
    if (!s) gw32(A(c, 1), version);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioComponentCopyConfigurationInfo)
{
    AudioComponent comp = component_of(A(c, 0));
    CFDictionaryRef info = NULL;
    OSStatus s = comp ? AudioComponentCopyConfigurationInfo(comp, &info) : (OSStatus)badComponentInstance;
    if (A(c, 1)) gw32(A(c, 1), s ? 0 : audio_guest_cf(info));
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioComponentValidate)
{
    AudioComponent comp = component_of(A(c, 0));
    AudioComponentValidationResult result = kAudioComponentValidationResult_Unknown;
    OSStatus s = comp ? AudioComponentValidate(comp, audio_host_cf(A(c, 1)), &result) : (OSStatus)badComponentInstance;
    if (A(c, 2)) gw32(A(c, 2), result);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioComponentInstanceNew)
{
    uint32_t instance = 0;
    OSStatus s = new_instance(A(c, 0), &instance);
    if (A(c, 1)) gw32(A(c, 1), instance);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioComponentInstantiate)
{
    if (!A(c, 2)) return;
    uint32_t instance = 0;
    const OSStatus s = new_instance(A(c, 0), &instance);
    const uint32_t args[3] = {A(c, 2), instance, (uint32_t)s};
    cpu_call(gr32(A(c, 2) + 12), args, 3);
}

BRIDGE(b_AudioComponentInstanceDispose) { R32(c, (uint32_t)dispose_instance(A(c, 0))); }

BRIDGE(b_AudioComponentInstanceGetComponent)
{
    struct unit *u = unit_of(A(c, 0));
    R32(c, u ? component_handle(AudioComponentInstanceGetComponent(u->host)) : 0);
}

static void open_v1_output(struct gcall *c, uint32_t kind)
{
    AudioComponentDescription d = {V1_COMPONENT_TYPE, v1_types[0][0], kind, 0, 0}, v2;
    uint32_t instance = 0;
    if (!A(c, 0)) {
        R32(c, (uint32_t)kAudio_ParamError);
        return;
    }
    v1_to_v2(&d, &v2);
    OSStatus s = new_instance(component_handle_as(AudioComponentFindNext(NULL, &v2), 1), &instance);
    gw32(A(c, 0), instance);
    R32(c, (uint32_t)s);
}

BRIDGE(b_OpenDefaultAudioOutput) { open_v1_output(c, kAudioUnitSubType_DefaultOutput); }
BRIDGE(b_OpenSystemSoundAudioOutput) { open_v1_output(c, kAudioUnitSubType_SystemOutput); }

BRIDGE(b_AudioUnitInitialize)
{
    struct unit *u = unit_of(A(c, 0));
    OSStatus s = u ? AudioUnitInitialize(u->host) : (OSStatus)badComponentInstance;
    if (u && !s) refresh_tap_format(u);
    trace_status("AudioUnitInitialize", u, 0, 0, 0, s);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioUnitUninitialize)
{
    AudioComponentInstance h = host_of(A(c, 0));
    R32(c, h ? (uint32_t)AudioUnitUninitialize(h) : (uint32_t)badComponentInstance);
}

BRIDGE(b_AudioUnitReset)
{
    AudioComponentInstance h = host_of(A(c, 0));
    R32(c, h ? (uint32_t)AudioUnitReset(h, A(c, 1), A(c, 2)) : (uint32_t)badComponentInstance);
}

BRIDGE(b_AudioOutputUnitStart)
{
    struct unit *u = unit_of(A(c, 0));
    if (!u) {
        R32(c, (uint32_t)badComponentInstance);
        return;
    }
    if (!guard_output(u)) {
        R32(c, (uint32_t)kAudioUnitErr_FailedInitialization);
        return;
    }
    refresh_tap_format(u);
    OSStatus s = AudioOutputUnitStart(u->host);
    trace_status("AudioOutputUnitStart", u, 0, 0, 0, s);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioOutputUnitStop)
{
    struct unit *u = unit_of(A(c, 0));
    if (!u) {
        R32(c, (uint32_t)badComponentInstance);
        return;
    }
    OSStatus s = AudioOutputUnitStop(u->host);
    audio_tap_flush(u->tap);
    trace_status("AudioOutputUnitStop", u, 0, 0, 0, s);
    R32(c, (uint32_t)s);
}

static int is_cf_property(AudioUnitPropertyID id)
{
    switch (id) {
    case kAudioUnitProperty_ClassInfo:
    case kAudioUnitProperty_ParameterValueStrings:
    case kAudioUnitProperty_ContextName:
    case kAudioUnitProperty_ElementName:
    case kAudioUnitProperty_MIDIOutputCallbackInfo:
    case kAudioUnitProperty_ClassInfoFromDocument:
        return 1;
    }
    return 0;
}

static int is_unsupported_property(AudioUnitPropertyID id)
{
    switch (id) {
    case kAudioUnitProperty_FastDispatch:
    case kAudioUnitProperty_CocoaUI:
    case kAudioUnitProperty_MIDIOutputCallback:
    case kAudioUnitProperty_InputSamplesInOutput:
        return 1;
    }
    return 0;
}

struct __attribute__((packed, aligned(4))) g_parameter_info {
    char name[52];
    uint32_t unit_name;
    uint32_t clump;
    uint32_t cf_name;
    uint32_t unit;
    float min;
    float max;
    float def;
    uint32_t flags;
};
_Static_assert(sizeof(struct g_parameter_info) == 84, "i386 AudioUnitParameterInfo");

static AudioUnitPropertyID host_property(AudioUnitPropertyID id)
{
    return id == kAudioUnitProperty_CurrentPreset ? kAudioUnitProperty_PresentPreset : id;
}

static int converts_rates(struct unit *u)
{
    return u->desc.componentType == kAudioUnitType_Output || u->desc.componentSubType == kAudioUnitSubType_AUConverter;
}

static uint32_t guest_size_of(AudioUnitPropertyID id, UInt32 host_size)
{
    if (is_cf_property(id)) return 4;
    if (id == kAudioUnitProperty_FactoryPresets) return 4;
    if (audio_player_property(id)) return audio_player_size(id, host_size);
    switch (id) {
    case PROP_CPU_LOAD: return 4;
    case kAudioOutputUnitProperty_StartTime: return G_START_TIME;
    case kAudioUnitProperty_SetRenderCallback:
    case kAudioOutputUnitProperty_SetInputCallback:
    case V1_INPUT_CALLBACK:
    case kAudioUnitProperty_PresentPreset:
    case kAudioUnitProperty_CurrentPreset:
    case kAudioUnitProperty_SetExternalBuffer:
    case kAudioUnitProperty_AUHostIdentifier:
        return 8;
    case kAudioUnitProperty_MakeConnection:
    case kAudioUnitProperty_ParameterStringFromValue:
    case kAudioUnitProperty_ParameterIDName:
    case kAudioUnitProperty_ParameterClumpName:
    case PROP_PARAMETER_VALUE_FROM_STRING:
        return 12;
    case kAudioUnitProperty_ParameterInfo:
        return sizeof(struct g_parameter_info);
    }
    return host_size;
}

static OSStatus set_callback(struct unit *u, enum callback_kind kind, AudioUnitPropertyID id, AudioUnitScope scope,
                             AudioUnitElement element, uint32_t data)
{
    uint32_t proc = gr32(data), refcon = gr32(data + 4);
    struct callback *cb = find_callback(u, kind, scope, element);
    if (!cb) cb = new_callback(u, kind, scope, element);
    if (!cb) return memFullErr;
    atomic_store_explicit(&cb->target, pack(proc, refcon), memory_order_release);
    AURenderCallbackStruct host = {proc ? (kind == CB_V1 ? v1_trampoline : render_trampoline) : NULL,
                                   proc ? cb : NULL};
    AudioUnitPropertyID host_id = kind == CB_V1 ? kAudioUnitProperty_SetRenderCallback : id;
    return AudioUnitSetProperty(u->host, host_id, scope, element, &host, sizeof(host));
}

static UInt32 layout_channels(const uint8_t *layout, UInt32 size)
{
    if (size < 12) return 0;
    UInt32 tag, bitmap, descriptions;
    memcpy(&tag, layout, 4);
    memcpy(&bitmap, layout + 4, 4);
    memcpy(&descriptions, layout + 8, 4);
    if (tag == kAudioChannelLayoutTag_UseChannelDescriptions) return descriptions;
    if (tag == kAudioChannelLayoutTag_UseChannelBitmap) return (UInt32)__builtin_popcount(bitmap);
    return tag & 0xffff;
}

static struct stored_layout *find_layout(struct unit *u, AudioUnitScope scope, AudioUnitElement element, int create)
{
    for (int k = 0; k < 4; ++k) {
        if (u->layouts[k].used && u->layouts[k].scope == scope && u->layouts[k].element == element) return &u->layouts[k];
    }
    for (int k = 0; create && k < 4; ++k) {
        if (!u->layouts[k].used) return &u->layouts[k];
    }
    return NULL;
}

static OSStatus restate_layout(struct unit *u, AudioUnitScope scope, AudioUnitElement element, uint32_t data,
                               UInt32 size)
{
    AudioStreamBasicDescription format;
    UInt32 format_size = sizeof(format);
    if (size > 64 || AudioUnitGetProperty(u->host, kAudioUnitProperty_StreamFormat, scope, element, &format,
                                          &format_size))
        return kAudioUnitErr_InvalidProperty;
    if (layout_channels(g2h(data), size) != format.mChannelsPerFrame) return kAudioUnitErr_InvalidProperty;
    struct stored_layout *l = find_layout(u, scope, element, 1);
    if (!l) return kAudioUnitErr_InvalidProperty;
    l->used = 1;
    l->scope = scope;
    l->element = element;
    l->size = size;
    memcpy(l->bytes, g2h(data), size);
    return noErr;
}

static OSStatus set_property(struct unit *u, AudioUnitPropertyID id, AudioUnitScope scope, AudioUnitElement element,
                             uint32_t data, UInt32 size)
{
    if (is_unsupported_property(id)) return kAudioUnitErr_InvalidProperty;
    if (audio_player_property(id)) return audio_player_set(u->host, id, scope, element, data, size);
    if (is_cf_property(id)) {
        if (size < 4) return kAudioUnitErr_InvalidPropertyValue;
        CFTypeRef value = audio_host_cf(gr32(data));
        return AudioUnitSetProperty(u->host, id, scope, element, &value, sizeof(value));
    }
    switch (id) {
    case PROP_RATE_CONVERSION:
        if (!converts_rates(u)) return kAudioUnitErr_InvalidProperty;
        if (scope) return kAudioUnitErr_InvalidScope;
        if (size < 4) return kAudioUnitErr_InvalidPropertyValue;
        u->rate_conversion = gr32(data);
        return noErr;
    case kAudioUnitProperty_HostCallbacks:
        if (scope) return kAudioUnitErr_InvalidScope;
        memset(u->host_callbacks, 0, sizeof(u->host_callbacks));
        memcpy(u->host_callbacks, g2h(data), size < G_HOST_CALLBACKS ? size : G_HOST_CALLBACKS);
        return noErr;
    case kAudioUnitProperty_ScheduleStartTimeStamp: {
        AudioTimeStamp start;
        if (size < sizeof(start)) return kAudioUnitErr_InvalidPropertyValue;
        memcpy(&start, g2h(data), sizeof(start));
        s32_time_field_to_host(&start, 8);
        return AudioUnitSetProperty(u->host, id, scope, element, &start, sizeof(start));
    }
    case kAudioOutputUnitProperty_StartTime: {
        if (size < G_START_TIME) return kAudioUnitErr_InvalidPropertyValue;
        AudioOutputUnitStartAtTimeParams start;
        memset(&start, 0, sizeof(start));
        memcpy(&start.mTimestamp, g2h(data), sizeof(start.mTimestamp));
        s32_time_field_to_host(&start.mTimestamp, 8);
        start.mFlags = gr32(data + sizeof(start.mTimestamp));
        return AudioUnitSetProperty(u->host, id, scope, element, &start, sizeof(start));
    }
    case kAudioUnitProperty_SetRenderCallback:
        if (size < 8) return kAudioUnitErr_InvalidPropertyValue;
        return set_callback(u, CB_RENDER, id, scope, element, data);
    case kAudioOutputUnitProperty_SetInputCallback:
        if (size < 8) return kAudioUnitErr_InvalidPropertyValue;
        return set_callback(u, CB_INPUT, id, scope, element, data);
    case V1_INPUT_CALLBACK:
        if (size < 8) return kAudioUnitErr_InvalidPropertyValue;
        return set_callback(u, CB_V1, id, scope, element, data);
    case kAudioUnitProperty_MakeConnection: {
        if (size < 12) return kAudioUnitErr_InvalidPropertyValue;
        AudioUnitConnection conn = {gr32(data) ? host_of(gr32(data)) : NULL, gr32(data + 4), gr32(data + 8)};
        if (gr32(data) && !conn.sourceAudioUnit) return kAudioUnitErr_InvalidPropertyValue;
        return AudioUnitSetProperty(u->host, id, scope, element, &conn, sizeof(conn));
    }
    case kAudioUnitProperty_PresentPreset:
    case kAudioUnitProperty_CurrentPreset: {
        if (size < 8) return kAudioUnitErr_InvalidPropertyValue;
        AUPreset preset = {(SInt32)gr32(data), audio_host_cf(gr32(data + 4))};
        return AudioUnitSetProperty(u->host, host_property(id), scope, element, &preset, sizeof(preset));
    }
    case kAudioUnitProperty_SetExternalBuffer: {
        if (size < 8) return kAudioUnitErr_InvalidPropertyValue;
        AudioUnitExternalBuffer buffer = {gp(gr32(data)), gr32(data + 4)};
        return AudioUnitSetProperty(u->host, id, scope, element, &buffer, sizeof(buffer));
    }
    case kAudioUnitProperty_AUHostIdentifier: {
        if (size < 8) return kAudioUnitErr_InvalidPropertyValue;
        AUHostVersionIdentifier ident;
        ident.hostName = audio_host_cf(gr32(data));
        memcpy(&ident.hostVersion, g2h(data + 4), 4);
        return AudioUnitSetProperty(u->host, id, scope, element, &ident, sizeof(ident));
    }
    }
    OSStatus s = AudioUnitSetProperty(u->host, id, scope, element, gp(data), size);
    if (!s && id == kAudioUnitProperty_StreamFormat) refresh_tap_format(u);
    if (s == kAudioUnitErr_InvalidProperty && id == kAudioUnitProperty_AudioChannelLayout && data)
        s = restate_layout(u, scope, element, data, size);
    return s;
}

static uint32_t guest_preset(const AUPreset *preset)
{
    static struct known {
        const AUPreset *host;
        CFStringRef name;
        uint32_t guest;
        struct known *next;
    } *known;
    pthread_mutex_lock(&units_lock);
    struct known *k = known;
    while (k && k->host != preset) k = k->next;
    if (!k && (k = calloc(1, sizeof(*k)))) {
        k->host = preset;
        k->guest = gcalloc(1, 8);
        k->next = known;
        known = k;
    }
    if (k && k->guest && k->name != preset->presetName) {
        k->name = preset->presetName ? CFRetain(preset->presetName) : NULL;
        gw32(k->guest + 4, audio_guest_cf(k->name));
    }
    if (k && k->guest) gw32(k->guest, (uint32_t)preset->presetNumber);
    pthread_mutex_unlock(&units_lock);
    return k ? k->guest : 0;
}

static OSStatus factory_presets(struct unit *u, AudioUnitScope scope, AudioUnitElement element, uint32_t out)
{
    CFArrayRef host = NULL;
    UInt32 size = sizeof(host);
    OSStatus s = AudioUnitGetProperty(u->host, kAudioUnitProperty_FactoryPresets, scope, element, &host, &size);
    if (s || !host) return s ? s : (OSStatus)kAudioUnitErr_InvalidProperty;
    CFIndex count = CFArrayGetCount(host);
    uint32_t *words = calloc(count ? (size_t)count : 1, sizeof(*words));
    if (!words) return memFullErr;
    for (CFIndex k = 0; k < count; ++k) words[k] = guest_preset(CFArrayGetValueAtIndex(host, k));
    gw32(out, cf_give(cf_array_of_words(words, count)));
    free(words);
    CFRelease(host);
    return noErr;
}

static OSStatus read_property(struct unit *u, AudioUnitPropertyID id, AudioUnitScope scope, AudioUnitElement element,
                              uint32_t out, uint32_t size_ptr)
{
    if (is_unsupported_property(id) || audio_player_property(id)) return kAudioUnitErr_InvalidProperty;
    UInt32 guest_size = gr32(size_ptr);
    OSStatus s;
    if (is_cf_property(id)) {
        if (guest_size < 4) return kAudioUnitErr_InvalidPropertyValue;
        CFTypeRef value = NULL;
        UInt32 size = sizeof(value);
        s = AudioUnitGetProperty(u->host, id, scope, element, &value, &size);
        if (!s) {
            gw32(out, audio_guest_cf(value));
            gw32(size_ptr, 4);
        }
        return s;
    }
    switch (id) {
    case PROP_RATE_CONVERSION:
        if (!converts_rates(u)) return kAudioUnitErr_InvalidProperty;
        if (scope) return kAudioUnitErr_InvalidScope;
        if (guest_size < 4) return kAudioUnitErr_InvalidPropertyValue;
        gw32(out, u->rate_conversion ? u->rate_conversion : kAudioUnitSampleRateConverterComplexity_Normal);
        gw32(size_ptr, 4);
        return noErr;
    case kAudioUnitProperty_HostCallbacks: {
        if (scope) return kAudioUnitErr_InvalidScope;
        uint32_t size = guest_size < G_HOST_CALLBACKS ? guest_size : G_HOST_CALLBACKS;
        memcpy(g2h(out), u->host_callbacks, size);
        gw32(size_ptr, size);
        return noErr;
    }
    case PROP_CPU_LOAD: {
        Float64 load = 0;
        Float32 narrow;
        UInt32 size = sizeof(load);
        s = AudioUnitGetProperty(u->host, id, scope, element, &load, &size);
        if (s) return s;
        if (size == sizeof(load)) narrow = (Float32)load;
        else memcpy(&narrow, &load, sizeof(narrow));
        if (guest_size < 4) return kAudioUnitErr_InvalidPropertyValue;
        memcpy(g2h(out), &narrow, 4);
        gw32(size_ptr, 4);
        return noErr;
    }
    case kAudioOutputUnitProperty_SetInputCallback: {
        if (guest_size < 8) return kAudioUnitErr_InvalidPropertyValue;
        struct callback *cb = find_callback(u, CB_INPUT, scope, element);
        uint64_t target = cb ? atomic_load(&cb->target) : 0;
        gw32(out, (uint32_t)target);
        gw32(out + 4, (uint32_t)(target >> 32));
        gw32(size_ptr, 8);
        return noErr;
    }
    case kAudioUnitProperty_SetRenderCallback:
    case V1_INPUT_CALLBACK:
        return kAudioUnitErr_InvalidProperty;
    case kAudioUnitProperty_MakeConnection: {
        if (guest_size < 12) return kAudioUnitErr_InvalidPropertyValue;
        AudioUnitConnection conn = {NULL, 0, 0};
        UInt32 size = sizeof(conn);
        s = AudioUnitGetProperty(u->host, id, scope, element, &conn, &size);
        if (!s) {
            struct unit *source = conn.sourceAudioUnit ? wrap(conn.sourceAudioUnit, 1) : NULL;
            gw32(out, source ? source->handle : 0);
            gw32(out + 4, conn.sourceOutputNumber);
            gw32(out + 8, conn.destInputNumber);
            gw32(size_ptr, 12);
        }
        return s;
    }
    case kAudioUnitProperty_FactoryPresets:
        if (guest_size < 4) return kAudioUnitErr_InvalidPropertyValue;
        s = factory_presets(u, scope, element, out);
        if (!s) gw32(size_ptr, 4);
        return s;
    case kAudioUnitProperty_PresentPreset:
    case kAudioUnitProperty_CurrentPreset: {
        if (guest_size < 8) return kAudioUnitErr_InvalidPropertyValue;
        AUPreset preset = {0, NULL};
        UInt32 size = sizeof(preset);
        s = AudioUnitGetProperty(u->host, host_property(id), scope, element, &preset, &size);
        if (!s) {
            gw32(out, (uint32_t)preset.presetNumber);
            gw32(out + 4, audio_guest_cf(preset.presetName));
            gw32(size_ptr, 8);
        }
        return s;
    }
    case kAudioUnitProperty_ParameterInfo: {
        if (guest_size < sizeof(struct g_parameter_info)) return kAudioUnitErr_InvalidPropertyValue;
        AudioUnitParameterInfo info;
        memset(&info, 0, sizeof(info));
        UInt32 size = sizeof(info);
        s = AudioUnitGetProperty(u->host, id, scope, element, &info, &size);
        if (!s) {
            struct g_parameter_info g;
            memcpy(g.name, info.name, sizeof(g.name));
            g.unit_name = audio_guest_cf(info.unitName);
            g.clump = info.clumpID;
            g.cf_name = audio_guest_cf(info.cfNameString);
            g.unit = info.unit;
            g.min = info.minValue;
            g.max = info.maxValue;
            g.def = info.defaultValue;
            g.flags = info.flags;
            memcpy(g2h(out), &g, sizeof(g));
            gw32(size_ptr, sizeof(g));
        }
        return s;
    }
    case kAudioUnitProperty_ParameterStringFromValue: {
        if (guest_size < 12) return kAudioUnitErr_InvalidPropertyValue;
        Float32 value = 0;
        if (gr32(out + 4)) memcpy(&value, g2h(gr32(out + 4)), 4);
        AudioUnitParameterStringFromValue v = {gr32(out), gr32(out + 4) ? &value : NULL, NULL};
        UInt32 size = sizeof(v);
        s = AudioUnitGetProperty(u->host, id, scope, element, &v, &size);
        if (!s) gw32(out + 8, audio_guest_cf(v.outString));
        return s;
    }
    case kAudioUnitProperty_ParameterIDName:
    case kAudioUnitProperty_ParameterClumpName: {
        if (guest_size < 12) return kAudioUnitErr_InvalidPropertyValue;
        AudioUnitParameterIDName v = {gr32(out), (SInt32)gr32(out + 4), NULL};
        UInt32 size = sizeof(v);
        s = AudioUnitGetProperty(u->host, id, scope, element, &v, &size);
        if (!s) gw32(out + 8, audio_guest_cf(v.outName));
        return s;
    }
    case PROP_PARAMETER_VALUE_FROM_STRING: {
        if (guest_size < 12) return kAudioUnitErr_InvalidPropertyValue;
        AudioUnitParameterValueFromString v = {gr32(out), audio_host_cf(gr32(out + 4)), 0};
        UInt32 size = sizeof(v);
        s = AudioUnitGetProperty(u->host, id, scope, element, &v, &size);
        if (!s) memcpy(g2h(out + 8), &v.outValue, 4);
        return s;
    }
    case kAudioUnitProperty_SetExternalBuffer:
    case kAudioUnitProperty_AUHostIdentifier:
        return kAudioUnitErr_InvalidProperty;
    }
    UInt32 size = guest_size;
    s = AudioUnitGetProperty(u->host, id, scope, element, gp(out), &size);
    if (s == kAudioUnitErr_InvalidProperty && id == kAudioUnitProperty_AudioChannelLayout) {
        struct stored_layout *l = find_layout(u, scope, element, 0);
        if (l && guest_size >= l->size) {
            memcpy(g2h(out), l->bytes, l->size);
            size = l->size;
            s = noErr;
        }
    }
    if (!s) gw32(size_ptr, size);
    return s;
}

static OSStatus property_info(struct unit *u, AudioUnitPropertyID id, AudioUnitScope scope, AudioUnitElement element,
                              UInt32 *size, Boolean *writable)
{
    if (is_unsupported_property(id)) return kAudioUnitErr_InvalidProperty;
    OSStatus s;
    if (id == PROP_RATE_CONVERSION || id == kAudioUnitProperty_HostCallbacks) {
        if (id == PROP_RATE_CONVERSION && !converts_rates(u)) return kAudioUnitErr_InvalidProperty;
        if (scope) return kAudioUnitErr_InvalidScope;
        *size = id == PROP_RATE_CONVERSION ? 4 : G_HOST_CALLBACKS;
        *writable = 1;
        return noErr;
    }
    if (id == V1_INPUT_CALLBACK)
        s = AudioUnitGetPropertyInfo(u->host, kAudioUnitProperty_SetRenderCallback, scope, element, size, writable);
    else
        s = AudioUnitGetPropertyInfo(u->host, host_property(id), scope, element, size, writable);
    if (s == kAudioUnitErr_InvalidProperty && id == kAudioUnitProperty_AudioChannelLayout) {
        struct stored_layout *l = find_layout(u, scope, element, 0);
        if (l) {
            s = noErr;
            *size = l->size;
            *writable = 1;
        }
    }
    if (!s) *size = guest_size_of(id, *size);
    return s;
}

static OSStatus get_property(struct unit *u, AudioUnitPropertyID id, AudioUnitScope scope, AudioUnitElement element,
                             uint32_t out, uint32_t size_ptr)
{
    UInt32 size = 0;
    Boolean writable = 0;
    if (!size_ptr) return kAudio_ParamError;
    if (!out) {
        OSStatus s = property_info(u, id, scope, element, &size, &writable);
        if (!s) gw32(size_ptr, size);
        return s;
    }
    OSStatus s = read_property(u, id, scope, element, out, size_ptr);
    if (!s) return s;
    OSStatus known = property_info(u, id, scope, element, &size, &writable);
    if (known) return known;
    gw32(size_ptr, 0);
    return s == kAudioUnitErr_PropertyNotInUse ? kAudioUnitErr_InvalidPropertyValue : s;
}

BRIDGE(b_AudioUnitSetProperty)
{
    struct unit *u = unit_of(A(c, 0));
    if (audio_trace() && A(c, 1) == kAudioUnitProperty_AudioChannelLayout && A(c, 4) && A(c, 5) >= 12)
        audio_log("channel layout tag 0x%08x bitmap 0x%x descriptions %u size %u", gr32(A(c, 4)), gr32(A(c, 4) + 4),
                  gr32(A(c, 4) + 8), A(c, 5));
    OSStatus s = u ? set_property(u, A(c, 1), A(c, 2), A(c, 3), A(c, 4), A(c, 5)) : (OSStatus)badComponentInstance;
    trace_status("AudioUnitSetProperty", u, A(c, 1), A(c, 2), A(c, 3), s);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioUnitGetProperty)
{
    struct unit *u = unit_of(A(c, 0));
    OSStatus s = u ? get_property(u, A(c, 1), A(c, 2), A(c, 3), A(c, 4), A(c, 5)) : (OSStatus)badComponentInstance;
    trace_status("AudioUnitGetProperty", u, A(c, 1), A(c, 2), A(c, 3), s);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioUnitGetPropertyInfo)
{
    struct unit *u = unit_of(A(c, 0));
    if (!u) {
        R32(c, (uint32_t)badComponentInstance);
        return;
    }
    AudioUnitPropertyID id = A(c, 1);
    UInt32 size = 0;
    Boolean writable = 0;
    OSStatus s = property_info(u, id, A(c, 2), A(c, 3), &size, &writable);
    if (!s) {
        if (A(c, 4)) gw32(A(c, 4), size);
        if (A(c, 5)) gw8(A(c, 5), writable);
    }
    trace_status("AudioUnitGetPropertyInfo", u, id, A(c, 2), A(c, 3), s);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioUnitGetParameter)
{
    struct unit *u = unit_of(A(c, 0));
    if (!u) {
        R32(c, (uint32_t)badComponentInstance);
        return;
    }
    Float32 value = 0;
    OSStatus s = AudioUnitGetParameter(u->host, A(c, 1), A(c, 2), A(c, 3), &value);
    if (!s && A(c, 4)) memcpy(AP(c, 4), &value, 4);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioUnitSetParameter)
{
    struct unit *u = unit_of(A(c, 0));
    if (!u) {
        R32(c, (uint32_t)badComponentInstance);
        return;
    }
    Float32 value = AF(c, 4);
    R32(c, (uint32_t)AudioUnitSetParameter(u->host, A(c, 1), A(c, 2), A(c, 3), value, A(c, 5)));
}

BRIDGE(b_AudioUnitScheduleParameters)
{
    AudioComponentInstance h = host_of(A(c, 0));
    if (!h) {
        R32(c, (uint32_t)badComponentInstance);
        return;
    }
    UInt32 count = A(c, 2);
    AudioUnitParameterEvent *events = calloc(count ? count : 1, sizeof(*events));
    if (!events) {
        R32(c, (uint32_t)memFullErr);
        return;
    }
    memcpy(events, AP(c, 1), count * sizeof(*events));
    OSStatus s = AudioUnitScheduleParameters(h, events, count);
    free(events);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioUnitRender)
{
    struct unit *u = unit_of(A(c, 0));
    if (!u) {
        R32(c, (uint32_t)badComponentInstance);
        return;
    }
    AudioUnitRenderActionFlags flags = A(c, 1) ? gr32(A(c, 1)) : 0;
    AudioTimeStamp time;
    memset(&time, 0, sizeof(time));
    if (A(c, 2)) memcpy(&time, AP(c, 2), sizeof(time));
    s32_time_field_to_host(&time, 8);
    struct habl h;
    AudioBufferList *list = habl_from_guest(&h, A(c, 5));
    static uint32_t turns;
    const uint32_t outer = render_turn;
    render_turn = __atomic_add_fetch(&turns, 1, __ATOMIC_RELAXED);
    OSStatus s = AudioUnitRender(u->host, A(c, 1) ? &flags : NULL, &time, A(c, 3), A(c, 4), list);
    render_turn = outer;
    if (list) habl_to_guest(&h, A(c, 5), &u->render_scratch);
    habl_free(&h);
    if (A(c, 1)) gw32(A(c, 1), flags);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioUnitProcess)
{
    struct unit *u = unit_of(A(c, 0));
    AudioUnitRenderActionFlags flags = A(c, 1) ? gr32(A(c, 1)) : 0;
    AudioTimeStamp time;
    memset(&time, 0, sizeof(time));
    if (A(c, 2)) memcpy(&time, AP(c, 2), sizeof(time));
    s32_time_field_to_host(&time, 8);
    struct habl h;
    AudioBufferList *list = habl_from_guest(&h, A(c, 4));
    OSStatus s = u ? AudioUnitProcess(u->host, A(c, 1) ? &flags : NULL, &time, A(c, 3), list) : (OSStatus)badComponentInstance;
    if (list && u) habl_to_guest(&h, A(c, 4), &u->render_scratch);
    habl_free(&h);
    if (A(c, 1)) gw32(A(c, 1), flags);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioUnitProcessMultiple)
{
    enum { MOST = 32 };
    struct unit *u = unit_of(A(c, 0));
    const uint32_t in = A(c, 4), out = A(c, 6);
    if (!u || in > MOST || out > MOST) {
        R32(c, (uint32_t)(u ? kAudio_ParamError : badComponentInstance));
        return;
    }
    AudioUnitRenderActionFlags flags = A(c, 1) ? gr32(A(c, 1)) : 0;
    AudioTimeStamp time;
    memset(&time, 0, sizeof(time));
    if (A(c, 2)) memcpy(&time, AP(c, 2), sizeof(time));
    s32_time_field_to_host(&time, 8);
    struct habl *h = calloc(in + out + 1, sizeof(*h));
    AudioBufferList *lists[2 * MOST];
    for (uint32_t k = 0; k < in + out; ++k)
        lists[k] = habl_from_guest(&h[k], gr32(k < in ? A(c, 5) + 4 * k : A(c, 7) + 4 * (k - in)));
    OSStatus s = AudioUnitProcessMultiple(u->host, A(c, 1) ? &flags : NULL, &time, A(c, 3), in, (const AudioBufferList **)lists,
                                          out, lists + in);
    for (uint32_t k = 0; k < in + out; ++k) {
        if (k >= in && lists[k]) habl_to_guest(&h[k], gr32(A(c, 7) + 4 * (k - in)), &u->render_scratch);
        habl_free(&h[k]);
    }
    free(h);
    if (A(c, 1)) gw32(A(c, 1), flags);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioUnitAddRenderNotify)
{
    struct unit *u = unit_of(A(c, 0));
    if (!u) {
        R32(c, (uint32_t)badComponentInstance);
        return;
    }
    struct callback *cb = new_callback(u, CB_NOTIFY, 0, 0);
    if (!cb) {
        R32(c, (uint32_t)memFullErr);
        return;
    }
    atomic_store(&cb->target, pack(A(c, 1), A(c, 2)));
    OSStatus s = install_notify(u);
    if (!s) {
        s = kAudioUnitErr_TooManyFramesToProcess;
        for (int k = 0; k < MAX_NOTIFIES; ++k) {
            struct callback *expected = NULL;
            if (atomic_compare_exchange_strong(&u->notifies[k], &expected, cb)) {
                s = noErr;
                break;
            }
        }
    }
    trace_status("AudioUnitAddRenderNotify", u, 0, 0, 0, s);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioUnitRemoveRenderNotify)
{
    struct unit *u = unit_of(A(c, 0));
    if (!u) {
        R32(c, (uint32_t)badComponentInstance);
        return;
    }
    uint64_t target = pack(A(c, 1), A(c, 2));
    for (int k = 0; k < MAX_NOTIFIES; ++k) {
        struct callback *cb = atomic_load(&u->notifies[k]);
        if (cb && atomic_load(&cb->target) == target) {
            atomic_store(&u->notifies[k], NULL);
            atomic_store(&cb->target, 0);
            break;
        }
    }
    R32(c, 0);
}

static void property_trampoline(void *refcon, AudioUnit unit, AudioUnitPropertyID id, AudioUnitScope scope,
                                AudioUnitElement element)
{
    struct listener *l = refcon;
    if (l->dead) return;
    uint32_t args[5] = {l->refcon, l->unit->handle, id, scope, element};
    audio_guest_call(l->proc, args, 5);
}

BRIDGE(b_AudioUnitAddPropertyListener)
{
    struct unit *u = unit_of(A(c, 0));
    if (!u) {
        R32(c, (uint32_t)badComponentInstance);
        return;
    }
    struct listener *l = calloc(1, sizeof(*l));
    if (!l) {
        R32(c, (uint32_t)memFullErr);
        return;
    }
    l->unit = u;
    l->id = A(c, 1);
    l->proc = A(c, 2);
    l->refcon = A(c, 3);
    OSStatus s = AudioUnitAddPropertyListener(u->host, l->id, property_trampoline, l);
    pthread_mutex_lock(&u->lock);
    l->next = u->listeners;
    u->listeners = l;
    if (s) l->dead = 1;
    pthread_mutex_unlock(&u->lock);
    R32(c, (uint32_t)s);
}

static void remove_listeners(struct unit *u, AudioUnitPropertyID id, uint32_t proc, int match_refcon, uint32_t refcon)
{
    pthread_mutex_lock(&u->lock);
    for (struct listener *l = u->listeners; l; l = l->next) {
        if (l->dead || l->id != id || l->proc != proc || (match_refcon && l->refcon != refcon)) continue;
        l->dead = 1;
        AudioUnitRemovePropertyListenerWithUserData(u->host, id, property_trampoline, l);
    }
    pthread_mutex_unlock(&u->lock);
}

BRIDGE(b_AudioUnitRemovePropertyListener)
{
    struct unit *u = unit_of(A(c, 0));
    if (!u) {
        R32(c, (uint32_t)badComponentInstance);
        return;
    }
    remove_listeners(u, A(c, 1), A(c, 2), 0, 0);
    R32(c, 0);
}

BRIDGE(b_AudioUnitRemovePropertyListenerWithUserData)
{
    struct unit *u = unit_of(A(c, 0));
    if (!u) {
        R32(c, (uint32_t)badComponentInstance);
        return;
    }
    remove_listeners(u, A(c, 1), A(c, 2), 1, A(c, 3));
    R32(c, 0);
}

struct graph_input {
    AUNode node;
    UInt32 input;
    struct callback *cb;
    struct graph_input *next;
};

struct graph_notify {
    uint32_t proc;
    uint32_t refcon;
    struct callback *cb;
    struct unit *attached;
    struct graph_notify *next;
};

struct graph {
    uint32_t magic;
    AUGraph host;
    uint32_t handle;
    int borrowed;
    struct unit holder;
    struct graph_input *inputs;
    struct graph_notify *notifies;
    struct graph *next;
};

static struct graph *graphs;

AudioComponentInstance s32_au_unit_host(uint32_t handle) { return host_of(handle); }

static struct graph *graph_of(uint32_t handle);

AUGraph s32_au_graph_host(uint32_t handle)
{
    struct graph *g = graph_of(handle);
    return g ? g->host : NULL;
}

static void trace_graph(const char *what, uint32_t graph, OSStatus s)
{
    if (audio_trace()) audio_log("%s graph=0x%08x -> %d", what, graph, (int)s);
}

static struct graph *graph_of(uint32_t handle)
{
    struct graph *g = handle_host(handle);
    return g && g->magic == GRAPH_MAGIC ? g : NULL;
}

static struct unit *node_unit(struct graph *g, AUNode node)
{
    AudioComponentInstance host = NULL;
    if (AUGraphNodeInfo(g->host, node, NULL, &host) != noErr || !host) return NULL;
    return wrap(host, 1);
}

static struct unit *head_unit(struct graph *g)
{
    UInt32 count = 0;
    AUGraphGetNodeCount(g->host, &count);
    for (UInt32 k = 0; k < count; ++k) {
        AUNode node;
        AudioComponentDescription d;
        if (AUGraphGetIndNode(g->host, k, &node) || AUGraphNodeInfo(g->host, node, &d, NULL)) continue;
        if (d.componentType == kAudioUnitType_Output) return node_unit(g, node);
    }
    return NULL;
}

static void attach_notifies(struct graph *g)
{
    struct unit *head = head_unit(g);
    if (!head) return;
    for (struct graph_notify *n = g->notifies; n; n = n->next) {
        if (n->attached == head || !atomic_load(&n->cb->target)) continue;
        install_notify(head);
        for (int k = 0; k < MAX_NOTIFIES; ++k) {
            struct callback *expected = NULL;
            if (atomic_compare_exchange_strong(&head->notifies[k], &expected, n->cb)) {
                n->attached = head;
                break;
            }
        }
    }
}

static int guard_graph(struct graph *g)
{
    Boolean open = 0;
    if (AUGraphIsOpen(g->host, &open) || !open) return 1;
    UInt32 count = 0;
    int guarded = 1;
    AUGraphGetNodeCount(g->host, &count);
    for (UInt32 k = 0; k < count; ++k) {
        AUNode node;
        struct unit *u = AUGraphGetIndNode(g->host, k, &node) ? NULL : node_unit(g, node);
        if (u && !guard_output(u)) guarded = 0;
    }
    attach_notifies(g);
    return guarded;
}

static void retire_graph_units(struct graph *g, AUNode only, int one)
{
    Boolean open = 0;
    if (AUGraphIsOpen(g->host, &open) || !open) return;
    UInt32 count = 0;
    AUGraphGetNodeCount(g->host, &count);
    for (UInt32 k = 0; k < count; ++k) {
        AUNode node;
        AudioComponentInstance host = NULL;
        if (AUGraphGetIndNode(g->host, k, &node) || (one && node != only)) continue;
        if (AUGraphNodeInfo(g->host, node, NULL, &host) || !host) continue;
        pthread_mutex_lock(&units_lock);
        struct unit *found = NULL;
        for (struct unit *u = units; u; u = u->next) {
            if (u->host == host) found = u;
        }
        pthread_mutex_unlock(&units_lock);
        if (found) {
            for (struct graph_notify *n = g->notifies; n; n = n->next) {
                if (n->attached == found) n->attached = NULL;
            }
            retire(found);
        }
    }
}

static struct graph *graph_record(AUGraph host, int borrowed)
{
    pthread_mutex_lock(&units_lock);
    struct graph *g = graphs;
    while (g && !(g->host == host && g->magic == GRAPH_MAGIC)) g = g->next;
    if (!g && (g = calloc(1, sizeof(*g)))) {
        g->magic = GRAPH_MAGIC;
        g->host = host;
        g->borrowed = borrowed;
        g->handle = handle_for_opaque(g);
        g->holder.magic = UNIT_MAGIC;
        pthread_mutex_init(&g->holder.lock, NULL);
        g->next = graphs;
        graphs = g;
    } else if (g && !borrowed) {
        g->borrowed = 0;
    }
    pthread_mutex_unlock(&units_lock);
    return g;
}

static void forget_graph(struct graph *g)
{
    pthread_mutex_lock(&units_lock);
    for (struct graph **p = &graphs; *p; p = &(*p)->next) {
        if (*p == g) {
            *p = g->next;
            break;
        }
    }
    pthread_mutex_unlock(&units_lock);
}

BRIDGE(b_NewAUGraph)
{
    if (!A(c, 0)) {
        R32(c, (uint32_t)kAudio_ParamError);
        return;
    }
    AUGraph host = NULL;
    OSStatus s = NewAUGraph(&host);
    struct graph *g = s ? NULL : graph_record(host, 0);
    if (!s && !g) {
        DisposeAUGraph(host);
        s = memFullErr;
    }
    if (A(c, 0)) gw32(A(c, 0), g ? g->handle : 0);
    R32(c, (uint32_t)s);
}

BRIDGE(b_DisposeAUGraph)
{
    struct graph *g = graph_of(A(c, 0));
    if (!g) {
        R32(c, (uint32_t)kAudio_ParamError);
        return;
    }
    if (g->borrowed) {
        R32(c, 0);
        return;
    }
    AUGraphStop(g->host);
    retire_graph_units(g, 0, 0);
    OSStatus s = DisposeAUGraph(g->host);
    forget_graph(g);
    handle_drop(g->handle);
    g->magic = 0;
    struct callback *cb = g->holder.callbacks;
    while (cb) {
        struct callback *next = cb->next;
        gabl_free(&cb->abl);
        gfree(cb->cells);
        free(cb);
        cb = next;
    }
    R32(c, (uint32_t)s);
}

static OSStatus add_node(struct graph *g, uint32_t desc, uint32_t out)
{
    AudioComponentDescription d;
    memcpy(&d, g2h(desc), sizeof(d));
    AUNode node = 0;
    OSStatus s = AUGraphAddNode(g->host, &d, &node);
    if (!s && out) gw32(out, (uint32_t)node);
    if (!s) guard_graph(g);
    if (audio_trace()) {
        char sub[16];
        audio_log("AUGraphAddNode %s -> node %d (%d)", audio_fourcc(d.componentSubType, sub), (int)node, (int)s);
    }
    return s;
}

BRIDGE(b_AUGraphAddNode)
{
    struct graph *g = graph_of(A(c, 0));
    R32(c, g ? (uint32_t)add_node(g, A(c, 1), A(c, 2)) : (uint32_t)kAudio_ParamError);
}

BRIDGE(b_AUGraphNewNode)
{
    struct graph *g = graph_of(A(c, 0));
    R32(c, g ? (uint32_t)add_node(g, A(c, 1), A(c, 4)) : (uint32_t)kAudio_ParamError);
}

BRIDGE(b_AUGraphRemoveNode)
{
    struct graph *g = graph_of(A(c, 0));
    if (!g) {
        R32(c, (uint32_t)kAudio_ParamError);
        return;
    }
    retire_graph_units(g, (AUNode)A(c, 1), 1);
    R32(c, (uint32_t)AUGraphRemoveNode(g->host, (AUNode)A(c, 1)));
}

BRIDGE(b_AUGraphGetNodeCount)
{
    struct graph *g = graph_of(A(c, 0));
    UInt32 count = 0;
    OSStatus s = g ? AUGraphGetNodeCount(g->host, &count) : kAudio_ParamError;
    if (!s && A(c, 1)) gw32(A(c, 1), count);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AUGraphGetIndNode)
{
    struct graph *g = graph_of(A(c, 0));
    AUNode node = 0;
    OSStatus s = g ? AUGraphGetIndNode(g->host, A(c, 1), &node) : kAudio_ParamError;
    if (!s && A(c, 2)) gw32(A(c, 2), (uint32_t)node);
    R32(c, (uint32_t)s);
}

static OSStatus node_info(struct graph *g, AUNode node, uint32_t desc_out, uint32_t unit_out)
{
    AudioComponentDescription d;
    AudioComponentInstance host = NULL;
    OSStatus s = AUGraphNodeInfo(g->host, node, &d, unit_out ? &host : NULL);
    if (s) return s;
    if (desc_out) memcpy(g2h(desc_out), &d, sizeof(d));
    if (unit_out) {
        struct unit *u = host ? wrap(host, 1) : NULL;
        gw32(unit_out, u ? u->handle : 0);
    }
    return noErr;
}

BRIDGE(b_AUGraphNodeInfo)
{
    struct graph *g = graph_of(A(c, 0));
    R32(c, g ? (uint32_t)node_info(g, (AUNode)A(c, 1), A(c, 2), A(c, 3)) : (uint32_t)kAudio_ParamError);
}

BRIDGE(b_AUGraphGetNodeInfo)
{
    struct graph *g = graph_of(A(c, 0));
    if (!g) {
        R32(c, (uint32_t)kAudio_ParamError);
        return;
    }
    OSStatus s = node_info(g, (AUNode)A(c, 1), A(c, 2), A(c, 5));
    R32(c, (uint32_t)s);
}

BRIDGE(b_AUGraphConnectNodeInput)
{
    struct graph *g = graph_of(A(c, 0));
    OSStatus s = g ? AUGraphConnectNodeInput(g->host, (AUNode)A(c, 1), A(c, 2), (AUNode)A(c, 3), A(c, 4))
                   : kAudio_ParamError;
    trace_graph("AUGraphConnectNodeInput", A(c, 0), s);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AUGraphDisconnectNodeInput)
{
    struct graph *g = graph_of(A(c, 0));
    R32(c, g ? (uint32_t)AUGraphDisconnectNodeInput(g->host, (AUNode)A(c, 1), A(c, 2))
             : (uint32_t)kAudio_ParamError);
}

BRIDGE(b_AUGraphClearConnections)
{
    struct graph *g = graph_of(A(c, 0));
    R32(c, g ? (uint32_t)AUGraphClearConnections(g->host) : (uint32_t)kAudio_ParamError);
}

BRIDGE(b_AUGraphSetNodeInputCallback)
{
    struct graph *g = graph_of(A(c, 0));
    if (!g) {
        R32(c, (uint32_t)kAudio_ParamError);
        return;
    }
    AUNode node = (AUNode)A(c, 1);
    UInt32 input = A(c, 2);
    uint32_t proc = A(c, 3) ? gr32(A(c, 3)) : 0, refcon = A(c, 3) ? gr32(A(c, 3) + 4) : 0;
    struct graph_input *gi = g->inputs;
    while (gi && (gi->node != node || gi->input != input)) gi = gi->next;
    if (!gi) {
        gi = calloc(1, sizeof(*gi));
        if (!gi) {
        R32(c, (uint32_t)memFullErr);
        return;
    }
        gi->node = node;
        gi->input = input;
        gi->cb = new_callback(&g->holder, CB_RENDER, kAudioUnitScope_Input, input);
        gi->next = g->inputs;
        g->inputs = gi;
    }
    if (!gi->cb) {
        R32(c, (uint32_t)memFullErr);
        return;
    }
    atomic_store(&gi->cb->target, pack(proc, refcon));
    AURenderCallbackStruct host = {proc ? render_trampoline : NULL, proc ? gi->cb : NULL};
    R32(c, (uint32_t)AUGraphSetNodeInputCallback(g->host, node, input, &host));
}

BRIDGE(b_AUGraphUpdate)
{
    struct graph *g = graph_of(A(c, 0));
    if (!g) {
        R32(c, (uint32_t)kAudio_ParamError);
        return;
    }
    Boolean updated = 0;
    OSStatus s = AUGraphUpdate(g->host, A(c, 1) ? &updated : NULL);
    trace_graph("AUGraphUpdate", g->handle, s);
    if (A(c, 1)) gw8(A(c, 1), updated);
    guard_graph(g);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AUGraphOpen)
{
    struct graph *g = graph_of(A(c, 0));
    if (!g) {
        R32(c, (uint32_t)kAudio_ParamError);
        return;
    }
    OSStatus s = AUGraphOpen(g->host);
    trace_graph("AUGraphOpen", g->handle, s);
    guard_graph(g);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AUGraphClose)
{
    struct graph *g = graph_of(A(c, 0));
    if (!g) {
        R32(c, (uint32_t)kAudio_ParamError);
        return;
    }
    retire_graph_units(g, 0, 0);
    R32(c, (uint32_t)AUGraphClose(g->host));
}

BRIDGE(b_AUGraphInitialize)
{
    struct graph *g = graph_of(A(c, 0));
    if (!g) {
        R32(c, (uint32_t)kAudio_ParamError);
        return;
    }
    guard_graph(g);
    OSStatus s = AUGraphInitialize(g->host);
    trace_graph("AUGraphInitialize", g->handle, s);
    struct unit *head = head_unit(g);
    if (head) refresh_tap_format(head);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AUGraphUninitialize)
{
    struct graph *g = graph_of(A(c, 0));
    R32(c, g ? (uint32_t)AUGraphUninitialize(g->host) : (uint32_t)kAudio_ParamError);
}

BRIDGE(b_AUGraphStart)
{
    struct graph *g = graph_of(A(c, 0));
    if (!g) {
        R32(c, (uint32_t)kAudio_ParamError);
        return;
    }
    if (!guard_graph(g)) {
        R32(c, (uint32_t)kAudioUnitErr_FailedInitialization);
        return;
    }
    struct unit *head = head_unit(g);
    if (head) refresh_tap_format(head);
    OSStatus s = AUGraphStart(g->host);
    if (audio_trace()) audio_log("AUGraphStart graph=0x%08x head=0x%08x -> %d", g->handle, head ? head->handle : 0,
                                 (int)s);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AUGraphStop)
{
    struct graph *g = graph_of(A(c, 0));
    if (!g) {
        R32(c, (uint32_t)kAudio_ParamError);
        return;
    }
    OSStatus s = AUGraphStop(g->host);
    trace_graph("AUGraphStop", g->handle, s);
    struct unit *head = head_unit(g);
    if (head) audio_tap_flush(head->tap);
    R32(c, (uint32_t)s);
}

static void graph_bool(struct gcall *c, OSStatus (*query)(AUGraph, Boolean *))
{
    struct graph *g = graph_of(A(c, 0));
    Boolean value = 0;
    OSStatus s = g ? query(g->host, &value) : kAudio_ParamError;
    if (!s && A(c, 1)) gw8(A(c, 1), value);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AUGraphIsOpen) { graph_bool(c, AUGraphIsOpen); }
BRIDGE(b_AUGraphIsInitialized) { graph_bool(c, AUGraphIsInitialized); }
BRIDGE(b_AUGraphIsRunning) { graph_bool(c, AUGraphIsRunning); }

BRIDGE(b_AUGraphGetCPULoad)
{
    struct graph *g = graph_of(A(c, 0));
    Float32 load = 0;
    OSStatus s = g ? AUGraphGetCPULoad(g->host, &load) : kAudio_ParamError;
    if (!s && A(c, 1)) memcpy(AP(c, 1), &load, 4);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AUGraphGetMaxCPULoad)
{
    struct graph *g = graph_of(A(c, 0));
    Float32 load = 0;
    OSStatus s = g ? AUGraphGetMaxCPULoad(g->host, &load) : kAudio_ParamError;
    if (!s && A(c, 1)) memcpy(AP(c, 1), &load, 4);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AUGraphAddRenderNotify)
{
    struct graph *g = graph_of(A(c, 0));
    if (!g) {
        R32(c, (uint32_t)kAudio_ParamError);
        return;
    }
    struct graph_notify *n = calloc(1, sizeof(*n));
    if (!n) {
        R32(c, (uint32_t)memFullErr);
        return;
    }
    n->proc = A(c, 1);
    n->refcon = A(c, 2);
    n->cb = new_callback(&g->holder, CB_NOTIFY, 0, 0);
    if (!n->cb) {
        free(n);
        {
        R32(c, (uint32_t)memFullErr);
        return;
    }
    }
    atomic_store(&n->cb->target, pack(n->proc, n->refcon));
    n->next = g->notifies;
    g->notifies = n;
    guard_graph(g);
    R32(c, 0);
}

BRIDGE(b_AUGraphRemoveRenderNotify)
{
    struct graph *g = graph_of(A(c, 0));
    if (!g) {
        R32(c, (uint32_t)kAudio_ParamError);
        return;
    }
    for (struct graph_notify *n = g->notifies; n; n = n->next) {
        if (n->proc != A(c, 1) || n->refcon != A(c, 2) || !atomic_load(&n->cb->target)) continue;
        atomic_store(&n->cb->target, 0);
        if (n->attached && n->attached->magic == UNIT_MAGIC) {
            for (int k = 0; k < MAX_NOTIFIES; ++k) {
                struct callback *expected = n->cb;
                atomic_compare_exchange_strong(&n->attached->notifies[k], &expected, NULL);
            }
        }
        n->attached = NULL;
        break;
    }
    R32(c, 0);
}

struct __attribute__((packed, aligned(4))) g_interaction {
    uint32_t type;
    uint32_t words[4];
};

static void interaction_to_guest(struct graph *g, const AUNodeInteraction *in, uint32_t out)
{
    struct g_interaction gi = {in->nodeInteractionType, {0, 0, 0, 0}};
    if (in->nodeInteractionType == kAUNodeInteraction_Connection) {
        gi.words[0] = (uint32_t)in->nodeInteraction.connection.sourceNode;
        gi.words[1] = in->nodeInteraction.connection.sourceOutputNumber;
        gi.words[2] = (uint32_t)in->nodeInteraction.connection.destNode;
        gi.words[3] = in->nodeInteraction.connection.destInputNumber;
    } else {
        const AUNodeRenderCallback *cb = &in->nodeInteraction.inputCallback;
        gi.words[0] = (uint32_t)cb->destNode;
        gi.words[1] = cb->destInputNumber;
        for (struct graph_input *x = g->inputs; x; x = x->next) {
            if ((void *)x->cb == cb->cback.inputProcRefCon) {
                uint64_t target = atomic_load(&x->cb->target);
                gi.words[2] = (uint32_t)target;
                gi.words[3] = (uint32_t)(target >> 32);
            }
        }
    }
    memcpy(g2h(out), &gi, sizeof(gi));
}

BRIDGE(b_AUGraphGetNumberOfInteractions)
{
    struct graph *g = graph_of(A(c, 0));
    UInt32 count = 0;
    OSStatus s = g ? AUGraphGetNumberOfInteractions(g->host, &count) : kAudio_ParamError;
    if (!s && A(c, 1)) gw32(A(c, 1), count);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AUGraphGetInteractionInfo)
{
    struct graph *g = graph_of(A(c, 0));
    if (!g) {
        R32(c, (uint32_t)kAudio_ParamError);
        return;
    }
    AUNodeInteraction in;
    OSStatus s = AUGraphGetInteractionInfo(g->host, A(c, 1), &in);
    if (!s && A(c, 2)) interaction_to_guest(g, &in, A(c, 2));
    R32(c, (uint32_t)s);
}

BRIDGE(b_AUGraphCountNodeInteractions)
{
    struct graph *g = graph_of(A(c, 0));
    UInt32 count = 0;
    OSStatus s = g ? AUGraphCountNodeInteractions(g->host, (AUNode)A(c, 1), &count) : kAudio_ParamError;
    if (!s && A(c, 2)) gw32(A(c, 2), count);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AUGraphGetNodeInteractions)
{
    struct graph *g = graph_of(A(c, 0));
    if (!g || !A(c, 2)) {
        R32(c, (uint32_t)kAudio_ParamError);
        return;
    }
    UInt32 count = gr32(A(c, 2));
    AUNodeInteraction *list = calloc(count ? count : 1, sizeof(*list));
    if (!list) {
        R32(c, (uint32_t)memFullErr);
        return;
    }
    OSStatus s = AUGraphGetNodeInteractions(g->host, (AUNode)A(c, 1), &count, list);
    if (!s) {
        for (UInt32 k = 0; k < count; ++k) interaction_to_guest(g, &list[k], A(c, 3) + k * sizeof(struct g_interaction));
        gw32(A(c, 2), count);
    }
    free(list);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AUGraphGetNumberOfConnections)
{
    struct graph *g = graph_of(A(c, 0));
    UInt32 count = 0;
    OSStatus s = g ? AUGraphGetNumberOfConnections(g->host, &count) : kAudio_ParamError;
    if (!s && A(c, 1)) gw32(A(c, 1), count);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AUGraphGetConnectionInfo)
{
    struct graph *g = graph_of(A(c, 0));
    AUNode source = 0, dest = 0;
    UInt32 output = 0, input = 0;
    OSStatus s = g ? AUGraphGetConnectionInfo(g->host, A(c, 1), &source, &output, &dest, &input)
                   : kAudio_ParamError;
    if (!s) {
        if (A(c, 2)) gw32(A(c, 2), (uint32_t)source);
        if (A(c, 3)) gw32(A(c, 3), output);
        if (A(c, 4)) gw32(A(c, 4), (uint32_t)dest);
        if (A(c, 5)) gw32(A(c, 5), input);
    }
    R32(c, (uint32_t)s);
}

BRIDGE(b_AUGraphCountNodeConnections)
{
    struct graph *g = graph_of(A(c, 0));
    UInt32 count = 0;
    OSStatus s = g ? AUGraphCountNodeConnections(g->host, (AUNode)A(c, 1), &count) : kAudio_ParamError;
    if (!s && A(c, 2)) gw32(A(c, 2), count);
    R32(c, (uint32_t)s);
}

_Static_assert(sizeof(AudioUnitNodeConnection) == 16, "AudioUnitNodeConnection");

BRIDGE(b_AUGraphGetNodeConnections)
{
    struct graph *g = graph_of(A(c, 0));
    if (!g || !A(c, 3)) {
        R32(c, (uint32_t)(g ? kAudio_ParamError : kAudio_ParamError));
        return;
    }
    UInt32 count = gr32(A(c, 3));
    OSStatus s = AUGraphGetNodeConnections(g->host, (AUNode)A(c, 1), A(c, 2) ? AP(c, 2) : NULL, &count);
    if (!s) gw32(A(c, 3), count);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AUGraphNewNodeSubGraph)
{
    struct graph *g = graph_of(A(c, 0));
    AUNode node = 0;
    OSStatus s = g ? AUGraphNewNodeSubGraph(g->host, &node) : kAudio_ParamError;
    if (!s && A(c, 1)) gw32(A(c, 1), (uint32_t)node);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AUGraphIsNodeSubGraph)
{
    struct graph *g = graph_of(A(c, 0));
    Boolean flag = 0;
    OSStatus s = g ? AUGraphIsNodeSubGraph(g->host, (AUNode)A(c, 1), &flag) : kAudio_ParamError;
    if (!s && A(c, 2)) gw8(A(c, 2), flag);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AUGraphGetNodeInfoSubGraph)
{
    struct graph *g = graph_of(A(c, 0));
    AUGraph sub = NULL;
    OSStatus s = g ? AUGraphGetNodeInfoSubGraph(g->host, (AUNode)A(c, 1), &sub) : kAudio_ParamError;
    struct graph *record = !s && sub ? graph_record(sub, 1) : NULL;
    if (!s && !record && sub) s = memFullErr;
    if (!s && A(c, 2)) gw32(A(c, 2), record ? record->handle : 0);
    R32(c, (uint32_t)s);
}

uint32_t s32_au_handle_for_host(AudioComponentInstance host)
{
    struct unit *u = host ? wrap(host, 1) : NULL;
    return u ? u->handle : 0;
}

BRIDGE(b_AudioComponentInstanceCanDo)
{
    AudioComponentInstance h = host_of(A(c, 0));
    R32(c, h ? (uint32_t)AudioComponentInstanceCanDo(h, (SInt16)A(c, 1)) : 0);
}

BRIDGE(b_MusicDeviceMIDIEvent)
{
    AudioComponentInstance h = host_of(A(c, 0));
    R32(c, h ? (uint32_t)MusicDeviceMIDIEvent(h, A(c, 1), A(c, 2), A(c, 3), A(c, 4)) : (uint32_t)badComponentInstance);
}

BRIDGE(b_MusicDeviceSysEx)
{
    AudioComponentInstance h = host_of(A(c, 0));
    if (!h) {
        R32(c, (uint32_t)badComponentInstance);
        return;
    }
    if (A(c, 2) && !gmem_is_mapped(A(c, 1), A(c, 2))) {
        R32(c, (uint32_t)kAudio_ParamError);
        return;
    }
    R32(c, (uint32_t)MusicDeviceSysEx(h, AP(c, 1), A(c, 2)));
}

BRIDGE(b_MusicDeviceStartNote)
{
    AudioComponentInstance h = host_of(A(c, 0));
    if (!h) {
        R32(c, (uint32_t)badComponentInstance);
        return;
    }
    NoteInstanceID note = A(c, 3) ? gr32(A(c, 3)) : 0;
    OSStatus s = MusicDeviceStartNote(h, A(c, 1), A(c, 2), &note, A(c, 4), AP(c, 5));
    if (A(c, 3)) gw32(A(c, 3), note);
    R32(c, (uint32_t)s);
}

BRIDGE(b_MusicDeviceStopNote)
{
    AudioComponentInstance h = host_of(A(c, 0));
    R32(c, h ? (uint32_t)MusicDeviceStopNote(h, A(c, 1), A(c, 2), A(c, 3)) : (uint32_t)badComponentInstance);
}

static uint32_t instrument_call(uint32_t handle, MusicDeviceInstrumentID instrument,
                                OSStatus (*call)(MusicDeviceComponent, MusicDeviceInstrumentID))
{
    struct unit *u = unit_of(handle);
    if (!u) return (uint32_t)badComponentInstance;
    OSStatus s = call(u->host, instrument);
    return s == unimpErr && u->desc.componentType == kAudioUnitType_MusicDevice ? 0 : (uint32_t)s;
}

BRIDGE(b_MusicDevicePrepareInstrument) { R32(c, instrument_call(A(c, 0), A(c, 1), MusicDevicePrepareInstrument)); }
BRIDGE(b_MusicDeviceReleaseInstrument) { R32(c, instrument_call(A(c, 0), A(c, 1), MusicDeviceReleaseInstrument)); }

static const struct bridge_def defs[] = {
    BFN("_AudioComponentFindNext", b_AudioComponentFindNext),
    BFN("_AudioComponentCount", b_AudioComponentCount),
    BFN("_AudioComponentCopyName", b_AudioComponentCopyName),
    BFN("_AudioComponentGetDescription", b_AudioComponentGetDescription),
    BFN("_AudioComponentGetVersion", b_AudioComponentGetVersion),
    BFN("_AudioComponentInstanceNew", b_AudioComponentInstanceNew),
    BFN("_AudioComponentInstantiate", b_AudioComponentInstantiate),
    BFN("_OpenDefaultAudioOutput", b_OpenDefaultAudioOutput),
    BFN("_OpenSystemSoundAudioOutput", b_OpenSystemSoundAudioOutput),
    BFN("_AudioComponentInstanceDispose", b_AudioComponentInstanceDispose),
    BFN("_AudioComponentInstanceGetComponent", b_AudioComponentInstanceGetComponent),
    BFN("_AudioUnitInitialize", b_AudioUnitInitialize),
    BFN("_AudioUnitUninitialize", b_AudioUnitUninitialize),
    BFN("_AudioUnitReset", b_AudioUnitReset),
    BFN("_AudioUnitSetProperty", b_AudioUnitSetProperty),
    BFN("_AudioUnitGetProperty", b_AudioUnitGetProperty),
    BFN("_AudioUnitGetPropertyInfo", b_AudioUnitGetPropertyInfo),
    BFN("_AudioUnitGetParameter", b_AudioUnitGetParameter),
    BFN("_AudioUnitSetParameter", b_AudioUnitSetParameter),
    BFN("_AudioUnitScheduleParameters", b_AudioUnitScheduleParameters),
    BFN("_AudioUnitRender", b_AudioUnitRender),
    BFN("_AudioUnitProcess", b_AudioUnitProcess),
    BFN("_AudioUnitProcessMultiple", b_AudioUnitProcessMultiple),
    BFN("_AudioComponentCopyConfigurationInfo", b_AudioComponentCopyConfigurationInfo),
    BFN("_AudioComponentValidate", b_AudioComponentValidate),
    BFN("_AudioUnitAddRenderNotify", b_AudioUnitAddRenderNotify),
    BFN("_AudioUnitRemoveRenderNotify", b_AudioUnitRemoveRenderNotify),
    BFN("_AudioUnitAddPropertyListener", b_AudioUnitAddPropertyListener),
    BFN("_AudioUnitRemovePropertyListener", b_AudioUnitRemovePropertyListener),
    BFN("_AudioUnitRemovePropertyListenerWithUserData", b_AudioUnitRemovePropertyListenerWithUserData),
    BFN("_AudioOutputUnitStart", b_AudioOutputUnitStart),
    BFN("_AudioOutputUnitStop", b_AudioOutputUnitStop),
    BFN("_NewAUGraph", b_NewAUGraph),
    BFN("_DisposeAUGraph", b_DisposeAUGraph),
    BFN("_AUGraphAddNode", b_AUGraphAddNode),
    BFN("_AUGraphNewNode", b_AUGraphNewNode),
    BFN("_AUGraphRemoveNode", b_AUGraphRemoveNode),
    BFN("_AUGraphGetNodeCount", b_AUGraphGetNodeCount),
    BFN("_AUGraphGetIndNode", b_AUGraphGetIndNode),
    BFN("_AUGraphNodeInfo", b_AUGraphNodeInfo),
    BFN("_AUGraphGetNodeInfo", b_AUGraphGetNodeInfo),
    BFN("_AUGraphConnectNodeInput", b_AUGraphConnectNodeInput),
    BFN("_AUGraphDisconnectNodeInput", b_AUGraphDisconnectNodeInput),
    BFN("_AUGraphClearConnections", b_AUGraphClearConnections),
    BFN("_AUGraphSetNodeInputCallback", b_AUGraphSetNodeInputCallback),
    BFN("_AUGraphUpdate", b_AUGraphUpdate),
    BFN("_AUGraphOpen", b_AUGraphOpen),
    BFN("_AUGraphClose", b_AUGraphClose),
    BFN("_AUGraphInitialize", b_AUGraphInitialize),
    BFN("_AUGraphUninitialize", b_AUGraphUninitialize),
    BFN("_AUGraphStart", b_AUGraphStart),
    BFN("_AUGraphStop", b_AUGraphStop),
    BFN("_AUGraphIsOpen", b_AUGraphIsOpen),
    BFN("_AUGraphIsInitialized", b_AUGraphIsInitialized),
    BFN("_AUGraphIsRunning", b_AUGraphIsRunning),
    BFN("_AUGraphGetCPULoad", b_AUGraphGetCPULoad),
    BFN("_AUGraphGetMaxCPULoad", b_AUGraphGetMaxCPULoad),
    BFN("_AUGraphAddRenderNotify", b_AUGraphAddRenderNotify),
    BFN("_AUGraphRemoveRenderNotify", b_AUGraphRemoveRenderNotify),
    BFN("_AUGraphGetNumberOfInteractions", b_AUGraphGetNumberOfInteractions),
    BFN("_AUGraphGetInteractionInfo", b_AUGraphGetInteractionInfo),
    BFN("_AUGraphCountNodeInteractions", b_AUGraphCountNodeInteractions),
    BFN("_AUGraphGetNodeInteractions", b_AUGraphGetNodeInteractions),
    BFN("_AUGraphGetNumberOfConnections", b_AUGraphGetNumberOfConnections),
    BFN("_AUGraphGetConnectionInfo", b_AUGraphGetConnectionInfo),
    BFN("_AUGraphCountNodeConnections", b_AUGraphCountNodeConnections),
    BFN("_AUGraphGetNodeConnections", b_AUGraphGetNodeConnections),
    BFN("_AUGraphNewNodeSubGraph", b_AUGraphNewNodeSubGraph),
    BFN("_AUGraphIsNodeSubGraph", b_AUGraphIsNodeSubGraph),
    BFN("_AUGraphGetNodeInfoSubGraph", b_AUGraphGetNodeInfoSubGraph),
    BFN("_AudioComponentInstanceCanDo", b_AudioComponentInstanceCanDo),
    BFN("_MusicDeviceMIDIEvent", b_MusicDeviceMIDIEvent),
    BFN("_MusicDeviceSysEx", b_MusicDeviceSysEx),
    BFN("_MusicDeviceStartNote", b_MusicDeviceStartNote),
    BFN("_MusicDeviceStopNote", b_MusicDeviceStopNote),
    BFN("_MusicDevicePrepareInstrument", b_MusicDevicePrepareInstrument),
    BFN("_MusicDeviceReleaseInstrument", b_MusicDeviceReleaseInstrument),
};

void bridge_audio_unit_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
