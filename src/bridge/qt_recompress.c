#include <AudioToolbox/AudioToolbox.h>
#include <math.h>
#include <stdlib.h>

#include "audio_fill.h"
#include "qt_movie.h"

enum {
    SoundMediaType = QT_FOURCC('s', 'o', 'u', 'n'),
    VideoMediaType = QT_FOURCC('v', 'i', 'd', 'e'),
    kAliasRef = QT_FOURCC('a', 'l', 'i', 's'),
    mediaSampleNotSync = 1,
    noExportProcAvailable = -2116,
    ATOM_HEADER = 20,
};

struct atom_view {
    const uint8_t *p;
    uint32_t size;
    uint16_t children;
};

static int root_of(uint32_t container, struct atom_view *root)
{
    const uint8_t *b = qt_handle_data(container);
    uint32_t n = container ? s32_handle_size(container) : 0;
    if (!b || n < 12 + ATOM_HEADER) return 0;
    uint32_t s = qt_be32(b + 12);
    if (s < ATOM_HEADER || 12 + (uint64_t)s > n) return 0;
    root->p = b + 12;
    root->size = s;
    root->children = qt_be16(b + 12 + 14);
    return 1;
}

static int child_of(const struct atom_view *parent, uint32_t type, struct atom_view *out)
{
    uint32_t at = ATOM_HEADER;
    for (uint16_t k = 0; k < parent->children && at + ATOM_HEADER <= parent->size; ++k) {
        uint32_t s = qt_be32(parent->p + at);
        if (s < ATOM_HEADER || at + s > parent->size) return 0;
        if (qt_be32(parent->p + at + 4) == type) {
            out->p = parent->p + at;
            out->size = s;
            out->children = qt_be16(parent->p + at + 14);
            return 1;
        }
        at += s;
    }
    return 0;
}

static const uint8_t *leaf(const struct atom_view *parent, uint32_t type, uint32_t need, uint32_t *size)
{
    struct atom_view a;
    if (!child_of(parent, type, &a) || a.children || a.size - ATOM_HEADER < need) return NULL;
    if (size) *size = a.size - ATOM_HEADER;
    return a.p + ATOM_HEADER;
}

static int read_switch(const struct atom_view *root, uint32_t type, int *out)
{
    uint32_t n;
    const uint8_t *p = leaf(root, type, 1, &n);
    if (!p) return 0;
    *out = n >= 4 ? qt_be32(p) != 0 : p[0] != 0;
    return 1;
}

static uint32_t audio_format(uint32_t id, uint32_t flags)
{
    if (id == kAudioFormatMPEG4AAC) return QT_FOURCC('m', 'p', '4', 'a');
    if (id == kAudioFormatLinearPCM)
        return flags & kAudioFormatFlagIsFloat     ? QT_FOURCC('f', 'l', '3', '2')
               : flags & kAudioFormatFlagIsBigEndian ? QT_FOURCC('t', 'w', 'o', 's')
                                                     : QT_FOURCC('s', 'o', 'w', 't');
    return id;
}

void qt_compression_read(uint32_t container, struct qt_compression *c)
{
    struct atom_view root, v, s, a;
    if (!root_of(container, &root)) return;
    const uint8_t *p;
    if (child_of(&root, VideoMediaType, &v) && v.children) {
        c->has_video = 1;
        if ((p = leaf(&v, QT_FOURCC('s', 'p', 't', 'l'), 14, NULL))) {
            c->codec = qt_be32(p);
            c->depth = (int16_t)qt_be16(p + 8);
            c->quality = qt_be32(p + 10);
        }
        if ((p = leaf(&v, QT_FOURCC('t', 'p', 'r', 'l'), 12, NULL))) {
            c->frame_rate = (int32_t)qt_be32(p + 4);
            c->key_rate = (int32_t)qt_be32(p + 8);
        }
        if ((p = leaf(&v, QT_FOURCC('d', 'r', 'a', 't'), 4, NULL))) c->data_rate = qt_be32(p);
        const uint8_t *w = leaf(&v, QT_FOURCC('w', 'd', 't', 'h'), 4, NULL), *h = leaf(&v, QT_FOURCC('h', 'e', 'g', 't'), 4, NULL);
        if (w && h) {
            c->width = (int)lround((int32_t)qt_be32(w) / 65536.0);
            c->height = (int)lround((int32_t)qt_be32(h) / 65536.0);
        } else if (child_of(&root, QT_FOURCC('i', 's', 'i', 'z'), &a)) {
            w = leaf(&a, QT_FOURCC('i', 'w', 'd', 't'), 4, NULL);
            h = leaf(&a, QT_FOURCC('i', 'h', 'g', 't'), 4, NULL);
            if (w && h) {
                c->width = (int32_t)qt_be32(w);
                c->height = (int32_t)qt_be32(h);
            }
        }
    }
    if (c->width >= 0x7fff || c->height >= 0x7fff) c->width = c->height = 0;
    if (child_of(&root, SoundMediaType, &s) && s.children) {
        c->has_sound = 1;
        if ((p = leaf(&s, QT_FOURCC('s', 's', 'c', 't'), 4, NULL))) c->sound_format = qt_be32(p);
        if ((p = leaf(&s, QT_FOURCC('s', 's', 'r', 't'), 4, NULL))) c->rate = qt_be32(p) / 65536.0;
        if ((p = leaf(&s, QT_FOURCC('s', 's', 'c', 'c'), 2, NULL))) c->channels = (int16_t)qt_be16(p);
        if ((p = leaf(&s, QT_FOURCC('s', 's', 's', 's'), 2, NULL))) c->bits = (int16_t)qt_be16(p);
        struct atom_view audi;
        if (child_of(&s, QT_FOURCC('a', 'u', 'd', 'i'), &audi) && (p = leaf(&audi, QT_FOURCC('o', 's', 'b', 'd'), 40, NULL))) {
            uint64_t bits = qt_be64(p);
            double rate;
            memcpy(&rate, &bits, 8);
            uint32_t id = qt_be32(p + 8), flags = qt_be32(p + 12), channels = qt_be32(p + 28), depth = qt_be32(p + 32);
            if (id) c->sound_format = audio_format(id, flags);
            if (rate > 0) c->rate = rate;
            if (channels) c->channels = (int)channels;
            if (depth) c->bits = (int)depth;
        }
    }
    if ((p = leaf(&root, QT_FOURCC('a', 's', 'r', 't'), 4, NULL)) && qt_be32(p)) c->rate = qt_be32(p) / 65536.0;
    if ((p = leaf(&root, QT_FOURCC('c', 'h', 'a', 'n'), 4, NULL)) && qt_be32(p)) c->channels = (int)qt_be32(p);
    read_switch(&root, QT_FOURCC('e', 'n', 'v', 'i'), &c->video);
    read_switch(&root, QT_FOURCC('e', 'n', 's', 'o'), &c->sound);
    struct atom_view save;
    if (child_of(&root, QT_FOURCC('s', 'a', 'v', 'e'), &save) && (p = leaf(&save, QT_FOURCC('f', 'a', 's', 't'), 1, NULL)))
        c->fast = p[0] != 0;
}

static uint32_t tb(const char *name, const uint32_t *args, unsigned count) { return qt_toolbox(name, args, count); }

static void add_sample(uint32_t media, uint32_t h, uint32_t offset, uint32_t size, int64_t duration, uint32_t desc,
                       uint32_t count, uint32_t flags)
{
    const uint32_t args[] = {media, h, offset, size, (uint32_t)(duration > 0 ? duration : 1), desc, count, flags, 0};
    tb("_AddMediaSample", args, 9);
}

static int has_visual(struct qt_movie *m)
{
    for (int k = 0; k < m->ntracks; ++k)
        if (m->tracks[k]->enabled && m->tracks[k]->media && qt_media_visual(m->tracks[k]->media->type)) return 1;
    return 0;
}

double qt_export_frame_rate(struct qt_movie *m, int32_t wanted)
{
    int32_t finest = 0;
    for (int k = 0; k < m->ntracks; ++k) {
        struct qt_media *media = m->tracks[k]->enabled ? m->tracks[k]->media : NULL;
        if (media && qt_media_visual(media->type) && media->scale > finest) finest = media->scale;
    }
    double fps = wanted > 0 ? wanted / 65536.0 : 0;
    return finest >= fps ? fps : 0;
}

static int32_t add_video(struct qt_movie *m, struct qt_movie *out, int64_t start, int64_t duration,
                         const struct qt_compression *c)
{
    int32_t natural[4];
    qt_movie_natural_bounds(m, natural);
    int width = c->width > 0 ? c->width : (int)lround((natural[2] - natural[0]) / 65536.0);
    int height = c->height > 0 ? c->height : (int)lround((natural[3] - natural[1]) / 65536.0);
    uint32_t codec = c->codec && qt_codec_can_encode(c->codec) ? c->codec : QT_FOURCC('a', 'v', 'c', '1');
    if (codec == QT_FOURCC('a', 'v', 'c', '1')) {
        width += width & 1;
        height += height & 1;
    }
    if (width <= 0 || height <= 0) return noErr;
    double fps = qt_export_frame_rate(m, c->frame_rate);
    int32_t scale = m->scale;
    if (fps > 0) {
        double ntsc = fps * 1.001;
        scale = 600;
        if (fabs(600 / fps - lround(600 / fps)) > 1e-3 && fabs(ntsc - lround(ntsc)) < 1e-3) scale = (int32_t)lround(ntsc) * 1000;
    }
    const uint32_t track_args[] = {out->handle, (uint32_t)width << 16, (uint32_t)height << 16, 0};
    uint32_t track = tb("_NewMovieTrack", track_args, 4);
    const uint32_t media_args[] = {track, VideoMediaType, (uint32_t)scale, 0, 0};
    uint32_t media = track ? tb("_NewTrackMedia", media_args, 5) : 0;
    if (!media) return qt_last_error() ? qt_last_error() : memFullErr;
    tb("_BeginMediaEdits", &media, 1);
    uint32_t quality = c->quality ? c->quality : 0x200;
    void *session = qt_encode_session(codec, width, height, quality, c->key_rate, c->data_rate, fps, c->dv);
    uint32_t desc = s32_handle_new(0, 0);
    int64_t end = start + duration, t = start, placed = 0;
    int32_t err = noErr;
    for (int64_t k = 0; t < end && !err; ++k) {
        int64_t next = fps > 0 ? start + (int64_t)llround((double)(k + 1) * m->scale / fps) : qt_movie_step(m, t, 1);
        if (fps > 0 && (double)(end - next) < m->scale / fps / 2) next = end;
        if (next <= t || next > end) next = end;
        struct qt_image img;
        if (qt_movie_frame(m, t, width, height, &img)) {
            if (!qt_image_alloc(&img, width, height)) {
                err = memFullErr;
                break;
            }
            for (size_t p = 0; p < (size_t)img.row_bytes * (size_t)height; p += 4) img.argb[p] = 255;
        }
        uint8_t *data = NULL;
        uint32_t size = 0;
        int sync = 1;
        err = qt_encode_image(codec, &img, c->depth ? c->depth : 24, quality, c->key_rate, &session, k == 0, &data, &size,
                              desc, &sync, c->dv);
        qt_image_free(&img);
        if (!err) {
            int64_t until = fps > 0 && next < end ? (int64_t)llround((double)(k + 1) * scale / fps)
                                                  : qt_rescale(next - start, m->scale, scale);
            if (s32_handle_size(desc) >= 48) gw32(gr32(desc) + 44, 0);
            uint32_t h = qt_handle_from(data, size);
            add_sample(media, h, 0, size, until - placed, desc, 1, sync ? 0 : mediaSampleNotSync);
            s32_handle_dispose(h);
            placed = until > placed ? until : placed + 1;
        }
        free(data);
        t = next;
    }
    qt_encode_end(session);
    s32_handle_dispose(desc);
    tb("_EndMediaEdits", &media, 1);
    struct qt_media *md = qt_media_of(media);
    if (!err && md && md->duration > 0) {
        const uint32_t insert[] = {track, 0, 0, (uint32_t)md->duration, 0x10000};
        tb("_InsertMediaIntoTrack", insert, 5);
    }
    return err;
}

struct pcm_feed {
    const int16_t *data;
    uint32_t frames, at;
    int channels;
};

static OSStatus feed_pcm(AudioConverterRef converter, UInt32 *count, AudioBufferList *list,
                         AudioStreamPacketDescription **descriptions, void *refcon)
{
    struct pcm_feed *f = refcon;
    uint32_t left = f->frames - f->at;
    if (*count > left) *count = left;
    list->mBuffers[0].mNumberChannels = (UInt32)f->channels;
    list->mBuffers[0].mData = (void *)(f->data + (size_t)f->at * (size_t)f->channels);
    list->mBuffers[0].mDataByteSize = *count * 2 * (UInt32)f->channels;
    f->at += *count;
    if (descriptions) *descriptions = NULL;
    return noErr;
}

int16_t *qt_remix(const int16_t *in, uint32_t frames, int from, int to)
{
    int16_t *out = malloc(((size_t)frames + 1) * (size_t)to * 2);
    float *gains = malloc(sizeof(float) * (size_t)from * (size_t)to);
    qt_mix_gains(from, to, 0, gains);
    for (uint32_t k = 0; k < frames; ++k) {
        const int16_t *s = in + (size_t)k * (size_t)from;
        for (int ch = 0; ch < to; ++ch) {
            float v = 0;
            for (int i = 0; i < from; ++i) v += s[i] * gains[i * to + ch];
            out[(size_t)k * (size_t)to + (size_t)ch] = (int16_t)lrintf(fmaxf(fminf(v, 32767), -32768));
        }
    }
    free(gains);
    return out;
}

static void put_atom(uint8_t **p, uint32_t type, const void *body, uint32_t size)
{
    qt_put32(*p, size + 8);
    qt_put32(*p + 4, type);
    if (size) memcpy(*p + 8, body, size);
    *p += size + 8;
}

static uint32_t sound_desc(uint32_t format, int channels, double rate, const AudioStreamBasicDescription *asbd,
                           const uint8_t *cookie, uint32_t cookie_size)
{
    int aac = format == QT_FOURCC('m', 'p', '4', 'a');
    uint32_t ext = 0;
    if (cookie_size) ext = 8 + 12 + (aac ? 12 : 0) + (8 + 4 + cookie_size) + 8;
    int compressed = qt_sound_compressed(format);
    uint32_t base = compressed ? 52 : 36;
    uint32_t h = s32_handle_new(base + ext, 1), d = gr32(h);
    gw32(d, base + ext);
    gw32(d + 4, format);
    gw16(d + 14, 1);
    gw16(d + 16, (uint16_t)(compressed ? 1 : 0));
    gw16(d + 24, (uint16_t)channels);
    gw16(d + 26, 16);
    gw16(d + 28, (uint16_t)(compressed ? (asbd->mBytesPerPacket ? -1 : -2) : 0));
    gw32(d + 32, (uint32_t)lround(rate * 65536.0));
    if (compressed) {
        gw32(d + 36, asbd->mFramesPerPacket);
        gw32(d + 40, asbd->mBytesPerPacket / (asbd->mChannelsPerFrame ? asbd->mChannelsPerFrame : 1));
        gw32(d + 44, asbd->mBytesPerPacket);
        gw32(d + 48, 2);
    }
    if (ext) {
        uint8_t *p = g2h(d + base), frma[4], zero[4] = {0};
        qt_put32(frma, format);
        qt_put32(p, ext);
        qt_put32(p + 4, QT_FOURCC('w', 'a', 'v', 'e'));
        p += 8;
        put_atom(&p, QT_FOURCC('f', 'r', 'm', 'a'), frma, 4);
        if (aac) put_atom(&p, format, zero, 4);
        uint8_t *body = malloc(cookie_size + 4);
        memset(body, 0, 4);
        memcpy(body + 4, cookie, cookie_size);
        put_atom(&p, aac ? QT_FOURCC('e', 's', 'd', 's') : format, body, cookie_size + 4);
        free(body);
        put_atom(&p, 0, NULL, 0);
    }
    return h;
}

static int32_t add_pcm(uint32_t media, uint32_t track, const int16_t *pcm, uint32_t frames, int channels, double rate,
                       uint32_t format)
{
    int little = format == QT_FOURCC('s', 'o', 'w', 't');
    uint32_t type = little ? format : QT_FOURCC('t', 'w', 'o', 's');
    uint32_t bytes = frames * (uint32_t)channels * 2;
    uint32_t h = s32_handle_new(bytes ? bytes : 1, 0);
    uint8_t *p = g2h(gr32(h));
    for (uint32_t k = 0; k < frames * (uint32_t)channels; ++k) {
        uint16_t v = (uint16_t)pcm[k];
        p[2 * k] = little ? (uint8_t)v : (uint8_t)(v >> 8);
        p[2 * k + 1] = little ? (uint8_t)(v >> 8) : (uint8_t)v;
    }
    AudioStreamBasicDescription none = {0};
    uint32_t desc = sound_desc(type, channels, rate, &none, NULL, 0);
    tb("_BeginMediaEdits", &media, 1);
    if (frames) add_sample(media, h, 0, bytes, 1, desc, frames, 0);
    tb("_EndMediaEdits", &media, 1);
    s32_handle_dispose(desc);
    s32_handle_dispose(h);
    if (frames) {
        const uint32_t insert[] = {track, 0, 0, frames, 0x10000};
        tb("_InsertMediaIntoTrack", insert, 5);
    }
    return noErr;
}

static AudioConverterRef encoder_for(uint32_t *format, double rate, int channels, double source_rate,
                                     AudioStreamBasicDescription *out)
{
    AudioStreamBasicDescription in = {0};
    in.mSampleRate = source_rate;
    in.mFormatID = kAudioFormatLinearPCM;
    in.mFormatFlags = kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked;
    in.mChannelsPerFrame = (UInt32)channels;
    in.mBitsPerChannel = 16;
    in.mFramesPerPacket = 1;
    in.mBytesPerFrame = in.mBytesPerPacket = 2 * (UInt32)channels;
    for (int attempt = 0; attempt < 2; ++attempt) {
        memset(out, 0, sizeof(*out));
        out->mSampleRate = rate;
        out->mFormatID = *format == QT_FOURCC('m', 'p', '4', 'a') ? kAudioFormatMPEG4AAC : *format;
        out->mChannelsPerFrame = (UInt32)channels;
        UInt32 size = sizeof(*out);
        AudioConverterRef converter = NULL;
        if (!AudioFormatGetProperty(kAudioFormatProperty_FormatInfo, 0, NULL, &size, out) &&
            !AudioConverterNew(&in, out, &converter) && converter)
            return converter;
        *format = QT_FOURCC('m', 'p', '4', 'a');
        if (rate < 8000 || rate > 48000) rate = 44100;
    }
    return NULL;
}

static int32_t add_sound(struct qt_movie *m, struct qt_track *only, struct qt_movie *out, int64_t start, int64_t duration,
                         const struct qt_compression *c)
{
    int16_t *source = NULL;
    uint32_t frames = 0;
    int from = 0;
    double source_rate = 0;
    if (!qt_movie_audio(m, only, start, duration, &source, &frames, &from, &source_rate)) return noErr;
    int channels = c->channels > 0 ? c->channels : from;
    if (channels > 8) channels = 8;
    int16_t *pcm = channels == from ? source : qt_remix(source, frames, from, channels);
    if (pcm != source) free(source);
    double rate = c->rate > 0 ? c->rate : source_rate;
    uint32_t format = c->sound_format;
    const uint32_t track_args[] = {out->handle, 0, 0, 0x100};
    uint32_t track = tb("_NewMovieTrack", track_args, 4);
    if (!track) {
        free(pcm);
        return qt_last_error() ? qt_last_error() : memFullErr;
    }
    AudioStreamBasicDescription in = {0}, encoded = {0};
    in.mSampleRate = source_rate;
    in.mFormatID = kAudioFormatLinearPCM;
    in.mFormatFlags = kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked;
    in.mChannelsPerFrame = (UInt32)channels;
    in.mBitsPerChannel = 16;
    in.mFramesPerPacket = 1;
    in.mBytesPerFrame = in.mBytesPerPacket = 2 * (UInt32)channels;
    AudioConverterRef converter = NULL;
    int compressed = qt_sound_compressed(format);
    if (compressed) {
        converter = encoder_for(&format, rate, channels, source_rate, &encoded);
        if (converter) rate = encoded.mSampleRate;
    } else if (fabs(rate - source_rate) > 0.5) {
        encoded = in;
        encoded.mSampleRate = rate;
        if (AudioConverterNew(&in, &encoded, &converter)) converter = NULL;
        if (!converter) rate = source_rate;
    }
    uint32_t out_frames = (uint32_t)llround((double)frames * rate / source_rate);
    const uint32_t media_args[] = {track, SoundMediaType, (uint32_t)lround(rate), 0, 0};
    uint32_t media = tb("_NewTrackMedia", media_args, 5);
    if (!media) {
        if (converter) AudioConverterDispose(converter);
        free(pcm);
        return qt_last_error() ? qt_last_error() : memFullErr;
    }
    if (!compressed || !converter) {
        int16_t *resampled = pcm;
        if (converter) {
            resampled = calloc((size_t)out_frames * (size_t)channels + 1, 2);
            struct pcm_feed f = {pcm, frames, 0, channels};
            struct audio_ahead ahead = {0};
            uint32_t done = 0;
            while (done < out_frames) {
                UInt32 n = out_frames - done;
                AudioBufferList list;
                list.mNumberBuffers = 1;
                list.mBuffers[0].mNumberChannels = (UInt32)channels;
                list.mBuffers[0].mDataByteSize = n * 2 * (UInt32)channels;
                list.mBuffers[0].mData = resampled + (size_t)done * (size_t)channels;
                if (audio_fill(converter, &ahead, feed_pcm, &f, &n, &list, NULL) || !n) break;
                done += n;
            }
            audio_ahead_drop(&ahead);
            AudioConverterDispose(converter);
        } else {
            out_frames = frames;
        }
        int32_t err = add_pcm(media, track, resampled, out_frames, channels, rate, format);
        if (resampled != pcm) free(resampled);
        free(pcm);
        return err;
    }
    UInt32 max_packet = 0, size = sizeof(max_packet);
    AudioConverterGetProperty(converter, kAudioConverterPropertyMaximumOutputPacketSize, &size, &max_packet);
    if (!max_packet) max_packet = encoded.mBytesPerPacket ? encoded.mBytesPerPacket : 8192;
    AudioConverterPrimeInfo prime = {0, 0};
    size = sizeof(prime);
    AudioConverterGetProperty(converter, kAudioConverterPrimeInfo, &size, &prime);
    UInt32 cookie_size = 0;
    uint8_t *cookie = NULL;
    if (!AudioConverterGetPropertyInfo(converter, kAudioConverterCompressionMagicCookie, &cookie_size, NULL) && cookie_size) {
        cookie = malloc(cookie_size);
        if (AudioConverterGetProperty(converter, kAudioConverterCompressionMagicCookie, &cookie_size, cookie)) cookie_size = 0;
    }
    size = sizeof(encoded);
    AudioConverterGetProperty(converter, kAudioConverterCurrentOutputStreamDescription, &size, &encoded);
    struct pcm_feed f = {pcm, frames, 0, channels};
    enum { BATCH = 64 };
    uint8_t *chunk = malloc((size_t)max_packet * BATCH);
    AudioStreamPacketDescription descriptions[BATCH];
    uint8_t *data = NULL;
    uint32_t total = 0, capacity = 0, packets = 0, *sizes = NULL;
    for (;;) {
        UInt32 n = BATCH;
        AudioBufferList list;
        list.mNumberBuffers = 1;
        list.mBuffers[0].mNumberChannels = (UInt32)channels;
        list.mBuffers[0].mDataByteSize = max_packet * BATCH;
        list.mBuffers[0].mData = chunk;
        OSStatus status = AudioConverterFillComplexBuffer(converter, feed_pcm, &f, &n, &list,
                                                          encoded.mBytesPerPacket ? NULL : descriptions);
        if (!n) break;
        uint32_t bytes = list.mBuffers[0].mDataByteSize;
        if (total + bytes > capacity) {
            capacity = (total + bytes) * 2;
            data = realloc(data, capacity);
        }
        memcpy(data + total, chunk, bytes);
        sizes = realloc(sizes, sizeof(*sizes) * (size_t)(packets + n));
        for (UInt32 k = 0; k < n; ++k)
            sizes[packets + k] = encoded.mBytesPerPacket ? encoded.mBytesPerPacket : descriptions[k].mDataByteSize;
        packets += n;
        total += bytes;
        if (status) break;
    }
    free(chunk);
    AudioConverterDispose(converter);
    free(pcm);
    uint32_t desc = sound_desc(format, channels, rate, &encoded, cookie, cookie_size);
    free(cookie);
    uint32_t h = s32_handle_new(total ? total : 1, 0);
    if (total) memcpy(g2h(gr32(h)), data, total);
    free(data);
    uint32_t fpp = encoded.mFramesPerPacket ? encoded.mFramesPerPacket : 1;
    tb("_BeginMediaEdits", &media, 1);
    if (encoded.mBytesPerPacket) {
        if (packets) add_sample(media, h, 0, total, fpp, desc, packets, 0);
    } else {
        uint32_t offset = 0;
        for (uint32_t k = 0; k < packets; ++k) {
            add_sample(media, h, offset, sizes[k], fpp, desc, 1, 0);
            offset += sizes[k];
        }
    }
    tb("_EndMediaEdits", &media, 1);
    free(sizes);
    s32_handle_dispose(h);
    s32_handle_dispose(desc);
    struct qt_media *md = qt_media_of(media);
    int64_t lead = prime.leadingFrames, length = out_frames;
    if (md && lead + length > md->duration) length = md->duration - lead;
    if (md && length > 0) {
        const uint32_t insert[] = {track, 0, (uint32_t)lead, (uint32_t)length, 0x10000};
        tb("_InsertMediaIntoTrack", insert, 5);
    }
    return noErr;
}

int32_t qt_recompress(struct qt_movie *m, struct qt_track *only, int64_t start, int64_t duration, const char *path,
                      const struct qt_compression *c)
{
    struct qt_movie *out = qt_movie_new(1);
    const uint32_t scale[] = {out->handle, (uint32_t)m->scale};
    tb("_SetMovieTimeScale", scale, 2);
    int only_sound = only && only->media && only->media->type == SoundMediaType;
    int only_visual = only && only->media && qt_media_visual(only->media->type);
    int32_t err = noErr;
    if (c->video && !only_sound && has_visual(m)) err = add_video(m, out, start, duration, c);
    if (!err && c->sound && !only_visual) err = add_sound(m, only, out, start, duration, c);
    if (!err && !out->ntracks) err = noExportProcAvailable;
    if (!err) {
        uint32_t ref = qt_dataref_for_path(path);
        const uint32_t flat[] = {out->handle, 1u | (c->fast ? 1u << 6 : 0), ref, kAliasRef, QT_FOURCC('T', 'V', 'O', 'D'),
                                 (uint32_t)-1, 1u << 31};
        uint32_t result = tb("_FlattenMovieDataToDataRef", flat, 7);
        err = qt_last_error();
        if (result) tb("_DisposeMovie", &result, 1);
        s32_handle_dispose(ref);
    }
    qt_movie_dispose(out);
    return err;
}
