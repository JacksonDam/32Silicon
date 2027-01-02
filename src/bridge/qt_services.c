#include <CoreAudio/CoreAudio.h>
#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <strings.h>

#include "cf.h"
#include "cgdisplay.h"
#include "qt_rest.h"
#include "screen_memory.h"

#define SILENCE -200.0f

enum {
    NOT_ENABLED = -2209,
    MIX_DEVICE = QT_FOURCC('d', 'c', 'l', 'y'),
    MIX_STEREO = QT_FOURCC('s', 't', 'm', 'x'),
    MIX_MONO = QT_FOURCC('m', 'o', 'm', 'x'),
    PREF_CSPD = QT_FOURCC('c', 's', 'p', 'd'),
    kDataRateT1Rate = 150000,
    kAccessKeySystemFlag = 1,
    kAccessKeyAtomType = QT_FOURCC('a', 'c', 'k', 'y'),
    MIME_MOVIE = QT_FOURCC('m', 'o', 'o', 'v'),
    MIME_DUMB = QT_FOURCC('d', 'u', 'm', 'b'),
    fullScreenHideCursor = 1 << 0,
    fullScreenDontChangeMenuBar = 1 << 2,
    fullScreenAllowEvents = 1 << 1,
    fullScreenPreflightSize = 1 << 3,
    fullScreenDontSwitchMonitorResolution = 1 << 4,
    fullScreenCaptureDisplay = 1 << 5,
    fullScreenCaptureAllDisplays = 1 << 6,
    kPlainWindowClass = 13,
    MAX_BANDS = 32,
    kMediaGetSoundLevelMeteringEnabledSelect = 0x0553,
    kMediaSetSoundLevelMeteringEnabledSelect = 0x0554,
    kMediaGetSoundLevelMeterInfoSelect = 0x0555,
    kMediaGetSoundEqualizerBandsSelect = 0x055a,
    kMediaSetSoundEqualizerBandsSelect = 0x055b,
    kMediaGetSoundEqualizerBandLevelsSelect = 0x055c,
};

struct context {
    struct qt_object o;
    AudioDeviceID device;
    uint32_t movie;
};

struct pref {
    uint32_t type;
    struct qt_blob container;
    struct pref *next;
};

struct key {
    uint8_t type[256];
    int system;
    struct qt_blob bytes;
    struct key *next;
};

struct band_state {
    uint32_t movie, mix, bands;
    float edges[MAX_BANDS + 1];
    struct band_state *next;
};

static pthread_mutex_t lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;
static struct pref *prefs;
static struct key *keys;
static struct band_state *band_states;

static struct context *context_of(uint32_t h) { return qt_object_of(h, QT_KIND_AUDIO_CONTEXT); }

static void destroy_context(void *self)
{
    struct context *x = self;
    struct qt_movie *m = qt_movie_of(x->movie);
    if (m && m->audio_context == x->o.handle) m->audio_context = 0;
}

uint32_t qt_audio_context_device(uint32_t h)
{
    struct context *x = context_of(h);
    return x ? x->device : 0;
}

static AudioDeviceID default_device(void)
{
    AudioObjectPropertyAddress a = {kAudioHardwarePropertyDefaultOutputDevice, kAudioObjectPropertyScopeGlobal,
                                    kAudioObjectPropertyElementMain};
    AudioDeviceID id = 0;
    UInt32 size = sizeof(id);
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, 0, NULL, &size, &id)) return 0;
    return id;
}

void qt_audio_device_format(double *rate, int *channels)
{
    *rate = 44100;
    *channels = 2;
    AudioDeviceID id = default_device();
    if (!id) return;
    AudioObjectPropertyAddress a = {kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal,
                                    kAudioObjectPropertyElementMain};
    Float64 value = 0;
    UInt32 size = sizeof(value);
    if (!AudioObjectGetPropertyData(id, &a, 0, NULL, &size, &value) && value > 0) *rate = value;
}

BRIDGE(b_QTAudioContextCreateForAudioDevice)
{
    uint32_t uid = A(c, 1), options = A(c, 2), out = A(c, 3);
    if (out) gw32(out, 0);
    if (!out || options) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    AudioDeviceID device = 0;
    if (uid) {
        CFStringRef name = (CFStringRef)s32_cf_from_guest(uid);
        if (!name || CFGetTypeID(name) != CFStringGetTypeID()) {
            R32(c, (uint32_t)paramErr);
            return;
        }
        AudioValueTranslation t = {&name, sizeof(name), &device, sizeof(device)};
        AudioObjectPropertyAddress a = {kAudioHardwarePropertyDeviceForUID, kAudioObjectPropertyScopeGlobal,
                                        kAudioObjectPropertyElementMain};
        UInt32 size = sizeof(t);
        if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, 0, NULL, &size, &t) || !device) {
            R32(c, (uint32_t)paramErr);
            return;
        }
    }
    struct context *x = qt_object_new(sizeof(*x), QT_KIND_AUDIO_CONTEXT, destroy_context);
    x->device = device;
    gw32(out, x->o.handle);
    R32(c, noErr);
}

BRIDGE(b_QTAudioContextRetain) { R32(c, qt_object_retain(A(c, 0), QT_KIND_AUDIO_CONTEXT)); }
BRIDGE(b_QTAudioContextRelease) { qt_object_release(A(c, 0), QT_KIND_AUDIO_CONTEXT); }

BRIDGE(b_QTAudioContextRegisterInsert) { R32(c, (uint32_t)featureUnsupported); }

BRIDGE(b_SetMovieAudioContext)
{
    struct qt_movie *m = qt_movie_of(A(c, 0));
    struct context *x = A(c, 1) ? context_of(A(c, 1)) : NULL;
    if (!m) {
        R32(c, (uint32_t)invalidMovie);
        return;
    }
    if ((A(c, 1) && !x) || (x && x->movie && x->movie != m->handle && qt_movie_of(x->movie))) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (m->audio_context && m->audio_context != A(c, 1)) {
        struct context *old = context_of(m->audio_context);
        if (old) old->movie = 0;
        qt_object_release(m->audio_context, QT_KIND_AUDIO_CONTEXT);
        m->audio_context = 0;
    }
    if (x && m->audio_context != x->o.handle) {
        qt_object_retain(x->o.handle, QT_KIND_AUDIO_CONTEXT);
        x->movie = m->handle;
        m->audio_context = x->o.handle;
    }
    qt_playback_changed(m);
    R32(c, noErr);
}

BRIDGE(b_GetMovieAudioContext)
{
    struct qt_movie *m = qt_movie_of(A(c, 0));
    if (A(c, 1)) gw32(A(c, 1), m ? m->audio_context : 0);
    R32(c, m ? (A(c, 1) ? noErr : (uint32_t)paramErr) : (uint32_t)invalidMovie);
}

static int has_sound(struct qt_movie *m)
{
    double rate;
    int channels;
    return qt_movie_summary_format(m, &rate, &channels);
}

BRIDGE(b_SetMovieAudioVolumeMeteringEnabled)
{
    struct qt_movie *m = qt_movie_of(A(c, 0));
    if (!m) {
        R32(c, (uint32_t)invalidMovie);
        return;
    }
    if (!has_sound(m) || A(c, 1) != MIX_DEVICE) {
        R32(c, (uint32_t)(has_sound(m) ? unimpErr : kQTPropertyAskLaterErr));
        return;
    }
    m->meter = (uint8_t)A(c, 2) != 0;
    R32(c, noErr);
}

BRIDGE(b_GetMovieAudioVolumeMeteringEnabled)
{
    struct qt_movie *m = qt_movie_of(A(c, 0));
    if (A(c, 2)) gw8(A(c, 2), (uint8_t)(m && A(c, 1) == MIX_DEVICE ? m->meter : 0));
    R32(c, m ? noErr : (uint32_t)invalidMovie);
}

static void write_levels(uint32_t levels, const float *values)
{
    if (!levels) return;
    uint32_t n = gr32(levels);
    if (n > 64) n = 64;
    for (uint32_t k = 0; k < n; ++k) {
        float v = values && values[k] > SILENCE ? values[k] : SILENCE;
        memcpy(g2h(levels + 4 + 4 * k), &v, 4);
    }
}

static int32_t volume_levels(struct qt_movie *m, struct qt_track *t, uint32_t avg, uint32_t peak)
{
    float a[64], p[64];
    double rate;
    int channels;
    qt_audio_device_format(&rate, &channels);
    int n = channels;
    if (avg && (int)gr32(avg) < n) n = (int)gr32(avg);
    if (peak && (int)gr32(peak) < n) n = (int)gr32(peak);
    if (n > 64) n = 64;
    qt_meter_levels(m, t, a, p, 64);
    if (avg) {
        gw32(avg, (uint32_t)(n < (int)gr32(avg) ? n : (int)gr32(avg)));
        write_levels(avg, a);
    }
    if (peak) {
        gw32(peak, (uint32_t)(n < (int)gr32(peak) ? n : (int)gr32(peak)));
        write_levels(peak, p);
    }
    return noErr;
}

BRIDGE(b_GetMovieAudioVolumeLevels)
{
    struct qt_movie *m = qt_movie_of(A(c, 0));
    if (!m) {
        R32(c, (uint32_t)invalidMovie);
        return;
    }
    if (A(c, 1) != MIX_DEVICE || !m->meter) {
        write_levels(A(c, 2), NULL);
        write_levels(A(c, 3), NULL);
        R32(c, (uint32_t)(A(c, 1) != MIX_DEVICE ? unimpErr : has_sound(m) ? NOT_ENABLED : kQTPropertyAskLaterErr));
        return;
    }
    R32(c, (uint32_t)volume_levels(m, NULL, A(c, 2), A(c, 3)));
}

BRIDGE(b_SetTrackAudioVolumeMeteringEnabled)
{
    struct qt_track *t = qt_track_of(A(c, 0));
    if (t) t->meter = (uint8_t)A(c, 1) != 0;
    R32(c, t ? noErr : (uint32_t)invalidTrack);
}

BRIDGE(b_GetTrackAudioVolumeMeteringEnabled)
{
    struct qt_track *t = qt_track_of(A(c, 0));
    if (A(c, 1)) gw8(A(c, 1), (uint8_t)(t ? t->meter : 0));
    R32(c, t ? noErr : (uint32_t)invalidTrack);
}

BRIDGE(b_GetTrackAudioVolumeLevels)
{
    struct qt_track *t = qt_track_of(A(c, 0));
    if (!t || !t->movie) {
        R32(c, (uint32_t)invalidTrack);
        return;
    }
    if (!t->meter) {
        write_levels(A(c, 1), NULL);
        write_levels(A(c, 2), NULL);
        R32(c, (uint32_t)NOT_ENABLED);
        return;
    }
    R32(c, (uint32_t)volume_levels(t->movie, t, A(c, 1), A(c, 2)));
}

static struct band_state *bands_of(uint32_t movie, int create)
{
    for (struct band_state *b = band_states; b; b = b->next)
        if (b->movie == movie) return b;
    if (!create) return NULL;
    struct band_state *b = calloc(1, sizeof(*b));
    b->movie = movie;
    b->next = band_states;
    band_states = b;
    return b;
}

BRIDGE(b_SetMovieAudioFrequencyMeteringNumBands)
{
    struct qt_movie *m = qt_movie_of(A(c, 0));
    uint32_t mix = A(c, 1), io = A(c, 2);
    if (!m) {
        R32(c, (uint32_t)invalidMovie);
        return;
    }
    if (mix != MIX_DEVICE && mix != MIX_STEREO && mix != MIX_MONO) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (!has_sound(m)) {
        R32(c, (uint32_t)kQTPropertyAskLaterErr);
        return;
    }
    uint32_t want = io ? gr32(io) : 0;
    if (want > MAX_BANDS) want = MAX_BANDS;
    pthread_mutex_lock(&lock);
    struct band_state *b = bands_of(m->handle, 1);
    b->mix = mix;
    b->bands = want;
    double rate, nyquist;
    int channels;
    qt_audio_device_format(&rate, &channels);
    nyquist = rate / 2;
    for (uint32_t k = 0; k <= want; ++k) b->edges[k] = (float)(20.0 * pow(nyquist / 20.0, (double)k / (want ? want : 1)));
    m->meter_bands = want;
    m->meter_bands_mix = mix;
    pthread_mutex_unlock(&lock);
    if (io) gw32(io, want);
    R32(c, noErr);
}

BRIDGE(b_GetMovieAudioFrequencyMeteringNumBands)
{
    struct qt_movie *m = qt_movie_of(A(c, 0));
    if (!m) {
        qt_clear32(A(c, 2));
        R32(c, (uint32_t)invalidMovie);
        return;
    }
    pthread_mutex_lock(&lock);
    struct band_state *b = bands_of(m->handle, 0);
    uint32_t n = b && b->mix == A(c, 1) ? b->bands : 0;
    pthread_mutex_unlock(&lock);
    if (A(c, 2)) gw32(A(c, 2), n);
    R32(c, noErr);
}

BRIDGE(b_GetMovieAudioFrequencyMeteringBandFrequencies)
{
    struct qt_movie *m = qt_movie_of(A(c, 0));
    uint32_t n = A(c, 2), out = A(c, 3);
    if (!m) {
        R32(c, (uint32_t)invalidMovie);
        return;
    }
    pthread_mutex_lock(&lock);
    struct band_state *b = bands_of(m->handle, 0);
    int32_t err = b && b->mix == A(c, 1) && b->bands ? noErr : paramErr;
    for (uint32_t k = 0; !err && out && k < n && k < b->bands; ++k) {
        float centre = sqrtf(b->edges[k] * b->edges[k + 1]);
        memcpy(g2h(out + 4 * k), &centre, 4);
    }
    pthread_mutex_unlock(&lock);
    R32(c, (uint32_t)err);
}

BRIDGE(b_GetMovieAudioFrequencyLevels)
{
    struct qt_movie *m = qt_movie_of(A(c, 0));
    uint32_t levels = A(c, 2);
    if (!m) {
        R32(c, (uint32_t)invalidMovie);
        return;
    }
    pthread_mutex_lock(&lock);
    struct band_state *b = bands_of(m->handle, 0);
    struct band_state copy;
    int ok = b && b->mix == A(c, 1) && b->bands;
    if (ok) copy = *b;
    pthread_mutex_unlock(&lock);
    if (!ok || !levels) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    uint32_t channels = gr32(levels), bands = gr32(levels + 4);
    if (bands > copy.bands) bands = copy.bands;
    if (channels > 8) channels = 8;
    float values[8 * MAX_BANDS];
    for (int k = 0; k < 8 * MAX_BANDS; ++k) values[k] = -INFINITY;
    int mono = copy.mix == MIX_MONO;
    qt_meter_spectrum(m, (int)copy.bands, copy.edges, mono, values, (int)channels);
    if (mono && channels > 1) channels = 1;
    gw32(levels, channels);
    gw32(levels + 4, bands);
    for (int k = 0; k < 8 * MAX_BANDS; ++k)
        if (!(values[k] > SILENCE)) values[k] = SILENCE;
    for (uint32_t ch = 0; ch < channels; ++ch)
        for (uint32_t k = 0; k < bands; ++k)
            memcpy(g2h(levels + 8 + 4 * (ch * bands + k)), &values[ch * copy.bands + k], 4);
    R32(c, noErr);
}

int32_t qt_sound_handler_meter(struct qt_media *md, int16_t selector, const uint32_t *args, unsigned words, int *handled)
{
    *handled = 1;
    struct qt_track *t = md ? md->track : NULL;
    switch (selector) {
    case kMediaGetSoundLevelMeteringEnabledSelect:
        if (words && args[0]) gw8(args[0], (uint8_t)(t ? t->meter : 0));
        return noErr;
    case kMediaSetSoundLevelMeteringEnabledSelect:
        if (t && words) t->meter = (uint8_t)args[0] != 0;
        return noErr;
    case kMediaGetSoundLevelMeterInfoSelect: {
        if (!words || !args[0]) return paramErr;
        float avg[2] = {-INFINITY, -INFINITY};
        if (t && t->movie) qt_meter_levels(t->movie, t, avg, NULL, 2);
        gw16(args[0], 2);
        for (int k = 0; k < 2; ++k) {
            double linear = isinf(avg[k]) ? 0 : pow(10, avg[k] / 20);
            gw8(args[0] + 2 + (uint32_t)k, (uint8_t)lround(linear > 1 ? 255 : linear * 255));
        }
        return noErr;
    }
    case kMediaSetSoundEqualizerBandsSelect: {
        uint32_t record = words ? args[0] : 0, centres = record ? gr32(record + 2) : 0;
        int count = record ? (int16_t)gr16(record) : 0;
        if (!md || !record || count < 0 || (count && !centres)) return paramErr;
        if (count > MAX_BANDS) count = MAX_BANDS;
        pthread_mutex_lock(&lock);
        struct band_state *b = bands_of(md->handle, 1);
        b->bands = (uint32_t)count;
        for (int k = 0; k <= count && count; ++k) {
            double low = k ? gr32(centres + 4 * (uint32_t)(k - 1)) / 65536.0 : 0, high = k < count ? gr32(centres + 4 * (uint32_t)k) / 65536.0 : 0;
            b->edges[k] = (float)(!k ? high / 2 : k == count ? low * 2 : sqrt(low * high));
        }
        pthread_mutex_unlock(&lock);
        if (t && t->movie && !t->movie->meter_bands) t->movie->meter_bands = (uint32_t)count;
        return noErr;
    }
    case kMediaGetSoundEqualizerBandsSelect:
    case kMediaGetSoundEqualizerBandLevelsSelect: {
        if (!md || !words || !args[0]) return paramErr;
        pthread_mutex_lock(&lock);
        const struct band_state *b = bands_of(md->handle, 0);
        struct band_state copy = {0};
        if (b) copy = *b;
        pthread_mutex_unlock(&lock);
        if (selector == kMediaGetSoundEqualizerBandsSelect) {
            gw16(args[0], (uint16_t)copy.bands);
            return noErr;
        }
        float values[MAX_BANDS];
        for (int k = 0; k < MAX_BANDS; ++k) values[k] = -INFINITY;
        if (copy.bands && t && t->movie) qt_meter_spectrum(t->movie, (int)copy.bands, copy.edges, 1, values, 1);
        for (uint32_t k = 0; k < copy.bands; ++k) {
            double level = isfinite(values[k]) ? 1 + values[k] / 60 : 0;
            gw8(args[0] + k, (uint8_t)lround(255 * fmin(fmax(level, 0), 1)));
        }
        return noErr;
    }
    }
    *handled = 0;
    return badComponentSelector;
}

static uint32_t new_container(void)
{
    uint32_t cell = qt_guest_cell();
    gw32(cell, 0);
    qt_toolbox("_QTNewAtomContainer", &cell, 1);
    return gr32(cell);
}

static void insert_child(uint32_t container, uint32_t type, uint32_t id, const void *bytes, uint32_t size)
{
    uint32_t data = size ? gmemdup(bytes, size) : 0;
    uint32_t args[8] = {container, 0, type, id, 0, size, data, 0};
    qt_toolbox("_QTInsertChild", args, 8);
    if (data) gfree(data);
}

static struct pref *pref_of(uint32_t type)
{
    for (struct pref *p = prefs; p; p = p->next)
        if (p->type == type) return p;
    return NULL;
}

BRIDGE(b_GetQuickTimePreference)
{
    uint32_t type = A(c, 0), out = A(c, 1);
    if (out) gw32(out, 0);
    if (!out) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    pthread_mutex_lock(&lock);
    struct pref *p = pref_of(type);
    struct qt_blob copy = {NULL, 0};
    if (p) qt_blob_set(&copy, p->container.bytes, p->container.size);
    pthread_mutex_unlock(&lock);
    if (p) {
        gw32(out, qt_handle_from(copy.bytes, copy.size));
        free(copy.bytes);
        R32(c, noErr);
        return;
    }
    if (type != PREF_CSPD) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    uint32_t container = new_container();
    int32_t speed = kDataRateT1Rate;
    insert_child(container, PREF_CSPD, 1, &speed, 4);
    gw32(out, container);
    R32(c, noErr);
}

BRIDGE(b_SetQuickTimePreference)
{
    uint32_t type = A(c, 0), container = A(c, 1);
    if (!container || !qt_handle_data(container)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    pthread_mutex_lock(&lock);
    struct pref *p = pref_of(type);
    if (!p) {
        p = calloc(1, sizeof(*p));
        p->type = type;
        p->next = prefs;
        prefs = p;
    }
    qt_blob_set(&p->container, qt_handle_data(container), s32_handle_size(container));
    pthread_mutex_unlock(&lock);
    R32(c, noErr);
}

BRIDGE(b_QTGetConnectionSpeedFromPrefs)
{
    uint32_t out = A(c, 0);
    if (!out) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    int32_t speed = kDataRateT1Rate;
    pthread_mutex_lock(&lock);
    struct pref *p = pref_of(PREF_CSPD);
    if (p) {
        uint32_t h = qt_handle_from(p->container.bytes, p->container.size);
        uint32_t find[5] = {h, 0, PREF_CSPD, 1, 0};
        uint32_t atom = qt_toolbox("_QTFindChildByID", find, 5);
        uint32_t cell = qt_guest_cell();
        uint32_t copy[6] = {h, atom, 0, 4, cell, 0};
        if (atom) {
            gw32(cell, (uint32_t)speed);
            qt_toolbox("_QTCopyAtomDataToPtr", copy, 6);
            speed = (int32_t)gr32(cell);
        }
        s32_handle_dispose(h);
    }
    pthread_mutex_unlock(&lock);
    gw32(out, (uint32_t)speed);
    R32(c, noErr);
}

static int same_type(const uint8_t *a, const uint8_t *b) { return a[0] == b[0] && !memcmp(a + 1, b + 1, a[0]); }

static struct key *find_key(const uint8_t *type, uint32_t h)
{
    uint32_t size = s32_handle_size(h);
    const void *bytes = qt_handle_data(h);
    for (struct key *k = keys; k; k = k->next)
        if (same_type(k->type, type) && k->bytes.size == size && (!size || !memcmp(k->bytes.bytes, bytes, size)))
            return k;
    return NULL;
}

BRIDGE(b_QTRegisterAccessKey)
{
    const uint8_t *type = AP(c, 0);
    uint32_t h = A(c, 2);
    if (!type || !h) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    pthread_mutex_lock(&lock);
    if (!find_key(type, h)) {
        struct key *k = calloc(1, sizeof(*k));
        memcpy(k->type, type, (size_t)type[0] + 1);
        k->system = (A(c, 1) & kAccessKeySystemFlag) != 0;
        qt_blob_set(&k->bytes, qt_handle_data(h), s32_handle_size(h));
        struct key **p = &keys;
        while (*p) p = &(*p)->next;
        *p = k;
    }
    pthread_mutex_unlock(&lock);
    R32(c, noErr);
}

BRIDGE(b_QTUnregisterAccessKey)
{
    const uint8_t *type = AP(c, 0);
    uint32_t h = A(c, 2);
    int32_t err = paramErr;
    pthread_mutex_lock(&lock);
    struct key *k = type && h ? find_key(type, h) : NULL;
    for (struct key **p = &keys; k && *p; p = &(*p)->next) {
        if (*p != k) continue;
        *p = k->next;
        free(k->bytes.bytes);
        free(k);
        err = noErr;
        break;
    }
    pthread_mutex_unlock(&lock);
    R32(c, (uint32_t)err);
}

BRIDGE(b_QTGetAccessKeys)
{
    const uint8_t *type = AP(c, 0);
    uint32_t out = A(c, 2);
    if (out) gw32(out, 0);
    if (!type || !out) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    uint32_t container = new_container(), id = 0;
    pthread_mutex_lock(&lock);
    for (int system = 0; system < 2; ++system)
        for (struct key *k = keys; k; k = k->next)
            if (k->system == system && same_type(k->type, type))
                insert_child(container, kAccessKeyAtomType, ++id, k->bytes.bytes, k->bytes.size);
    pthread_mutex_unlock(&lock);
    gw32(out, container);
    R32(c, noErr);
}

BRIDGE(b_QTGetMovieRestrictions)
{
    qt_clear32(A(c, 1));
    qt_clear32(A(c, 2));
    R32(c, qt_movie_of(A(c, 0)) ? noErr : (uint32_t)invalidMovie);
}

BRIDGE(b_QTGetSupportedRestrictions)
{
    uint32_t cls = A(c, 0), flags = cls == QT_FOURCC('s', 'a', 'v', 'e') ? 0x0F : cls == QT_FOURCC('e', 'd', 'i', 't') ? 0x3F : 0;
    if (A(c, 1)) gw32(A(c, 1), flags);
    R32(c, flags ? noErr : (uint32_t)paramErr);
}

BRIDGE(b_QTRestrictionsGetIndClass)
{
    qt_clear32(A(c, 2));
    R32(c, (uint32_t)paramErr);
}

BRIDGE(b_QTRestrictionsGetInfo)
{
    qt_clear32(A(c, 1));
    qt_clear32(A(c, 2));
    R32(c, (uint32_t)paramErr);
}

BRIDGE(b_QTRestrictionsGetItem)
{
    qt_clear32(A(c, 2));
    R32(c, (uint32_t)paramErr);
}

static int mime_is(const char *s, int n, const char *want)
{
    int end = 0;
    while (end < n && s[end] && s[end] != ';') ++end;
    while (end > 0 && s[end - 1] == ' ') --end;
    int start = 0;
    while (start < end && s[start] == ' ') ++start;
    return (int)strlen(want) == end - start && !strncasecmp(s + start, want, (size_t)(end - start));
}

BRIDGE(b_QTGetMIMETypeInfo)
{
    const char *mime = AS(c, 0);
    int n = (int16_t)A(c, 1);
    uint32_t selector = A(c, 2), out = A(c, 3), size = A(c, 4);
    if (!mime || !out || !size || (int32_t)gr32(size) < 1 || (selector != MIME_MOVIE && selector != MIME_DUMB)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    int yes = selector == MIME_MOVIE ? mime_is(mime, n, "video/quicktime") || mime_is(mime, n, "application/x-quicktimeplayer")
                                     : mime_is(mime, n, "application/octet-stream");
    gw8(out, (uint8_t)yes);
    gw32(size, 1);
    R32(c, noErr);
}

BRIDGE(b_CheckQuickTimeRegistration) { (void)c; }
BRIDGE(b_ShowMovieInformation) { (void)c; }

static void bandwidth(struct gcall *c, uint32_t out)
{
    if (out) {
        void *token = qt_object_new(sizeof(struct qt_object), QT_KIND_BANDWIDTH, NULL);
        gw32(out, ((struct qt_object *)token)->handle);
    }
    R32(c, noErr);
}

BRIDGE(b_QTBandwidthRequest) { bandwidth(c, A(c, 3)); }
BRIDGE(b_QTBandwidthRequestForTimeBase) { bandwidth(c, A(c, 4)); }
BRIDGE(b_QTScheduledBandwidthRequest) { bandwidth(c, A(c, 3)); }

BRIDGE(b_QTBandwidthRelease)
{
    struct qt_object *o = qt_object_of(A(c, 0), QT_KIND_BANDWIDTH);
    if (o) qt_object_free(o);
    R32(c, noErr);
}

struct full_state {
    uint32_t window;
    int menu_hidden, cursor_hidden, switched, captured;
    uint32_t before[3];
};

/* The smallest mode with room for what is asked; 0 keeps the display's size. */
static void full_screen_size(uint32_t size[2], int16_t width, int16_t height)
{
    uint32_t sizes[64][2], want[2] = {width > 0 ? (uint32_t)width : size[0], height > 0 ? (uint32_t)height : size[1]};
    if (width <= 0 && height <= 0) return;
    int n = s32_display_sizes(sizes, 64), best = -1;
    for (int k = 0; k < n; ++k) {
        if (sizes[k][0] < want[0] || sizes[k][1] < want[1]) continue;
        if (best < 0 || (uint64_t)sizes[k][0] * sizes[k][1] < (uint64_t)sizes[best][0] * sizes[best][1]) best = k;
    }
    if (best < 0) return;
    size[0] = sizes[best][0];
    size[1] = sizes[best][1];
}

BRIDGE(b_BeginFullScreen)
{
    uint32_t state_out = A(c, 0), gd = A(c, 1), width_at = A(c, 2), height_at = A(c, 3), window_out = A(c, 4);
    uint32_t erase = A(c, 5), flags = A(c, 6);
    if (state_out) gw32(state_out, 0);
    if (window_out) gw32(window_out, 0);
    if (!gd) gd = qt_toolbox("_GetMainDevice", NULL, 0);
    int16_t r[4] = {0, 0, 0, 0};
    if (gd && gr32(gd))
        for (int k = 0; k < 4; ++k) r[k] = (int16_t)gr16(gr32(gd) + 34 + 2 * (uint32_t)k);
    uint32_t now[2] = {(uint32_t)(r[3] - r[1]), (uint32_t)(r[2] - r[0])}, size[2] = {now[0], now[1]};
    if (!(flags & fullScreenAllowEvents))
        full_screen_size(size, width_at ? (int16_t)gr16(width_at) : 0, height_at ? (int16_t)gr16(height_at) : 0);
    if (width_at) gw16(width_at, (uint16_t)size[0]);
    if (height_at) gw16(height_at, (uint16_t)size[1]);
    if (flags & fullScreenPreflightSize) {
        R32(c, noErr);
        return;
    }
    struct full_state s = {0, 0, 0, 0, 0, {0, 0, 0}};
    if (flags & (fullScreenCaptureDisplay | fullScreenCaptureAllDisplays)) {
        uint32_t display = s32_shown_main_display();
        s.captured = !s32_display_captured() && !qt_toolbox("_CGDisplayCapture", &display, 1);
    }
    if (!(flags & fullScreenDontSwitchMonitorResolution) && (size[0] != now[0] || size[1] != now[1])) {
        s32_display_mode(&s.before[0], &s.before[1], &s.before[2]);
        s32_display_switch(size[0], size[1], s.before[2]);
        s.switched = 1;
        r[2] = (int16_t)(r[0] + (int)size[1]);
        r[3] = (int16_t)(r[1] + (int)size[0]);
    }
    if (!(flags & fullScreenDontChangeMenuBar)) {
        qt_toolbox("_HideMenuBar", NULL, 0);
        s.menu_hidden = 1;
    }
    if (flags & fullScreenHideCursor) {
        qt_toolbox("_HideCursor", NULL, 0);
        s.cursor_hidden = 1;
    }
    s32_screen_memory_hold(1);
    if (window_out) {
        uint32_t rect = gcalloc(1, 16), cell = rect + 8;
        for (int k = 0; k < 4; ++k) gw16(rect + 2 * (uint32_t)k, (uint16_t)r[k]);
        uint32_t args[4] = {kPlainWindowClass, 0, rect, cell};
        int32_t err = (int32_t)qt_toolbox("_CreateNewWindow", args, 4);
        s.window = err ? 0 : gr32(cell);
        gfree(rect);
        if (s.window) {
            uint32_t color = erase ? erase : gcalloc(1, 8);
            uint32_t set[2] = {s.window, color};
            qt_toolbox("_SetWindowContentColor", set, 2);
            if (!erase) gfree(color);
            gw32(window_out, s.window);
            qt_toolbox("_ShowWindow", &s.window, 1);
            qt_toolbox("_SelectWindow", &s.window, 1);
        }
    }
    uint32_t block = gcalloc(1, sizeof(s));
    memcpy(g2h(block), &s, sizeof(s));
    if (state_out) gw32(state_out, block);
    R32(c, noErr);
}

BRIDGE(b_EndFullScreen)
{
    uint32_t block = A(c, 0);
    if (!block) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    struct full_state s;
    memcpy(&s, g2h(block), sizeof(s));
    s32_screen_memory_hold(0);
    if (s.window) qt_toolbox("_DisposeWindow", &s.window, 1);
    if (s.switched) s32_display_switch(s.before[0], s.before[1], s.before[2]);
    if (s.captured) {
        uint32_t display = s32_shown_main_display();
        qt_toolbox("_CGDisplayRelease", &display, 1);
    }
    if (s.menu_hidden) qt_toolbox("_ShowMenuBar", NULL, 0);
    if (s.cursor_hidden) qt_toolbox("_ShowCursor", NULL, 0);
    gfree(block);
    R32(c, noErr);
}

static const struct bridge_def defs[] = {
    BFN("_QTAudioContextCreateForAudioDevice", b_QTAudioContextCreateForAudioDevice),
    BFN("_QTAudioContextRetain", b_QTAudioContextRetain),
    BFN("_QTAudioContextRelease", b_QTAudioContextRelease),
    BFN("_QTAudioContextRegisterInsert", b_QTAudioContextRegisterInsert),
    BFN("_SetMovieAudioContext", b_SetMovieAudioContext),
    BFN("_GetMovieAudioContext", b_GetMovieAudioContext),
    BFN("_SetMovieAudioVolumeMeteringEnabled", b_SetMovieAudioVolumeMeteringEnabled),
    BFN("_GetMovieAudioVolumeMeteringEnabled", b_GetMovieAudioVolumeMeteringEnabled),
    BFN("_GetMovieAudioVolumeLevels", b_GetMovieAudioVolumeLevels),
    BFN("_SetTrackAudioVolumeMeteringEnabled", b_SetTrackAudioVolumeMeteringEnabled),
    BFN("_GetTrackAudioVolumeMeteringEnabled", b_GetTrackAudioVolumeMeteringEnabled),
    BFN("_GetTrackAudioVolumeLevels", b_GetTrackAudioVolumeLevels),
    BFN("_SetMovieAudioFrequencyMeteringNumBands", b_SetMovieAudioFrequencyMeteringNumBands),
    BFN("_GetMovieAudioFrequencyMeteringNumBands", b_GetMovieAudioFrequencyMeteringNumBands),
    BFN("_GetMovieAudioFrequencyMeteringBandFrequencies", b_GetMovieAudioFrequencyMeteringBandFrequencies),
    BFN("_GetMovieAudioFrequencyLevels", b_GetMovieAudioFrequencyLevels),
    BFN("_GetQuickTimePreference", b_GetQuickTimePreference),
    BFN("_SetQuickTimePreference", b_SetQuickTimePreference),
    BFN("_QTGetConnectionSpeedFromPrefs", b_QTGetConnectionSpeedFromPrefs),
    BFN("_QTRegisterAccessKey", b_QTRegisterAccessKey),
    BFN("_QTUnregisterAccessKey", b_QTUnregisterAccessKey),
    BFN("_QTGetAccessKeys", b_QTGetAccessKeys),
    BFN("_QTGetMovieRestrictions", b_QTGetMovieRestrictions),
    BFN("_QTGetSupportedRestrictions", b_QTGetSupportedRestrictions),
    BFN("_QTRestrictionsGetIndClass", b_QTRestrictionsGetIndClass),
    BFN("_QTRestrictionsGetInfo", b_QTRestrictionsGetInfo),
    BFN("_QTRestrictionsGetItem", b_QTRestrictionsGetItem),
    BFN("_QTGetMIMETypeInfo", b_QTGetMIMETypeInfo),
    BFN("_CheckQuickTimeRegistration", b_CheckQuickTimeRegistration),
    BFN("_ShowMovieInformation", b_ShowMovieInformation),
    BFN("_QTBandwidthRequest", b_QTBandwidthRequest),
    BFN("_QTBandwidthRequestForTimeBase", b_QTBandwidthRequestForTimeBase),
    BFN("_QTScheduledBandwidthRequest", b_QTScheduledBandwidthRequest),
    BFN("_QTBandwidthRelease", b_QTBandwidthRelease),
    BFN("_QTScheduledBandwidthRelease", b_QTBandwidthRelease),
    BFN("_BeginFullScreen", b_BeginFullScreen),
    BFN("_EndFullScreen", b_EndFullScreen),
};

void qt_services_register(void) { bridge_register(defs, sizeof(defs) / sizeof(defs[0])); }
