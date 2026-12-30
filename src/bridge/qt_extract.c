#include <AudioToolbox/AudioToolbox.h>
#include <math.h>
#include <stdlib.h>

#include "audio_fill.h"
#include "qt_rest.h"

enum {
    CLASS_MOVIE = QT_FOURCC('x', 'm', 'o', 'v'),
    CLASS_AUDIO = QT_FOURCC('x', 'a', 'u', 'd'),
    ID_TIME = QT_FOURCC('t', 'i', 'm', 'e'),
    ID_DISCRETE = QT_FOURCC('d', 'i', 's', 'c'),
    ID_QUALITY = QT_FOURCC('q', 'u', 'a', 'l'),
    ID_ASBD = QT_FOURCC('a', 's', 'b', 'd'),
    ID_LAYOUT = QT_FOURCC('c', 'l', 'a', 'y'),
    ID_DURATION = QT_FOURCC('d', 'u', 'r', 'a'),
    kQTMovieAudioExtractionComplete = 1,
    QUALITY_DEFAULT = 0x8000,
    CHUNK = 1024,
    SoundMediaType = QT_FOURCC('s', 'o', 'u', 'n'),
    MusicMediaType = QT_FOURCC('m', 'u', 's', 'i'),
};

struct source {
    uint32_t track;
    int channels, bytes, format;
    double rate;
    struct qt_sound *decoder;
    int64_t position;
    AudioConverterRef converter;
    struct audio_ahead ahead;
    float *buffer;
    uint32_t buffer_frames;
    float gain;
};

struct session {
    struct qt_object o;
    uint32_t movie;
    struct source *sources;
    int nsources;
    double rate;
    int mix_channels;
    AudioStreamBasicDescription out;
    uint8_t *layout;
    uint32_t layout_size;
    int layout_set, discrete, started;
    uint32_t quality;
    int64_t frame, end, time;
    int32_t time_scale;
    float *mix;
    uint32_t mix_frames;
};

static int contributes(const struct qt_track *t)
{
    return t->enabled && t->media && (t->media->type == SoundMediaType || t->media->type == MusicMediaType) && t->media->ndescs;
}

static void open_source(struct source *s, struct qt_track *t)
{
    s->track = t->handle;
    s->gain = qt_track_gain(t);
    /* Extraction leaves music out: its part of the mix is silence. */
    if (t->media->type == MusicMediaType) {
        s->rate = 44100;
        s->channels = 2;
        s->gain = 0;
        s->format = QT_PCM_F32;
        return;
    }
    s->format = qt_pcm_format(&t->media->descs[0], &s->channels, &s->bytes, &s->rate);
    if (s->format < 0 && (s->decoder = qt_sound_open(t->media, 1))) {
        qt_sound_format(s->decoder, &s->rate, &s->channels);
        s->bytes = 4;
        s->format = QT_PCM_F32;
    }
    if (s->format < 0) s->rate = 0;
}

static double edit_media_frame(const struct qt_track *t, const struct source *s, double movie_units, double *left)
{
    double position = 0;
    for (int k = 0; k < t->nedits; ++k) {
        const struct qt_edit *e = &t->edits[k];
        if (movie_units >= position && movie_units < position + e->duration) {
            *left = (position + e->duration - movie_units) / t->movie->scale * s->rate;
            if (e->media_time < 0) return -1;
            double rate = e->rate ? fabs(e->rate / 65536.0) : 1;
            double media = e->media_time + (movie_units - position) * rate * t->media->scale / t->movie->scale;
            return media / t->media->scale * s->rate;
        }
        position += e->duration;
    }
    *left = 0;
    return -2;
}

static void read_source(struct source *s, int64_t at, uint32_t frames, float *out)
{
    memset(out, 0, sizeof(float) * frames * (size_t)s->channels);
    struct qt_track *t = qt_track_of(s->track);
    if (!t || !t->media || !t->movie || s->rate <= 0 || t->media->type == MusicMediaType) return;
    uint32_t done = 0;
    uint8_t *raw = NULL;
    size_t raw_size = 0;
    while (done < frames) {
        double left = 0, movie_units = (double)(at + done) / s->rate * t->movie->scale;
        double media = edit_media_frame(t, s, movie_units, &left);
        if (media == -2) break;
        uint32_t n = frames - done;
        uint32_t span = (uint32_t)ceil(left - 1e-9);
        if (span < 1) span = 1;
        if (n > span) n = span;
        if (media >= 0) {
            int64_t first = (int64_t)llround(media);
            float *dst = out + (size_t)done * (size_t)s->channels;
            if (s->decoder) {
                qt_sound_read(s->decoder, first, n, dst);
            } else {
                size_t need = (size_t)n * (size_t)s->bytes * (size_t)s->channels;
                if (need > raw_size) {
                    free(raw);
                    raw = malloc(need);
                    raw_size = need;
                }
                qt_media_read_frames(t->media, first, n, (uint32_t)(s->bytes * s->channels), raw);
                for (size_t k = 0; k < (size_t)n * (size_t)s->channels; ++k)
                    dst[k] = qt_pcm_value(raw + k * (size_t)s->bytes, s->format);
            }
        }
        done += n;
    }
    free(raw);
    for (size_t k = 0; k < (size_t)frames * (size_t)s->channels; ++k) out[k] *= s->gain;
}

static OSStatus feed(AudioConverterRef converter, UInt32 *count, AudioBufferList *list,
                     AudioStreamPacketDescription **descriptions, void *refcon)
{
    struct source *s = refcon;
    UInt32 n = *count ? *count : 1;
    if (n > 4096) n = 4096;
    if (n > s->buffer_frames) {
        free(s->buffer);
        s->buffer = malloc(sizeof(float) * n * (size_t)s->channels);
        s->buffer_frames = n;
    }
    read_source(s, s->position, n, s->buffer);
    s->position += n;
    list->mNumberBuffers = 1;
    list->mBuffers[0].mNumberChannels = (UInt32)s->channels;
    list->mBuffers[0].mDataByteSize = n * 4 * (UInt32)s->channels;
    list->mBuffers[0].mData = s->buffer;
    *count = n;
    if (descriptions) *descriptions = NULL;
    return noErr;
}

static uint32_t converter_quality(uint32_t q) { return q; }

static void prepare_converter(struct session *x, struct source *s)
{
    if (s->converter) {
        AudioConverterDispose(s->converter);
        audio_ahead_drop(&s->ahead);
        s->converter = NULL;
    }
    if (s->rate <= 0 || fabs(s->rate - x->rate) < 1e-9) return;
    AudioStreamBasicDescription in = {0};
    in.mSampleRate = s->rate;
    in.mFormatID = kAudioFormatLinearPCM;
    in.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
    in.mChannelsPerFrame = (UInt32)s->channels;
    in.mBitsPerChannel = 32;
    in.mFramesPerPacket = 1;
    in.mBytesPerFrame = in.mBytesPerPacket = 4 * (UInt32)s->channels;
    AudioStreamBasicDescription out = in;
    out.mSampleRate = x->rate;
    if (AudioConverterNew(&in, &out, &s->converter)) {
        s->converter = NULL;
        return;
    }
    UInt32 q = converter_quality(x->quality);
    AudioConverterSetProperty(s->converter, kAudioConverterSampleRateConverterQuality, sizeof(q), &q);
}

static void seek_sources(struct session *x)
{
    for (int k = 0; k < x->nsources; ++k) {
        struct source *s = &x->sources[k];
        s->position = s->rate > 0 ? (int64_t)llround((double)x->frame * s->rate / x->rate) : 0;
        if (s->converter) AudioConverterReset(s->converter);
        audio_ahead_drop(&s->ahead);
    }
}

static void render_source(struct session *x, struct source *s, uint32_t frames, float *out)
{
    if (s->rate <= 0) {
        memset(out, 0, sizeof(float) * frames * (size_t)s->channels);
        return;
    }
    if (!s->converter) {
        read_source(s, s->position, frames, out);
        s->position += frames;
        return;
    }
    AudioBufferList list;
    list.mNumberBuffers = 1;
    list.mBuffers[0].mNumberChannels = (UInt32)s->channels;
    list.mBuffers[0].mDataByteSize = frames * 4 * (UInt32)s->channels;
    list.mBuffers[0].mData = out;
    UInt32 n = frames;
    memset(out, 0, sizeof(float) * frames * (size_t)s->channels);
    audio_fill(s->converter, &s->ahead, feed, s, &n, &list, NULL);
}

static void default_layout(struct session *x)
{
    uint32_t n = x->out.mChannelsPerFrame ? x->out.mChannelsPerFrame : 1;
    free(x->layout);
    x->layout_size = 12;
    x->layout = calloc(1, 12);
    uint32_t tag = n == 1 ? kAudioChannelLayoutTag_Mono
                 : n == 2 ? kAudioChannelLayoutTag_Stereo
                          : (kAudioChannelLayoutTag_DiscreteInOrder | n);
    memcpy(x->layout, &tag, 4);
}

static void default_format(struct session *x)
{
    AudioStreamBasicDescription *a = &x->out;
    memset(a, 0, sizeof(*a));
    a->mSampleRate = x->rate;
    a->mFormatID = kAudioFormatLinearPCM;
    a->mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked | kAudioFormatFlagIsNonInterleaved;
    a->mBytesPerPacket = 4;
    a->mFramesPerPacket = 1;
    a->mBytesPerFrame = 4;
    a->mChannelsPerFrame = (UInt32)x->mix_channels;
    a->mBitsPerChannel = 32;
}

static void configure(struct session *x)
{
    x->mix_channels = 0;
    if (x->discrete) {
        for (int k = 0; k < x->nsources; ++k) x->mix_channels += x->sources[k].rate > 0 ? x->sources[k].channels : 0;
    } else {
        for (int k = 0; k < x->nsources; ++k)
            if (x->sources[k].rate > 0 && x->sources[k].channels > x->mix_channels) x->mix_channels = x->sources[k].channels;
    }
    if (x->mix_channels < 1) x->mix_channels = 1;
    default_format(x);
    if (!x->layout_set) default_layout(x);
}

static void destroy(void *self)
{
    struct session *x = self;
    for (int k = 0; k < x->nsources; ++k) {
        struct source *s = &x->sources[k];
        if (s->converter) AudioConverterDispose(s->converter);
        audio_ahead_drop(&s->ahead);
        qt_sound_close(s->decoder);
        free(s->buffer);
    }
    free(x->sources);
    free(x->layout);
    free(x->mix);
}

int qt_movie_summary_format(struct qt_movie *m, double *rate, int *channels)
{
    *rate = 0;
    *channels = 2;
    for (int k = 0; k < m->ntracks; ++k) {
        struct qt_track *t = m->tracks[k];
        if (!contributes(t)) continue;
        struct source s;
        memset(&s, 0, sizeof(s));
        open_source(&s, t);
        qt_sound_close(s.decoder);
        if (s.rate <= 0) continue;
        if (s.rate > *rate) *rate = s.rate;
        if (s.channels > *channels) *channels = s.channels;
    }
    return *rate > 0;
}

static struct session *session_of(uint32_t handle) { return qt_object_of(handle, QT_KIND_EXTRACTION); }

BRIDGE(b_MovieAudioExtractionBegin)
{
    struct qt_movie *m = qt_movie_of(A(c, 0));
    if (!m || !A(c, 2)) {
        qt_clear32(A(c, 2));
        R32(c, (uint32_t)(m ? paramErr : invalidMovie));
        return;
    }
    struct session *x = qt_object_new(sizeof(*x), QT_KIND_EXTRACTION, destroy);
    x->movie = m->handle;
    x->quality = kAudioConverterQuality_High;
    int count = 0;
    for (int k = 0; k < m->ntracks; ++k) count += contributes(m->tracks[k]);
    x->sources = calloc((size_t)count + 1, sizeof(*x->sources));
    int64_t end = 0;
    for (int k = 0; k < m->ntracks; ++k) {
        struct qt_track *t = m->tracks[k];
        if (!contributes(t)) continue;
        struct source *s = &x->sources[x->nsources++];
        open_source(s, t);
        if (s->rate > x->rate) x->rate = s->rate;
        int64_t d = qt_track_duration(t);
        if (s->rate > 0 && d > end) end = d;
    }
    if (x->rate <= 0) x->rate = 44100;
    x->end = (int64_t)llround((double)end / m->scale * x->rate);
    x->time_scale = m->scale;
    configure(x);
    for (int k = 0; k < x->nsources; ++k) prepare_converter(x, &x->sources[k]);
    seek_sources(x);
    gw32(A(c, 2), x->o.handle);
    R32(c, noErr);
}

BRIDGE(b_MovieAudioExtractionEnd)
{
    struct session *x = session_of(A(c, 0));
    if (!x) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    qt_object_free(x);
    R32(c, noErr);
}

struct property {
    uint32_t cls, id, type, size;
    int settable, before_fill;
};

static const struct property properties[] = {
    {CLASS_MOVIE, ID_TIME, QT_PT_TIME, 16, 1, 0},
    {CLASS_MOVIE, ID_DISCRETE, QT_PT_BOOL, 1, 1, 1},
    {CLASS_MOVIE, ID_QUALITY, QT_PT_UI32, 4, 1, 0},
    {CLASS_AUDIO, ID_QUALITY, QT_PT_UI32, 4, 1, 0},
    {CLASS_AUDIO, ID_ASBD, QT_PT_ASBD, sizeof(AudioStreamBasicDescription), 1, 1},
    {CLASS_AUDIO, ID_LAYOUT, QT_PT_LAYOUT, 0, 1, 1},
    {CLASS_AUDIO, ID_DURATION, QT_PT_TIME, 16, 0, 0},
};

static const struct property *find_property(uint32_t cls, uint32_t id)
{
    for (size_t k = 0; k < sizeof(properties) / sizeof(properties[0]); ++k)
        if (properties[k].cls == cls && properties[k].id == id) return &properties[k];
    return NULL;
}

static uint32_t property_flags(const struct session *x, const struct property *p)
{
    uint32_t flags = QT_PF_GET_NOW;
    if (p->settable && !(p->before_fill && x->started)) flags |= QT_PF_SET_NOW;
    return flags;
}

static void time_record(uint8_t out[16], int64_t value, int32_t scale)
{
    memset(out, 0, 16);
    memcpy(out, &value, 8);
    memcpy(out + 8, &scale, 4);
}

static uint32_t layout_bytes(const uint8_t *layout, uint32_t size)
{
    if (size < 12) return 12;
    uint32_t n;
    memcpy(&n, layout + 8, 4);
    return 12 + 20 * n;
}

BRIDGE(b_MovieAudioExtractionGetPropertyInfo)
{
    struct session *x = session_of(A(c, 0));
    const struct property *p = find_property(A(c, 1), A(c, 2));
    if (!x || !p) {
        qt_prop_info(A(c, 3), A(c, 4), A(c, 5), 0, 0, 0);
        R32(c, (uint32_t)(x ? kQTPropertyNotSupportedErr : paramErr));
        return;
    }
    uint32_t size = p->id == ID_LAYOUT ? layout_bytes(x->layout, x->layout_size) : p->size;
    qt_prop_info(A(c, 3), A(c, 4), A(c, 5), p->type, size, property_flags(x, p));
    R32(c, noErr);
}

BRIDGE(b_MovieAudioExtractionGetProperty)
{
    struct session *x = session_of(A(c, 0));
    const struct property *p = find_property(A(c, 1), A(c, 2));
    uint32_t size = A(c, 3), out = A(c, 4), used = A(c, 5);
    if (!x || !p) {
        qt_clear32(used);
        R32(c, (uint32_t)(x ? kQTPropertyNotSupportedErr : paramErr));
        return;
    }
    uint8_t record[16];
    uint8_t flag = (uint8_t)x->discrete;
    int32_t err;
    int32_t scale = (int32_t)llround(x->rate);
    switch (p->id) {
    case ID_TIME:
        time_record(record, x->time_scale ? x->time : x->frame, x->time_scale ? x->time_scale : scale);
        err = qt_prop_out(size, out, used, record, 16, 0);
        break;
    case ID_DURATION:
        time_record(record, x->end > x->frame ? x->end - x->frame : 0, scale);
        err = qt_prop_out(size, out, used, record, 16, 0);
        break;
    case ID_DISCRETE: err = qt_prop_out(size, out, used, &flag, 1, 0); break;
    case ID_QUALITY: err = qt_prop_out(size, out, used, &x->quality, 4, 0); break;
    case ID_ASBD: err = qt_prop_out(size, out, used, &x->out, sizeof(x->out), 0); break;
    default: err = qt_prop_out(size, out, used, x->layout, layout_bytes(x->layout, x->layout_size), 1); break;
    }
    R32(c, (uint32_t)err);
}

static int valid_output(const AudioStreamBasicDescription *a)
{
    if (a->mFormatID != kAudioFormatLinearPCM || a->mSampleRate <= 0 || !a->mChannelsPerFrame) return 0;
    uint32_t bits = a->mBitsPerChannel;
    if (a->mFormatFlags & kAudioFormatFlagIsFloat) return bits == 32 || bits == 64;
    return bits == 8 || bits == 16 || bits == 24 || bits == 32;
}

BRIDGE(b_MovieAudioExtractionSetProperty)
{
    struct session *x = session_of(A(c, 0));
    const struct property *p = find_property(A(c, 1), A(c, 2));
    uint32_t size = A(c, 3), in = A(c, 4);
    if (!x || !p) {
        R32(c, (uint32_t)(x ? kQTPropertyNotSupportedErr : paramErr));
        return;
    }
    if (!p->settable || (p->before_fill && x->started)) {
        R32(c, (uint32_t)kQTPropertyReadOnlyErr);
        return;
    }
    if (p->id == ID_LAYOUT ? size < 12 : size != p->size) {
        R32(c, (uint32_t)kQTPropertyBadValueSizeErr);
        return;
    }
    if (!in) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    switch (p->id) {
    case ID_TIME: {
        int64_t value = (int64_t)gr64(in);
        int32_t scale = (int32_t)gr32(in + 8);
        if (scale <= 0) {
            R32(c, (uint32_t)paramErr);
            return;
        }
        x->frame = (int64_t)llround((double)value * x->rate / scale);
        if (x->frame < 0) x->frame = 0;
        x->time = value;
        x->time_scale = scale;
        seek_sources(x);
        break;
    }
    case ID_DISCRETE:
        x->discrete = gr8(in) != 0;
        configure(x);
        break;
    case ID_QUALITY: {
        uint32_t q = gr32(in);
        if (q != QUALITY_DEFAULT && q > 0x7F) {
            R32(c, (uint32_t)paramErr);
            return;
        }
        x->quality = q == QUALITY_DEFAULT ? kAudioConverterQuality_High : q;
        for (int k = 0; k < x->nsources; ++k) {
            UInt32 v = converter_quality(x->quality);
            if (x->sources[k].converter)
                AudioConverterSetProperty(x->sources[k].converter, kAudioConverterSampleRateConverterQuality,
                                          sizeof(v), &v);
        }
        break;
    }
    case ID_ASBD: {
        AudioStreamBasicDescription a;
        memcpy(&a, g2h(in), sizeof(a));
        if (!valid_output(&a)) {
            R32(c, (uint32_t)paramErr);
            return;
        }
        uint32_t old_channels = x->out.mChannelsPerFrame;
        x->out = a;
        if (fabs(a.mSampleRate - x->rate) > 1e-9) {
            int64_t old_rate_frame = x->frame;
            double old_rate = x->rate;
            x->rate = a.mSampleRate;
            x->frame = (int64_t)llround((double)old_rate_frame * x->rate / old_rate);
            x->end = (int64_t)llround((double)x->end * x->rate / old_rate);
            for (int k = 0; k < x->nsources; ++k) prepare_converter(x, &x->sources[k]);
            seek_sources(x);
        }
        if (!x->layout_set && a.mChannelsPerFrame != old_channels) default_layout(x);
        break;
    }
    case ID_LAYOUT:
        free(x->layout);
        x->layout_size = size;
        x->layout = malloc(size);
        memcpy(x->layout, g2h(in), size);
        x->layout_set = 1;
        break;
    }
    R32(c, noErr);
}

static void write_value(uint8_t *p, const AudioStreamBasicDescription *a, float v)
{
    int big = (a->mFormatFlags & kAudioFormatFlagIsBigEndian) != 0;
    uint32_t bits = a->mBitsPerChannel;
    if (a->mFormatFlags & kAudioFormatFlagIsFloat) {
        if (bits == 64) {
            double d = v;
            uint64_t w;
            memcpy(&w, &d, 8);
            if (big) qt_put64(p, w);
            else memcpy(p, &w, 8);
        } else {
            uint32_t w;
            memcpy(&w, &v, 4);
            if (big) qt_put32(p, w);
            else memcpy(p, &w, 4);
        }
        return;
    }
    int is_signed = (a->mFormatFlags & kAudioFormatFlagIsSignedInteger) != 0;
    double scale = ldexp(1.0, (int)bits - 1);
    double x = round((double)v * scale);
    if (x > scale - 1) x = scale - 1;
    if (x < -scale) x = -scale;
    int64_t i = (int64_t)x;
    if (!is_signed) i += (int64_t)scale;
    uint32_t bytes = bits / 8;
    for (uint32_t k = 0; k < bytes; ++k) {
        uint8_t b = (uint8_t)((uint64_t)i >> (8 * k));
        p[big ? bytes - 1 - k : k] = b;
    }
}

BRIDGE(b_MovieAudioExtractionFillBuffer)
{
    struct session *x = session_of(A(c, 0));
    uint32_t frames_at = A(c, 1), list = A(c, 2), flags_at = A(c, 3);
    if (!x || !frames_at || !list) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    const AudioStreamBasicDescription *a = &x->out;
    int planar = (a->mFormatFlags & kAudioFormatFlagIsNonInterleaved) != 0;
    uint32_t channels = a->mChannelsPerFrame, nbuffers = gr32(list);
    uint32_t sample_bytes = a->mBitsPerChannel / 8;
    if ((planar && nbuffers != channels) || (!planar && nbuffers != 1) || !sample_bytes) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    uint32_t want = gr32(frames_at);
    for (uint32_t b = 0; b < nbuffers; ++b) {
        uint32_t buffer = list + 4 + 12 * b;
        uint32_t per = planar ? sample_bytes : sample_bytes * channels;
        if ((planar && gr32(buffer) != 1) || (!planar && gr32(buffer) != channels) || !gr32(buffer + 8)) {
            R32(c, (uint32_t)paramErr);
            return;
        }
        uint32_t room = gr32(buffer + 4) / per;
        if (room < want) want = room;
    }
    x->started = 1;
    int64_t left = x->end - x->frame;
    uint32_t n = left <= 0 ? 0 : (int64_t)want < left ? want : (uint32_t)left;
    uint32_t mixc = x->discrete ? (uint32_t)x->mix_channels : channels;
    if (n > x->mix_frames) {
        free(x->mix);
        x->mix = malloc(sizeof(float) * n * mixc);
        x->mix_frames = n;
    }
    if (n) memset(x->mix, 0, sizeof(float) * n * mixc);
    uint32_t base = 0;
    for (int k = 0; k < x->nsources && n; ++k) {
        struct source *s = &x->sources[k];
        if (s->rate <= 0) continue;
        struct qt_track *t = qt_track_of(s->track);
        float *tmp = malloc(sizeof(float) * n * (size_t)s->channels), *gains = malloc(sizeof(float) * mixc * (size_t)s->channels);
        qt_mix_gains(s->channels, (int)mixc, t && t->media ? t->media->balance / 128.0f : 0, gains);
        render_source(x, s, n, tmp);
        for (uint32_t f = 0; f < n; ++f) {
            if (x->discrete) {
                for (int ch = 0; ch < s->channels; ++ch)
                    x->mix[(size_t)f * mixc + base + (uint32_t)ch] = tmp[(size_t)f * (size_t)s->channels + (size_t)ch];
            } else {
                for (uint32_t ch = 0; ch < mixc * (uint32_t)s->channels; ++ch)
                    x->mix[(size_t)f * mixc + ch % mixc] += tmp[(size_t)f * (size_t)s->channels + ch / mixc] * gains[ch];
            }
        }
        if (x->discrete) base += (uint32_t)s->channels;
        free(tmp);
        free(gains);
    }
    for (uint32_t f = 0; f < n; ++f) {
        for (uint32_t ch = 0; ch < channels; ++ch) {
            float v = x->mix[(size_t)f * mixc + ch % mixc];
            uint32_t buffer = list + 4 + 12 * (planar ? ch : 0);
            uint8_t *data = g2h(gr32(buffer + 8));
            size_t at = planar ? (size_t)f * sample_bytes : ((size_t)f * channels + ch) * sample_bytes;
            write_value(data + at, a, v);
        }
    }
    for (uint32_t b = 0; b < nbuffers; ++b)
        gw32(list + 4 + 12 * b + 4, n * (planar ? sample_bytes : sample_bytes * channels));
    x->frame += n;
    if (n) x->time_scale = 0;
    gw32(frames_at, n);
    if (flags_at) gw32(flags_at, x->frame >= x->end ? kQTMovieAudioExtractionComplete : 0);
    R32(c, noErr);
}

static const struct bridge_def defs[] = {
    BFN("_MovieAudioExtractionBegin", b_MovieAudioExtractionBegin),
    BFN("_MovieAudioExtractionEnd", b_MovieAudioExtractionEnd),
    BFN("_MovieAudioExtractionFillBuffer", b_MovieAudioExtractionFillBuffer),
    BFN("_MovieAudioExtractionGetProperty", b_MovieAudioExtractionGetProperty),
    BFN("_MovieAudioExtractionGetPropertyInfo", b_MovieAudioExtractionGetPropertyInfo),
    BFN("_MovieAudioExtractionSetProperty", b_MovieAudioExtractionSetProperty),
};

void qt_extract_register(void) { bridge_register(defs, sizeof(defs) / sizeof(defs[0])); }
