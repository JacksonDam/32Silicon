#define COREVIDEO_SILENCE_GL_DEPRECATION 1
#include "qt_texts.h"
#include "audio.h"

#include <CoreVideo/CoreVideo.h>
#include <VideoToolbox/VideoToolbox.h>
#include <math.h>
#include <stdlib.h>

#include "cf.h"
#include "cvtextures.h"
#include "glcontext.h"
#include "qt_rest.h"
#include "qt_shapes.h"

enum {
    CONTEXT_MAGIC = 0x53335643,
    SoundMediaType = QT_FOURCC('s', 'o', 'u', 'n'),
    MusicMediaType = QT_FOURCC('m', 'u', 's', 'i'),
    paramErrValue = -50,
};

struct visual_context {
    uint32_t magic;
    int refs;
    uint32_t handle;
    int gl;
    OSType format;
    int width, height, buffer_width, buffer_height;
    CFMutableDictionaryRef attributes;
    CVPixelBufferRef image;
    VTPixelTransferSessionRef transfer;
    CVOpenGLTextureCacheRef cache;
    CGLContextObj cgl;
    int fresh;
    uint32_t callback, refcon;
};

struct meter {
    float *ring;
    uint32_t frames, at, filled;
    int channels;
    double rate;
};

struct voice {
    struct meter meter;
    uint32_t track;
    double position;
    int channels, bytes, format;
    double rate;
    struct qt_sound *decoder;
    float *decoded;
    size_t decoded_size;
    int started;
};

struct playing {
    uint32_t movie;
    int64_t keys[8];
    int nkeys;
    uint32_t port;
    int16_t box[4];
    uint32_t context;
    int dirty;
    int drew;
    struct qt_covered covered;
    int64_t track_keys[8];
    uint32_t track_ports[8];
    int ntrack_keys;
    struct audio_output out;
    int audio_open, audio_running;
    struct voice *voices;
    int nvoices;
    int channels;
    double rate;
    struct meter meter;
    uint32_t device;
    struct playing *next;
};

static pthread_mutex_t lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;
static struct playing *movies;

static struct playing *find(struct qt_movie *m, int create)
{
    pthread_mutex_lock(&lock);
    struct playing *p = movies;
    while (p && p->movie != m->handle) p = p->next;
    if (!p && create) {
        p = calloc(1, sizeof(*p));
        p->movie = m->handle;
        p->dirty = 1;
        p->next = movies;
        movies = p;
    }
    pthread_mutex_unlock(&lock);
    return p;
}

static void meter_reset(struct meter *mt, int channels, double rate)
{
    if (mt->ring && mt->channels == channels && mt->rate == rate) return;
    free(mt->ring);
    mt->frames = rate > 0 ? (uint32_t)(rate * 1.5) : 0;
    mt->ring = mt->frames && channels > 0 ? calloc((size_t)mt->frames * (size_t)channels, sizeof(float)) : NULL;
    mt->at = mt->filled = 0;
    mt->channels = channels;
    mt->rate = rate;
}

static void meter_free(struct meter *mt)
{
    free(mt->ring);
    memset(mt, 0, sizeof(*mt));
}

static void meter_put(struct meter *mt, const float *frame)
{
    if (!mt->ring) return;
    memcpy(mt->ring + (size_t)mt->at * (size_t)mt->channels, frame, sizeof(float) * (size_t)mt->channels);
    mt->at = (mt->at + 1) % mt->frames;
    if (mt->filled < mt->frames) ++mt->filled;
}

static int meter_levels(const struct meter *mt, float *avg, float *peak, int max)
{
    int n = mt->channels < max ? mt->channels : max;
    uint32_t window = (uint32_t)(mt->rate * 0.05);
    if (window > mt->filled) window = mt->filled;
    for (int ch = 0; ch < n; ++ch) {
        double sum = 0;
        float top = 0;
        for (uint32_t k = 0; k < mt->filled; ++k) {
            uint32_t i = (mt->at + mt->frames - 1 - k) % mt->frames;
            float v = mt->ring[(size_t)i * (size_t)mt->channels + (size_t)ch];
            if (k < window) sum += (double)v * v;
            if (fabsf(v) > top) top = fabsf(v);
        }
        double rms = window ? sqrt(sum / window) : 0;
        if (avg) avg[ch] = rms > 0 ? (float)(20 * log10(rms)) : -INFINITY;
        if (peak) peak[ch] = top > 0 ? 20.0f * log10f(top) : -INFINITY;
    }
    return n;
}

static void stop_audio(struct playing *p)
{
    if (p->audio_running) audio_output_stop(&p->out);
    p->audio_running = 0;
}

static void close_audio(struct playing *p)
{
    stop_audio(p);
    if (p->audio_open) audio_output_close(&p->out);
    p->audio_open = 0;
    for (int k = 0; k < p->nvoices; ++k) {
        qt_sound_close(p->voices[k].decoder);
        free(p->voices[k].decoded);
        meter_free(&p->voices[k].meter);
    }
    meter_free(&p->meter);
    free(p->voices);
    p->voices = NULL;
    p->nvoices = 0;
}

void qt_playback_forget(struct qt_movie *m)
{
    qt_window_port_release(m->handle);
    pthread_mutex_lock(&lock);
    for (struct playing **q = &movies; *q; q = &(*q)->next) {
        if ((*q)->movie == m->handle) {
            struct playing *p = *q;
            *q = p->next;
            pthread_mutex_unlock(&lock);
            close_audio(p);
            free(p);
            return;
        }
    }
    pthread_mutex_unlock(&lock);
}

static struct visual_context *context_of(uint32_t handle)
{
    struct visual_context *v = handle && handle_is(handle) ? handle_host(handle) : NULL;
    return v && v->magic == CONTEXT_MAGIC ? v : NULL;
}

/* Films are drawn from a display link's thread while another one releases the context: each call keeps it until it is done. */
static pthread_mutex_t contexts_lock = PTHREAD_MUTEX_INITIALIZER;

static struct visual_context *hold(uint32_t handle)
{
    pthread_mutex_lock(&contexts_lock);
    struct visual_context *v = context_of(handle);
    if (v) ++v->refs;
    pthread_mutex_unlock(&contexts_lock);
    return v;
}

static void let_go(struct visual_context *v)
{
    if (!v) return;
    pthread_mutex_lock(&contexts_lock);
    int last = --v->refs <= 0;
    if (last) {
        v->magic = 0;
        handle_drop(v->handle);
    }
    pthread_mutex_unlock(&contexts_lock);
    if (!last) return;
    if (v->image) CVPixelBufferRelease(v->image);
    if (v->transfer) {
        VTPixelTransferSessionInvalidate(v->transfer);
        CFRelease(v->transfer);
    }
    if (v->cache) CVOpenGLTextureCacheRelease(v->cache);
    CFRelease(v->attributes);
    free(v);
}

/* the film keeps its context: programs release theirs as soon as they have attached it */
void qt_movie_set_context(struct qt_movie *m, uint32_t context)
{
    uint32_t old = m->visual_context;
    m->visual_context = hold(context) ? context : 0;
    let_go(context_of(old));
}

static void set_image(struct visual_context *v, CVPixelBufferRef image)
{
    pthread_mutex_lock(&contexts_lock);
    CVPixelBufferRef old = v->image;
    v->image = image;
    v->fresh = 1;
    pthread_mutex_unlock(&contexts_lock);
    if (old) CVPixelBufferRelease(old);
}

static void movie_box(struct qt_movie *m, int16_t r[4])
{
    int32_t natural[4], box[4];
    qt_movie_natural_bounds(m, natural);
    qt_matrix_transform_rect(m->matrix, natural, box);
    r[0] = (int16_t)lround(box[1] / 65536.0);
    r[1] = (int16_t)lround(box[0] / 65536.0);
    r[2] = (int16_t)lround(box[3] / 65536.0);
    r[3] = (int16_t)lround(box[2] / 65536.0);
}

static int frame_keys(struct qt_movie *m, int64_t at, int64_t keys[8])
{
    int n = 0;
    for (int k = 0; k < m->ntracks && n < 8; ++k) {
        struct qt_track *t = m->tracks[k];
        if (!qt_track_selected(t, QT_SELECT_DISPLAY)) continue;
        keys[n++] = qt_track_frame_key(t, at);
    }
    return n;
}

static void track_box(struct qt_movie *m, struct qt_track *t, const int16_t movie[4], int16_t out[4])
{
    int32_t natural[4];
    qt_movie_natural_bounds(m, natural);
    double nl = natural[0] / 65536.0, nt = natural[1] / 65536.0;
    double nw = (natural[2] - natural[0]) / 65536.0, nh = (natural[3] - natural[1]) / 65536.0;
    int32_t w, h;
    qt_track_size(t, &w, &h);
    int32_t box[4] = {0, 0, w, h}, r[4];
    qt_matrix_transform_rect(t->matrix, box, r);
    double sx = nw > 0 ? (movie[3] - movie[1]) / nw : 1, sy = nh > 0 ? (movie[2] - movie[0]) / nh : 1;
    out[0] = (int16_t)lround(movie[0] + (r[1] / 65536.0 - nt) * sy);
    out[1] = (int16_t)lround(movie[1] + (r[0] / 65536.0 - nl) * sx);
    out[2] = (int16_t)lround(movie[0] + (r[3] / 65536.0 - nt) * sy);
    out[3] = (int16_t)lround(movie[1] + (r[2] / 65536.0 - nl) * sx);
}

static int render_track_ports(struct playing *p, struct qt_movie *m, int64_t at, const int16_t box[4], int force)
{
    int n = 0, drew = 0;
    for (int k = 0; k < m->ntracks && n < 8; ++k) {
        struct qt_track *t = m->tracks[k];
        if (!t->port && !t->transfer_proc) continue;
        if (!t->enabled || !t->media || !qt_media_visual(t->media->type)) continue;
        int64_t key = qt_track_frame_key(t, at);
        int same = !force && !p->dirty && !m->invalid && n < p->ntrack_keys && p->track_keys[n] == key &&
                   p->track_ports[n] == t->port;
        p->track_keys[n] = key;
        p->track_ports[n] = t->port;
        ++n;
        if (same || key < 0) continue;
        struct qt_pixels dst;
        if (t->port && qt_port_pixels(t->port, &dst)) {
            struct qt_image img;
            if (!qt_track_frame_scaled(t, at, m->scale, &img)) {
                int16_t r[4];
                track_box(m, t, box, r);
                const int16_t whole[4] = {0, 0, (int16_t)img.height, (int16_t)img.width};
                qt_draw_frame(&img, whole, &dst, r, t->media->graphics_mode, t->media->op_color, 0,
                              (m->play_hints & QT_HINT_HIGH_QUALITY) != 0);
                qt_port_drawn(t->port, r);
                qt_port_display(t->port);
                qt_image_free(&img);
            }
        }
        drew = 1;
        if (t->transfer_proc) {
            struct qt_port_state saved;
            qt_port_save(&saved);
            if (t->port) qt_set_current_port(t->port);
            uint32_t args[2] = {t->handle, t->transfer_refcon};
            cpu_call(t->transfer_proc, args, 2);
            qt_port_restore(&saved);
        }
    }
    p->ntrack_keys = n;
    return drew;
}

static CVPixelBufferRef pixel_buffer(const struct qt_image *img, OSType format)
{
    if (format != kCVPixelFormatType_32BGRA && format != kCVPixelFormatType_24RGB) format = kCVPixelFormatType_32ARGB;
    CVPixelBufferRef pb = NULL;
    if (CVPixelBufferCreate(NULL, (size_t)img->width, (size_t)img->height, format, NULL, &pb) || !pb) return NULL;
    CVPixelBufferLockBaseAddress(pb, 0);
    uint8_t *base = CVPixelBufferGetBaseAddress(pb);
    size_t rb = CVPixelBufferGetBytesPerRow(pb);
    for (int y = 0; y < img->height; ++y) {
        const uint8_t *s = img->argb + (size_t)img->row_bytes * (size_t)y;
        uint8_t *d = base + rb * (size_t)y;
        for (int x = 0; x < img->width; ++x) {
            if (format == kCVPixelFormatType_32ARGB) memcpy(d + 4 * x, s + 4 * x, 4);
            else if (format == kCVPixelFormatType_32BGRA) {
                d[4 * x] = s[4 * x + 3];
                d[4 * x + 1] = s[4 * x + 2];
                d[4 * x + 2] = s[4 * x + 1];
                d[4 * x + 3] = s[4 * x];
            } else {
                memcpy(d + 3 * x, s + 4 * x + 1, 3);
            }
        }
    }
    CVPixelBufferUnlockBaseAddress(pb, 0);
    return pb;
}

/* the image in the format and size that the program asked for */
static CVPixelBufferRef context_buffer(struct visual_context *v, const struct qt_image *img)
{
    CVPixelBufferRef pb = pixel_buffer(img, v->format), other = NULL;
    size_t width = v->buffer_width > 0 ? (size_t)v->buffer_width : (size_t)img->width;
    size_t height = v->buffer_height > 0 ? (size_t)v->buffer_height : (size_t)img->height;
    if (!pb || (width == (size_t)img->width && height == (size_t)img->height &&
                (v->gl || CVPixelBufferGetPixelFormatType(pb) == v->format)))
        return pb;
    if (width > (size_t)INT32_MAX / 4 / height) return pb;
    if (!v->transfer) {
        if (VTPixelTransferSessionCreate(NULL, &v->transfer)) return pb;
        VTSessionSetProperty(v->transfer, kVTPixelTransferPropertyKey_DestinationYCbCrMatrix, kCVImageBufferYCbCrMatrix_ITU_R_601_4);
    }
    if (CVPixelBufferCreate(NULL, width, height, v->gl ? CVPixelBufferGetPixelFormatType(pb) : v->format, NULL, &other) || !other) return pb;
    if (VTPixelTransferSessionTransferImage(v->transfer, pb, other)) {
        CVPixelBufferRelease(other);
        return pb;
    }
    CVPixelBufferRelease(pb);
    return other;
}

static void deliver(struct visual_context *v, struct qt_movie *m, int64_t at, const int16_t box[4])
{
    int width = v->buffer_width > 0 ? v->buffer_width : v->width > 0 ? v->width : box[3] - box[1];
    int height = v->buffer_height > 0 ? v->buffer_height : v->height > 0 ? v->height : box[2] - box[0];
    struct qt_image img;
    if (width <= 0 || height <= 0 || qt_movie_frame_ex(m, at, m->scale, width, height, &img, QT_SELECT_DISPLAY)) return;
    CVPixelBufferRef pb = context_buffer(v, &img);
    qt_image_free(&img);
    if (!pb) return;
    set_image(v, pb);
    if (v->callback) {
        uint32_t stamp = gcalloc(1, 64);
        const uint32_t args[] = {v->handle, stamp, v->refcon};
        cpu_call(v->callback, args, 3);
        gfree(stamp);
    }
}

static void draw_covered(const struct qt_pixels *view, const struct qt_pixels *dst, const int16_t box[4], uint32_t clip,
                         const struct qt_covered *covered)
{
    if (covered->count > 8) {
        qt_copy_pixels(view, view->bounds, dst, box, 0, clip);
        return;
    }
    for (int k = 0; k < covered->count; ++k) {
        int16_t sr[4], dr[4];
        for (int i = 0; i < 4; ++i) {
            int limit = view->bounds[i & 1 ? 3 : 2], v = covered->rects[k][i];
            sr[i] = (int16_t)(v < 0 ? 0 : v > limit ? limit : v);
            dr[i] = (int16_t)(sr[i] + box[i & 1]);
        }
        if (sr[2] > sr[0] && sr[3] > sr[1]) qt_copy_pixels(view, sr, dst, dr, 0, clip);
    }
}

static void render(struct playing *p, struct qt_movie *m, int force)
{
    if (!m->active) return;
    int64_t at = qt_timebase_value(m->timebase, m->scale), keys[8];
    int n = frame_keys(m, at, keys);
    int16_t box[4];
    movie_box(m, box);
    uint32_t port = m->gworld;
    if (render_track_ports(p, m, at, box, force)) p->drew = 1;
    int same = !force && !p->dirty && !m->invalid && n == p->nkeys && !memcmp(keys, p->keys, sizeof(int64_t) * (size_t)n) &&
               port == p->port && !memcmp(box, p->box, sizeof(box)) && m->visual_context == p->context;
    m->invalid = 0;
    if (same || !n) return;
    if (port != p->port || memcmp(box, p->box, sizeof(box))) p->covered.count = 0;
    p->drew = 1;
    p->nkeys = n;
    memcpy(p->keys, keys, sizeof(keys));
    p->port = port;
    memcpy(p->box, box, sizeof(box));
    p->context = m->visual_context;
    p->dirty = 0;
    struct visual_context *v = hold(m->visual_context);
    if (v) {
        deliver(v, m, at, box);
        let_go(v);
        return;
    }
    if (!port) return;
    struct qt_pixels dst;
    int width = box[3] - box[1], height = box[2] - box[0];
    struct qt_image img;
    if (width > 0 && height > 0 && qt_window_port_is_cocoa(port)) {
        struct qt_covered covered = {.count = 0};
        if (qt_movie_blends(m)) qt_port_rgb(port, 1, covered.background);
        if (qt_movie_frame_over(m, at, m->scale, width, height, &img, QT_SELECT_DISPLAY, &covered)) return;
        qt_window_port_show(port, m->handle, &img, box);
        qt_image_free(&img);
        return;
    }
    if (width <= 0 || height <= 0 || !qt_port_pixels(port, &dst)) return;
    struct qt_covered covered = {.count = 0};
    qt_port_rgb(port, 1, covered.background);
    if (qt_movie_frame_over(m, at, m->scale, width, height, &img, QT_SELECT_DISPLAY, &covered)) return;
    struct qt_pixels view;
    qt_image_view(&img, &view);
    uint32_t clip = qt_movie_screen_clip(m);
    draw_covered(&view, &dst, box, clip, &p->covered);
    draw_covered(&view, &dst, box, clip, &covered);
    if (clip) qt_dispose_region(clip);
    p->covered = covered;
    qt_port_drawn(port, box);
    qt_port_display(port);
    qt_image_free(&img);
}

static int sound_track(const struct qt_track *t)
{
    return t->enabled && t->media && (t->media->type == SoundMediaType || t->media->type == MusicMediaType) && t->media->ndescs;
}

static void mix_voice(struct playing *p, struct voice *v, struct qt_movie *m, int32_t rate, int64_t movie_now,
                      UInt32 frames, float *out)
{
    struct qt_track *t = v->rate > 0 ? qt_track_of(v->track) : NULL;
    if (!t || !t->media || !t->enabled || t->mute || qt_track_gain(t) <= 0) return;
    struct qt_media *md = t->media;
    double expected = qt_track_media_time(t, movie_now);
    if (expected < 0) return;
    if (!v->started || fabs(expected - v->position) > md->scale / 10.0) v->position = expected;
    v->started = 1;
    double step = rate / 65536.0 * md->scale / p->rate;
    float left = m->balance > 0 ? 1 - m->balance : 1, right = m->balance < 0 ? 1 + m->balance : 1;
    size_t need = (size_t)(frames * fabs(step)) + 2;
    size_t bytes = need * (size_t)v->bytes * (size_t)v->channels;
    uint8_t *raw = v->decoder ? NULL : malloc(bytes);
    int64_t first = (int64_t)floor(step >= 0 ? v->position : v->position - need);
    uint32_t got = (uint32_t)need;
    if (v->decoder) {
        if (v->decoded_size < bytes) {
            free(v->decoded);
            v->decoded = malloc(bytes);
            v->decoded_size = bytes;
        }
        raw = (uint8_t *)v->decoded;
        qt_sound_read(v->decoder, (int64_t)llround(first * v->rate / md->scale), (uint32_t)need, v->decoded);
    } else {
        got = qt_media_read_frames(md, first, (uint32_t)need, (uint32_t)(v->bytes * v->channels), raw);
    }
    float gain = m->gain * qt_track_gain(t), gains[64 * 64], contribution[64];
    int sources = v->channels < 64 ? v->channels : 64;
    qt_mix_gains(sources, p->channels, md->balance / 128.0f, gains);
    for (int k = 0; k < sources * p->channels; ++k) gains[k] *= gain * (k % p->channels == 0 ? left : k % p->channels == 1 ? right : 1);
    if (t->meter) meter_reset(&v->meter, p->channels, p->rate);
    for (UInt32 f = 0; f < frames; ++f) {
        int64_t i = (int64_t)(v->position + f * step - first);
        if (i < 0 || i >= got) continue;
        const uint8_t *frame = raw + (size_t)i * (size_t)v->channels * (size_t)v->bytes;
        memset(contribution, 0, sizeof(float) * (size_t)p->channels);
        for (int s = 0; s < sources; ++s) {
            float x = qt_pcm_value(frame + (size_t)s * (size_t)v->bytes, v->format);
            for (int ch = 0; ch < p->channels; ++ch) contribution[ch] += x * gains[s * p->channels + ch];
        }
        for (int ch = 0; ch < p->channels; ++ch) out[f * (UInt32)p->channels + (UInt32)ch] += contribution[ch];
        if (t->meter) meter_put(&v->meter, contribution);
    }
    if (!v->decoder) free(raw);
    v->position += frames * step;
}

static OSStatus pull(void *refcon, AudioUnitRenderActionFlags *flags, const AudioTimeStamp *stamp, UInt32 bus, UInt32 frames,
                     AudioBufferList *io)
{
    struct playing *p = refcon;
    for (UInt32 k = 0; k < io->mNumberBuffers; ++k) memset(io->mBuffers[k].mData, 0, io->mBuffers[k].mDataByteSize);
    struct qt_movie *m = qt_movie_of(p->movie);
    if (!m) return noErr;
    int32_t rate = qt_timebase_rate(m->timebase);
    if (!rate || m->mute || m->gain <= 0) return noErr;
    int64_t movie_now = qt_timebase_value(m->timebase, m->scale);
    for (int k = 0; k < p->nvoices; ++k) mix_voice(p, &p->voices[k], m, rate, movie_now, frames, io->mBuffers[0].mData);
    if (m->meter || m->meter_bands) {
        meter_reset(&p->meter, p->channels, p->rate);
        const float *mix = io->mBuffers[0].mData;
        for (UInt32 f = 0; f < frames; ++f) meter_put(&p->meter, mix + (size_t)f * (size_t)p->channels);
    }
    return noErr;
}

static int same_voices(const struct playing *p, struct qt_movie *m)
{
    int n = 0;
    for (int k = 0; k < m->ntracks; ++k) {
        if (!sound_track(m->tracks[k])) continue;
        if (n >= p->nvoices || p->voices[n].track != m->tracks[k]->handle) return 0;
        ++n;
    }
    return n == p->nvoices;
}

static void open_voice(struct voice *v, struct qt_track *t)
{
    v->track = t->handle;
    double rate;
    int format = t->media->type == MusicMediaType ? -1 : qt_pcm_format(&t->media->descs[0], &v->channels, &v->bytes, &rate);
    if (format < 0 && (v->decoder = qt_sound_open(t->media, 1))) {
        qt_sound_format(v->decoder, &rate, &v->channels);
        v->bytes = 4;
        format = QT_PCM_F32;
    }
    if (format < 0 || rate <= 0) return;
    v->format = format;
    v->rate = rate;
}

static void start_audio(struct playing *p, struct qt_movie *m)
{
    if (!p->audio_open || !same_voices(p, m)) {
        close_audio(p);
        int count = 0;
        for (int k = 0; k < m->ntracks; ++k) count += sound_track(m->tracks[k]);
        if (!count) return;
        p->voices = calloc((size_t)count, sizeof(*p->voices));
        p->rate = 0;
        p->channels = 2;
        for (int k = 0; k < m->ntracks; ++k) {
            if (!sound_track(m->tracks[k])) continue;
            struct voice *v = &p->voices[p->nvoices++];
            open_voice(v, m->tracks[k]);
            if (v->rate <= 0) continue;
            if (v->rate > p->rate) p->rate = v->rate;
            if (v->channels > p->channels) p->channels = v->channels < 64 ? v->channels : 64;
        }
        if (p->rate <= 0) return;
        AudioStreamBasicDescription asbd = {0};
        asbd.mSampleRate = p->rate;
        asbd.mFormatID = kAudioFormatLinearPCM;
        asbd.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
        asbd.mChannelsPerFrame = (UInt32)p->channels;
        asbd.mBitsPerChannel = 32;
        asbd.mFramesPerPacket = 1;
        asbd.mBytesPerFrame = asbd.mBytesPerPacket = 4 * (UInt32)p->channels;
        if (audio_output_open(&p->out, &asbd, pull, p, "quicktime")) return;
        p->audio_open = 1;
        uint32_t device = qt_audio_context_device(m->audio_context);
        if (device && p->out.unit)
            AudioUnitSetProperty(p->out.unit, kAudioOutputUnitProperty_CurrentDevice, kAudioUnitScope_Global, 0, &device,
                                 sizeof(device));
    }
    if (p->audio_running) return;
    int64_t now = qt_timebase_value(m->timebase, m->scale);
    for (int k = 0; k < p->nvoices; ++k) {
        struct qt_track *t = qt_track_of(p->voices[k].track);
        if (t) p->voices[k].position = qt_track_media_time(t, now);
        p->voices[k].started = 0;
    }
    if (!audio_output_start(&p->out)) p->audio_running = 1;
}

static void drawing_complete(struct playing *p, struct qt_movie *m)
{
    int drew = p->drew;
    p->drew = 0;
    if (!m->drawing_proc || (m->drawing_flags != 1 && !drew)) return;
    uint32_t args[2] = {m->handle, m->drawing_refcon};
    cpu_call(m->drawing_proc, args, 2);
}

static void task(struct playing *p)
{
    struct qt_movie *m = qt_movie_of(p->movie);
    if (!m) return;
    qt_timebase_task();
    render(p, m, 0);
    drawing_complete(p, m);
    int32_t rate = qt_timebase_rate(m->timebase);
    int64_t now = qt_timebase_value(m->timebase, m->scale), end = qt_movie_last(m);
    int done = rate > 0 ? now >= end : rate < 0 ? now <= qt_movie_first(m) : 1;
    if (rate && !done && m->active) start_audio(p, m);
    else stop_audio(p);
}

void qt_playback_task(struct qt_movie *m)
{
    if (m) {
        task(find(m, 1));
        return;
    }
    pthread_mutex_lock(&lock);
    for (struct playing *p = movies; p; p = p->next) task(p);
    pthread_mutex_unlock(&lock);
}

static int playing_now(struct playing *p, struct qt_movie *m)
{
    return p && p->audio_running && qt_timebase_rate(m->timebase) != 0;
}

int qt_meter_levels(struct qt_movie *m, struct qt_track *t, float *avg, float *peak, int max)
{
    pthread_mutex_lock(&lock);
    struct playing *p = movies;
    while (p && p->movie != m->handle) p = p->next;
    int n = 0;
    if (playing_now(p, m)) {
        const struct meter *mt = &p->meter;
        for (int k = 0; t && k < p->nvoices; ++k)
            if (p->voices[k].track == t->handle) mt = &p->voices[k].meter;
        if (!t || mt != &p->meter) n = mt->ring ? meter_levels(mt, avg, peak, max) : 0;
    }
    pthread_mutex_unlock(&lock);
    for (int k = n; k < max; ++k) {
        if (avg) avg[k] = -INFINITY;
        if (peak) peak[k] = -INFINITY;
    }
    return n;
}

int qt_meter_spectrum(struct qt_movie *m, int bands, const float *edges, int mono, float *out, int max_channels)
{
    pthread_mutex_lock(&lock);
    struct playing *p = movies;
    while (p && p->movie != m->handle) p = p->next;
    int channels = 0;
    if (playing_now(p, m) && p->meter.ring && p->meter.filled) {
        const struct meter *mt = &p->meter;
        channels = mono ? 1 : mt->channels < max_channels ? mt->channels : max_channels;
        uint32_t window = (uint32_t)(mt->rate * 0.05);
        if (window > mt->filled) window = mt->filled;
        for (int ch = 0; ch < channels; ++ch) {
            for (int b = 0; b < bands; ++b) {
                double power = 0;
                int bins = 0;
                for (double f = edges[b]; f < edges[b + 1] && bins < 16; f += (edges[b + 1] - edges[b]) / 8, ++bins) {
                    double re = 0, im = 0, w = 2 * M_PI * f / mt->rate;
                    for (uint32_t k = 0; k < window; ++k) {
                        uint32_t i = (mt->at + mt->frames - window + k) % mt->frames;
                        double v = 0;
                        if (mono) {
                            for (int c2 = 0; c2 < mt->channels; ++c2) v += mt->ring[(size_t)i * (size_t)mt->channels + (size_t)c2];
                            v /= mt->channels;
                        } else {
                            v = mt->ring[(size_t)i * (size_t)mt->channels + (size_t)ch];
                        }
                        re += v * cos(w * k);
                        im -= v * sin(w * k);
                    }
                    power += (re * re + im * im) / ((double)window * window);
                }
                power = bins ? power / bins : 0;
                out[ch * bands + b] = power > 0 ? (float)(10 * log10(power)) : -INFINITY;
            }
        }
    }
    pthread_mutex_unlock(&lock);
    return channels;
}

int qt_playback_next_us(int64_t *us)
{
    int any = 0;
    int64_t best = INT64_MAX;
    pthread_mutex_lock(&lock);
    for (struct playing *p = movies; p; p = p->next) {
        struct qt_movie *m = qt_movie_of(p->movie);
        if (!m || !m->active) continue;
        int64_t at = qt_timebase_value(m->timebase, m->scale), keys[8];
        int n = frame_keys(m, at, keys);
        if (m->gworld && n && (p->dirty || m->invalid || n != p->nkeys || memcmp(keys, p->keys, sizeof(int64_t) * (size_t)n))) {
            best = 0;
            any = 1;
            continue;
        }
        int32_t rate = qt_timebase_rate(m->timebase);
        if (!rate) continue;
        for (int k = 0; k < m->ntracks; ++k) {
            if (!m->tracks[k]->enabled || !qt_track_is_effect(m->tracks[k])) continue;
            if (best > 1000000 / 30) best = 1000000 / 30;
            any = 1;
        }
        int64_t next = qt_movie_frame_edge(m, at, rate > 0);
        if (next == at) continue;
        double seconds = (double)(next - at) / m->scale * 65536.0 / rate;
        if (seconds < 0) seconds = 0;
        int64_t wait = (int64_t)(seconds * 1000000.0);
        if (wait < best) best = wait;
        any = 1;
    }
    pthread_mutex_unlock(&lock);
    *us = best;
    return any;
}

void qt_playback_update(struct qt_movie *m)
{
    struct playing *p = find(m, 1);
    p->dirty = 1;
    render(p, m, 1);
}

void qt_playback_changed(struct qt_movie *m)
{
    struct playing *p = find(m, 1);
    p->dirty = 1;
    int32_t rate = qt_timebase_rate(m->timebase);
    if (rate && m->active) start_audio(p, m);
    else stop_audio(p);
}

static int number(CFDictionaryRef d, CFStringRef key, int *out)
{
    CFNumberRef n = d ? CFDictionaryGetValue(d, key) : NULL;
    return n && CFGetTypeID(n) == CFNumberGetTypeID() && CFNumberGetValue(n, kCFNumberIntType, out);
}

#define VISUAL_KEYS(X)                                                                                                 \
    X(kQTVisualContextTypeKey) X(kQTVisualContextType_PixelBuffer) X(kQTVisualContextType_OpenGLTexture)               \
    X(kQTVisualContextTargetDimensionsKey) X(kQTVisualContextTargetDimensions_WidthKey)                                \
    X(kQTVisualContextTargetDimensions_HeightKey) X(kQTVisualContextPixelBufferAttributesKey)                          \
    X(kQTVisualContextWorkingColorSpaceKey) X(kQTVisualContextOutputColorSpaceKey) X(kQTVisualContextExpectedReadAheadKey)

#define VISUAL_KEY(name) static CFStringRef name##_value(void) { return CFSTR(TEXT_##name); }
VISUAL_KEYS(VISUAL_KEY)

static void read_attributes(struct visual_context *v)
{
    int format = kCVPixelFormatType_32ARGB, width = 0, height = 0, buffer_width = 0, buffer_height = 0;
    CFDictionaryRef pixels = CFDictionaryGetValue(v->attributes, kQTVisualContextPixelBufferAttributesKey_value());
    if (pixels && CFGetTypeID(pixels) == CFDictionaryGetTypeID()) {
        number(pixels, kCVPixelBufferPixelFormatTypeKey, &format);
        number(pixels, kCVPixelBufferWidthKey, &buffer_width);
        number(pixels, kCVPixelBufferHeightKey, &buffer_height);
    }
    CFDictionaryRef dims = CFDictionaryGetValue(v->attributes, kQTVisualContextTargetDimensionsKey_value());
    if (dims && CFGetTypeID(dims) == CFDictionaryGetTypeID()) {
        number(dims, kQTVisualContextTargetDimensions_WidthKey_value(), &width);
        number(dims, kQTVisualContextTargetDimensions_HeightKey_value(), &height);
    }
    v->format = (OSType)format;
    v->width = width;
    v->height = height;
    v->buffer_width = buffer_width;
    v->buffer_height = buffer_height;
}

static void apply_attributes(struct visual_context *v, CFDictionaryRef attributes)
{
    if (attributes && CFGetTypeID(attributes) == CFDictionaryGetTypeID()) {
        CFIndex count = CFDictionaryGetCount(attributes);
        const void **keys = malloc(sizeof(void *) * (size_t)(count + 1)), **values = malloc(sizeof(void *) * (size_t)(count + 1));
        CFDictionaryGetKeysAndValues(attributes, keys, values);
        for (CFIndex k = 0; k < count; ++k) CFDictionarySetValue(v->attributes, keys[k], values[k]);
        free(keys);
        free(values);
    }
    read_attributes(v);
}

static int32_t context_count(uint32_t handle, int change)
{
    struct visual_context *v = context_of(handle);
    int32_t count = v ? v->refs + change : 0;
    if (v && change) qt_toolbox(change > 0 ? "_QTVisualContextRetain" : "_QTVisualContextRelease", &handle, 1);
    return count;
}

static const struct handle_class context_class = {0x5200, context_count};

static struct visual_context *new_context(int gl, uint32_t attributes)
{
    struct visual_context *v = calloc(1, sizeof(*v));
    v->magic = CONTEXT_MAGIC;
    v->refs = 1;
    v->gl = gl;
    v->attributes = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(v->attributes, kQTVisualContextTypeKey_value(),
                         gl ? kQTVisualContextType_OpenGLTexture_value() : kQTVisualContextType_PixelBuffer_value());
    apply_attributes(v, (CFDictionaryRef)s32_cf_from_guest(attributes));
    v->handle = handle_for_opaque(v);
    handle_set_class(v->handle, &context_class);
    return v;
}

BRIDGE(b_QTPixelBufferContextCreate)
{
    if (!A(c, 2)) {
        R32(c, (uint32_t)paramErrValue);
        return;
    }
    gw32(A(c, 2), new_context(0, A(c, 1))->handle);
    R32(c, noErr);
}

BRIDGE(b_QTOpenGLTextureContextCreate)
{
    CGLContextObj cgl = s32_cgl_host_context(A(c, 1));
    if (!A(c, 4) || !cgl) {
        if (A(c, 4)) gw32(A(c, 4), 0);
        R32(c, (uint32_t)paramErrValue);
        return;
    }
    struct visual_context *v = new_context(1, A(c, 3));
    v->cgl = cgl;
    s32_cv_cache_create(NULL, NULL, cgl, CGLGetPixelFormat(cgl), NULL, &v->cache);
    gw32(A(c, 4), v->handle);
    R32(c, noErr);
}

BRIDGE(b_QTVisualContextRetain)
{
    hold(A(c, 0));
    R32(c, A(c, 0));
}

BRIDGE(b_QTVisualContextRelease)
{
    struct visual_context *v = hold(A(c, 0));
    if (!v) return;
    pthread_mutex_lock(&contexts_lock);
    --v->refs;
    pthread_mutex_unlock(&contexts_lock);
    let_go(v);
}

BRIDGE(b_QTVisualContextGetTypeID) { R32(c, context_class.type); }

int qt_visual_context_put(uint32_t handle, const struct qt_image *img)
{
    struct visual_context *v = img ? hold(handle) : NULL;
    if (!v) return 0;
    CVPixelBufferRef pb = context_buffer(v, img);
    if (pb) set_image(v, pb);
    let_go(v);
    return pb != NULL;
}

static void task_context(uint32_t handle)
{
    pthread_mutex_lock(&lock);
    for (struct playing *p = movies; p; p = p->next) {
        struct qt_movie *m = qt_movie_of(p->movie);
        if (m && m->visual_context == handle) task(p);
    }
    pthread_mutex_unlock(&lock);
}

BRIDGE(b_QTVisualContextTask)
{
    if (context_of(A(c, 0))) task_context(A(c, 0));
}

BRIDGE(b_QTVisualContextIsNewImageAvailable)
{
    struct visual_context *v = hold(A(c, 0));
    if (v && !v->fresh) task_context(A(c, 0));
    R32(c, v && v->fresh);
    let_go(v);
}

BRIDGE(b_QTVisualContextCopyImageForTime)
{
    uint32_t out = A(c, 3);
    struct visual_context *v = out ? hold(A(c, 0)) : NULL;
    if (out) gw32(out, 0);
    if (!v) {
        R32(c, (uint32_t)paramErrValue);
        return;
    }
    if (!v->image) task_context(A(c, 0));
    pthread_mutex_lock(&contexts_lock);
    CVPixelBufferRef image = v->image ? CVPixelBufferRetain(v->image) : NULL;
    if (image) v->fresh = 0;
    pthread_mutex_unlock(&contexts_lock);
    if (image && v->gl && v->cache) {
        CVOpenGLTextureRef texture = NULL;
        if (!s32_cv_texture_create(NULL, v->cache, image, NULL, &texture) && texture)
            gw32(out, cf_give(texture));
        CVPixelBufferRelease(image);
    } else if (image) {
        gw32(out, cf_give(image));
    }
    let_go(v);
    R32(c, noErr);
}

BRIDGE(b_QTVisualContextSetAttribute)
{
    struct visual_context *v = context_of(A(c, 0));
    CFStringRef key = (CFStringRef)s32_cf_from_guest(A(c, 1));
    CFTypeRef value = s32_cf_from_guest(A(c, 2));
    if (!v || !key) {
        R32(c, (uint32_t)paramErrValue);
        return;
    }
    if (value) {
        const void *keys[] = {key}, *values[] = {value};
        CFDictionaryRef one = CFDictionaryCreate(NULL, keys, values, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        apply_attributes(v, one);
        CFRelease(one);
    } else {
        CFDictionaryRemoveValue(v->attributes, key);
        read_attributes(v);
    }
    R32(c, noErr);
}

BRIDGE(b_QTVisualContextGetAttribute)
{
    struct visual_context *v = context_of(A(c, 0));
    CFStringRef key = (CFStringRef)s32_cf_from_guest(A(c, 1));
    if (!v || !key || !A(c, 2)) {
        R32(c, (uint32_t)paramErrValue);
        return;
    }
    CFTypeRef value = CFDictionaryGetValue(v->attributes, key);
    gw32(A(c, 2), value ? cf_give(CFRetain(value)) : 0);
    R32(c, noErr);
}

BRIDGE(b_QTVisualContextSetImageAvailableCallback)
{
    struct visual_context *v = context_of(A(c, 0));
    if (v) {
        v->callback = A(c, 1);
        v->refcon = A(c, 2);
    }
    R32(c, v ? noErr : (uint32_t)paramErrValue);
}

#define VISUAL_INIT(name)                                                                                              \
    static void init_##name(uint32_t address) { gw32(address, s32_cf_to_guest(name##_value())); }
VISUAL_KEYS(VISUAL_INIT)
#define VISUAL_ENTRY(name) BDATA("_" #name, 4, init_##name),

static const struct bridge_def defs[] = {
    VISUAL_KEYS(VISUAL_ENTRY)
    BFN("_QTPixelBufferContextCreate", b_QTPixelBufferContextCreate),
    BFN("_QTOpenGLTextureContextCreate", b_QTOpenGLTextureContextCreate),
    BFN("_QTVisualContextRetain", b_QTVisualContextRetain),
    BFN("_QTVisualContextRelease", b_QTVisualContextRelease),
    BFN("_QTVisualContextGetTypeID", b_QTVisualContextGetTypeID),
    BFN("_QTVisualContextTask", b_QTVisualContextTask),
    BFN("_QTVisualContextIsNewImageAvailable", b_QTVisualContextIsNewImageAvailable),
    BFN("_QTVisualContextCopyImageForTime", b_QTVisualContextCopyImageForTime),
    BFN("_QTVisualContextSetAttribute", b_QTVisualContextSetAttribute),
    BFN("_QTVisualContextGetAttribute", b_QTVisualContextGetAttribute),
    BFN("_QTVisualContextSetImageAvailableCallback", b_QTVisualContextSetImageAvailableCallback),
};

void qt_playback_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
