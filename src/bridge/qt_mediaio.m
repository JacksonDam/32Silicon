#import <AVFoundation/AVFoundation.h>
#import <AudioToolbox/AudioToolbox.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>

#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <unistd.h>

#include "audio_fill.h"
#include "carbon_files.h"
#include "qt_movie.h"
#include "qt_dv.h"
#include "qt_rest.h"

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

#ifndef __MACERRORS__
enum { noExportProcAvailableErr = -2116 };
#endif

enum {
    MovieImportType = QT_FOURCC('e', 'a', 't', ' '),
    MovieExportType = QT_FOURCC('s', 'p', 'i', 't'),
    SoundMediaType = QT_FOURCC('s', 'o', 'u', 'n'),
    VideoMediaType = QT_FOURCC('v', 'i', 'd', 'e'),
    kAliasRef = QT_FOURCC('a', 'l', 'i', 's'),
    kImageSequence = QT_FOURCC('g', 'r', 'e', 'x'),
    kEnableVideo = QT_FOURCC('e', 'n', 'v', 'i'),
    kEnableSound = QT_FOURCC('e', 'n', 's', 'o'),
    kImageType = QT_FOURCC('g', 'r', 'e', 'x'),
    kDVExportNTSC = QT_FOURCC('d', 'v', 'c', 'v'),
    kDVExportLockedAudio = QT_FOURCC('l', 'o', 'c', 'k'),
    kDVExportDVFormat = QT_FOURCC('d', 'v', 'c', 'f'),
    kQTPropertyClass_MovieExporter = QT_FOURCC('s', 'p', 'i', 't'),
    kHighResolutionAudio = QT_FOURCC('h', 'r', 'a', 'u'),
    movieProgressOpen = 0,
    movieProgressUpdatePercent = 1,
    movieProgressClose = 2,
    progressOpExportMovie = 12,
    mediaSampleNotSync = 1 << 0,
    movieImportResultUsedMultipleTracks = 8,
    movieImportCreateTrack = 1,
    movieImportInParallel = 2,
    movieImportMustUseTrack = 4,
    movieImportResultComplete = 64,
    kNoImporter = -2003,
    canMovieImportFiles = 1 << 1,
    canMovieExportFiles = 1 << 4,
    canMovieExportFromProcedures = 1 << 7,
    canMovieExportValidateMovie = 1 << 16,
    canMovieImportDataReferences = 1 << 18,
    kQTMovieImportLoadStateComplete = 100000,
    codecNormalQuality = 0x200,
    codecHighQuality = 0x300,
};

static uint32_t tb(const char *name, const uint32_t *args, unsigned count) { return qt_toolbox(name, args, count); }

static uint32_t new_track(uint32_t movie, double width, double height, int sound)
{
    const uint32_t args[] = {movie, (uint32_t)lround(width * 65536), (uint32_t)lround(height * 65536),
                             sound ? 0x100u : 0};
    return tb("_NewMovieTrack", args, 4);
}

struct memory_source {
    const char *path;
    uint32_t type, size;
    const uint8_t *ref;
};

static _Thread_local const struct memory_source *memory_source;

static uint32_t new_media(uint32_t track, uint32_t type, int32_t scale, const char *path)
{
    const struct memory_source *memory = path && memory_source && !strcmp(path, memory_source->path) ? memory_source : NULL;
    uint32_t ref = memory ? qt_handle_from(memory->ref, memory->size) : path ? qt_dataref_for_path(path) : 0;
    const uint32_t args[] = {track, type, (uint32_t)scale, ref, memory ? memory->type : ref ? kAliasRef : 0};
    uint32_t media = tb("_NewTrackMedia", args, 5);
    if (ref) s32_handle_dispose(ref);
    struct qt_media *md = qt_media_of(media);
    qt_media_protect(md);
    if (md && !path) {
        uint32_t h = s32_handle_new(0, 0);
        uint8_t bytes[4];
        memcpy(bytes, &h, 4);
        int index = qt_media_add_dref(md, HandleDataHandlerSubType, bytes, 4);
        md->drefs[index - 1].owned = 1;
        md->default_dref = index;
    }
    return media;
}

static int64_t place_media(uint32_t track, uint32_t media, int64_t at, int64_t media_start, int64_t media_duration)
{
    struct qt_media *md = qt_media_of(media);
    if (!md || !md->track) return 0;
    int64_t end = qt_media_display_end(md);
    if (media_duration < 0 || media_start + media_duration > end) media_duration = end - media_start;
    if (media_duration <= 0) return 0;
    const uint32_t args[] = {track, (uint32_t)at, (uint32_t)media_start, (uint32_t)media_duration, 0x10000};
    tb("_InsertMediaIntoTrack", args, 5);
    return qt_rescale(media_duration, md->scale, md->track->movie->scale);
}

static uint32_t sound_description(uint32_t format, int channels, int bits, double rate)
{
    uint32_t h = s32_handle_new(36, 1), d = gr32(h);
    gw32(d, 36);
    gw32(d + 4, format);
    gw16(d + 14, 1);
    gw16(d + 24, (uint16_t)channels);
    gw16(d + 26, (uint16_t)bits);
    gw32(d + 32, (uint32_t)lround(rate * 65536.0));
    return h;
}

static void fixed_packets(uint32_t desc, uint32_t samples, uint32_t packet, uint32_t frame)
{
    if (s32_handle_resize(desc, 52)) return;
    uint32_t d = gr32(desc);
    gw32(d, 52);
    gw16(d + 16, 1);
    gw16(d + 28, (uint16_t)-1);
    gw32(d + 36, samples);
    gw32(d + 40, packet);
    gw32(d + 44, frame);
    gw32(d + 48, ((uint32_t)gr16(d + 26) + 7) / 8);
}

struct pcm {
    uint32_t format;
    int channels, bits, packet;
    double rate;
    int64_t offset, bytes;
};

static double ieee_extended(const uint8_t *p)
{
    int exponent = ((p[0] & 0x7f) << 8 | p[1]) - 16383;
    double value = ldexp((double)qt_be64(p + 2), exponent - 63);
    return (p[0] & 0x80) ? -value : value;
}

static uint32_t le32(const uint8_t *p) { return (uint32_t)(p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24); }

static int parse_wave(int fd, int64_t total, struct pcm *out)
{
    uint8_t head[12];
    if (pread(fd, head, 12, 0) != 12 || memcmp(head, "RIFF", 4) || memcmp(head + 8, "WAVE", 4)) return 0;
    int have_fmt = 0, tag = 0;
    for (int64_t at = 12; at + 8 <= total;) {
        uint8_t chunk[8 + 16];
        if (pread(fd, chunk, sizeof(chunk), at) < 8) return 0;
        uint32_t size = le32(chunk + 4);
        if (!memcmp(chunk, "fmt ", 4) && size >= 16) {
            const uint8_t *f = chunk + 8;
            tag = f[0] | f[1] << 8;
            out->channels = f[2] | f[3] << 8;
            out->rate = (double)le32(f + 4);
            out->bits = f[14] | f[15] << 8;
            have_fmt = 1;
        } else if (!memcmp(chunk, "data", 4) && have_fmt) {
            out->offset = at + 8;
            out->bytes = size;
            if (out->offset + out->bytes > total) out->bytes = total - out->offset;
            if (tag != 1 || out->channels <= 0) return 0;
            if (out->bits == 8)
                out->format = QT_FOURCC('r', 'a', 'w', ' ');
            else if (out->bits == 16)
                out->format = QT_FOURCC('s', 'o', 'w', 't');
            else
                return 0;
            return 1;
        }
        at += 8 + (int64_t)size + (size & 1);
    }
    return 0;
}

static int parse_aiff(int fd, int64_t total, struct pcm *out)
{
    uint8_t head[12];
    if (pread(fd, head, 12, 0) != 12 || memcmp(head, "FORM", 4) ||
        (memcmp(head + 8, "AIFF", 4) && memcmp(head + 8, "AIFC", 4)))
        return 0;
    int aifc = !memcmp(head + 8, "AIFC", 4), have_comm = 0;
    uint32_t compression = QT_FOURCC('N', 'O', 'N', 'E');
    for (int64_t at = 12; at + 8 <= total;) {
        uint8_t chunk[8 + 22];
        ssize_t got = pread(fd, chunk, sizeof(chunk), at);
        if (got < 8) return 0;
        uint32_t size = qt_be32(chunk + 4);
        if (!memcmp(chunk, "COMM", 4) && got >= 8 + 18) {
            const uint8_t *c = chunk + 8;
            out->channels = qt_be16(c);
            out->bits = qt_be16(c + 6);
            out->rate = ieee_extended(c + 8);
            if (aifc && size >= 22 && got >= 8 + 22) compression = qt_be32(c + 18);
            have_comm = 1;
        } else if (!memcmp(chunk, "SSND", 4) && have_comm && got >= 16) {
            uint32_t skip = qt_be32(chunk + 8);
            out->offset = at + 16 + skip;
            out->bytes = (int64_t)size - 8 - skip;
            if (out->offset + out->bytes > total) out->bytes = total - out->offset;
            out->format = compression;
            switch (compression) {
            case QT_FOURCC('N', 'O', 'N', 'E'):
            case QT_FOURCC('t', 'w', 'o', 's'):
                out->format = out->bits <= 16   ? QT_FOURCC('t', 'w', 'o', 's')
                              : out->bits == 24 ? QT_FOURCC('i', 'n', '2', '4')
                                                : QT_FOURCC('i', 'n', '3', '2');
                return out->bits == 8 || out->bits == 16 || out->bits == 24 || out->bits == 32;
            case QT_FOURCC('s', 'o', 'w', 't'): out->format = compression; return out->bits == 16;
            case QT_FOURCC('f', 'l', '3', '2'):
            case QT_FOURCC('f', 'l', '6', '4'):
                out->format = compression;
                out->bits = compression == QT_FOURCC('f', 'l', '3', '2') ? 32 : 64;
                return 1;
            case QT_FOURCC('M', 'A', 'C', '3'):
            case QT_FOURCC('M', 'A', 'C', '6'):
                out->format = compression;
                out->packet = compression == QT_FOURCC('M', 'A', 'C', '3') ? 2 : 1;
                return out->channels == 1 || out->channels == 2;
            }
            return 0;
        }
        at += 8 + (int64_t)size + (size & 1);
    }
    return 0;
}

static int32_t import_pcm(const char *path, const struct pcm *p, uint32_t movie, int64_t at, uint32_t *used,
                          int64_t *added)
{
    int frame = p->channels * (p->packet ? p->packet : (p->bits + 7) / 8);
    if (frame <= 0 || p->rate <= 0 || p->bytes < frame) return paramErr;
    uint32_t track = new_track(movie, 0, 0, 1);
    uint32_t media = track ? new_media(track, SoundMediaType, (int32_t)lround(p->rate), path) : 0;
    if (!media) return qt_last_error() ? qt_last_error() : paramErr;
    uint32_t desc = sound_description(p->format, p->channels, p->packet ? 16 : p->bits, p->rate);
    fixed_packets(desc, p->packet ? 6 : 1, (uint32_t)(p->packet ? p->packet : frame / p->channels), (uint32_t)frame);
    tb("_BeginMediaEdits", &media, 1);
    uint32_t units = (uint32_t)(p->bytes / frame), frames = units * (p->packet ? 6 : 1);
    const uint32_t args[] = {media, (uint32_t)p->offset, units * (uint32_t)frame, 1, desc, frames, 0, 0};
    int32_t err = (int32_t)tb("_AddMediaSampleReference", args, 8);
    tb("_EndMediaEdits", &media, 1);
    s32_handle_dispose(desc);
    if (err) return err;
    *added = place_media(track, media, at, 0, -1);
    *used = track;
    return noErr;
}

static void append_atoms(uint32_t desc, CFDictionaryRef atoms)
{
    if (!atoms || CFGetTypeID(atoms) != CFDictionaryGetTypeID()) return;
    CFIndex count = CFDictionaryGetCount(atoms);
    const void **keys = malloc(sizeof(void *) * (size_t)(count + 1)),
               **values = malloc(sizeof(void *) * (size_t)(count + 1));
    CFDictionaryGetKeysAndValues(atoms, keys, values);
    for (CFIndex k = 0; k < count; ++k) {
        char name[8] = {0};
        if (!CFStringGetCString(keys[k], name, sizeof(name), kCFStringEncodingMacRoman) || strlen(name) != 4) continue;
        CFTypeRef v = values[k];
        CFDataRef data = CFGetTypeID(v) == CFDataGetTypeID() ? CFRetain(v) : NULL;
        if (!data && CFGetTypeID(v) == CFArrayGetTypeID() && CFArrayGetCount(v) &&
            CFGetTypeID(CFArrayGetValueAtIndex(v, 0)) == CFDataGetTypeID())
            data = CFRetain(CFArrayGetValueAtIndex(v, 0));
        if (!data) continue;
        uint32_t id = gr32(gr32(desc)), size = (uint32_t)CFDataGetLength(data);
        if (!s32_handle_resize(desc, id + 8 + size)) {
            uint8_t *p = g2h(gr32(desc) + id);
            qt_put32(p, 8 + size);
            qt_put32(p + 4, QT_FOURCC(name[0], name[1], name[2], name[3]));
            memcpy(p + 8, CFDataGetBytePtr(data), size);
            gw32(gr32(desc), id + 8 + size);
        }
        CFRelease(data);
    }
    free(keys);
    free(values);
}

static uint32_t image_description(CMVideoFormatDescriptionRef format, uint32_t type)
{
    CMVideoDimensions d = CMVideoFormatDescriptionGetDimensions(format);
    uint32_t h = s32_handle_new(86, 1), p = gr32(h);
    gw32(p, 86);
    gw32(p + 4, type);
    gw16(p + 14, 1);
    gw32(p + 20, QT_FOURCC('a', 'p', 'p', 'l'));
    gw32(p + 28, codecNormalQuality);
    gw16(p + 32, (uint16_t)d.width);
    gw16(p + 34, (uint16_t)d.height);
    gw32(p + 36, 72 << 16);
    gw32(p + 40, 72 << 16);
    gw16(p + 48, 1);
    gw16(p + 82, 24);
    gw16(p + 84, 0xffff);
    append_atoms(
        h, CMFormatDescriptionGetExtension(format, kCMFormatDescriptionExtension_SampleDescriptionExtensionAtoms));
    return h;
}

static int can_decode(uint32_t type)
{
    uint32_t slot = gcalloc(1, 8);
    const uint32_t args[] = {type, 0, slot, slot + 4};
    int ok = !(int32_t)tb("_FindCodec", args, 4) && gr32(slot + 4);
    gfree(slot);
    return ok;
}

static int64_t in_scale(CMTime t, int32_t scale)
{
    return CMTIME_IS_NUMERIC(t) ? CMTimeConvertScale(t, scale, kCMTimeRoundingMethod_RoundHalfAwayFromZero).value : 0;
}

static int64_t track_offset(AVAssetTrack *source, uint32_t movie)
{
    struct qt_movie *m = qt_movie_of(movie);
    return m ? in_scale([source timeRange].start, m->scale) : 0;
}

struct ref {
    int64_t offset, size, duration, display;
    int sync;
};

static int video_by_reference(AVURLAsset *asset, AVAssetTrack *source, const char *path, uint32_t movie, int64_t at,
                              uint32_t *used, int64_t *added)
{
    NSArray *formats = [source formatDescriptions];
    if ([formats count] != 1 || ![source canProvideSampleCursors]) return 0;
    CMFormatDescriptionRef format = (__bridge CMFormatDescriptionRef)[formats firstObject];
    uint32_t type = CMFormatDescriptionGetMediaSubType(format);
    if (!can_decode(type)) return 0;
    AVSampleCursor *cursor = [source makeSampleCursorAtFirstSampleInDecodeOrder];
    if (!cursor) return 0;
    int32_t scale = [source naturalTimeScale] > 0 ? [source naturalTimeScale] : 600;
    NSString *own = [[[asset URL] URLByResolvingSymlinksInPath] path];
    size_t count = 0, capacity = 256;
    struct ref *refs = malloc(capacity * sizeof(*refs));
    int64_t first_display = INT64_MAX, decode = 0;
    int ok = 1;
    do {
        NSURL *chunk = [cursor currentChunkStorageURL];
        AVSampleCursorStorageRange range = [cursor currentSampleStorageRange];
        if ((chunk && ![[[chunk URLByResolvingSymlinksInPath] path] isEqualToString:own]) || range.offset < 0 ||
            range.length <= 0 || range.length > UINT32_MAX) {
            ok = 0;
            break;
        }
        if (count == capacity) refs = realloc(refs, (capacity *= 2) * sizeof(*refs));
        struct ref *r = &refs[count++];
        r->offset = range.offset;
        r->size = range.length;
        r->duration = in_scale([cursor currentSampleDuration], scale);
        if (r->duration <= 0) r->duration = 1;
        int64_t dts = in_scale([cursor decodeTimeStamp], scale), pts = in_scale([cursor presentationTimeStamp], scale);
        r->display = pts - dts;
        if (decode + r->display < first_display) first_display = decode + r->display;
        decode += r->duration;
        r->sync = [cursor currentSampleSyncInfo].sampleIsFullSync;
    } while ([cursor stepInDecodeOrderByCount:1] == 1);
    if (!ok || !count) {
        free(refs);
        return 0;
    }
    CGSize size = [source naturalSize];
    uint32_t track = new_track(movie, size.width, size.height, 0);
    uint32_t media = track ? new_media(track, VideoMediaType, scale, path) : 0;
    struct qt_media *md = qt_media_of(media);
    if (!md) {
        free(refs);
        return 0;
    }
    tb("_BeginMediaEdits", &media, 1);
    uint32_t desc = image_description((CMVideoFormatDescriptionRef)format, type);
    uint32_t index = qt_media_add_desc(md, g2h(gr32(desc)), s32_handle_size(desc));
    s32_handle_dispose(desc);
    for (size_t k = 0; k < count; ++k) {
        struct qt_run run = {refs[k].offset,
                             (uint32_t)refs[k].size,
                             (int32_t)refs[k].duration,
                             1,
                             index,
                             (uint32_t)md->default_dref,
                             refs[k].sync ? 0u : (uint32_t)mediaSampleNotSync,
                             (int32_t)refs[k].display,
                             0,
                             0,
                             0};
        qt_media_append_run(md, &run);
    }
    md->modified = qt_mac_time();
    md->track->movie->changed = 1;
    tb("_EndMediaEdits", &media, 1);
    free(refs);
    int64_t span = in_scale([source timeRange].duration, scale);
    *added = place_media(track, media, at + track_offset(source, movie), first_display == INT64_MAX ? 0 : first_display,
                         span > 0 ? span : -1);
    *used = track;
    return 1;
}

static void add_sample(uint32_t media, const void *bytes, uint32_t size, int64_t duration, uint32_t desc,
                       uint32_t count, uint32_t flags)
{
    uint32_t h = qt_handle_from(bytes, size);
    const uint32_t args[] = {media, h, 0, size, (uint32_t)(duration > 0 ? duration : 1), desc, count, flags, 0};
    tb("_AddMediaSample", args, 9);
    s32_handle_dispose(h);
}

static AVAssetReaderTrackOutput *start_reader(AVAsset *asset, AVAssetTrack *source, NSDictionary *settings)
{
    NSError *error = nil;
    AVAssetReader *reader = [AVAssetReader assetReaderWithAsset:asset error:&error];
    AVAssetReaderTrackOutput *output = [AVAssetReaderTrackOutput assetReaderTrackOutputWithTrack:source
                                                                                  outputSettings:settings];
    if (!reader || ![reader canAddOutput:output]) return nil;
    [reader addOutput:output];
    return [reader startReading] ? output : nil;
}

static void video_by_decoding(AVAsset *asset, AVAssetTrack *source, uint32_t movie, int64_t at, uint32_t *used,
                              int64_t *added)
{
    AVAssetReaderTrackOutput *output = start_reader(
        asset, source,
        @{(id)kCVPixelBufferPixelFormatTypeKey : @(kCVPixelFormatType_32ARGB)});
    if (!output) return;
    int32_t scale = [source naturalTimeScale] > 0 ? [source naturalTimeScale] : 600;
    CGSize size = [source naturalSize];
    uint32_t track = new_track(movie, size.width, size.height, 0);
    uint32_t media = track ? new_media(track, VideoMediaType, scale, NULL) : 0;
    if (!media) return;
    tb("_BeginMediaEdits", &media, 1);
    uint32_t desc = s32_handle_new(0, 0);
    void *session = NULL;
    CMSampleBufferRef sample;
    while ((sample = [output copyNextSampleBuffer])) {
        @autoreleasepool {
            CVPixelBufferRef pb = CMSampleBufferGetImageBuffer(sample);
            int64_t d = in_scale(CMSampleBufferGetDuration(sample), scale);
            struct qt_image img;
            if (pb && qt_image_alloc(&img, (int)CVPixelBufferGetWidth(pb), (int)CVPixelBufferGetHeight(pb))) {
                CVPixelBufferLockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
                const uint8_t *base = CVPixelBufferGetBaseAddress(pb);
                size_t rb = CVPixelBufferGetBytesPerRow(pb);
                for (int y = 0; y < img.height; ++y)
                    memcpy(img.argb + (size_t)img.row_bytes * (size_t)y, base + rb * (size_t)y, (size_t)img.width * 4);
                CVPixelBufferUnlockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
                uint8_t *bytes = NULL;
                uint32_t n = 0;
                int sync = 1;
                if (!qt_encode_image(QT_FOURCC('j', 'p', 'e', 'g'), &img, 24, codecHighQuality, 0, &session, 1, &bytes,
                                     &n, desc, &sync, 0))
                    add_sample(media, bytes, n, d, desc, 1, 0);
                free(bytes);
                qt_image_free(&img);
            }
            CFRelease(sample);
        }
    }
    qt_encode_end(session);
    tb("_EndMediaEdits", &media, 1);
    s32_handle_dispose(desc);
    *added = place_media(track, media, at + track_offset(source, movie), 0, -1);
    *used = track;
}

static void audio_by_decoding(AVAsset *asset, AVAssetTrack *source, uint32_t movie, int64_t at, uint32_t *used,
                              int64_t *added)
{
    CMAudioFormatDescriptionRef format =
        (__bridge CMAudioFormatDescriptionRef)[[source formatDescriptions] firstObject];
    const AudioStreamBasicDescription *asbd = format ? CMAudioFormatDescriptionGetStreamBasicDescription(format) : NULL;
    if (!asbd) return;
    double rate = asbd->mSampleRate > 0 ? asbd->mSampleRate : 44100;
    int channels = asbd->mChannelsPerFrame > 0 && asbd->mChannelsPerFrame <= 8 ? (int)asbd->mChannelsPerFrame : 2;
    AVAssetReaderTrackOutput *output = start_reader(
        asset, source, @{
            AVFormatIDKey : @(kAudioFormatLinearPCM),
            AVLinearPCMBitDepthKey : @16,
            AVLinearPCMIsBigEndianKey : @NO,
            AVLinearPCMIsFloatKey : @NO,
            AVLinearPCMIsNonInterleaved : @NO,
            AVSampleRateKey : @(rate),
            AVNumberOfChannelsKey : @(channels),
        });
    if (!output) return;
    uint32_t track = new_track(movie, 0, 0, 1);
    uint32_t media = track ? new_media(track, SoundMediaType, (int32_t)lround(rate), NULL) : 0;
    if (!media) return;
    uint32_t desc = sound_description(QT_FOURCC('s', 'o', 'w', 't'), channels, 16, rate);
    tb("_BeginMediaEdits", &media, 1);
    uint32_t frame = (uint32_t)(2 * channels);
    CMSampleBufferRef sample;
    while ((sample = [output copyNextSampleBuffer])) {
        CMBlockBufferRef block = CMSampleBufferGetDataBuffer(sample);
        size_t n = block ? CMBlockBufferGetDataLength(block) : 0;
        if (n >= frame) {
            uint8_t *bytes = malloc(n);
            CMBlockBufferCopyDataBytes(block, 0, n, bytes);
            add_sample(media, bytes, (uint32_t)(n / frame * frame), 1, desc, (uint32_t)(n / frame), 0);
            free(bytes);
        }
        CFRelease(sample);
    }
    tb("_EndMediaEdits", &media, 1);
    s32_handle_dispose(desc);
    *added = place_media(track, media, at + track_offset(source, movie), 0, -1);
    *used = track;
}

static int32_t import_asset(const char *path, uint32_t movie, int64_t at, uint32_t *used, int64_t *added, int audio_only)
{
    @autoreleasepool {
        NSURL *url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:path]];
        AVURLAsset *asset = [AVURLAsset URLAssetWithURL:url
                                                options:@{
                                                    AVURLAssetPreferPreciseDurationAndTimingKey : @YES
                                                }];
        NSArray *video = [asset tracksWithMediaType:AVMediaTypeVideo],
                *audio = [asset tracksWithMediaType:AVMediaTypeAudio];
        int tracks = 0;
        uint32_t last = 0;
        for (AVAssetTrack *t in audio_only ? audio : [video arrayByAddingObjectsFromArray:audio]) {
            uint32_t track = 0;
            int64_t span = 0;
            if ([[t mediaType] isEqualToString:AVMediaTypeVideo]) {
                if (!video_by_reference(asset, t, path, movie, at, &track, &span))
                    video_by_decoding(asset, t, movie, at, &track, &span);
            } else {
                audio_by_decoding(asset, t, movie, at, &track, &span);
            }
            if (!track) continue;
            ++tracks;
            last = track;
            if (span > *added) *added = span;
        }
        if (!tracks) return kNoImporter;
        *used = tracks == 1 ? last : 0;
        return noErr;
    }
}

struct packets {
    struct qt_run *runs;
    size_t count, capacity;
    int channels, kbits;
    double rate;
};

static void add_packet(struct packets *list, int64_t offset, uint32_t size, int32_t duration)
{
    if (list->count == list->capacity) {
        list->capacity = list->capacity ? list->capacity * 2 : 1024;
        list->runs = realloc(list->runs, list->capacity * sizeof(*list->runs));
    }
    list->runs[list->count++] = (struct qt_run){offset, size, duration, 1, 0, 0, 0, 0, 0, 0, 0};
}

static uint32_t mp3_frame(const uint8_t *b, struct packets *list, int32_t *duration)
{
    static const uint16_t kbits[2][15] = {{0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320},
                                          {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160}};
    static const int rates[3] = {44100, 48000, 32000};
    int version = b[1] >> 3 & 3, bits = b[2] >> 4, rate = b[2] >> 2 & 3;
    if (b[0] != 0xff || (b[1] & 0xe6) != 0xe2 || version == 1 || !bits || bits == 15 || rate == 3) return 0;
    int hz = rates[rate] >> (version == 3 ? 0 : version == 2 ? 1 : 2), channels = b[3] >> 6 == 3 ? 1 : 2;
    if (list->rate && (list->rate != hz || list->channels != channels)) return 0;
    list->rate = hz;
    list->channels = channels;
    list->kbits = kbits[version != 3][bits];
    *duration = version == 3 ? 1152 : 576;
    return (uint32_t)(*duration / 8 * kbits[version != 3][bits] * 1000 / hz) + (b[2] >> 1 & 1);
}

static uint32_t adts_frame(const uint8_t *b, struct packets *list, uint8_t config[2])
{
    static const int rates[13] = {96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350};
    int rate = b[2] >> 2 & 15, channels = (b[2] & 1) << 2 | b[3] >> 6;
    if (b[0] != 0xff || (b[1] & 0xf6) != 0xf0 || rate > 12 || !channels || channels > 2 || (b[6] & 3)) return 0;
    if (list->rate && (list->rate != rates[rate] || list->channels != channels)) return 0;
    list->rate = rates[rate];
    list->channels = channels;
    config[0] = (uint8_t)(((b[2] >> 6) + 1) << 3 | rate >> 1);
    config[1] = (uint8_t)(rate << 7 | channels << 3);
    return (uint32_t)(b[3] & 3) << 11 | (uint32_t)b[4] << 3 | b[5] >> 5;
}

static uint32_t mp3_description(const struct packets *list, uint32_t each, uint32_t size, int fixed)
{
    uint32_t type = fixed ? QT_FOURCC('m', 's', 0, 'U') : QT_FOURCC('.', 'm', 'p', '3');
    uint32_t h = sound_description(type, list->channels, 16, list->rate);
    if (s32_handle_resize(h, 128)) return h;
    uint32_t d = gr32(h);
    memset(g2h(d + 36), 0, 92);
    gw32(d, 128);
    gw16(d + 16, 1);
    gw16(d + 28, (uint16_t)(fixed ? -1 : -2));
    gw32(d + 36, each);
    gw32(d + 40, size);
    gw32(d + 44, size * (uint32_t)list->channels);
    gw32(d + 48, 2);
    uint8_t *p = g2h(d + 52);
    qt_put32(p, 76);
    qt_put32(p + 4, QT_FOURCC('w', 'a', 'v', 'e'));
    qt_put32(p + 8, 12);
    qt_put32(p + 12, QT_FOURCC('f', 'r', 'm', 'a'));
    qt_put32(p + 16, type);
    qt_put32(p + 20, 38);
    qt_put32(p + 24, type);
    gw16(d + 80, 0x55);
    gw16(d + 82, (uint16_t)list->channels);
    gw32(d + 84, (uint32_t)list->rate);
    gw32(d + 88, fixed ? (uint32_t)list->kbits * 125 : (uint32_t)(size * list->rate / list->runs[0].duration));
    gw16(d + 92, 1);
    gw16(d + 96, 12);
    gw16(d + 98, 1);
    gw32(d + 100, 0x22);
    gw16(d + 104, (uint16_t)size);
    gw16(d + 106, 1);
    qt_put32(p + 58, 10);
    qt_put32(p + 62, QT_FOURCC('e', 'n', 'd', 'a'));
    qt_put32(p + 68, 8);
    return h;
}

static uint32_t aac_description(const struct packets *list, const uint8_t config[2])
{
    const uint8_t cookie[] = {3, 0x80, 0x80, 0x80, 0x22, 0, 0, 0, 4, 0x80, 0x80, 0x80, 0x14, 0x40, 0x15, 0, 0x18, 0, 0, 0, 0, 0,
                              0, 0, 0, 0, 5, 0x80, 0x80, 0x80, 2, config[0], config[1], 6, 0x80, 0x80, 0x80, 1, 2};
    const AudioStreamBasicDescription a = {list->rate, kAudioFormatMPEG4AAC, 0, 0, 1024, 0, (UInt32)list->channels, 0, 0};
    int32_t err = 0;
    return qt_sound_desc_create((const uint8_t *)&a, NULL, 0, cookie, sizeof(cookie), QT_FOURCC('m', 'v', 'v', '1'), &err);
}

static int32_t import_packets(const char *path, struct packets *list, uint32_t desc, uint32_t movie, int64_t at, uint32_t *used,
                              int64_t *added)
{
    uint32_t track = desc ? new_track(movie, 0, 0, 1) : 0;
    uint32_t media = track ? new_media(track, SoundMediaType, (int32_t)lround(list->rate), path) : 0;
    struct qt_media *md = qt_media_of(media);
    if (!md) return qt_last_error() ? qt_last_error() : paramErr;
    tb("_BeginMediaEdits", &media, 1);
    int16_t dref = (int16_t)md->default_dref;
    memcpy(g2h(gr32(desc) + 14), &dref, 2);
    uint32_t index = qt_media_add_desc(md, g2h(gr32(desc)), s32_handle_size(desc));
    for (size_t k = 0; k < list->count; ++k) {
        list->runs[k].desc = index;
        list->runs[k].dref = (uint32_t)md->default_dref;
        qt_media_append_run(md, &list->runs[k]);
    }
    md->modified = qt_mac_time();
    md->track->movie->changed = 1;
    tb("_EndMediaEdits", &media, 1);
    *added = place_media(track, media, at, 0, -1);
    *used = track;
    return noErr;
}

static int32_t import_ima4(const char *path, const struct pcm *p, uint32_t movie, int64_t at, uint32_t *used, int64_t *added)
{
    uint32_t size = 34 * (uint32_t)p->channels;
    struct packets list = {.channels = p->channels, .rate = p->rate};
    if (p->channels < 1 || p->rate <= 0 || p->bytes < size) return kNoImporter;
    struct qt_run run = {p->offset, size, 64, (uint32_t)(p->bytes / size), 0, 0, 0, 0, 0, 0, 64};
    list.runs = &run;
    list.count = 1;
    uint32_t desc = sound_description(p->format, p->channels, 16, p->rate);
    fixed_packets(desc, 64, 34, size);
    int32_t err = import_packets(path, &list, desc, movie, at, used, added);
    s32_handle_dispose(desc);
    return err;
}

static int32_t import_frames(const char *path, uint32_t movie, int64_t at, uint32_t *used, int64_t *added)
{
    NSData *data = [NSData dataWithContentsOfFile:[NSString stringWithUTF8String:path] options:NSDataReadingMappedIfSafe error:NULL];
    const uint8_t *b = [data bytes];
    int64_t size = (int64_t)[data length], start = 0;
    if (size > 10 && !memcmp(b, "ID3", 3))
        start = 10 + ((int64_t)(b[6] & 127) << 21 | (b[7] & 127) << 14 | (b[8] & 127) << 7 | (b[9] & 127)) + (b[5] & 16 ? 10 : 0);
    struct packets list = {0};
    uint8_t config[2] = {0};
    int adts = start + 7 <= size && b[start] == 0xff && (b[start + 1] & 0xf6) == 0xf0, constant = 1;
    int64_t offset = start;
    while (offset + 7 <= size) {
        int32_t duration = 1024;
        uint32_t n = adts ? adts_frame(b + offset, &list, config) : mp3_frame(b + offset, &list, &duration);
        uint32_t skip = !adts ? 0 : b[offset + 1] & 1 ? 7 : 9;
        if (n <= skip || offset + n > size) break;
        add_packet(&list, offset + skip, n - skip, duration);
        constant &= list.runs[list.count - 1].size == list.runs[0].size;
        offset += n;
    }
    int whole = list.count && (size - offset < 4096 || !memcmp(b + offset, "TAG", 3) || !memcmp(b + offset, "APETAG", 6));
    int32_t err = kNoImporter;
    if (whole) {
        uint32_t bytes = list.runs[0].size, desc;
        int32_t frames = list.runs[0].duration;
        if (adts) {
            desc = aac_description(&list, config);
        } else if (constant) {
            uint32_t each = (uint32_t)(frames * list.channels), units = (uint32_t)list.count / (uint32_t)list.channels;
            desc = mp3_description(&list, each, bytes, 1);
            list.runs[0] = (struct qt_run){start, bytes * (uint32_t)list.channels, (int32_t)each, units, 0, 0, 0, 0, 0, 0, each};
            list.count = units ? 1 : 0;
        } else {
            desc = mp3_description(&list, (uint32_t)frames, (uint32_t)((offset - start) / (int64_t)list.count), 0);
        }
        if (list.count) err = import_packets(path, &list, desc, movie, at, used, added);
        s32_handle_dispose(desc);
    }
    free(list.runs);
    return err;
}

static double sequence_seconds(MusicSequence sequence)
{
    UInt32 tracks = 0;
    MusicTimeStamp last = 0;
    MusicSequenceGetTrackCount(sequence, &tracks);
    for (UInt32 k = 0; k < tracks; ++k) {
        MusicTrack track;
        MusicTimeStamp length = 0;
        UInt32 size = sizeof(length);
        if (MusicSequenceGetIndTrack(sequence, k, &track) ||
            MusicTrackGetProperty(track, kSequenceTrackProperty_TrackLength, &length, &size))
            continue;
        if (length > last) last = length;
    }
    Float64 seconds = 0;
    MusicSequenceGetSecondsForBeats(sequence, last, &seconds);
    return seconds;
}

static AudioUnit synth_graph(AUGraph graph)
{
    const AudioComponentDescription synth = {kAudioUnitType_MusicDevice, kAudioUnitSubType_DLSSynth, kAudioUnitManufacturer_Apple, 0, 0},
                                    end = {kAudioUnitType_Output, kAudioUnitSubType_GenericOutput, kAudioUnitManufacturer_Apple, 0, 0};
    AUNode from, to;
    AudioUnit player = NULL, out = NULL;
    UInt32 offline = 1;
    if (AUGraphAddNode(graph, &synth, &from) || AUGraphAddNode(graph, &end, &to) || AUGraphOpen(graph) ||
        AUGraphConnectNodeInput(graph, from, 0, to, 0) || AUGraphNodeInfo(graph, from, NULL, &player) || AUGraphNodeInfo(graph, to, NULL, &out))
        return NULL;
    AudioUnitSetProperty(player, kAudioUnitProperty_OfflineRender, kAudioUnitScope_Global, 0, &offline, sizeof(offline));
    AudioStreamBasicDescription a = {44100, kAudioFormatLinearPCM, kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked, 4, 1, 4, 2, 16, 0};
    if (AudioUnitSetProperty(out, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Output, 0, &a, sizeof(a))) return NULL;
    return AUGraphInitialize(graph) ? NULL : out;
}

static int32_t import_midi(const char *path, uint32_t movie, int64_t at, uint32_t *used, int64_t *added)
{
    MusicSequence sequence = NULL;
    MusicPlayer player = NULL;
    AUGraph graph = NULL;
    int32_t err = kNoImporter;
    NSData *file = [NSData dataWithContentsOfFile:[NSString stringWithUTF8String:path]];
    if (!file || NewMusicSequence(&sequence)) return err;
    double seconds = MusicSequenceFileLoadData(sequence, (__bridge CFDataRef)file, kMusicSequenceFile_MIDIType, 0) ? 0 : sequence_seconds(sequence);
    AudioUnit out = seconds > 0 && seconds < 3600 && !NewAUGraph(&graph) ? synth_graph(graph) : NULL;
    if (out && !MusicSequenceSetAUGraph(sequence, graph) && !NewMusicPlayer(&player) && !MusicPlayerSetSequence(player, sequence) &&
        !MusicPlayerPreroll(player) && !MusicPlayerStart(player)) {
        uint32_t frames = (uint32_t)llround(seconds * 44100), done = 0;
        uint8_t *samples = calloc(frames, 4);
        for (AudioTimeStamp when = {.mFlags = kAudioTimeStampSampleTimeValid}; done < frames;) {
            AudioUnitRenderActionFlags flags = 0;
            uint32_t n = frames - done < 512 ? frames - done : 512;
            uint8_t block[512 * 4];
            AudioBufferList list = {1, {{2, sizeof(block), block}}};
            if (AudioUnitRender(out, &flags, &when, 0, 512, &list)) break;
            memcpy(samples + 4 * (size_t)done, list.mBuffers[0].mData, 4 * (size_t)n);
            done += n;
            when.mSampleTime += 512;
        }
        uint32_t track = done == frames ? new_track(movie, 0, 0, 1) : 0;
        uint32_t media = track ? new_media(track, SoundMediaType, 44100, NULL) : 0;
        if (media) {
            uint32_t desc = sound_description(QT_FOURCC('s', 'o', 'w', 't'), 2, 16, 44100);
            tb("_BeginMediaEdits", &media, 1);
            add_sample(media, samples, frames * 4, 1, desc, frames, 0);
            tb("_EndMediaEdits", &media, 1);
            s32_handle_dispose(desc);
            *added = place_media(track, media, at, 0, -1);
            *used = track;
            err = noErr;
        }
        free(samples);
    }
    if (player) {
        MusicPlayerStop(player);
        DisposeMusicPlayer(player);
    }
    DisposeMusicSequence(sequence);
    if (graph) DisposeAUGraph(graph);
    return err;
}

struct text_style {
    char font[64];
    int size, face, width, height, just, timed, relative;
    int32_t scale;
    uint16_t color[3], back[3];
};

static void text_tag(struct text_style *s, const char *tag)
{
    static const struct {
        const char *name;
        int bit;
    } faces[] = {{"bold", 1}, {"italic", 2}, {"underline", 4}, {"outline", 8}, {"shadow", 16}, {"condense", 32}, {"extend", 64}};
    const char *value = strchr(tag, ':');
    size_t name = value ? (size_t)(value - tag) : strlen(tag);
    value = value ? value + 1 : "";
    while (*value == ' ') ++value;
#define TAG(text) (name == sizeof(text) - 1 && !strncasecmp(tag, text, name))
    unsigned rgb[3];
    if (TAG("QTtext")) s->timed = 1;
    else if (TAG("font")) snprintf(s->font, sizeof(s->font), "%s", value);
    else if (TAG("plain")) s->face = 0;
    else if (TAG("size") && atoi(value) > 0) s->size = atoi(value);
    else if (TAG("width") && atoi(value) > 0) s->width = atoi(value);
    else if (TAG("height") && atoi(value) > 0) s->height = atoi(value);
    else if (TAG("timeScale") && atoi(value) > 0) s->scale = atoi(value);
    else if (TAG("timeStamps")) s->relative = !strncasecmp(value, "relative", 8);
    else if (TAG("justify")) s->just = !strncasecmp(value, "left", 4) ? -2 : !strncasecmp(value, "right", 5) ? -1 : 1;
    else if ((TAG("textColor") || TAG("backColor")) && sscanf(value, "%u , %u , %u", &rgb[0], &rgb[1], &rgb[2]) == 3)
        for (int k = 0; k < 3; ++k) (TAG("textColor") ? s->color : s->back)[k] = (uint16_t)rgb[k];
    for (size_t k = 0; k < sizeof(faces) / sizeof(faces[0]); ++k)
        if (name == strlen(faces[k].name) && !strncasecmp(tag, faces[k].name, name)) s->face |= faces[k].bit;
#undef TAG
}

static int64_t time_stamp(const char *line, int32_t scale)
{
    unsigned hours, minutes, seconds, fraction = 0;
    if (sscanf(line, "[%u:%u:%u.%u]", &hours, &minutes, &seconds, &fraction) < 3) return -1;
    return ((int64_t)hours * 3600 + minutes * 60 + seconds) * scale + fraction;
}

static uint32_t font_number(const char *name)
{
    uint32_t block = gcalloc(1, 260);
    gw8(block, (uint8_t)strlen(name));
    memcpy(g2h(block + 1), name, strlen(name));
    const uint32_t args[] = {block, block + 256};
    tb("_GetFNum", args, 2);
    uint32_t number = gr16(block + 256);
    gfree(block);
    return number;
}

static void add_text(uint32_t handler, const struct text_style *s, const char *text, size_t size, int64_t duration)
{
    if (duration <= 0) return;
    if (!size) text = " ", size = 1;
    uint32_t block = gcalloc(1, 32 + (uint32_t)size);
    const uint32_t box = block + 12, bytes = block + 32;
    for (uint32_t k = 0; k < 3; ++k) {
        gw16(block + 2 * k, s->color[k]);
        gw16(block + 6 + 2 * k, s->back[k]);
    }
    gw16(box + 4, (uint16_t)s->height);
    gw16(box + 6, (uint16_t)s->width);
    memcpy(g2h(bytes), text, size);
    const uint32_t args[] = {handler, bytes, (uint32_t)size, *s->font ? font_number(s->font) : 1, (uint32_t)s->size, (uint32_t)s->face,
                             block, block + 6, (uint32_t)s->just, box, 0, 0, 0, 0, 0, (uint32_t)duration, 0};
    tb("_TextMediaAddTextSample", args, 17);
    gfree(block);
}

static int32_t import_text(const char *path, uint32_t movie, int64_t at, uint32_t *used, int64_t *added)
{
    NSMutableData *file = [NSMutableData dataWithContentsOfFile:[NSString stringWithUTF8String:path]];
    if (!file.length) return kNoImporter;
    [file appendBytes:"" length:1];
    char *text = file.mutableBytes;
    size_t length = strlen(text);
    struct text_style s = {.size = 12, .width = 160, .height = 50, .just = 1, .scale = 600, .color = {0xffff, 0xffff, 0xffff}};
    int height = 48;
    if (!strncasecmp(text, "{QTtext}", 8)) {
        for (char *open = text, *close; *open && *open != '['; open = close + 1) {
            if (!(open = strchr(open, '{')) || !(close = strchr(open, '}'))) break;
            char *stamp = strchr(text, '[');
            if (stamp && open > stamp) break;
            *close = 0;
            text_tag(&s, open + 1);
            *close = '}';
        }
        height = s.height;
    }
    uint32_t track = new_track(movie, s.width, height, 0), media = track ? new_media(track, QT_FOURCC('t', 'e', 'x', 't'), s.scale, NULL) : 0;
    uint32_t handler = media ? tb("_GetMediaHandler", &media, 1) : 0;
    if (!handler) return kNoImporter;
    tb("_BeginMediaEdits", &media, 1);
    char *line = text, *body = NULL, *body_end = NULL;
    int64_t time = 0;
    if (s.timed && (line = strchr(text, '[')) && time_stamp(line, s.scale) > 0) body = body_end = line;
    while (line && line < text + length) {
        char *end = line + strcspn(line, "\r\n"), *next = end;
        if (*next == '\r' && next[1] == '\n') ++next;
        if (*next) ++next;
        int64_t stamp = s.timed ? time_stamp(line, s.scale) : -1;
        if (!s.timed) {
            add_text(handler, &s, line, (size_t)(end - line), 2 * s.scale);
        } else if (stamp >= 0) {
            if (body) add_text(handler, &s, body, (size_t)(body_end - body), s.relative ? stamp : stamp - time);
            time = stamp;
            body = body_end = next;
        } else {
            body_end = end;
        }
        line = next;
    }
    if (s.timed && body && body_end > body) add_text(handler, &s, body, (size_t)(body_end - body), 2 * s.scale);
    tb("_EndMediaEdits", &media, 1);
    *added = place_media(track, media, at, 0, -1);
    *used = track;
    return noErr;
}

static int32_t import_picture(const char *path, uint32_t movie, int64_t at, uint32_t *used, int64_t *added)
{
    NSData *file = [NSData dataWithContentsOfFile:[NSString stringWithUTF8String:path]];
    int16_t frame[4];
    if (file.length <= 512 + 10) return kNoImporter;
    const uint8_t *bytes = (const uint8_t *)file.bytes + 512;
    const size_t size = file.length - 512;
    if (qt_picture_frame(bytes, size, frame) || frame[2] <= frame[0] || frame[3] <= frame[1]) return kNoImporter;
    const int width = frame[3] - frame[1], height = frame[2] - frame[0];
    uint32_t track = new_track(movie, width, height, 0), media = track ? new_media(track, VideoMediaType, 600, NULL) : 0;
    if (!media) return kNoImporter;
    uint32_t desc = s32_handle_new(86, 1), d = gr32(desc);
    gw32(d, 86);
    gw32(d + 4, QT_FOURCC('q', 'd', 'r', 'w'));
    gw16(d + 14, 1);
    gw32(d + 28, codecNormalQuality);
    gw16(d + 32, (uint16_t)width);
    gw16(d + 34, (uint16_t)height);
    gw32(d + 36, 72 << 16);
    gw32(d + 40, 72 << 16);
    gw32(d + 44, (uint32_t)size);
    gw16(d + 48, 1);
    gw16(d + 82, 32);
    gw16(d + 84, 0xffff);
    tb("_BeginMediaEdits", &media, 1);
    add_sample(media, bytes, (uint32_t)size, 40, desc, 1, 0);
    tb("_EndMediaEdits", &media, 1);
    s32_handle_dispose(desc);
    *added = place_media(track, media, at, 0, -1);
    *used = track;
    return noErr;
}

static _Thread_local uint32_t wanted_type;

static uint32_t plain_type(const char *path)
{
    static const struct {
        const char *ext;
        uint32_t type;
    } exts[] = {{".txt", QT_FOURCC('T', 'E', 'X', 'T')}, {".text", QT_FOURCC('T', 'E', 'X', 'T')}, {".pct", QT_FOURCC('P', 'I', 'C', 'T')},
                {".pict", QT_FOURCC('P', 'I', 'C', 'T')}, {".pic", QT_FOURCC('P', 'I', 'C', 'T')}};
    if (wanted_type) return wanted_type;
    uint8_t info[32];
    uint32_t type = getxattr(path, XATTR_FINDERINFO_NAME, info, sizeof(info), 0, 0) == sizeof(info) ? qt_be32(info) : 0;
    if (type == QT_FOURCC('T', 'E', 'X', 'T') || type == QT_FOURCC('P', 'I', 'C', 'T')) return type;
    const char *dot = strrchr(path, '.');
    for (size_t k = 0; dot && !type && k < sizeof(exts) / sizeof(exts[0]); ++k)
        if (!strcasecmp(dot, exts[k].ext)) return exts[k].type;
    return 0;
}

static uint32_t sniff_bytes(const uint8_t *b, size_t got)
{
    uint32_t type = 0;
    if (got >= 12 && !memcmp(b, "RIFF", 4) && !memcmp(b + 8, "WAVE", 4))
        type = QT_FOURCC('W', 'A', 'V', 'E');
    else if (got >= 12 && !memcmp(b, "RIFF", 4) && !memcmp(b + 8, "AVI ", 4))
        type = QT_FOURCC('V', 'f', 'W', ' ');
    else if (got >= 12 && !memcmp(b, "FORM", 4) && !memcmp(b + 8, "AIFF", 4))
        type = QT_FOURCC('A', 'I', 'F', 'F');
    else if (got >= 12 && !memcmp(b, "FORM", 4) && !memcmp(b + 8, "AIFC", 4))
        type = QT_FOURCC('A', 'I', 'F', 'C');
    else if (got >= 12 && !memcmp(b + 4, "ftyp", 4)) {
        if (!memcmp(b + 8, "qt  ", 4))
            type = 0;
        else if (!memcmp(b + 8, "3g", 2))
            type = QT_FOURCC('3', 'g', 'p', 'p');
        else
            type = QT_FOURCC('m', 'p', 'g', '4');
    } else if (got >= 4 && !memcmp(b, "caff", 4))
        type = QT_FOURCC('c', 'a', 'f', 'f');
    else if (got >= 4 && !memcmp(b, "MThd", 4))
        type = QT_FOURCC('M', 'i', 'd', 'i');
    else if (got >= 3 && (!memcmp(b, "ID3", 3) || (b[0] == 0xff && (b[1] & 0xe0) == 0xe0)))
        type = QT_FOURCC('M', 'P', '3', ' ');
    else if (got >= 4 && b[0] == 0 && b[1] == 0 && b[2] == 1 && (b[3] == 0xba || b[3] == 0xb3))
        type = QT_FOURCC('M', 'P', 'E', 'G');
    else if (got >= 4 && b[0] == 0 && b[1] == 0 && b[2] == 1 && b[3] == 0xb0)
        type = QT_FOURCC('m', 'p', 'g', '4');
    else if (got >= 3 && b[0] == 0x1f && b[1] == 0x07 && b[2] == 0x00)
        type = QT_FOURCC('d', 'v', 'c', '!');
    return type;
}

static uint32_t sniff(const char *path)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 0;
    uint8_t b[16];
    ssize_t got = read(fd, b, sizeof(b));
    close(fd);
    uint32_t type = got > 0 ? sniff_bytes(b, (size_t)got) : 0;
    if (!type) {
        const char *dot = strrchr(path, '.');
        static const struct {
            const char *ext;
            uint32_t type;
        } exts[] = {{".dv", QT_FOURCC('d', 'v', 'c', '!')},
                    {".dif", QT_FOURCC('d', 'v', 'c', '!')},
                    {".mpg", QT_FOURCC('M', 'P', 'E', 'G')},
                    {".mpeg", QT_FOURCC('M', 'P', 'E', 'G')},
                    {".mp3", QT_FOURCC('M', 'P', '3', ' ')}};
        for (size_t k = 0; dot && k < sizeof(exts) / sizeof(exts[0]); ++k)
            if (!strcasecmp(dot, exts[k].ext)) type = exts[k].type;
    }
    if (!type) type = plain_type(path);
    return type;
}

static int32_t import_into(const char *path, uint32_t movie, int64_t at, uint32_t *used, int64_t *added)
{
    *used = 0;
    *added = 0;
    uint32_t type = sniff(path);
    if (!type) return kNoImporter;
    if (type == QT_FOURCC('W', 'A', 'V', 'E') || type == QT_FOURCC('A', 'I', 'F', 'F') ||
        type == QT_FOURCC('A', 'I', 'F', 'C')) {
        int fd = open(path, O_RDONLY);
        struct stat st;
        struct pcm p = {0};
        int ok =
            fd >= 0 && !fstat(fd, &st) &&
            (type == QT_FOURCC('W', 'A', 'V', 'E') ? parse_wave(fd, st.st_size, &p) : parse_aiff(fd, st.st_size, &p));
        if (fd >= 0) close(fd);
        if (ok) return import_pcm(path, &p, movie, at, used, added);
        if (p.format == QT_FOURCC('i', 'm', 'a', '4') && p.bytes) return import_ima4(path, &p, movie, at, used, added);
    }
    if (type == QT_FOURCC('T', 'E', 'X', 'T')) return import_text(path, movie, at, used, added);
    if (type == QT_FOURCC('P', 'I', 'C', 'T')) return import_picture(path, movie, at, used, added);
    if (type == QT_FOURCC('M', 'i', 'd', 'i')) return import_midi(path, movie, at, used, added);
    if (type == QT_FOURCC('M', 'P', '3', ' ')) {
        int32_t err = import_frames(path, movie, at, used, added);
        if (err != kNoImporter) return err;
    }
    if (type == QT_FOURCC('d', 'v', 'c', '!')) {
        int need_audio = 0;
        int32_t err = qt_dv_import(path, movie, at, used, added, &need_audio);
        if (err != kNoImporter) {
            uint32_t audio_used = 0;
            int64_t audio_added = 0;
            if (!err && need_audio && !import_asset(path, movie, at, &audio_used, &audio_added, 1)) {
                *used = 0;
                if (audio_added > *added) *added = audio_added;
            }
            return err;
        }
    }
    return import_asset(path, movie, at, used, added, 0);
}

int qt_import_can(const char *path) { return sniff(path) != 0; }
int qt_import_can_bytes(const uint8_t *bytes, uint32_t size) { return bytes && sniff_bytes(bytes, size) != 0; }

int32_t qt_import_path(const char *path, int16_t flags, uint32_t *movie)
{
    *movie = 0;
    if (!sniff(path)) return noMovieFound;
    struct qt_movie *m = qt_movie_new(flags & 1);
    uint32_t used;
    int64_t added;
    int32_t err = import_into(path, m->handle, 0, &used, &added);
    if (!err && !m->ntracks) err = kNoImporter;
    if (err) {
        qt_movie_dispose(m);
        return err == kNoImporter ? noMovieFound : err;
    }
    qt_movie_touch(m);
    qt_movie_mark_saved(m);
    *movie = m->handle;
    return noErr;
}

int32_t qt_import_bytes(const uint8_t *bytes, uint32_t size, const char *name, uint32_t ref_type, const uint8_t *ref,
                        uint32_t ref_size, int16_t flags, uint32_t *movie)
{
    *movie = 0;
    const char *dot = name ? strrchr(name, '.') : NULL;
    if (!dot || strlen(dot) > 8 || strchr(dot, '/')) dot = "";
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/import.XXXXXX%s", [NSTemporaryDirectory() fileSystemRepresentation], dot);
    int fd = mkstemps(path, (int)strlen(dot));
    if (fd < 0) return noMovieFound;
    int whole = write(fd, bytes, size) == (ssize_t)size;
    close(fd);
    const struct memory_source source = {path, ref_type, ref_size, ref};
    memory_source = &source;
    int32_t err = whole ? qt_import_path(path, flags, movie) : noMovieFound;
    memory_source = NULL;
    unlink(path);
    return err;
}

struct importer {
    uint32_t type;
    int64_t loaded;
};

static const struct {
    uint32_t type;
    const char *extensions[4];
} import_extensions[] = {{QT_FOURCC('W', 'A', 'V', 'E'), {"wav"}},
                         {QT_FOURCC('A', 'I', 'F', 'F'), {"aiff", "aif"}},
                         {QT_FOURCC('A', 'I', 'F', 'C'), {"aifc"}},
                         {QT_FOURCC('m', 'p', 'g', '4'), {"mp4", "m4v"}},
                         {QT_FOURCC('3', 'g', 'p', 'p'), {"3gp"}},
                         {QT_FOURCC('M', 'P', '3', ' '), {"mp3"}},
                         {QT_FOURCC('V', 'f', 'W', ' '), {"avi"}},
                         {QT_FOURCC('M', 'P', 'E', 'G'), {"mpg", "mpeg"}},
                         {QT_FOURCC('d', 'v', 'c', '!'), {"dv"}},
                         {QT_FOURCC('c', 'a', 'f', 'f'), {"caf"}},
                         {QT_FOURCC('M', 'i', 'd', 'i'), {"mid", "midi", "kar"}},
                         {QT_FOURCC('T', 'E', 'X', 'T'), {"txt", "text"}},
                         {QT_FOURCC('P', 'I', 'C', 'T'), {"pct", "pict", "pic"}}};

static void add_leaf(uint32_t container, uint32_t type, const void *bytes, uint32_t size)
{
    uint32_t block = gmalloc(size ? size : 1);
    memcpy(g2h(block), bytes, size);
    const uint32_t args[] = {container, 0, type, 0, 0, size, block, 0};
    tb("_QTInsertChild", args, 8);
    gfree(block);
}

static int32_t mime_list(uint32_t type, uint32_t out)
{
    if (!out) return paramErr;
    int32_t err = (int16_t)tb("_QTNewAtomContainer", &out, 1);
    for (size_t k = 0; !err && k < sizeof(import_extensions) / sizeof(import_extensions[0]); ++k) {
        if (import_extensions[k].type != type) continue;
        for (int j = 0; j < 4 && import_extensions[k].extensions[j]; ++j) {
            char name[16];
            snprintf(name, sizeof(name), "a.%s", import_extensions[k].extensions[j]);
            char *mime = s32_mime_for_name(name);
            const char *kind = mime ? mime : "application/octet-stream";
            add_leaf(gr32(out), QT_FOURCC('m', 'i', 'm', 'e'), kind, (uint32_t)strlen(kind));
            add_leaf(gr32(out), QT_FOURCC('e', 'x', 't', ' '), name + 2, (uint32_t)strlen(name + 2));
            add_leaf(gr32(out), QT_FOURCC('d', 'e', 's', 'c'), name + 2, (uint32_t)strlen(name + 2));
            free(mime);
        }
    }
    return err;
}

struct import_request {
    uint32_t movie, target, used_slot, added_slot, flags_slot;
    int32_t at;
    uint32_t flags;
};

static struct qt_track *same_sound(struct qt_movie *m, const struct qt_track *made)
{
    const struct qt_media *md = made->media;
    if (!md || md->type != SoundMediaType || md->ndescs != 1 || md->descs[0].size < 36) return NULL;
    for (int k = 0; k < m->ntracks; ++k) {
        struct qt_track *t = m->tracks[k];
        const struct qt_media *other = t->media;
        if (t == made || !t->enabled || !other || other->type != md->type || other->scale != md->scale || other->ndescs != 1) continue;
        if (other->descs[0].size != md->descs[0].size) continue;
        if (!memcmp(other->descs[0].bytes + 4, md->descs[0].bytes + 4, 4) && !memcmp(other->descs[0].bytes + 24, md->descs[0].bytes + 24, 12)) return t;
    }
    return NULL;
}

static int32_t import_request(struct importer *s, const char *path, const struct import_request *r)
{
    struct qt_movie *m = qt_movie_of(r->movie);
    if (!m) return invalidMovie;
    uint32_t used = 0;
    int64_t added = 0;
    wanted_type = s->type == QT_FOURCC('T', 'E', 'X', 'T') || s->type == QT_FOURCC('P', 'I', 'C', 'T') ? s->type : 0;
    int32_t err = import_into(path, r->movie, r->at, &used, &added);
    wanted_type = 0;
    struct qt_track *target = qt_track_of(r->target), *made = qt_track_of(used);
    if (!err && !target && made && !(r->flags & (movieImportCreateTrack | movieImportInParallel))) target = same_sound(m, made);
    if (!err && target && made && (!r->target || (r->flags & movieImportMustUseTrack))) {
        if (target->movie == m && target->media && made->media && target->media->type == made->media->type) {
            const uint32_t insert[] = {used, target->handle, (uint32_t)r->at, (uint32_t)added, (uint32_t)r->at};
            err = (int16_t)tb("_InsertTrackSegment", insert, 5);
            tb("_DisposeMovieTrack", &used, 1);
            used = target->handle;
        } else {
            tb("_DisposeMovieTrack", &used, 1);
            err = paramErr;
            used = 0;
        }
    }
    qt_movie_touch(m);
    if (!err) s->loaded = added;
    if (r->used_slot) gw32(r->used_slot, used);
    if (r->added_slot) gw32(r->added_slot, err ? 0 : (uint32_t)added);
    if (r->flags_slot) gw32(r->flags_slot, err ? 0 : movieImportResultComplete | (used ? 0 : movieImportResultUsedMultipleTracks));
    return err;
}

static int32_t import_handle(struct importer *s, uint32_t h, const struct import_request *r)
{
    char path[PATH_MAX];
    if (!h || !qt_handle_data(h)) return paramErr;
    snprintf(path, sizeof(path), "%s/import.XXXXXX", [NSTemporaryDirectory() fileSystemRepresentation]);
    int fd = mkstemp(path);
    if (fd < 0) return noMovieFound;
    uint32_t size = s32_handle_size(h);
    int whole = write(fd, qt_handle_data(h), size) == (ssize_t)size;
    close(fd);
    uint32_t copy = qt_handle_from(qt_handle_data(h), size);
    const struct memory_source source = {path, QT_FOURCC('h', 'n', 'd', 'l'), 4, (const uint8_t *)&copy};
    memory_source = &source;
    int32_t err = whole ? import_request(s, path, r) : noMovieFound;
    memory_source = NULL;
    unlink(path);
    if (err) s32_handle_dispose(copy);
    return err;
}

static int32_t import_component(struct qt_instance *self, int16_t selector, const uint32_t *args, unsigned words)
{
    struct importer *s = self->state;
    uint32_t a[9] = {0};
    for (unsigned k = 0; k < words && k < 9; ++k) a[k] = args[k];
    switch (selector) {
    case kComponentOpenSelect: {
        uint32_t desc[5];
        qt_instance_description(self, desc);
        s = calloc(1, sizeof(*s));
        s->type = desc[1];
        self->state = s;
        return noErr;
    }
    case kComponentCloseSelect:
        free(s);
        self->state = NULL;
        return noErr;
    case kComponentVersionSelect: return 0x00070000;
    case kComponentTargetSelect: return noErr;
    case kComponentCanDoSelect:
        return words && ((int16_t)a[0] <= 0 || ((int16_t)a[0] >= 0x0001 && (int16_t)a[0] <= 0x0022));
    }
    if (!s) return badComponentInstance;
    char path[PATH_MAX];
    switch (selector) {
    case 0x0002:
    case 0x0010: {
        int is_ref = selector == 0x0010;
        int ok = is_ref ? qt_dataref_path(a[0], a[1], path, sizeof(path)) : qt_fsspec_path(a[0], path, sizeof(path));
        if (!ok) return is_ref ? couldNotResolveDataRef : fnfErr;
        const uint32_t *b = a + (is_ref ? 2 : 1);
        return import_request(s, path, &(struct import_request){b[0], b[1], b[2], b[4], b[6], (int32_t)b[3], b[5]});
    }
    case 0x0001:
        return import_handle(s, a[0], &(struct import_request){a[1], a[2], a[3], a[5], a[7], (int32_t)a[4], a[6]});
    case 0x0004:
    case 0x0009:
    case 0x0015:
    case 0x001e:
    case 0x0021: return s->type == QT_FOURCC('T', 'E', 'X', 'T') || s->type == QT_FOURCC('M', 'i', 'd', 'i') ? noErr : badComponentSelector;
    case 0x0003:
    case 0x0005:
    case 0x0006:
    case 0x0007:
    case 0x0008:
    case 0x000a:
    case 0x000c:
    case 0x0013:
    case 0x0016:
    case 0x001c:
    case 0x001f: return noErr;
    case 0x000b:
    case 0x0022:
        if (a[2]) gw8(a[2], 0);
        return noErr;
    case 0x000d:
    case 0x0020:
        if (a[0]) gw32(a[0], 0);
        return noErr;
    case 0x000e:
        if (a[2])
            gw8(a[2], (uint8_t)(a[0] ? qt_fsspec_path(a[0], path, sizeof(path)) && qt_import_can(path)
                                     : a[1] && qt_import_can_bytes(qt_handle_data(a[1]), s32_handle_size(a[1]))));
        return noErr;
    case 0x0018:
        if (a[2]) gw8(a[2], (uint8_t)(qt_dataref_path(a[0], a[1], path, sizeof(path)) && qt_import_can(path)));
        return noErr;
    case 0x000f:
        if (a[0]) gw32(a[0], s->type);
        return noErr;
    case 0x0011:
        if (a[0]) gw32(a[0], 0);
        if (a[1]) gw32(a[1], 0);
        return badComponentSelector;
    case 0x0012: return mime_list(s->type, a[0]);
    case 0x0014: {
        if (!a[0]) return paramErr;
        uint32_t slot = gcalloc(1, 4);
        int32_t err = (int32_t)tb("_QTNewAtomContainer", &slot, 1);
        gw32(a[0], err ? 0 : gr32(slot));
        gfree(slot);
        return err;
    }
    case 0x0017:
        if (a[1]) gw32(a[1], movieImportResultComplete);
        return noErr;
    case 0x0019:
        if (a[0]) gw32(a[0], kQTMovieImportLoadStateComplete);
        return noErr;
    case 0x001a:
        if (a[0]) gw32(a[0], (uint32_t)s->loaded);
        return noErr;
    case 0x001b: return paramErr;
    case 0x001d:
        if (a[0]) gw8(a[0], 0);
        return noErr;
    case kQTGetComponentPropertyInfoSelect:
    case kQTGetComponentPropertySelect:
    case kQTSetComponentPropertySelect: return kQTPropertyNotSupportedErr;
    }
    return badComponentSelector;
}

static const uint32_t import_types[] = {QT_FOURCC('W', 'A', 'V', 'E'), QT_FOURCC('A', 'I', 'F', 'F'),
                                        QT_FOURCC('A', 'I', 'F', 'C'), QT_FOURCC('m', 'p', 'g', '4'),
                                        QT_FOURCC('3', 'g', 'p', 'p'), QT_FOURCC('M', 'P', '3', ' '),
                                        QT_FOURCC('V', 'f', 'W', ' '), QT_FOURCC('M', 'P', 'E', 'G'),
                                        QT_FOURCC('d', 'v', 'c', '!'), QT_FOURCC('c', 'a', 'f', 'f'),
                                        QT_FOURCC('M', 'i', 'd', 'i'), QT_FOURCC('T', 'E', 'X', 'T'),
                                        QT_FOURCC('P', 'I', 'C', 'T')};
static uint32_t importers[sizeof(import_types) / sizeof(import_types[0])];

BRIDGE(b_GetMovieImporterForDataRef)
{
    char path[PATH_MAX];
    uint32_t out = A(c, 3);
    if (out) gw32(out, 0);
    uint32_t type = qt_dataref_path(A(c, 1), A(c, 0), path, sizeof(path)) ? sniff(path) : 0;
    for (size_t k = 0; type && k < sizeof(import_types) / sizeof(import_types[0]); ++k) {
        if (import_types[k] == type) {
            if (out) gw32(out, importers[k]);
            qt_set_error(noErr);
            R32(c, noErr);
            return;
        }
    }
    qt_set_error(kNoImporter);
    R32(c, (uint32_t)kNoImporter);
}

static void write_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

struct audio {
    int16_t *samples;
    uint32_t frames;
    int channels, bits;
    double rate;
};

static int16_t to_int16(float v)
{
    long n = lrintf(v * 32768);
    return (int16_t)(n > 32767 ? 32767 : n < -32768 ? -32768 : n);
}

static struct qt_track *sound_track(struct qt_movie *m, struct qt_track *only)
{
    for (int k = 0; k < m->ntracks; ++k) {
        struct qt_track *t = m->tracks[k];
        if ((!only || t == only) && t->enabled && t->media && t->media->type == SoundMediaType && t->media->ndescs)
            return t;
    }
    return NULL;
}

static int render_audio(struct qt_movie *m, struct qt_track *only, int64_t start, int64_t duration, struct audio *out)
{
    memset(out, 0, sizeof(*out));
    struct qt_track *t = sound_track(m, only);
    if (!t) return 0;
    const struct qt_blob *d = &t->media->descs[0];
    int per = 0, format = qt_pcm_format(d, &out->channels, &per, &out->rate);
    out->bits = format >= 0 && per == 1 ? 8 : 16;
    struct qt_sound *decoder = format >= 0 ? NULL : qt_sound_open(t->media, 1);
    if (decoder) qt_sound_format(decoder, &out->rate, &out->channels);
    if (out->rate <= 0 || (format < 0 && !decoder)) return 0;
    out->frames = (uint32_t)llround((double)duration / m->scale * out->rate);
    out->samples = calloc((size_t)out->frames * (size_t)out->channels + 1, 2);
    const uint32_t chunk = 4096;
    if (decoder) {
        float *buffer = malloc(sizeof(float) * chunk * (size_t)out->channels);
        for (uint32_t f = 0; f < out->frames; f += chunk) {
            uint32_t n = out->frames - f < chunk ? out->frames - f : chunk;
            int64_t movie_time = start + (int64_t)llround(f / out->rate * m->scale);
            double media = qt_track_media_time(t, movie_time);
            if (media < 0) continue;
            qt_sound_read(decoder, (int64_t)llround(media / t->media->scale * out->rate), n, buffer);
            for (uint32_t k = 0; k < n * (uint32_t)out->channels; ++k)
                out->samples[(size_t)f * (size_t)out->channels + k] = to_int16(buffer[k]);
        }
        free(buffer);
        qt_sound_close(decoder);
        return 1;
    }
    uint8_t *raw = malloc((size_t)chunk * (size_t)per * (size_t)out->channels);
    for (uint32_t f = 0; f < out->frames; f += chunk) {
        uint32_t n = out->frames - f < chunk ? out->frames - f : chunk;
        int64_t movie_time = start + (int64_t)llround(f / out->rate * m->scale);
        double media = qt_track_media_time(t, movie_time);
        if (media < 0) continue;
        int64_t first = (int64_t)llround(media / t->media->scale * out->rate);
        qt_media_read_frames(t->media, first, n, (uint32_t)(per * out->channels), raw);
        for (uint32_t k = 0; k < n * (uint32_t)out->channels; ++k)
            out->samples[(size_t)f * (size_t)out->channels + k] = to_int16(qt_pcm_value(raw + (size_t)k * (size_t)per, format));
    }
    free(raw);
    return 1;
}

int qt_movie_audio(struct qt_movie *m, struct qt_track *only, int64_t start, int64_t duration, int16_t **samples,
                   uint32_t *frames, int *channels, double *rate)
{
    struct audio a;
    if (!render_audio(m, only, start, duration, &a) || !a.frames) {
        free(a.samples);
        return 0;
    }
    *samples = a.samples;
    *frames = a.frames;
    *channels = a.channels;
    *rate = a.rate;
    return 1;
}

static void remix_audio(struct audio *a, int channels)
{
    if (channels < 1 || channels == a->channels || !a->samples) return;
    int16_t *out = qt_remix(a->samples, a->frames, a->channels, channels);
    free(a->samples);
    a->samples = out;
    a->channels = channels;
}

static int32_t write_pcm_file(const char *path, const struct audio *a, int wave)
{
    FILE *f = fopen(path, "wb");
    if (!f) return permErr;
    uint32_t width = (uint32_t)a->bits / 8, data = a->frames * (uint32_t)a->channels * width, pad = data & 1;
    uint8_t header[54];
    size_t hs;
    if (wave) {
        memcpy(header, "RIFF", 4);
        write_le32(header + 4, 36 + data + pad);
        memcpy(header + 8, "WAVEfmt ", 8);
        write_le32(header + 16, 16);
        write_le32(header + 20, 1 | (uint32_t)a->channels << 16);
        write_le32(header + 24, (uint32_t)lround(a->rate));
        write_le32(header + 28, (uint32_t)lround(a->rate) * (uint32_t)a->channels * width);
        write_le32(header + 32, (uint32_t)a->channels * width | (uint32_t)a->bits << 16);
        memcpy(header + 36, "data", 4);
        write_le32(header + 40, data);
        hs = 44;
    } else {
        memcpy(header, "FORM", 4);
        qt_put32(header + 4, 46 + data + pad);
        memcpy(header + 8, "AIFFCOMM", 8);
        qt_put32(header + 16, 18);
        qt_put16(header + 20, (uint16_t)a->channels);
        qt_put32(header + 22, a->frames);
        qt_put16(header + 26, (uint16_t)a->bits);
        int exponent;
        double fraction = frexp(a->rate, &exponent);
        qt_put16(header + 28, (uint16_t)(exponent - 1 + 16383));
        qt_put64(header + 30, (uint64_t)ldexp(fraction, 64));
        memcpy(header + 38, "SSND", 4);
        qt_put32(header + 42, 8 + data);
        qt_put32(header + 46, 0);
        qt_put32(header + 50, 0);
        hs = 54;
    }
    int ok = fwrite(header, 1, hs, f) == hs;
    uint8_t *body = calloc((size_t)data + 1, 1);
    for (uint32_t k = 0; k < a->frames * (uint32_t)a->channels; ++k) {
        uint16_t v = (uint16_t)a->samples[k];
        if (width == 1) {
            body[k] = (uint8_t)((v >> 8) ^ (wave ? 0x80 : 0));
            continue;
        }
        body[2 * k] = wave ? (uint8_t)v : (uint8_t)(v >> 8);
        body[2 * k + 1] = wave ? (uint8_t)(v >> 8) : (uint8_t)v;
    }
    ok = ok && fwrite(body, 1, data + pad, f) == data + pad;
    free(body);
    fclose(f);
    return ok ? noErr : ioErr;
}

static int has_video(struct qt_movie *m)
{
    for (int k = 0; k < m->ntracks; ++k)
        if (m->tracks[k]->enabled && m->tracks[k]->media && qt_media_visual(m->tracks[k]->media->type)) return 1;
    return 0;
}

static int64_t next_frame(struct qt_movie *m, int64_t at, int64_t end)
{
    int64_t next = qt_movie_step(m, at, 1);
    return next > at && next < end ? next : end;
}

static CVPixelBufferRef frame_buffer(struct qt_movie *m, int64_t at, int width, int height)
{
    struct qt_image img;
    if (qt_movie_frame(m, at, width, height, &img)) return NULL;
    CVPixelBufferRef pb = NULL;
    CVPixelBufferCreate(NULL, (size_t)width, (size_t)height, kCVPixelFormatType_32ARGB, NULL, &pb);
    if (pb) {
        CVPixelBufferLockBaseAddress(pb, 0);
        uint8_t *base = CVPixelBufferGetBaseAddress(pb);
        size_t rb = CVPixelBufferGetBytesPerRow(pb);
        for (int y = 0; y < height; ++y)
            memcpy(base + rb * (size_t)y, img.argb + (size_t)img.row_bytes * (size_t)y, (size_t)width * 4);
        CVPixelBufferUnlockBaseAddress(pb, 0);
    }
    qt_image_free(&img);
    return pb;
}

static CMSampleBufferRef audio_buffer(const struct audio *a, uint32_t first, uint32_t count)
{
    AudioStreamBasicDescription asbd = {0};
    asbd.mSampleRate = a->rate;
    asbd.mFormatID = kAudioFormatLinearPCM;
    asbd.mFormatFlags = kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked;
    asbd.mChannelsPerFrame = (UInt32)a->channels;
    asbd.mBitsPerChannel = 16;
    asbd.mFramesPerPacket = 1;
    asbd.mBytesPerFrame = asbd.mBytesPerPacket = 2 * (UInt32)a->channels;
    CMAudioFormatDescriptionRef format = NULL;
    if (CMAudioFormatDescriptionCreate(NULL, &asbd, 0, NULL, 0, NULL, NULL, &format)) return NULL;
    size_t bytes = (size_t)count * asbd.mBytesPerFrame;
    CMBlockBufferRef block = NULL;
    CMSampleBufferRef sample = NULL;
    if (!CMBlockBufferCreateWithMemoryBlock(NULL, NULL, bytes, NULL, NULL, 0, bytes, 0, &block)) {
        CMBlockBufferReplaceDataBytes(a->samples + (size_t)first * (size_t)a->channels, block, 0, bytes);
        CMAudioSampleBufferCreateReadyWithPacketDescriptions(
            NULL, block, format, count, CMTimeMake(first, (int32_t)lround(a->rate)), NULL, &sample);
        CFRelease(block);
    }
    CFRelease(format);
    return sample;
}

struct export_source {
    uint32_t type, scale, property, data, refcon;
};

struct exporter {
    uint32_t type;
    uint32_t image_type;
    int video, sound;
    struct qt_dv_settings dv;
    int high_resolution_audio;
    int32_t text_settings, text_fraction;
    uint32_t progress, refcon;
    struct qt_compression comp;
    uint32_t saved;
    struct export_source sources[16];
    uint32_t nsources;
};

struct feed {
    const int16_t *data;
    uint32_t frames, at;
};

static OSStatus feed_input(AudioConverterRef converter, UInt32 *packets, AudioBufferList *list,
                           AudioStreamPacketDescription **descriptions, void *refcon)
{
    struct feed *f = refcon;
    uint32_t left = f->frames - f->at;
    if (*packets > left) *packets = left;
    list->mBuffers[0].mData = (void *)(f->data + 2 * (size_t)f->at);
    list->mBuffers[0].mDataByteSize = *packets * 4;
    list->mBuffers[0].mNumberChannels = 2;
    f->at += *packets;
    return noErr;
}

int16_t *qt_render_audio48(struct qt_movie *m, struct qt_track *only, int64_t start, int64_t duration, uint32_t frames)
{
    struct audio a;
    int16_t *out = calloc((size_t)frames * 2 + 2, 2);
    if (!render_audio(m, only, start, duration, &a)) return out;
    int16_t *stereo = qt_remix(a.samples, a.frames, a.channels, 2);
    free(a.samples);
    if (fabs(a.rate - 48000) < 0.5) {
        memcpy(out, stereo, (size_t)(a.frames < frames ? a.frames : frames) * 4);
        free(stereo);
        return out;
    }
    AudioStreamBasicDescription in = {0}, to = {0};
    in.mFormatID = to.mFormatID = kAudioFormatLinearPCM;
    in.mFormatFlags = to.mFormatFlags = kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked;
    in.mChannelsPerFrame = to.mChannelsPerFrame = 2;
    in.mBitsPerChannel = to.mBitsPerChannel = 16;
    in.mFramesPerPacket = to.mFramesPerPacket = 1;
    in.mBytesPerFrame = to.mBytesPerFrame = in.mBytesPerPacket = to.mBytesPerPacket = 4;
    in.mSampleRate = a.rate;
    to.mSampleRate = 48000;
    AudioConverterRef converter = NULL;
    if (!AudioConverterNew(&in, &to, &converter)) {
        UInt32 quality = kAudioConverterQuality_High;
        AudioConverterSetProperty(converter, kAudioConverterSampleRateConverterQuality, sizeof(quality), &quality);
        struct feed f = {stereo, a.frames, 0};
        struct audio_ahead ahead = {0};
        uint32_t done = 0;
        while (done < frames) {
            UInt32 n = frames - done;
            AudioBufferList list;
            list.mNumberBuffers = 1;
            list.mBuffers[0].mNumberChannels = 2;
            list.mBuffers[0].mDataByteSize = n * 4;
            list.mBuffers[0].mData = out + 2 * (size_t)done;
            if (audio_fill(converter, &ahead, feed_input, &f, &n, &list, NULL) || !n) break;
            done += n;
        }
        audio_ahead_drop(&ahead);
        AudioConverterDispose(converter);
    }
    free(stereo);
    return out;
}

static int32_t export_av_to(struct qt_movie *m, const struct exporter *s, struct qt_track *only, int64_t start,
                            int64_t duration, const char *path, NSString *file_type, NSString *codec);
int qt_vt_can_encode(uint32_t type, int width, int height);

static AVAssetWriterInput *video_input(NSString *codec, int width, int height, const struct qt_compression *c, double fps)
{
    NSMutableDictionary *properties = [NSMutableDictionary dictionary];
    if ([codec isEqualToString:AVVideoCodecTypeH264]) properties[AVVideoAllowFrameReorderingKey] = @NO;
    if (c->data_rate) properties[AVVideoAverageBitRateKey] = @((double)c->data_rate * 8);
    if (c->key_rate > 0) properties[AVVideoMaxKeyFrameIntervalKey] = @(c->key_rate);
    if (fps > 0) properties[AVVideoExpectedSourceFrameRateKey] = @(fps);
    for (int attempt = 0; attempt < 2; ++attempt) {
        @try {
            NSMutableDictionary *settings =
                [NSMutableDictionary dictionaryWithDictionary:@{AVVideoCodecKey : codec, AVVideoWidthKey : @(width), AVVideoHeightKey : @(height)}];
            if (attempt == 0 && [properties count]) settings[AVVideoCompressionPropertiesKey] = properties;
            return [AVAssetWriterInput assetWriterInputWithMediaType:AVMediaTypeVideo outputSettings:settings];
        } @catch (NSException *exception) {
        }
    }
    return nil;
}

static int32_t remux(const char *from, const char *path, NSString *file_type)
{
    @autoreleasepool {
        AVURLAsset *asset = [AVURLAsset URLAssetWithURL:[NSURL fileURLWithPath:[NSString stringWithUTF8String:from]] options:nil];
        AVAssetExportSession *session = [AVAssetExportSession exportSessionWithAsset:asset
                                                                          presetName:AVAssetExportPresetPassthrough];
        if (!session || ![[session supportedFileTypes] containsObject:file_type]) return noExportProcAvailableErr;
        unlink(path);
        session.outputURL = [NSURL fileURLWithPath:[NSString stringWithUTF8String:path]];
        session.outputFileType = file_type;
        dispatch_semaphore_t done = dispatch_semaphore_create(0);
        [session exportAsynchronouslyWithCompletionHandler:^{
          dispatch_semaphore_signal(done);
        }];
        dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 300 * NSEC_PER_SEC));
        dispatch_release(done);
        return session.status == AVAssetExportSessionStatusCompleted ? noErr : ioErr;
    }
}

static int32_t export_av(struct qt_movie *m, const struct exporter *s, struct qt_track *only, int64_t start,
                         int64_t duration, const char *path, NSString *file_type)
{
    const struct qt_compression *c = &s->comp;
    int h263 = c->has_video && c->codec == QT_FOURCC('h', '2', '6', '3') && qt_vt_can_encode(c->codec, 176, 144);
    char temp[PATH_MAX];
    if (h263) {
        snprintf(temp, sizeof(temp), "%s.s32-%d.mov", path, getpid());
        int32_t err = export_av_to(m, s, only, start, duration, temp, AVFileTypeQuickTimeMovie, @"h263");
        if (!err) err = remux(temp, path, file_type);
        unlink(temp);
        return err;
    }
    return export_av_to(m, s, only, start, duration, path, file_type, AVVideoCodecTypeH264);
}

static int32_t export_av_to(struct qt_movie *m, const struct exporter *s, struct qt_track *only, int64_t start,
                            int64_t duration, const char *path, NSString *file_type, NSString *codec)
{
    @autoreleasepool {
        const struct qt_compression *c = &s->comp;
        unlink(path);
        NSError *error = nil;
        AVAssetWriter *writer =
            [AVAssetWriter assetWriterWithURL:[NSURL fileURLWithPath:[NSString stringWithUTF8String:path]]
                                     fileType:file_type
                                        error:&error];
        if (!writer) return ioErr;
        int32_t natural[4];
        qt_movie_natural_bounds(m, natural);
        int width = c->width > 0 ? c->width : (int)lround((natural[2] - natural[0]) / 65536.0);
        int height = c->height > 0 ? c->height : (int)lround((natural[3] - natural[1]) / 65536.0);
        width = (width + 1) / 2 * 2;
        height = (height + 1) / 2 * 2;
        double fps = qt_export_frame_rate(m, c->frame_rate);
        AVAssetWriterInput *video = nil, *sound = nil;
        AVAssetWriterInputPixelBufferAdaptor *adaptor = nil;
        int only_sound = only && only->media && only->media->type == SoundMediaType;
        if (s->video && !only_sound && has_video(m) && width > 0 && height > 0) {
            video = video_input(codec, width, height, c, fps);
            video.expectsMediaDataInRealTime = NO;
            adaptor = video ? [AVAssetWriterInputPixelBufferAdaptor
                                  assetWriterInputPixelBufferAdaptorWithAssetWriterInput:video
                                                             sourcePixelBufferAttributes:@{
                                                                 (id)kCVPixelBufferPixelFormatTypeKey : @(kCVPixelFormatType_32ARGB)
                                                             }]
                            : nil;
            if (video && [writer canAddInput:video])
                [writer addInput:video];
            else
                video = nil;
        }
        struct audio a = {0};
        if (s->sound && (!only || only_sound) && render_audio(m, only, start, duration, &a) && a.frames) {
            double rate = c->rate >= 8000 && c->rate <= 48000 ? c->rate : a.rate >= 8000 && a.rate <= 48000 ? a.rate : 44100;
            int channels = c->channels > 0 ? c->channels : a.channels;
            remix_audio(&a, channels <= 2 ? channels : 2);
            @try {
                sound = [AVAssetWriterInput assetWriterInputWithMediaType:AVMediaTypeAudio
                                                           outputSettings:@{
                                                               AVFormatIDKey : @(kAudioFormatMPEG4AAC),
                                                               AVSampleRateKey : @(rate),
                                                               AVNumberOfChannelsKey : @(a.channels),
                                                           }];
            } @catch (NSException *exception) {
                sound = nil;
            }
            sound.expectsMediaDataInRealTime = NO;
            if (sound && [writer canAddInput:sound])
                [writer addInput:sound];
            else
                sound = nil;
        }
        if ((!video && !sound) || ![writer startWriting]) {
            free(a.samples);
            return video || sound ? ioErr : noExportProcAvailableErr;
        }
        [writer startSessionAtSourceTime:kCMTimeZero];
        int64_t end = start + duration, k = 0, t = start;
        uint32_t f = 0;
        int video_left = video != nil, sound_left = sound != nil, idle = 0;
        while ((video_left || sound_left) && writer.status == AVAssetWriterStatusWriting && idle < 120000) {
            double video_at = video_left ? (double)(t - start) / m->scale : INFINITY;
            double sound_at = sound_left ? f / a.rate : INFINITY;
            int video_ready = video_left && [video isReadyForMoreMediaData];
            int sound_ready = sound_left && [sound isReadyForMoreMediaData];
            if (!video_ready && !sound_ready) {
                usleep(500);
                ++idle;
                continue;
            }
            idle = 0;
            if (video_ready && (video_at <= sound_at || !sound_ready)) {
                CVPixelBufferRef pb = frame_buffer(m, t, width, height);
                if (pb) [adaptor appendPixelBuffer:pb withPresentationTime:CMTimeMake(t - start, m->scale)];
                if (pb) CVPixelBufferRelease(pb);
                int64_t next = fps > 0 ? start + (int64_t)llround((double)(++k) * m->scale / fps) : next_frame(m, t, end);
                if (fps > 0 && (double)(end - next) < m->scale / fps / 2) next = end;
                t = next > t ? next : end;
                if (t >= end) {
                    [video markAsFinished];
                    video_left = 0;
                }
            } else {
                CMSampleBufferRef sample = audio_buffer(&a, f, a.frames - f < 4096 ? a.frames - f : 4096);
                if (sample) [sound appendSampleBuffer:sample];
                if (sample) CFRelease(sample);
                f += 4096;
                if (f >= a.frames) {
                    [sound markAsFinished];
                    sound_left = 0;
                }
            }
        }
        free(a.samples);
        [writer endSessionAtSourceTime:CMTimeMake(duration, m->scale)];
        dispatch_semaphore_t done = dispatch_semaphore_create(0);
        [writer finishWritingWithCompletionHandler:^{
          dispatch_semaphore_signal(done);
        }];
        dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 120 * NSEC_PER_SEC));
        dispatch_release(done);
        return writer.status == AVAssetWriterStatusCompleted ? noErr : ioErr;
    }
}

static const struct {
    uint32_t type;
    const char *uti;
    const char *extension;
} image_formats[] = {
    {QT_FOURCC('P', 'N', 'G', 'f'), "public.png", "png"},
    {QT_FOURCC('J', 'P', 'E', 'G'), "public.jpeg", "jpg"},
    {QT_FOURCC('T', 'I', 'F', 'F'), "public.tiff", "tif"},
    {QT_FOURCC('B', 'M', 'P', 'f'), "com.microsoft.bmp", "bmp"},
    {QT_FOURCC('G', 'I', 'F', 'f'), "com.compuserve.gif", "gif"},
};

static size_t image_format(uint32_t type)
{
    for (size_t k = 0; k < sizeof(image_formats) / sizeof(image_formats[0]); ++k)
        if (image_formats[k].type == type) return k;
    return 0;
}

static int32_t export_images(struct qt_movie *m, uint32_t image_type, int64_t start, int64_t duration, const char *path)
{
    if (!has_video(m)) return noExportProcAvailableErr;
    size_t format = image_format(image_type);
    char base[PATH_MAX];
    snprintf(base, sizeof(base), "%s", path);
    char *dot = strrchr(base, '.'), *slash = strrchr(base, '/');
    if (dot && (!slash || dot > slash)) *dot = 0;
    int index = 1;
    int32_t err = noErr;
    int64_t end = start + duration;
    for (int64_t t = start; t < end && !err; t = next_frame(m, t, end), ++index) {
        struct qt_image img;
        if (qt_movie_frame(m, t, 0, 0, &img)) continue;
        size_t size = 0;
        uint8_t *bytes = qt_imageio_encode(&img, image_formats[format].uti, 0.9, 0, 72, &size);
        qt_image_free(&img);
        char name[PATH_MAX + 32];
        snprintf(name, sizeof(name), "%s %04d.%s", base, index, image_formats[format].extension);
        FILE *f = bytes ? fopen(name, "wb") : NULL;
        if (!f || fwrite(bytes, 1, size, f) != size) err = ioErr;
        if (f) fclose(f);
        free(bytes);
    }
    return err;
}

static int32_t flatten_to(struct qt_movie *m, struct qt_track *only, int64_t start, int64_t duration, const char *path,
                          int video, int sound)
{
    struct qt_movie *part = qt_movie_new(1);
    const uint32_t settings[] = {m->handle, part->handle};
    tb("_CopyMovieSettings", settings, 2);
    const uint32_t args[] = {m->handle, part->handle, (uint32_t)start, (uint32_t)duration, 0};
    int32_t err = (int32_t)tb("_InsertMovieSegment", args, 5);
    for (int k = part->ntracks - 1; !err && k >= 0; --k) {
        struct qt_track *t = part->tracks[k];
        int drop = t->media && only && only->media && t->media->type != only->media->type;
        if (t->media && !video && qt_media_visual(t->media->type)) drop = 1;
        if (t->media && !sound && t->media->type == SoundMediaType) drop = 1;
        if (drop) {
            uint32_t h = t->handle;
            tb("_DisposeMovieTrack", &h, 1);
        }
    }
    if (!err) {
        uint32_t ref = qt_dataref_for_path(path);
        const uint32_t flat[] = {part->handle, 1u | 1u << 6, ref, kAliasRef, QT_FOURCC('T', 'V', 'O', 'D'),
                                 (uint32_t)-1, 1u << 31};
        uint32_t result = tb("_FlattenMovieDataToDataRef", flat, 7);
        err = qt_last_error();
        if (result) tb("_DisposeMovie", &result, 1);
        s32_handle_dispose(ref);
    }
    qt_movie_dispose(part);
    return err;
}

static struct qt_track *text_track(struct qt_movie *m, struct qt_track *only)
{
    for (int k = 0; k < m->ntracks; ++k) {
        struct qt_track *t = m->tracks[k];
        if ((!only || t == only) && t->enabled && t->media && t->media->type == QT_FOURCC('t', 'e', 'x', 't')) return t;
    }
    return NULL;
}

static int32_t export_text(struct qt_movie *m, struct qt_track *only, int64_t start, int64_t duration, const char *path)
{
    struct qt_track *t = text_track(m, only);
    if (!t) return noExportProcAvailableErr;
    FILE *file = fopen(path, "wb");
    if (!file) return ioErr;
    int64_t shown = -1;
    for (int64_t at = start, end = start + duration; at < end; at = next_frame(m, at, end)) {
        double when = qt_track_media_time(t, at);
        int64_t from = -1;
        uint32_t length = 0;
        uint8_t *words = when < 0 ? NULL : qt_text_words(t, (int64_t)when, &from, &length);
        if (words && from != shown) {
            fwrite(words, 1, length, file);
            fputc('\r', file);
        }
        shown = from;
        free(words);
    }
    return fclose(file) ? ioErr : noErr;
}

static int32_t export_kind(const struct exporter *s, struct qt_movie *m, struct qt_track *only, int64_t start,
                           int64_t duration, const char *path)
{
    switch (s->type) {
    case QT_FOURCC('d', 'v', 'c', '!'): {
        struct qt_dv_settings dv = s->dv;
        dv.video = s->video;
        dv.sound = s->sound;
        return qt_dv_export(m, only, start, duration, path, &dv);
    }
    case QT_FOURCC('M', 'o', 'o', 'V'): {
        if (s->comp.has_video || s->comp.has_sound) {
            struct qt_compression c = s->comp;
            c.video = s->video;
            c.sound = s->sound;
            return qt_recompress(m, only, start, duration, path, &c);
        }
        return flatten_to(m, only, start, duration, path, s->video, s->sound);
    }
    case QT_FOURCC('A', 'I', 'F', 'F'):
    case QT_FOURCC('W', 'A', 'V', 'E'): {
        struct audio a;
        if (!s->sound || !render_audio(m, only, start, duration, &a)) return noExportProcAvailableErr;
        int32_t err = write_pcm_file(path, &a, s->type == QT_FOURCC('W', 'A', 'V', 'E'));
        free(a.samples);
        return err;
    }
    case QT_FOURCC('m', 'p', 'g', '4'): return export_av(m, s, only, start, duration, path, AVFileTypeMPEG4);
    case QT_FOURCC('M', '4', 'V', ' '): return export_av(m, s, only, start, duration, path, AVFileTypeAppleM4V);
    case QT_FOURCC('3', 'g', 'p', 'p'): return export_av(m, s, only, start, duration, path, AVFileType3GPP);
    case QT_FOURCC('T', 'E', 'X', 'T'): return export_text(m, only, start, duration, path);
    case kImageSequence: return export_images(m, s->image_type, start, duration, path);
    }
    return noExportProcAvailableErr;
}

static int32_t export_with(const struct exporter *s, struct qt_movie *m, struct qt_track *only, int64_t start,
                           int64_t duration, const char *path)
{
    if (duration <= 0) duration = qt_movie_duration(m) - start;
    if (duration <= 0) return invalidDuration;
    uint32_t proc = m->progress_proc, refcon = m->progress_refcon;
    if (s->progress) {
        m->progress_proc = s->progress;
        m->progress_refcon = s->refcon;
    }
    int32_t err = noErr;
    if (qt_movie_progress(m, movieProgressOpen, progressOpExportMovie, 0)) err = userCanceledErr;
    else err = export_kind(s, m, only, start, duration, path);
    if (!err && s->type != QT_FOURCC('d', 'v', 'c', '!') &&
        qt_movie_progress(m, movieProgressUpdatePercent, progressOpExportMovie, 0x10000))
        err = userCanceledErr;
    qt_movie_progress(m, movieProgressClose, progressOpExportMovie, err ? 0 : 0x10000);
    m->progress_proc = proc;
    m->progress_refcon = refcon;
    return err;
}

static const struct {
    uint32_t type;
    uint32_t extension;
    uint32_t source;
    const char *name;
} export_types[] = {
    {QT_FOURCC('M', 'o', 'o', 'V'), QT_FOURCC('m', 'o', 'v', ' '), 0, "Movie"},
    {QT_FOURCC('A', 'I', 'F', 'F'), QT_FOURCC('a', 'i', 'f', ' '), SoundMediaType, "AIFF"},
    {QT_FOURCC('W', 'A', 'V', 'E'), QT_FOURCC('w', 'a', 'v', ' '), SoundMediaType, "Wave"},
    {QT_FOURCC('m', 'p', 'g', '4'), QT_FOURCC('m', 'p', '4', ' '), 0, "MPEG-4"},
    {QT_FOURCC('M', '4', 'V', ' '), QT_FOURCC('m', '4', 'v', ' '), 0, "MPEG-4 Video"},
    {QT_FOURCC('3', 'g', 'p', 'p'), QT_FOURCC('3', 'g', 'p', ' '), 0, "3G"},
    {kImageSequence, QT_FOURCC('p', 'n', 'g', ' '), VideoMediaType, "Image Sequence"},
    {QT_FOURCC('d', 'v', 'c', '!'), QT_FOURCC('d', 'v', ' ', ' '), 0, "DV Stream"},
    {QT_FOURCC('T', 'E', 'X', 'T'), QT_FOURCC('t', 'x', 't', ' '), QT_FOURCC('t', 'e', 'x', 't'), "Text"},
};

static int export_index(uint32_t type)
{
    for (size_t k = 0; k < sizeof(export_types) / sizeof(export_types[0]); ++k)
        if (export_types[k].type == type) return (int)k;
    return 0;
}

int qt_export_known(uint32_t type)
{
    for (size_t k = 0; k < sizeof(export_types) / sizeof(export_types[0]); ++k)
        if (export_types[k].type == type) return 1;
    return 0;
}

int32_t qt_export_path(struct qt_movie *m, uint32_t type, struct qt_track *only, int64_t start, int64_t duration,
                       const char *path)
{
    if (!qt_export_known(type)) return noExportProcAvailableErr;
    struct exporter s = {type, QT_FOURCC('P', 'N', 'G', 'f'), 1, 1, {1, 1, 1, 1, QT_FOURCC('d', 'v', ' ', ' '), 0}, 0, 0, 0, 0, 0, {0}, 0, {{0}}, 0};
    return export_with(&s, m, only, start, duration, path);
}

static void put_setting(uint32_t container, uint32_t type, const void *value, uint32_t size)
{
    uint32_t slot = gcalloc(1, size + 4);
    memcpy(g2h(slot), value, size);
    const uint32_t insert[] = {container, 0, type, 1, 0, size, slot, 0};
    tb("_QTInsertChild", insert, 8);
    gfree(slot);
}

static int get_setting(uint32_t container, uint32_t type, void *value, uint32_t size)
{
    const uint32_t find[] = {container, 0, type, 1, 0};
    uint32_t atom = tb("_QTFindChildByID", find, 5);
    if (!atom) return 0;
    uint32_t slot = gcalloc(1, size + 4);
    const uint32_t copy[] = {container, atom, 0, size, slot + 4, slot};
    int ok = !(int32_t)tb("_QTCopyAtomDataToPtr", copy, 6) && gr32(slot) == size;
    if (ok) memcpy(value, g2h(slot + 4), size);
    gfree(slot);
    return ok;
}

static int32_t export_property(struct exporter *s, int16_t selector, const uint32_t *a)
{
    int *field = NULL;
    unsigned bit = 0;
    if (a[0] == kQTPropertyClass_MovieExporter && a[1] == kHighResolutionAudio && s->type != QT_FOURCC('d', 'v', 'c', '!') &&
        s->type != kImageSequence)
        field = &s->high_resolution_audio;
    else if (s->type == QT_FOURCC('d', 'v', 'c', '!') && a[0] == kQTPropertyClass_DVCompressor)
        bit = a[1] == kDVCompressorPropertyID_AspectRatio16x9   ? QT_DV_WIDE
              : a[1] == kDVCompressorPropertyID_ProgressiveScan ? QT_DV_PROGRESSIVE
                                                                : 0;
    if (!field && !bit) return kQTPropertyNotSupportedErr;
    if (selector == kQTGetComponentPropertyInfoSelect) {
        if (a[2]) gw32(a[2], QT_FOURCC('b', 'o', 'o', 'l'));
        if (a[3]) gw32(a[3], 1);
        if (a[4]) gw32(a[4], 3);
        return noErr;
    }
    if (!a[3] || a[2] < 1) return paramErr;
    if (selector == kQTGetComponentPropertySelect) {
        gw8(a[3], (uint8_t)(field ? *field != 0 : (s->dv.dv & bit) != 0));
        if (a[4]) gw32(a[4], 1);
        return noErr;
    }
    int on = gr8(a[3]) != 0;
    if (field) *field = on;
    else s->dv.dv = on ? s->dv.dv | bit : s->dv.dv & ~bit;
    return noErr;
}

static int32_t gather(struct qt_movie *m, const struct export_source *from, uint32_t id)
{
    uint32_t cell = gcalloc(1, 56), width = 0, height = 0;
    int64_t end = -1;
    if (from->property) {
        uint32_t ask[] = {from->refcon, id, QT_FOURCC('d', 'u', 'r', 'a'), cell};
        if (!(int16_t)cpu_call(from->property, ask, 4) && gr32(cell + 8))
            end = (int64_t)llround((double)(int64_t)gr64(cell) * from->scale / gr32(cell + 8));
        if (qt_media_visual(from->type)) {
            ask[2] = QT_FOURCC('w', 'd', 't', 'h');
            if (!(int16_t)cpu_call(from->property, ask, 4)) width = gr32(cell);
            ask[2] = QT_FOURCC('h', 'e', 'g', 't');
            if (!(int16_t)cpu_call(from->property, ask, 4)) height = gr32(cell);
        }
    }
    uint32_t block = s32_handle_new(4, 1), track = 0, media = 0, desc = 0;
    gw32(gr32(block), s32_handle_new(0, 0));
    int32_t err = noErr;
    int64_t at = 0;
    while (!err && (end < 0 || at < end)) {
        memset(g2h(cell), 0, 56);
        gw32(cell, 56);
        gw32(cell + 4, id);
        gw32(cell + 8, from->scale);
        gw32(cell + 12, (uint32_t)at);
        gw32(cell + 16, (uint32_t)at);
        gw32(cell + 28, desc);
        gw32(cell + 40, qt_media_visual(from->type) ? 1 : 4096);
        const uint32_t ask[] = {from->refcon, cell};
        err = (int16_t)cpu_call(from->data, ask, 2);
        if (err) break;
        uint32_t data = gr32(cell + 20), size = gr32(cell + 24), count = gr32(cell + 44), each = gr32(cell + 48);
        desc = gr32(cell + 28);
        int64_t next = (int32_t)gr32(cell + 16) + (int64_t)count * (int32_t)each;
        if (!data || !desc || next <= at) break;
        if (!track) {
            if (qt_media_visual(from->type) && (!width || !height)) {
                width = (uint32_t)gr16(gr32(desc) + 32) << 16;
                height = (uint32_t)gr16(gr32(desc) + 34) << 16;
            }
            const uint32_t new_track[] = {m->handle, width, height, 256};
            track = tb("_NewMovieTrack", new_track, 4);
            const uint32_t new_media[] = {track, from->type, from->scale, block, QT_FOURCC('h', 'n', 'd', 'l')};
            media = track ? tb("_NewTrackMedia", new_media, 5) : 0;
            if (!media) {
                err = qt_last_error() ? qt_last_error() : paramErr;
                break;
            }
            tb("_BeginMediaEdits", &media, 1);
        }
        uint32_t h = qt_handle_from(g2h(data), size);
        const uint32_t add[] = {media, h, 0, size, each, desc, count, gr32(cell + 52), 0};
        err = (int16_t)tb("_AddMediaSample", add, 9);
        s32_handle_dispose(h);
        at = next;
    }
    if (err == eofErr) err = noErr;
    if (media) {
        tb("_EndMediaEdits", &media, 1);
        const uint32_t insert[] = {track, 0, 0, (uint32_t)(end >= 0 && end < at ? end : at), 0x10000};
        if (!err) err = (int16_t)tb("_InsertMediaIntoTrack", insert, 5);
    }
    s32_handle_dispose(block);
    gfree(cell);
    return err;
}

static int32_t export_sources(struct exporter *s, const char *path)
{
    if (!s->nsources) return paramErr;
    struct qt_movie *m = qt_movie_new(1);
    int32_t err = noErr;
    for (uint32_t k = 0; !err && k < s->nsources; ++k) err = gather(m, &s->sources[k], k + 1);
    if (!err) err = export_with(s, m, NULL, 0, qt_movie_duration(m), path);
    qt_movie_dispose(m);
    return err;
}

static int32_t export_component(struct qt_instance *self, int16_t selector, const uint32_t *args, unsigned words)
{
    struct exporter *s = self->state;
    uint32_t a[9] = {0};
    for (unsigned k = 0; k < words && k < 9; ++k) a[k] = args[k];
    switch (selector) {
    case kComponentOpenSelect: {
        uint32_t desc[5];
        qt_instance_description(self, desc);
        s = calloc(1, sizeof(*s));
        s->type = desc[1];
        s->image_type = QT_FOURCC('P', 'N', 'G', 'f');
        s->video = s->sound = 1;
        s->dv.ntsc = s->dv.locked = 1;
        s->dv.format = QT_FOURCC('d', 'v', ' ', ' ');
        self->state = s;
        return noErr;
    }
    case kComponentCloseSelect:
        if (s && s->saved) s32_handle_dispose(s->saved);
        free(s);
        self->state = NULL;
        return noErr;
    case kComponentVersionSelect: return 0x00070000;
    case kComponentTargetSelect: return noErr;
    case kComponentCanDoSelect:
        return words &&
               ((int16_t)a[0] <= 0 || ((int16_t)a[0] >= 0x0080 && (int16_t)a[0] < 0x0091 && (int16_t)a[0] != 0x0083) ||
                (s && s->type == QT_FOURCC('T', 'E', 'X', 'T') && (int16_t)a[0] >= 0x0100 && (int16_t)a[0] <= 0x0104));
    }
    if (!s) return badComponentInstance;
    char path[PATH_MAX];
    if (selector >= 0x0100 && selector <= 0x0104) {
        if (s->type != QT_FOURCC('T', 'E', 'X', 'T')) return badComponentSelector;
        if (selector == 0x0102) s->text_fraction = (int32_t)a[0];
        else if (selector == 0x0104) s->text_settings = (int32_t)a[0];
        else if (!a[0]) return paramErr;
        else if (selector == 0x0100) memset(g2h(a[0]), 0, 44);
        else gw32(a[0], (uint32_t)(selector == 0x0101 ? s->text_fraction : s->text_settings));
        return noErr;
    }
    switch (selector) {
    case 0x0081:
    case 0x0088: {
        int is_ref = selector == 0x0088;
        int ok = is_ref ? qt_dataref_path(a[0], a[1], path, sizeof(path)) : qt_fsspec_path(a[0], path, sizeof(path));
        if (!ok) return is_ref ? couldNotResolveDataRef : fnfErr;
        struct qt_movie *m = qt_movie_of(a[is_ref ? 2 : 1]);
        if (!m) return invalidMovie;
        return export_with(s, m, qt_track_of(a[is_ref ? 3 : 2]), (int32_t)a[is_ref ? 4 : 3], (int32_t)a[is_ref ? 5 : 4],
                           path);
    }
    case 0x0089:
        return qt_dataref_path(a[0], a[1], path, sizeof(path)) ? export_sources(s, path) : couldNotResolveDataRef;
    case 0x008a:
        if (!a[4] || !a[0] || (int32_t)a[1] <= 0 || s->nsources == sizeof(s->sources) / sizeof(s->sources[0])) return paramErr;
        s->sources[s->nsources++] = (struct export_source){a[0], a[1], a[3], a[4], a[5]};
        if (a[2]) gw32(a[2], s->nsources);
        return noErr;
    case 0x0080: {
        struct qt_movie *m = qt_movie_of(a[1]);
        if (!m) return invalidMovie;
        if (!a[0]) return paramErr;
        char temp[PATH_MAX];
        const char *dir = getenv("TMPDIR");
        snprintf(temp, sizeof(temp), "%s/s32-export-%d-%p", dir && *dir ? dir : "/tmp", getpid(), (void *)s);
        int32_t err = s->type == kImageSequence
                          ? noExportProcAvailableErr
                          : export_with(s, m, qt_track_of(a[2]), (int32_t)a[3], (int32_t)a[4], temp);
        if (!err) {
            NSData *data = [NSData dataWithContentsOfFile:[NSString stringWithUTF8String:temp]];
            err = data ? qt_handle_set(a[0], [data bytes], (uint32_t)[data length]) : ioErr;
        }
        unlink(temp);
        return err;
    }
    case 0x0084:
        s->progress = a[0] == (uint32_t)-1 ? 0 : a[0];
        s->refcon = a[1];
        return noErr;
    case 0x0085: return noErr;
    case 0x0086:
        if (a[4]) gw8(a[4], 0);
        return noErr;
    case 0x0087:
        if (a[0]) gw32(a[0], QT_FOURCC('T', 'V', 'O', 'D'));
        return noErr;
    case 0x008b: {
        struct qt_movie *m = qt_movie_of(a[0]);
        int ok = m != NULL;
        uint32_t need = export_types[export_index(s->type)].source;
        if (ok && need == SoundMediaType) ok = sound_track(m, qt_track_of(a[1])) != NULL;
        if (ok && need == VideoMediaType) ok = has_video(m);
        if (ok && need == QT_FOURCC('t', 'e', 'x', 't')) ok = text_track(m, qt_track_of(a[1])) != NULL;
        if (a[2]) gw8(a[2], (uint8_t)ok);
        return noErr;
    }
    case 0x008c: {
        if (!a[0]) return paramErr;
        uint32_t slot = gcalloc(1, 4);
        int32_t err = (int32_t)tb("_QTNewAtomContainer", &slot, 1);
        uint32_t container = gr32(slot);
        gfree(slot);
        if (!err && s->saved) {
            const uint32_t dispose = container;
            tb("_QTDisposeAtomContainer", &dispose, 1);
            container = qt_handle_from(qt_handle_data(s->saved), s32_handle_size(s->saved));
        } else if (!err) {
            uint8_t video = (uint8_t)s->video, sound = (uint8_t)s->sound, image[4];
            put_setting(container, kEnableVideo, &video, 1);
            put_setting(container, kEnableSound, &sound, 1);
            if (s->type == kImageSequence) {
                qt_put32(image, s->image_type);
                put_setting(container, kImageType, image, 4);
            }
            if (s->type == QT_FOURCC('d', 'v', 'c', '!')) {
                uint8_t ntsc = (uint8_t)s->dv.ntsc, locked = (uint8_t)s->dv.locked;
                put_setting(container, kDVExportNTSC, &ntsc, 1);
                put_setting(container, kDVExportLockedAudio, &locked, 1);
                qt_put32(image, s->dv.format);
                put_setting(container, kDVExportDVFormat, image, 4);
            }
        }
        gw32(a[0], err ? 0 : container);
        return err;
    }
    case 0x008d: {
        if (!a[0]) return paramErr;
        uint8_t flag, image[4];
        struct qt_compression c = {0};
        c.video = s->video;
        c.sound = s->sound;
        qt_compression_read(a[0], &c);
        s->video = c.video;
        s->sound = c.sound;
        if (s->type == QT_FOURCC('M', 'o', 'o', 'V') || s->type == QT_FOURCC('m', 'p', 'g', '4') ||
            s->type == QT_FOURCC('M', '4', 'V', ' ') || s->type == QT_FOURCC('3', 'g', 'p', 'p')) {
            s->comp = c;
            if (s->saved) s32_handle_dispose(s->saved);
            s->saved = c.has_video || c.has_sound ? qt_handle_from(qt_handle_data(a[0]), s32_handle_size(a[0])) : 0;
        }
        if (get_setting(a[0], kImageType, image, 4)) s->image_type = image_formats[image_format(qt_be32(image))].type;
        if (get_setting(a[0], kDVExportNTSC, &flag, 1)) s->dv.ntsc = flag != 0;
        if (get_setting(a[0], kDVExportLockedAudio, &flag, 1)) s->dv.locked = flag != 0;
        if (get_setting(a[0], kDVExportDVFormat, image, 4))
            s->dv.format = qt_be32(image) == QT_FOURCC('d', 'v', 'p', ' ') ? QT_FOURCC('d', 'v', 'p', ' ')
                                                                           : QT_FOURCC('d', 'v', ' ', ' ');
        return noErr;
    }
    case 0x008e:
        if (a[0]) {
            uint32_t ext = export_types[export_index(s->type)].extension;
            if (s->type == kImageSequence) {
                const char *e = image_formats[image_format(s->image_type)].extension;
                ext = QT_FOURCC(e[0], e[1], e[2], ' ');
            }
            gw32(a[0], ext);
        }
        return noErr;
    case 0x008f:
        if (a[0]) {
            const char *name = export_types[export_index(s->type)].name;
            size_t n = strlen(name);
            gw8(a[0], (uint8_t)n);
            memcpy(g2h(a[0] + 1), name, n);
        }
        return noErr;
    case 0x0090:
        if (a[0]) gw32(a[0], export_types[export_index(s->type)].source);
        return noErr;
    case kQTGetComponentPropertyInfoSelect:
    case kQTGetComponentPropertySelect:
    case kQTSetComponentPropertySelect: return export_property(s, selector, a);
    }
    return badComponentSelector;
}

int32_t qt_convert_movie(uint32_t component, struct qt_movie *m, struct qt_track *only, const char *path)
{
    struct qt_instance *i = qt_instance_is(component, export_component) ? qt_instance_of(component) : NULL;
    struct exporter *s = i ? i->state : NULL;
    if (!s || (s->type != QT_FOURCC('M', 'o', 'o', 'V') && s->type != QT_FOURCC('d', 'v', 'c', '!'))) return 1;
    struct exporter copy = *s;
    if (s->type == QT_FOURCC('d', 'v', 'c', '!')) {
        int pal = !s->dv.ntsc;
        copy.type = QT_FOURCC('M', 'o', 'o', 'V');
        memset(&copy.comp, 0, sizeof(copy.comp));
        copy.comp.has_video = copy.comp.has_sound = 1;
        copy.comp.codec = !pal ? QT_FOURCC('d', 'v', 'c', ' ')
                          : s->dv.format == QT_FOURCC('d', 'v', 'p', ' ') ? QT_FOURCC('d', 'v', 'p', 'p')
                                                                          : QT_FOURCC('d', 'v', 'c', 'p');
        copy.comp.width = 720;
        copy.comp.height = pal ? 576 : 480;
        copy.comp.frame_rate = pal ? 25 << 16 : (int32_t)lround(30000.0 / 1001 * 65536);
        copy.comp.quality = codecNormalQuality;
        copy.comp.depth = 24;
        copy.comp.sound_format = QT_FOURCC('t', 'w', 'o', 's');
        copy.comp.rate = 48000;
        copy.comp.channels = 2;
        copy.comp.bits = 16;
        copy.comp.dv = s->dv.dv;
    }
    return export_with(&copy, m, only, 0, qt_movie_duration(m), path);
}

static uint32_t sound_base(uint32_t desc)
{
    uint32_t size = s32_handle_size(desc), p = gr32(desc);
    if (size < 36 || !p) return 0;
    int16_t version = (int16_t)gr16(p + 16);
    uint32_t base = version == 1 ? 52 : version == 2 ? (size >= 40 && gr32(p + 36) >= 72 ? gr32(p + 36) : 72) : 36;
    return base <= size ? base : 0;
}

static uint32_t sound_end(uint32_t desc)
{
    uint32_t size = s32_handle_size(desc), declared = gr32(gr32(desc));
    return declared >= sound_base(desc) && declared <= size ? declared : size;
}

static uint32_t sound_extension(uint32_t desc, uint32_t type, uint32_t *size)
{
    uint32_t base = sound_base(desc), end = sound_end(desc), p = gr32(desc);
    for (uint32_t at = base; base && at + 8 <= end;) {
        uint32_t n = qt_be32(g2h(p + at));
        if (n < 8 || at + n > end) break;
        if (qt_be32(g2h(p + at + 4)) == type) {
            *size = n;
            return at;
        }
        at += n;
    }
    return 0;
}

BRIDGE(b_AddSoundDescriptionExtension)
{
    uint32_t desc = A(c, 0), ext = A(c, 1);
    uint32_t base = desc ? sound_base(desc) : 0;
    if (!base || !ext) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (base == 36) {
        uint32_t total = s32_handle_size(desc), end = sound_end(desc);
        if (s32_handle_resize(desc, total + 16)) {
            R32(c, (uint32_t)memFullErr);
            return;
        }
        uint32_t at = gr32(desc);
        memmove(g2h(at + 52), g2h(at + 36), total - 36);
        memset(g2h(at + 36), 0, 16);
        gw16(at + 16, 1);
        gw32(at, end + 16);
    }
    uint32_t end = sound_end(desc), n = s32_handle_size(ext);
    if (s32_handle_resize(desc, end + 8 + n)) {
        R32(c, (uint32_t)memFullErr);
        return;
    }
    uint8_t *p = g2h(gr32(desc) + end);
    qt_put32(p, 8 + n);
    qt_put32(p + 4, A(c, 2));
    if (n) memcpy(p + 8, qt_handle_data(ext), n);
    gw32(gr32(desc), end + 8 + n);
    R32(c, noErr);
}

BRIDGE(b_GetSoundDescriptionExtension)
{
    uint32_t size = 0, at = A(c, 0) ? sound_extension(A(c, 0), A(c, 2), &size) : 0;
    if (A(c, 1)) gw32(A(c, 1), at ? qt_handle_from(g2h(gr32(A(c, 0)) + at + 8), size - 8) : 0);
    R32(c, at ? noErr : (uint32_t)codecExtensionNotFoundErr);
}

BRIDGE(b_RemoveSoundDescriptionExtension)
{
    uint32_t desc = A(c, 0), size = 0, removed = 0, at;
    while (desc && (at = sound_extension(desc, A(c, 1), &size))) {
        uint32_t total = s32_handle_size(desc), end = sound_end(desc), p = gr32(desc);
        memmove(g2h(p + at), g2h(p + at + size), total - at - size);
        gw32(p, end - size);
        s32_handle_resize(desc, total - size);
        ++removed;
    }
    R32(c, removed ? noErr : (uint32_t)codecExtensionNotFoundErr);
}

static const struct bridge_def defs[] = {
    BFN("_GetMovieImporterForDataRef", b_GetMovieImporterForDataRef),
    BFN("_AddSoundDescriptionExtension", b_AddSoundDescriptionExtension),
    BFN("_GetSoundDescriptionExtension", b_GetSoundDescriptionExtension),
    BFN("_RemoveSoundDescriptionExtension", b_RemoveSoundDescriptionExtension),
};

void qt_mediaio_init(void)
{
    const uint32_t appl = QT_FOURCC('a', 'p', 'p', 'l');
    for (size_t k = 0; k < sizeof(import_types) / sizeof(import_types[0]); ++k)
        importers[k] = qt_register_builtin(MovieImportType, import_types[k], appl,
                                           canMovieImportFiles | canMovieImportDataReferences, "Movie Importer",
                                           "Imports files into movies", import_component);
    for (size_t k = 0; k < sizeof(export_types) / sizeof(export_types[0]); ++k)
        qt_register_builtin(MovieExportType, export_types[k].type, appl,
                            canMovieExportFiles | canMovieExportFromProcedures | canMovieExportValidateMovie, export_types[k].name,
                            export_types[k].name, export_component);
}

void qt_mediaio_register(void) { bridge_register(defs, sizeof(defs) / sizeof(defs[0])); }
