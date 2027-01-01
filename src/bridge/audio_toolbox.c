#include "audio.h"
#include "audio_fill.h"
#include "carbon_files.h"
#include "cf.h"
#include "handles.h"
#include "../log.h"

#include <AudioToolbox/AudioFileComponent.h>
#include <limits.h>
#include <stdlib.h>
#include <unistd.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

#define FOURCC(a, b, c, d) (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | ((uint32_t)(c) << 8) | (uint32_t)(d))

enum {
    CONVERTER_MAGIC = 0x61636e76,
    FILE_MAGIC = 0x6166696c,
    EXTFILE_MAGIC = 0x65786166,
};

struct converter {
    uint32_t magic;
    AudioConverterRef host;
    uint32_t handle;
    int owned;
    AudioStreamBasicDescription in;
    AudioStreamBasicDescription out;
    uint32_t proc;
    uint32_t user;
    uint32_t cells;
    struct gabl input;
    uint32_t pending_data;
    uint32_t pending_size;
    OSStatus pending_status;
    struct audio_ahead ahead;
    struct converter *next;
};

static pthread_mutex_t converters_lock = PTHREAD_MUTEX_INITIALIZER;
static struct converter *converters;

static struct converter *converter_of(uint32_t handle)
{
    struct converter *c = handle_host(handle);
    return c && c->magic == CONVERTER_MAGIC ? c : NULL;
}

static void refresh_formats(struct converter *k)
{
    audio_ahead_drop(&k->ahead);
    UInt32 size = sizeof(k->in);
    AudioConverterGetProperty(k->host, kAudioConverterCurrentInputStreamDescription, &size, &k->in);
    size = sizeof(k->out);
    AudioConverterGetProperty(k->host, kAudioConverterCurrentOutputStreamDescription, &size, &k->out);
}

static struct converter *wrap_converter(AudioConverterRef host, int owned)
{
    pthread_mutex_lock(&converters_lock);
    for (struct converter *k = converters; k; k = k->next) {
        if (k->host == host && k->magic == CONVERTER_MAGIC) {
            pthread_mutex_unlock(&converters_lock);
            return k;
        }
    }
    struct converter *k = calloc(1, sizeof(*k));
    if (k) {
        k->magic = CONVERTER_MAGIC;
        k->host = host;
        k->owned = owned;
        k->cells = gcalloc(1, 16);
        k->handle = handle_for_opaque(k);
        k->next = converters;
        converters = k;
    }
    pthread_mutex_unlock(&converters_lock);
    if (k) refresh_formats(k);
    return k;
}

static void unwrap_converter(struct converter *k)
{
    pthread_mutex_lock(&converters_lock);
    for (struct converter **p = &converters; *p; p = &(*p)->next) {
        if (*p == k) {
            *p = k->next;
            break;
        }
    }
    pthread_mutex_unlock(&converters_lock);
    handle_drop(k->handle);
    k->magic = 0;
    audio_ahead_drop(&k->ahead);
    gabl_free(&k->input);
    gfree(k->cells);
    free(k);
}

/* GarageBand 3 leaves the channels of its AAC format at 0 and means those of the source, which today is an error */
static void fill_channels(const AudioStreamBasicDescription *in, AudioStreamBasicDescription *out)
{
    if (!out->mChannelsPerFrame && out->mFormatID != kAudioFormatLinearPCM) out->mChannelsPerFrame = in->mChannelsPerFrame;
}

BRIDGE(b_AudioConverterNew)
{
    AudioStreamBasicDescription in, out;
    memcpy(&in, AP(c, 0), sizeof(in));
    memcpy(&out, AP(c, 1), sizeof(out));
    fill_channels(&in, &out);
    AudioConverterRef host = NULL;
    OSStatus s = AudioConverterNew(&in, &out, &host);
    struct converter *k = s ? NULL : wrap_converter(host, 1);
    if (A(c, 2)) gw32(A(c, 2), k ? k->handle : 0);
    if (audio_trace()) audio_log("AudioConverterNew %.0f->%.0f Hz -> 0x%08x (%d)", in.mSampleRate, out.mSampleRate,
                                 k ? k->handle : 0, (int)s);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioConverterNewSpecific)
{
    AudioStreamBasicDescription in, out;
    memcpy(&in, AP(c, 0), sizeof(in));
    memcpy(&out, AP(c, 1), sizeof(out));
    UInt32 count = A(c, 2);
    AudioClassDescription *classes = calloc(count ? count : 1, sizeof(*classes));
    if (!classes) {
        R32(c, (uint32_t)kAudio_MemFullError);
        return;
    }
    memcpy(classes, AP(c, 3), count * sizeof(*classes));
    fill_channels(&in, &out);
    AudioConverterRef host = NULL;
    OSStatus s = AudioConverterNewSpecific(&in, &out, count, classes, &host);
    free(classes);
    struct converter *k = s ? NULL : wrap_converter(host, 1);
    if (A(c, 4)) gw32(A(c, 4), k ? k->handle : 0);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioConverterDispose)
{
    struct converter *k = converter_of(A(c, 0));
    if (!k) {
        R32(c, (uint32_t)kAudio_ParamError);
        return;
    }
    OSStatus s = k->owned ? AudioConverterDispose(k->host) : noErr;
    unwrap_converter(k);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioConverterReset)
{
    struct converter *k = converter_of(A(c, 0));
    if (k) {
        k->pending_size = 0;
        k->pending_data = 0;
        audio_ahead_drop(&k->ahead);
    }
    R32(c, k ? (uint32_t)AudioConverterReset(k->host) : (uint32_t)kAudio_ParamError);
}

static int converter_cf_property(AudioConverterPropertyID id)
{
    return id == kAudioConverterPropertySettings;
}

static int converter_layout_property(AudioConverterPropertyID id)
{
    return id == kAudioConverterInputChannelLayout || id == kAudioConverterOutputChannelLayout;
}

static UInt32 trimmed_layout(const AudioChannelLayout *layout, UInt32 size)
{
    UInt32 empty = offsetof(AudioChannelLayout, mChannelDescriptions);
    return size > empty && !layout->mNumberChannelDescriptions ? empty : size;
}

static UInt32 converter_layout_size(AudioConverterRef host, AudioConverterPropertyID id, UInt32 size)
{
    AudioChannelLayout *layout = calloc(1, size);
    UInt32 got = size;
    if (layout && !AudioConverterGetProperty(host, id, &got, layout)) size = trimmed_layout(layout, got);
    free(layout);
    return size;
}

BRIDGE(b_AudioConverterGetPropertyInfo)
{
    struct converter *k = converter_of(A(c, 0));
    if (!k) {
        R32(c, (uint32_t)kAudio_ParamError);
        return;
    }
    UInt32 size = 0;
    Boolean writable = 0;
    OSStatus s = AudioConverterGetPropertyInfo(k->host, A(c, 1), &size, &writable);
    if (!s && converter_cf_property(A(c, 1))) size = 4;
    if (converter_layout_property(A(c, 1))) {
        if (!s) size = converter_layout_size(k->host, A(c, 1), size);
        if (s && A(c, 2)) gw32(A(c, 2), 0);
        if (s && A(c, 3)) gw8(A(c, 3), 1);
    }
    if (!s && A(c, 2)) gw32(A(c, 2), size);
    if (!s && A(c, 3)) gw8(A(c, 3), writable);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioConverterGetProperty)
{
    struct converter *k = converter_of(A(c, 0));
    if (!k) {
        R32(c, (uint32_t)kAudio_ParamError);
        return;
    }
    OSStatus s;
    if (converter_cf_property(A(c, 1))) {
        CFTypeRef value = NULL;
        UInt32 size = sizeof(value);
        s = AudioConverterGetProperty(k->host, A(c, 1), &size, &value);
        if (!s) {
            gw32(A(c, 3), audio_guest_cf(value));
            gw32(A(c, 2), 4);
        }
    } else {
        UInt32 size = gr32(A(c, 2));
        s = AudioConverterGetProperty(k->host, A(c, 1), &size, AP(c, 3));
        if (converter_layout_property(A(c, 1))) size = s ? 0 : trimmed_layout(AP(c, 3), size);
        if (!s || converter_layout_property(A(c, 1))) gw32(A(c, 2), size);
    }
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioConverterSetProperty)
{
    struct converter *k = converter_of(A(c, 0));
    if (!k) {
        R32(c, (uint32_t)kAudio_ParamError);
        return;
    }
    OSStatus s;
    if (converter_cf_property(A(c, 1))) {
        CFTypeRef value = audio_host_cf(gr32(A(c, 3)));
        s = AudioConverterSetProperty(k->host, A(c, 1), sizeof(value), &value);
    } else {
        s = AudioConverterSetProperty(k->host, A(c, 1), A(c, 2), AP(c, 3));
    }
    if (!s) refresh_formats(k);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioConverterConvertBuffer)
{
    struct converter *k = converter_of(A(c, 0));
    if (!k) {
        R32(c, (uint32_t)kAudio_ParamError);
        return;
    }
    UInt32 size = gr32(A(c, 3));
    OSStatus s = AudioConverterConvertBuffer(k->host, A(c, 1), AP(c, 2), &size, AP(c, 4));
    gw32(A(c, 3), size);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioConverterConvertComplexBuffer)
{
    struct converter *k = converter_of(A(c, 0));
    if (!k) {
        R32(c, (uint32_t)kAudio_ParamError);
        return;
    }
    struct habl in, out;
    AudioBufferList *hin = habl_from_guest(&in, A(c, 2));
    AudioBufferList *hout = habl_from_guest(&out, A(c, 3));
    OSStatus s = AudioConverterConvertComplexBuffer(k->host, A(c, 1), hin, hout);
    habl_to_guest(&out, A(c, 3), NULL);
    habl_free(&in);
    habl_free(&out);
    R32(c, (uint32_t)s);
}

static OSStatus complex_input(AudioConverterRef converter, UInt32 *packets, AudioBufferList *io,
                              AudioStreamPacketDescription **descriptions, void *refcon)
{
    struct converter *k = refcon;
    AudioBufferList empty = {io->mNumberBuffers, {{0, 0, NULL}}};
    uint32_t list = gabl_from_host(&k->input, io->mNumberBuffers ? io : &empty, 0);
    for (UInt32 i = 0; i < k->input.count; ++i) {
        gw32(list + G_ABL_HEADER + i * 12 + 4, 0);
        gw32(list + G_ABL_HEADER + i * 12 + 8, 0);
    }
    gw32(k->cells, *packets);
    gw32(k->cells + 4, 0);
    uint32_t args[5] = {k->handle, k->cells, list, descriptions ? k->cells + 4 : 0, k->user};
    OSStatus s = (OSStatus)audio_guest_call(k->proc, args, 5);
    *packets = gr32(k->cells);
    for (UInt32 i = 0; i < io->mNumberBuffers && i < k->input.count; ++i) {
        struct g_audio_buffer gb;
        memcpy(&gb, g2h(list + G_ABL_HEADER + i * 12), sizeof(gb));
        io->mBuffers[i].mNumberChannels = gb.channels;
        io->mBuffers[i].mDataByteSize = gb.size;
        io->mBuffers[i].mData = gp(gb.data);
    }
    if (descriptions) *descriptions = gp(gr32(k->cells + 4));
    return s;
}

BRIDGE(b_AudioConverterFillComplexBuffer)
{
    struct converter *k = converter_of(A(c, 0));
    if (!k) {
        R32(c, (uint32_t)kAudio_ParamError);
        return;
    }
    uint32_t saved_proc = k->proc, saved_user = k->user;
    k->proc = A(c, 1);
    k->user = A(c, 2);
    UInt32 packets = gr32(A(c, 3));
    struct habl out;
    AudioBufferList *hout = habl_from_guest(&out, A(c, 4));
    OSStatus s = audio_fill(k->host, &k->ahead, complex_input, k, &packets, hout, AP(c, 5));
    habl_to_guest(&out, A(c, 4), NULL);
    habl_free(&out);
    gw32(A(c, 3), packets);
    k->proc = saved_proc;
    k->user = saved_user;
    R32(c, (uint32_t)s);
}

static OSStatus simple_input(AudioConverterRef converter, UInt32 *packets, AudioBufferList *io,
                             AudioStreamPacketDescription **descriptions, void *refcon)
{
    struct converter *k = refcon;
    uint32_t per = k->in.mBytesPerPacket ? k->in.mBytesPerPacket : 1;
    if (!k->pending_size) {
        if (k->pending_status) return k->pending_status;
        gw32(k->cells, *packets * per);
        gw32(k->cells + 4, 0);
        uint32_t args[4] = {k->handle, k->cells, k->cells + 4, k->user};
        OSStatus s = (OSStatus)audio_guest_call(k->proc, args, 4);
        k->pending_size = gr32(k->cells);
        k->pending_data = gr32(k->cells + 4);
        if (s && !k->pending_size) {
            *packets = 0;
            return s;
        }
        k->pending_status = s;
        if (!k->pending_size || !k->pending_data) {
            k->pending_size = 0;
            *packets = 0;
            io->mBuffers[0].mDataByteSize = 0;
            return noErr;
        }
    }
    uint32_t available = k->pending_size / per;
    if (!available) {
        k->pending_size = 0;
        *packets = 0;
        return noErr;
    }
    if (*packets > available) *packets = available;
    uint32_t bytes = *packets * per;
    io->mNumberBuffers = 1;
    io->mBuffers[0].mNumberChannels = k->in.mChannelsPerFrame;
    io->mBuffers[0].mDataByteSize = bytes;
    io->mBuffers[0].mData = g2h(k->pending_data);
    k->pending_data += bytes;
    k->pending_size -= bytes;
    if (descriptions) *descriptions = NULL;
    return noErr;
}

BRIDGE(b_AudioConverterFillBuffer)
{
    struct converter *k = converter_of(A(c, 0));
    if (!k) {
        R32(c, (uint32_t)kAudio_ParamError);
        return;
    }
    k->proc = A(c, 1);
    k->user = A(c, 2);
    k->pending_status = noErr;
    UInt32 bytes = gr32(A(c, 3));
    uint32_t per = k->out.mBytesPerPacket ? k->out.mBytesPerPacket : 1;
    UInt32 packets = bytes / per;
    AudioBufferList out = {1, {{k->out.mChannelsPerFrame, packets * per, AP(c, 4)}}};
    OSStatus s = audio_fill(k->host, &k->ahead, simple_input, k, &packets, &out, NULL);
    if (s == k->pending_status) s = k->pending_status;
    k->pending_status = noErr;
    gw32(A(c, 3), packets * per);
    R32(c, (uint32_t)s);
}

struct afile {
    uint32_t magic;
    AudioFileID host;
    uint32_t handle;
    uint32_t client;
    uint32_t read;
    uint32_t write;
    uint32_t get_size;
    uint32_t set_size;
    uint32_t cells;
    uint32_t scratch;
    uint32_t scratch_size;
};

struct extfile {
    uint32_t magic;
    ExtAudioFileRef host;
    uint32_t handle;
    struct afile *wrapped, *inner;
};

static struct afile *afile_of(uint32_t handle)
{
    struct afile *f = handle_host(handle);
    return f && f->magic == FILE_MAGIC ? f : NULL;
}

AudioFileID s32_audio_file_host(uint32_t handle)
{
    struct afile *f = handle ? afile_of(handle) : NULL;
    return f ? f->host : NULL;
}

static struct extfile *extfile_of(uint32_t handle)
{
    struct extfile *f = handle_host(handle);
    return f && f->magic == EXTFILE_MAGIC ? f : NULL;
}

static struct afile *new_afile(void)
{
    struct afile *f = calloc(1, sizeof(*f));
    if (!f) return NULL;
    f->magic = FILE_MAGIC;
    f->cells = gcalloc(1, 16);
    f->handle = handle_for_opaque(f);
    return f;
}

static void free_afile(struct afile *f)
{
    handle_drop(f->handle);
    f->magic = 0;
    if (f->scratch) gfree(f->scratch);
    gfree(f->cells);
    free(f);
}

static uint32_t file_scratch(struct afile *f, uint32_t size)
{
    if (f->scratch && f->scratch_size >= size) return f->scratch;
    if (f->scratch) gfree(f->scratch);
    f->scratch_size = (size + 4095) & ~4095u;
    f->scratch = gmalloc(f->scratch_size ? f->scratch_size : 4096);
    return f->scratch;
}

static uint32_t finish_open(OSStatus s, AudioFileID host, struct afile *f)
{
    if (s) {
        if (f) free_afile(f);
        return 0;
    }
    if (!f) f = new_afile();
    if (!f) {
        AudioFileClose(host);
        return 0;
    }
    f->host = host;
    return f->handle;
}

static CFURLRef url_for_fsref(uint32_t fsref)
{
    const char *path = fsref ? s32_fsref_path(fsref) : NULL;
    if (!path) return NULL;
    return CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, (CFIndex)strlen(path), false);
}

static OSStatus open_error(OSStatus s, CFURLRef url)
{
    if (s != kAudioFileUnspecifiedError || !url) return s;
    char path[PATH_MAX];
    if (!CFURLGetFileSystemRepresentation(url, true, (UInt8 *)path, sizeof(path))) return s;
    return access(path, F_OK) ? kAudio_FileNotFoundError : s;
}

static OSStatus create_error(OSStatus s) { return s == kAudioFileUnspecifiedError ? kAudioFilePermissionsError : s; }

BRIDGE(b_AudioFileOpenURL)
{
    CFURLRef url = audio_host_cf(A(c, 0));
    AudioFileID host = NULL;
    OSStatus s = url ? open_error(AudioFileOpenURL(url, (AudioFilePermissions)(int8_t)A(c, 1), A(c, 2), &host), url)
                     : (OSStatus)kAudio_FileNotFoundError;
    uint32_t handle = finish_open(s, host, NULL);
    if (A(c, 3)) gw32(A(c, 3), handle);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioFileOpen)
{
    CFURLRef url = url_for_fsref(A(c, 0));
    AudioFileID host = NULL;
    OSStatus s = url ? open_error(AudioFileOpenURL(url, (AudioFilePermissions)(int8_t)A(c, 1), A(c, 2), &host), url)
                     : (OSStatus)kAudio_FileNotFoundError;
    if (url) CFRelease(url);
    uint32_t handle = finish_open(s, host, NULL);
    if (A(c, 3)) gw32(A(c, 3), handle);
    R32(c, (uint32_t)s);
}

static OSStatus file_read(void *client, SInt64 position, UInt32 count, void *buffer, UInt32 *actual)
{
    struct afile *f = client;
    uint32_t scratch = file_scratch(f, count);
    if (!scratch) return kAudio_MemFullError;
    gw32(f->cells, 0);
    uint32_t args[6] = {f->client, (uint32_t)position, (uint32_t)((uint64_t)position >> 32), count, scratch, f->cells};
    OSStatus s = (OSStatus)audio_guest_call(f->read, args, 6);
    uint32_t got = gr32(f->cells);
    if (got > count) got = count;
    memcpy(buffer, g2h(scratch), got);
    *actual = got;
    return s;
}

static OSStatus file_write(void *client, SInt64 position, UInt32 count, const void *buffer, UInt32 *actual)
{
    struct afile *f = client;
    if (!f->write) return kAudioFileOperationNotSupportedError;
    uint32_t scratch = file_scratch(f, count);
    if (!scratch) return kAudio_MemFullError;
    memcpy(g2h(scratch), buffer, count);
    gw32(f->cells, 0);
    uint32_t args[6] = {f->client, (uint32_t)position, (uint32_t)((uint64_t)position >> 32), count, scratch, f->cells};
    OSStatus s = (OSStatus)audio_guest_call(f->write, args, 6);
    *actual = gr32(f->cells);
    return s;
}

static SInt64 file_get_size(void *client)
{
    struct afile *f = client;
    uint32_t args[1] = {f->client};
    return (SInt64)audio_guest_call(f->get_size, args, 1);
}

static OSStatus file_set_size(void *client, SInt64 size)
{
    struct afile *f = client;
    if (!f->set_size) return kAudioFileOperationNotSupportedError;
    uint32_t args[3] = {f->client, (uint32_t)size, (uint32_t)((uint64_t)size >> 32)};
    return (OSStatus)audio_guest_call(f->set_size, args, 3);
}

BRIDGE(b_AudioFileOpenWithCallbacks)
{
    struct afile *f = new_afile();
    if (!f) {
        R32(c, (uint32_t)kAudio_MemFullError);
        return;
    }
    f->client = A(c, 0);
    f->read = A(c, 1);
    f->write = A(c, 2);
    f->get_size = A(c, 3);
    f->set_size = A(c, 4);
    AudioFileID host = NULL;
    OSStatus s = AudioFileOpenWithCallbacks(f, file_read, f->write ? file_write : NULL, file_get_size,
                                            f->set_size ? file_set_size : NULL, A(c, 5), &host);
    uint32_t handle = finish_open(s, host, f);
    if (A(c, 6)) gw32(A(c, 6), handle);
    if (audio_trace()) audio_log("AudioFileOpenWithCallbacks -> 0x%08x (%d)", handle, (int)s);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioFileClose)
{
    struct afile *f = afile_of(A(c, 0));
    if (!f) {
        R32(c, (uint32_t)kAudioFileNotOpenError);
        return;
    }
    OSStatus s = AudioFileClose(f->host);
    free_afile(f);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioFileReadBytes)
{
    struct afile *f = afile_of(A(c, 0));
    if (!f) {
        R32(c, (uint32_t)kAudio_ParamError);
        return;
    }
    UInt32 bytes = gr32(A(c, 4));
    OSStatus s = AudioFileReadBytes(f->host, (Boolean)A(c, 1), AQ(c, 2), &bytes, AP(c, 5));
    gw32(A(c, 4), bytes);
    R32(c, (uint32_t)s);
}

static void read_packets(struct gcall *c, int data)
{
    struct afile *f = afile_of(A(c, 0));
    if (!f) {
        R32(c, (uint32_t)kAudio_ParamError);
        return;
    }
    UInt32 bytes = A(c, 2) ? gr32(A(c, 2)) : 0;
    UInt32 packets = gr32(A(c, 6));
    OSStatus s;
    if (data) {
        s = AudioFileReadPacketData(f->host, (Boolean)A(c, 1), &bytes, AP(c, 3), AQ(c, 4), &packets, AP(c, 7));
    } else {
        s = AudioFileReadPackets(f->host, (Boolean)A(c, 1), &bytes, AP(c, 3), AQ(c, 4), &packets, AP(c, 7));
    }
    if (A(c, 2)) gw32(A(c, 2), bytes);
    gw32(A(c, 6), packets);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioFileReadPackets) { read_packets(c, 0); }
BRIDGE(b_AudioFileReadPacketData) { read_packets(c, 1); }

struct __attribute__((packed, aligned(4))) g_frame_packet {
    int64_t frame;
    int64_t packet;
    uint32_t offset;
};
_Static_assert(sizeof(struct g_frame_packet) == 20, "i386 AudioFramePacketTranslation");

static int file_cf_property(AudioFilePropertyID id)
{
    return id == kAudioFilePropertyInfoDictionary || id == kAudioFilePropertyAlbumArtwork;
}

static int file_frame_packet_property(AudioFilePropertyID id)
{
    return id == kAudioFilePropertyPacketToFrame || id == kAudioFilePropertyFrameToPacket;
}

struct file_api {
    OSStatus (*info)(void *object, UInt32 id, UInt32 *size, UInt32 *writable);
    OSStatus (*get)(void *object, UInt32 id, UInt32 *size, void *data);
    OSStatus (*set)(void *object, UInt32 id, UInt32 size, const void *data);
};

static OSStatus file_info(void *o, UInt32 id, UInt32 *size, UInt32 *writable)
{
    return AudioFileGetPropertyInfo(o, id, size, writable);
}

static OSStatus file_get(void *o, UInt32 id, UInt32 *size, void *data)
{
    return AudioFileGetProperty(o, id, size, data);
}

static OSStatus file_set(void *o, UInt32 id, UInt32 size, const void *data)
{
    return AudioFileSetProperty(o, id, size, data);
}

static OSStatus component_info(void *o, UInt32 id, UInt32 *size, UInt32 *writable)
{
    return AudioFileComponentGetPropertyInfo(o, id, size, writable);
}

static OSStatus component_get(void *o, UInt32 id, UInt32 *size, void *data)
{
    return AudioFileComponentGetProperty(o, id, size, data);
}

static OSStatus component_set(void *o, UInt32 id, UInt32 size, const void *data)
{
    return AudioFileComponentSetProperty(o, id, size, data);
}

static const struct file_api file_props = {file_info, file_get, file_set};
static const struct file_api component_props = {component_info, component_get, component_set};

static OSStatus property_info(const struct file_api *api, void *object, uint32_t id, uint32_t size_ptr,
                              uint32_t writable_ptr)
{
    UInt32 size = size_ptr ? gr32(size_ptr) : 0, writable = 0;
    OSStatus s = api->info(object, id, &size, &writable);
    if (s == kAudioFileBadPropertySizeError) {
        AudioChannelLayout layout;
        UInt32 room = sizeof(layout);
        int unsupported = api->get(object, id, &room, &layout) == kAudioFileUnsupportedPropertyError;
        s = unsupported ? kAudioFileUnsupportedPropertyError : kAudioFileInvalidChunkError;
        size = 0;
        writable = !unsupported;
    }
    if (!s && file_cf_property(id)) size = 4;
    if (!s && file_frame_packet_property(id)) size = sizeof(struct g_frame_packet);
    if (size_ptr) gw32(size_ptr, size);
    if (writable_ptr) gw32(writable_ptr, writable);
    return s;
}

static OSStatus property_get(const struct file_api *api, void *object, uint32_t id, uint32_t size_ptr, uint32_t out)
{
    OSStatus s;
    if (!size_ptr) return kAudio_ParamError;
    if (file_cf_property(id)) {
        CFTypeRef value = NULL;
        UInt32 size = sizeof(value);
        s = api->get(object, id, &size, &value);
        if (!s) {
            gw32(out, audio_guest_cf(value));
            gw32(size_ptr, 4);
        }
    } else if (file_frame_packet_property(id)) {
        struct g_frame_packet g;
        memcpy(&g, g2h(out), sizeof(g));
        AudioFramePacketTranslation t = {g.frame, g.packet, g.offset};
        UInt32 size = sizeof(t);
        s = api->get(object, id, &size, &t);
        if (!s) {
            g.frame = t.mFrame;
            g.packet = t.mPacket;
            g.offset = t.mFrameOffsetInPacket;
            memcpy(g2h(out), &g, sizeof(g));
            gw32(size_ptr, sizeof(g));
        }
    } else {
        UInt32 size = gr32(size_ptr);
        s = api->get(object, id, &size, gp(out));
        if (!s) gw32(size_ptr, size);
    }
    if (audio_trace()) {
        char text[16];
        audio_log("AudioFileGetProperty %s -> %d", audio_fourcc(id, text), (int)s);
    }
    return s;
}

static OSStatus property_set(const struct file_api *api, void *object, uint32_t id, uint32_t size, uint32_t data)
{
    if (file_cf_property(id)) {
        CFTypeRef value = audio_host_cf(gr32(data));
        return api->set(object, id, sizeof(value), &value);
    }
    return api->set(object, id, size, gp(data));
}

BRIDGE(b_AudioFileGetPropertyInfo)
{
    struct afile *f = afile_of(A(c, 0));
    R32(c, f ? (uint32_t)property_info(&file_props, f->host, A(c, 1), A(c, 2), A(c, 3)) : (uint32_t)kAudio_ParamError);
}

BRIDGE(b_AudioFileGetProperty)
{
    struct afile *f = afile_of(A(c, 0));
    R32(c, f ? (uint32_t)property_get(&file_props, f->host, A(c, 1), A(c, 2), A(c, 3)) : (uint32_t)kAudio_ParamError);
}

BRIDGE(b_AudioFileSetProperty)
{
    struct afile *f = afile_of(A(c, 0));
    R32(c, f ? (uint32_t)property_set(&file_props, f->host, A(c, 1), A(c, 2), A(c, 3)) : (uint32_t)kAudio_ParamError);
}

static const uint32_t global_cf_out[] = {
    FOURCC('f', 't', 'n', 'm'), FOURCC('f', 'e', 'x', 't'), FOURCC('a', 'l', 'x', 't'), FOURCC('a', 'm', 'i', 'm'),
    FOURCC('a', 'u', 't', 'i'), FOURCC('f', 'u', 't', 'i'), FOURCC('f', 'm', 'i', 'm'),
};

static const uint32_t global_cf_specifier[] = {
    FOURCC('t', 'E', 'x', 't'), FOURCC('t', 'm', 'i', 'm'), FOURCC('t', 'u', 't', 'i'),
};

static int in_list(const uint32_t *list, size_t count, uint32_t id)
{
    for (size_t k = 0; k < count; ++k) {
        if (list[k] == id) return 1;
    }
    return 0;
}

struct specifier {
    const void *data;
    UInt32 size;
    CFTypeRef cf;
};

static void make_specifier(struct specifier *sp, uint32_t id, uint32_t size, uint32_t data)
{
    if (in_list(global_cf_specifier, 3, id) && size == 4 && data) {
        sp->cf = audio_host_cf(gr32(data));
        sp->data = &sp->cf;
        sp->size = sizeof(sp->cf);
    } else {
        sp->data = gp(data);
        sp->size = size;
    }
}

enum { GLOBAL_FAST_DISPATCH = FOURCC('f', 'd', 'f', 't') };

static OSStatus global_size(AudioFileComponent component, uint32_t id, uint32_t spec_size, uint32_t spec,
                            uint32_t size_ptr)
{
    if (component && id == GLOBAL_FAST_DISPATCH) return kAudioFileUnsupportedPropertyError;
    struct specifier sp;
    make_specifier(&sp, id, spec_size, spec);
    UInt32 size = 0;
    OSStatus s = component ? AudioFileComponentGetGlobalInfoSize(component, id, sp.size, sp.data, &size)
                           : AudioFileGetGlobalInfoSize(id, sp.size, (void *)sp.data, &size);
    if (!s && in_list(global_cf_out, 7, id)) size = 4;
    if (!s && size_ptr) gw32(size_ptr, size);
    return s;
}

static OSStatus global_get(AudioFileComponent component, uint32_t id, uint32_t spec_size, uint32_t spec,
                           uint32_t size_ptr, uint32_t out)
{
    if (component && id == GLOBAL_FAST_DISPATCH) return kAudioFileUnsupportedPropertyError;
    if (!size_ptr) return kAudio_ParamError;
    struct specifier sp;
    make_specifier(&sp, id, spec_size, spec);
    OSStatus s;
    if (in_list(global_cf_out, 7, id)) {
        CFTypeRef value = NULL;
        UInt32 size = sizeof(value);
        s = component ? AudioFileComponentGetGlobalInfo(component, id, sp.size, sp.data, &size, &value)
                      : AudioFileGetGlobalInfo(id, sp.size, (void *)sp.data, &size, &value);
        if (!s) {
            gw32(out, audio_guest_cf(value));
            gw32(size_ptr, 4);
        }
    } else {
        UInt32 size = gr32(size_ptr);
        s = component ? AudioFileComponentGetGlobalInfo(component, id, sp.size, sp.data, &size, gp(out))
                      : AudioFileGetGlobalInfo(id, sp.size, (void *)sp.data, &size, gp(out));
        if (!s) gw32(size_ptr, size);
    }
    if (audio_trace()) {
        char text[16];
        audio_log("AudioFileGetGlobalInfo %s -> %d", audio_fourcc(id, text), (int)s);
    }
    return s;
}

BRIDGE(b_AudioFileGetGlobalInfoSize) { R32(c, (uint32_t)global_size(NULL, A(c, 0), A(c, 1), A(c, 2), A(c, 3))); }

BRIDGE(b_AudioFileGetGlobalInfo) { R32(c, (uint32_t)global_get(NULL, A(c, 0), A(c, 1), A(c, 2), A(c, 3), A(c, 4))); }

static uint32_t finish_ext(OSStatus s, ExtAudioFileRef host, struct afile *wrapped)
{
    if (s) return 0;
    struct extfile *e = calloc(1, sizeof(*e));
    if (!e) {
        ExtAudioFileDispose(host);
        return 0;
    }
    e->magic = EXTFILE_MAGIC;
    e->host = host;
    e->wrapped = wrapped;
    e->handle = handle_for_opaque(e);
    return e->handle;
}

BRIDGE(b_ExtAudioFileWrapAudioFileID)
{
    struct afile *f = afile_of(A(c, 0));
    ExtAudioFileRef host = NULL;
    OSStatus s = f ? ExtAudioFileWrapAudioFileID(f->host, (Boolean)A(c, 1), &host) : (OSStatus)kAudio_ParamError;
    uint32_t handle = finish_ext(s, host, f);
    if (A(c, 2)) gw32(A(c, 2), handle);
    R32(c, (uint32_t)s);
}

BRIDGE(b_ExtAudioFileOpenURL)
{
    CFURLRef url = audio_host_cf(A(c, 0));
    ExtAudioFileRef host = NULL;
    OSStatus s = url ? open_error(ExtAudioFileOpenURL(url, &host), url) : (OSStatus)kAudio_FileNotFoundError;
    uint32_t handle = finish_ext(s, host, NULL);
    if (A(c, 1)) gw32(A(c, 1), handle);
    R32(c, (uint32_t)s);
}

BRIDGE(b_ExtAudioFileOpen)
{
    CFURLRef url = url_for_fsref(A(c, 0));
    ExtAudioFileRef host = NULL;
    OSStatus s = url ? open_error(ExtAudioFileOpenURL(url, &host), url) : (OSStatus)kAudio_FileNotFoundError;
    if (url) CFRelease(url);
    uint32_t handle = finish_ext(s, host, NULL);
    if (A(c, 1)) gw32(A(c, 1), handle);
    R32(c, (uint32_t)s);
}

BRIDGE(b_ExtAudioFileDispose)
{
    struct extfile *e = extfile_of(A(c, 0));
    if (!e) {
        R32(c, (uint32_t)kAudio_ParamError);
        return;
    }
    AudioConverterRef converter = NULL;
    UInt32 size = sizeof(converter);
    if (!ExtAudioFileGetProperty(e->host, kExtAudioFileProperty_AudioConverter, &size, &converter) && converter) {
        pthread_mutex_lock(&converters_lock);
        struct converter *k = converters;
        while (k && k->host != converter) k = k->next;
        pthread_mutex_unlock(&converters_lock);
        if (k) unwrap_converter(k);
    }
    OSStatus s = ExtAudioFileDispose(e->host);
    if (e->inner) free_afile(e->inner);
    handle_drop(e->handle);
    e->magic = 0;
    free(e);
    R32(c, (uint32_t)s);
}

BRIDGE(b_ExtAudioFileRead)
{
    struct extfile *e = extfile_of(A(c, 0));
    if (!e) {
        R32(c, (uint32_t)kAudio_ParamError);
        return;
    }
    UInt32 frames = gr32(A(c, 1));
    struct habl h;
    AudioBufferList *list = habl_from_guest(&h, A(c, 2));
    OSStatus s = ExtAudioFileRead(e->host, &frames, list);
    habl_to_guest(&h, A(c, 2), NULL);
    habl_free(&h);
    gw32(A(c, 1), frames);
    R32(c, (uint32_t)s);
}

BRIDGE(b_ExtAudioFileWrite)
{
    struct extfile *e = extfile_of(A(c, 0));
    if (!e) {
        R32(c, (uint32_t)kAudio_ParamError);
        return;
    }
    struct habl h;
    AudioBufferList *list = habl_from_guest(&h, A(c, 2));
    OSStatus s = ExtAudioFileWrite(e->host, A(c, 1), list);
    habl_free(&h);
    R32(c, (uint32_t)s);
}

BRIDGE(b_ExtAudioFileSeek)
{
    struct extfile *e = extfile_of(A(c, 0));
    R32(c, e ? (uint32_t)ExtAudioFileSeek(e->host, AQ(c, 1)) : (uint32_t)kAudio_ParamError);
}

BRIDGE(b_ExtAudioFileTell)
{
    struct extfile *e = extfile_of(A(c, 0));
    if (!e) {
        R32(c, (uint32_t)kAudio_ParamError);
        return;
    }
    SInt64 frame = 0;
    OSStatus s = ExtAudioFileTell(e->host, &frame);
    if (!s) gw64(A(c, 1), (uint64_t)frame);
    R32(c, (uint32_t)s);
}

enum ext_kind { EXT_PLAIN, EXT_CF, EXT_CONVERTER, EXT_FILE, EXT_UNSUPPORTED };

static enum ext_kind ext_kind_of(ExtAudioFilePropertyID id)
{
    switch (id) {
    case kExtAudioFileProperty_ConverterConfig:
        return EXT_CF;
    case kExtAudioFileProperty_AudioConverter:
        return EXT_CONVERTER;
    case kExtAudioFileProperty_AudioFile:
        return EXT_FILE;
    case kExtAudioFileProperty_IOBuffer:
        return EXT_UNSUPPORTED;
    }
    return EXT_PLAIN;
}

BRIDGE(b_ExtAudioFileGetPropertyInfo)
{
    struct extfile *e = extfile_of(A(c, 0));
    if (!e) {
        R32(c, (uint32_t)kAudio_ParamError);
        return;
    }
    UInt32 size = 0;
    Boolean writable = 0;
    OSStatus s = ExtAudioFileGetPropertyInfo(e->host, A(c, 1), &size, &writable);
    if (!s && ext_kind_of(A(c, 1)) != EXT_PLAIN) size = 4;
    if (!s && A(c, 2)) gw32(A(c, 2), size);
    if (!s && A(c, 3)) gw8(A(c, 3), writable);
    R32(c, (uint32_t)s);
}

BRIDGE(b_ExtAudioFileGetProperty)
{
    struct extfile *e = extfile_of(A(c, 0));
    if (!e) {
        R32(c, (uint32_t)kAudio_ParamError);
        return;
    }
    ExtAudioFilePropertyID id = A(c, 1);
    enum ext_kind kind = ext_kind_of(id);
    OSStatus s;
    if (kind == EXT_UNSUPPORTED) {
        s = kAudioFileUnsupportedPropertyError;
    } else if (kind == EXT_PLAIN) {
        UInt32 size = gr32(A(c, 2));
        s = ExtAudioFileGetProperty(e->host, id, &size, AP(c, 3));
        if (!s) gw32(A(c, 2), size);
    } else {
        void *value = NULL;
        UInt32 size = sizeof(value);
        s = ExtAudioFileGetProperty(e->host, id, &size, &value);
        if (!s) {
            uint32_t guest = 0;
            if (kind == EXT_CF) {
                guest = audio_guest_cf(value);
            } else if (kind == EXT_CONVERTER && value) {
                struct converter *k = wrap_converter(value, 0);
                guest = k ? k->handle : 0;
            } else if (kind == EXT_FILE && value) {
                struct afile *f = e->wrapped && e->wrapped->host == value ? e->wrapped : e->inner;
                if (!f && (f = new_afile())) {
                    f->host = value;
                    e->inner = f;
                }
                guest = f ? f->handle : 0;
            }
            gw32(A(c, 3), guest);
            gw32(A(c, 2), 4);
        }
    }
    if (audio_trace()) {
        char text[16];
        audio_log("ExtAudioFileGetProperty %s -> %d", audio_fourcc(id, text), (int)s);
    }
    R32(c, (uint32_t)s);
}

BRIDGE(b_ExtAudioFileSetProperty)
{
    struct extfile *e = extfile_of(A(c, 0));
    if (!e) {
        R32(c, (uint32_t)kAudio_ParamError);
        return;
    }
    ExtAudioFilePropertyID id = A(c, 1);
    enum ext_kind kind = ext_kind_of(id);
    OSStatus s;
    if (kind == EXT_PLAIN) {
        s = ExtAudioFileSetProperty(e->host, id, A(c, 2), AP(c, 3));
        if (s == kAudio_ParamError && id == kExtAudioFileProperty_ClientDataFormat) s = kAudioConverterErr_FormatNotSupported;
    } else if (kind == EXT_CF) {
        CFTypeRef value = audio_host_cf(gr32(A(c, 3)));
        s = ExtAudioFileSetProperty(e->host, id, sizeof(value), &value);
    } else {
        s = kAudioFileUnsupportedPropertyError;
    }
    if (audio_trace()) {
        char text[16];
        audio_log("ExtAudioFileSetProperty %s -> %d", audio_fourcc(id, text), (int)s);
    }
    R32(c, (uint32_t)s);
}

static const uint32_t format_cf_out[] = {
    FOURCC('f', 'n', 'a', 'm'), FOURCC('l', 'o', 'n', 'm'), FOURCC('l', 's', 'n', 'm'), FOURCC('c', 'n', 'a', 'm'),
    FOURCC('c', 's', 'n', 'm'),
};

struct __attribute__((packed, aligned(4))) g_format_info {
    AudioStreamBasicDescription asbd;
    uint32_t cookie;
    uint32_t cookie_size;
};

struct __attribute__((packed, aligned(4))) g_format_list_item {
    AudioStreamBasicDescription asbd;
    uint32_t tag;
};
_Static_assert(sizeof(struct g_format_list_item) == 44, "i386 AudioFormatListItem");

static int format_info_specifier(uint32_t id)
{
    return id == kAudioFormatProperty_FormatList || id == FOURCC('o', 'f', 'l', 's');
}

static void make_format_specifier(struct specifier *sp, AudioFormatInfo *info, uint32_t id, uint32_t size,
                                  uint32_t data)
{
    if (format_info_specifier(id) && size >= sizeof(struct g_format_info) && data) {
        struct g_format_info g;
        memcpy(&g, g2h(data), sizeof(g));
        info->mASBD = g.asbd;
        info->mMagicCookie = gp(g.cookie);
        info->mMagicCookieSize = g.cookie_size;
        sp->data = info;
        sp->size = sizeof(*info);
        sp->cf = NULL;
        return;
    }
    sp->data = gp(data);
    sp->size = size;
    sp->cf = NULL;
}

BRIDGE(b_AudioFormatGetPropertyInfo)
{
    AudioFormatInfo info;
    struct specifier sp;
    make_format_specifier(&sp, &info, A(c, 0), A(c, 1), A(c, 2));
    UInt32 size = 0;
    OSStatus s = AudioFormatGetPropertyInfo(A(c, 0), sp.size, sp.data, &size);
    if (!s && in_list(format_cf_out, 5, A(c, 0))) size = 4;
    if (!s && format_info_specifier(A(c, 0))) size = size / sizeof(AudioFormatListItem) * sizeof(struct g_format_list_item);
    if (!s && A(c, 3)) gw32(A(c, 3), size);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioFormatGetProperty)
{
    AudioFormatInfo info;
    struct specifier sp;
    uint32_t id = A(c, 0);
    make_format_specifier(&sp, &info, id, A(c, 1), A(c, 2));
    OSStatus s;
    if (in_list(format_cf_out, 5, id)) {
        CFTypeRef value = NULL;
        UInt32 size = sizeof(value);
        s = AudioFormatGetProperty(id, sp.size, sp.data, &size, &value);
        if (!s) {
            gw32(A(c, 4), audio_guest_cf(value));
            gw32(A(c, 3), 4);
        }
    } else if (format_info_specifier(id)) {
        UInt32 guest_size = gr32(A(c, 3));
        UInt32 count = guest_size / sizeof(struct g_format_list_item);
        AudioFormatListItem *items = calloc(count ? count : 1, sizeof(*items));
        UInt32 size = count * sizeof(*items);
        s = items ? AudioFormatGetProperty(id, sp.size, sp.data, &size, items) : kAudio_MemFullError;
        if (!s) {
            count = size / sizeof(*items);
            for (UInt32 k = 0; k < count; ++k) {
                struct g_format_list_item g = {items[k].mASBD, items[k].mChannelLayoutTag};
                memcpy(g2h(A(c, 4) + k * sizeof(g)), &g, sizeof(g));
            }
            gw32(A(c, 3), count * sizeof(struct g_format_list_item));
        }
        free(items);
    } else {
        UInt32 size = gr32(A(c, 3));
        s = AudioFormatGetProperty(id, sp.size, sp.data, &size, AP(c, 4));
        if (!s) gw32(A(c, 3), size);
    }
    if (audio_trace()) {
        char text[16];
        audio_log("AudioFormatGetProperty %s -> %d", audio_fourcc(id, text), (int)s);
    }
    R32(c, (uint32_t)s);
}

static CFURLRef url_for_path(const char *path)
{
    return CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, (CFIndex)strlen(path), false);
}

static OSStatus child_path(uint32_t parent, uint32_t name, char *out, size_t size)
{
    const char *dir = parent ? s32_fsref_path(parent) : NULL;
    CFStringRef text = audio_host_cf(name);
    char leaf[1024];
    if (!dir) return S32_ERR_NOT_FOUND;
    if (!text || !CFStringGetFileSystemRepresentation(text, leaf, sizeof(leaf))) return kAudio_ParamError;
    s32_join(out, size, dir, leaf);
    return noErr;
}

static int exists(const char *path)
{
    struct stat st;
    return lstat(path, &st) == 0;
}

static OSStatus create_url(const char *path, uint32_t type, uint32_t format, uint32_t flags, AudioFileID *out)
{
    CFURLRef url = url_for_path(path);
    if (!url) return kAudio_ParamError;
    OSStatus s = AudioFileCreateWithURL(url, type, gp(format), flags, out);
    CFRelease(url);
    return s;
}

BRIDGE(b_AudioFileCreateWithURL)
{
    CFURLRef url = audio_host_cf(A(c, 0));
    AudioFileID host = NULL;
    OSStatus s = url ? create_error(AudioFileCreateWithURL(url, A(c, 1), AP(c, 2), A(c, 3), &host))
                     : (OSStatus)kAudio_ParamError;
    uint32_t handle = finish_open(s, host, NULL);
    if (A(c, 4)) gw32(A(c, 4), handle);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioFileCreate)
{
    char path[1024];
    AudioFileID host = NULL;
    OSStatus s = child_path(A(c, 0), A(c, 1), path, sizeof(path));
    if (!s && exists(path)) s = S32_ERR_DUPLICATE;
    if (!s) s = create_url(path, A(c, 2), A(c, 3), A(c, 4), &host);
    if (!s && A(c, 5)) s32_fsref_store(A(c, 5), path);
    uint32_t handle = finish_open(s, host, NULL);
    if (A(c, 6)) gw32(A(c, 6), handle);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioFileInitialize)
{
    const char *path = A(c, 0) ? s32_fsref_path(A(c, 0)) : NULL;
    AudioFileID host = NULL;
    OSStatus s = path ? create_url(path, A(c, 1), A(c, 2), A(c, 3) | kAudioFileFlags_EraseFile, &host)
                      : (OSStatus)S32_ERR_NOT_FOUND;
    uint32_t handle = finish_open(s, host, NULL);
    if (A(c, 4)) gw32(A(c, 4), handle);
    R32(c, (uint32_t)s);
}

static struct afile *callback_file(uint32_t client, uint32_t read, uint32_t write, uint32_t get_size,
                                   uint32_t set_size)
{
    struct afile *f = new_afile();
    if (!f) return NULL;
    f->client = client;
    f->read = read;
    f->write = write;
    f->get_size = get_size;
    f->set_size = set_size;
    return f;
}

BRIDGE(b_AudioFileInitializeWithCallbacks)
{
    struct afile *f = callback_file(A(c, 0), A(c, 1), A(c, 2), A(c, 3), A(c, 4));
    if (!f) {
        R32(c, (uint32_t)kAudio_MemFullError);
        return;
    }
    AudioFileID host = NULL;
    OSStatus s = AudioFileInitializeWithCallbacks(f, f->read ? file_read : NULL, f->write ? file_write : NULL,
                                                  f->get_size ? file_get_size : NULL,
                                                  f->set_size ? file_set_size : NULL, A(c, 5), AP(c, 6), A(c, 7),
                                                  &host);
    uint32_t handle = finish_open(s, host, f);
    if (A(c, 8)) gw32(A(c, 8), handle);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioFileWriteBytes)
{
    struct afile *f = afile_of(A(c, 0));
    if (!f || !A(c, 4)) {
        R32(c, (uint32_t)kAudio_ParamError);
        return;
    }
    UInt32 bytes = gr32(A(c, 4));
    OSStatus s = AudioFileWriteBytes(f->host, (Boolean)A(c, 1), AQ(c, 2), &bytes, AP(c, 5));
    gw32(A(c, 4), bytes);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioFileWritePackets)
{
    struct afile *f = afile_of(A(c, 0));
    if (!f || !A(c, 6)) {
        R32(c, (uint32_t)kAudio_ParamError);
        return;
    }
    UInt32 packets = gr32(A(c, 6));
    OSStatus s = AudioFileWritePackets(f->host, (Boolean)A(c, 1), A(c, 2), AP(c, 3), AQ(c, 4), &packets, AP(c, 7));
    gw32(A(c, 6), packets);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioFileOptimize)
{
    struct afile *f = afile_of(A(c, 0));
    R32(c, f ? (uint32_t)AudioFileOptimize(f->host) : (uint32_t)kAudio_ParamError);
}

BRIDGE(b_AudioFileCountUserData)
{
    struct afile *f = afile_of(A(c, 0));
    UInt32 count = 0;
    OSStatus s = f ? AudioFileCountUserData(f->host, A(c, 1), &count) : (OSStatus)kAudio_ParamError;
    if (!s && A(c, 2)) gw32(A(c, 2), count);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioFileGetUserDataSize)
{
    struct afile *f = afile_of(A(c, 0));
    UInt32 size = 0;
    OSStatus s = f ? AudioFileGetUserDataSize(f->host, A(c, 1), A(c, 2), &size) : (OSStatus)kAudio_ParamError;
    if (!s && A(c, 3)) gw32(A(c, 3), size);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioFileGetUserData)
{
    struct afile *f = afile_of(A(c, 0));
    if (!f || !A(c, 3)) {
        R32(c, (uint32_t)kAudio_ParamError);
        return;
    }
    UInt32 size = gr32(A(c, 3));
    OSStatus s = AudioFileGetUserData(f->host, A(c, 1), A(c, 2), &size, AP(c, 4));
    if (!s) gw32(A(c, 3), size);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioFileSetUserData)
{
    struct afile *f = afile_of(A(c, 0));
    R32(c, f ? (uint32_t)AudioFileSetUserData(f->host, A(c, 1), A(c, 2), A(c, 3), AP(c, 4))
             : (uint32_t)kAudio_ParamError);
}

BRIDGE(b_AudioFileRemoveUserData)
{
    struct afile *f = afile_of(A(c, 0));
    R32(c, f ? (uint32_t)AudioFileRemoveUserData(f->host, A(c, 1), A(c, 2)) : (uint32_t)kAudio_ParamError);
}

BRIDGE(b_ExtAudioFileCreateWithURL)
{
    CFURLRef url = audio_host_cf(A(c, 0));
    ExtAudioFileRef host = NULL;
    OSStatus s = url ? create_error(ExtAudioFileCreateWithURL(url, A(c, 1), AP(c, 2), AP(c, 3), A(c, 4), &host))
                     : (OSStatus)kAudio_ParamError;
    uint32_t handle = finish_ext(s, host, NULL);
    if (A(c, 5)) gw32(A(c, 5), handle);
    R32(c, (uint32_t)s);
}

BRIDGE(b_ExtAudioFileCreateNew)
{
    char path[1024];
    ExtAudioFileRef host = NULL;
    OSStatus s = child_path(A(c, 0), A(c, 1), path, sizeof(path));
    if (!s && exists(path)) s = S32_ERR_DUPLICATE;
    if (!s) {
        CFURLRef url = url_for_path(path);
        s = url ? ExtAudioFileCreateWithURL(url, A(c, 2), AP(c, 3), AP(c, 4), 0, &host) : (OSStatus)kAudio_ParamError;
        if (url) CFRelease(url);
    }
    uint32_t handle = finish_ext(s, host, NULL);
    if (A(c, 5)) gw32(A(c, 5), handle);
    R32(c, (uint32_t)s);
}

BRIDGE(b_ExtAudioFileWriteAsync)
{
    struct extfile *e = extfile_of(A(c, 0));
    if (!e) {
        R32(c, (uint32_t)kAudio_ParamError);
        return;
    }
    struct habl h;
    AudioBufferList *list = habl_from_guest(&h, A(c, 2));
    OSStatus s = ExtAudioFileWriteAsync(e->host, A(c, 1), list);
    habl_free(&h);
    R32(c, (uint32_t)s);
}

BRIDGE(b_GetNameFromSoundBank)
{
    const char *path = A(c, 0) ? s32_fsref_path(A(c, 0)) : NULL;
    if (!path) {
        R32(c, (uint32_t)S32_ERR_NOT_FOUND);
        return;
    }
    CFURLRef url = url_for_path(path);
    CFStringRef name = NULL;
    OSStatus s = url ? CopyNameFromSoundBank(url, &name) : (OSStatus)kAudio_ParamError;
    if (url) CFRelease(url);
    if (A(c, 1)) gw32(A(c, 1), !s && name ? cf_give(name) : 0);
    R32(c, (uint32_t)s);
}

struct stream {
    uint32_t magic;
    AudioFileStreamID host;
    uint32_t handle;
    uint32_t client, listener, packets;
    uint32_t flags_cell;
    uint32_t data, data_size;
    uint32_t descs, descs_count;
    struct stream *next;
};

enum { STREAM_MAGIC = 0x6166736d };

static pthread_mutex_t streams_lock = PTHREAD_MUTEX_INITIALIZER;
static struct stream *streams;

static void stream_listener(void *client, AudioFileStreamID stream, AudioFileStreamPropertyID id, UInt32 *flags)
{
    struct stream *r = client;
    if (!r->listener) return;
    gw32(r->flags_cell, flags ? *flags : 0);
    uint32_t args[4] = {r->client, handle_for_opaque(stream), id, r->flags_cell};
    audio_guest_call(r->listener, args, 4);
    if (flags) *flags = gr32(r->flags_cell);
}

static uint32_t stream_scratch(uint32_t *block, uint32_t *have, uint32_t need)
{
    if (*block && *have >= need) return *block;
    if (*block) gfree(*block);
    *have = (need + 4095) & ~4095u;
    *block = gmalloc(*have ? *have : 4096);
    if (!*block) *have = 0;
    return *block;
}

static void stream_packets(void *client, UInt32 bytes, UInt32 count, const void *data,
                           AudioStreamPacketDescription *descriptions)
{
    struct stream *r = client;
    if (!r->packets) return;
    uint32_t guest_data = 0;
    if (data && h_in_guest(data) && h_in_guest((const uint8_t *)data + (bytes ? bytes - 1 : 0))) {
        guest_data = h2g(data);
    } else if (data && stream_scratch(&r->data, &r->data_size, bytes)) {
        guest_data = r->data;
        memcpy(g2h(guest_data), data, bytes);
    }
    uint32_t guest_descs = 0;
    if (descriptions && count) {
        if (h_in_guest(descriptions)) {
            guest_descs = h2g(descriptions);
        } else if (stream_scratch(&r->descs, &r->descs_count, count * (uint32_t)sizeof(*descriptions))) {
            guest_descs = r->descs;
            memcpy(g2h(guest_descs), descriptions, count * sizeof(*descriptions));
        }
    }
    uint32_t args[5] = {r->client, bytes, count, guest_data, guest_descs};
    audio_guest_call(r->packets, args, 5);
}

static struct stream *stream_of(uint32_t handle)
{
    void *host = handle ? handle_host(handle) : NULL;
    pthread_mutex_lock(&streams_lock);
    struct stream *r = streams;
    while (r && r->host != host) r = r->next;
    pthread_mutex_unlock(&streams_lock);
    return r;
}

BRIDGE(b_AudioFileStreamOpen)
{
    struct stream *r = calloc(1, sizeof(*r));
    if (!r || !A(c, 4)) {
        free(r);
        R32(c, (uint32_t)kAudio_ParamError);
        return;
    }
    r->magic = STREAM_MAGIC;
    r->client = A(c, 0);
    r->listener = A(c, 1);
    r->packets = A(c, 2);
    r->flags_cell = gcalloc(1, 4);
    OSStatus s = AudioFileStreamOpen(r, stream_listener, stream_packets, A(c, 3), &r->host);
    if (s) {
        gfree(r->flags_cell);
        free(r);
        gw32(A(c, 4), 0);
        R32(c, (uint32_t)s);
        return;
    }
    r->handle = handle_for_opaque(r->host);
    pthread_mutex_lock(&streams_lock);
    r->next = streams;
    streams = r;
    pthread_mutex_unlock(&streams_lock);
    gw32(A(c, 4), r->handle);
    R32(c, 0);
}

BRIDGE(b_AudioFileStreamClose)
{
    struct stream *r = stream_of(A(c, 0));
    AudioFileStreamID host = r ? r->host : handle_host(A(c, 0));
    OSStatus s = host ? AudioFileStreamClose(host) : (OSStatus)kAudio_ParamError;
    if (r) {
        pthread_mutex_lock(&streams_lock);
        for (struct stream **p = &streams; *p; p = &(*p)->next) {
            if (*p == r) {
                *p = r->next;
                break;
            }
        }
        pthread_mutex_unlock(&streams_lock);
        if (r->data) gfree(r->data);
        if (r->descs) gfree(r->descs);
        gfree(r->flags_cell);
        r->magic = 0;
        free(r);
    }
    R32(c, (uint32_t)s);
}

static int stream_format_list(AudioFileStreamPropertyID id)
{
    return id == kAudioFileStreamProperty_FormatList;
}

BRIDGE(b_AudioFileStreamGetPropertyInfo)
{
    AudioFileStreamID host = A(c, 0) ? handle_host(A(c, 0)) : NULL;
    UInt32 size = 0;
    Boolean writable = 0;
    OSStatus s = host ? AudioFileStreamGetPropertyInfo(host, A(c, 1), &size, &writable) : (OSStatus)kAudio_ParamError;
    if (!s && stream_format_list(A(c, 1))) size = size / sizeof(AudioFormatListItem) * sizeof(struct g_format_list_item);
    if (!s && file_frame_packet_property(A(c, 1))) size = sizeof(struct g_frame_packet);
    if (!s && A(c, 2)) gw32(A(c, 2), size);
    if (!s && A(c, 3)) gw8(A(c, 3), writable);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioFileStreamGetProperty)
{
    AudioFileStreamID host = A(c, 0) ? handle_host(A(c, 0)) : NULL;
    uint32_t id = A(c, 1), size_ptr = A(c, 2), out = A(c, 3);
    if (!host || !size_ptr) {
        R32(c, (uint32_t)kAudio_ParamError);
        return;
    }
    OSStatus s;
    if (stream_format_list(id)) {
        UInt32 count = gr32(size_ptr) / sizeof(struct g_format_list_item);
        AudioFormatListItem *items = calloc(count ? count : 1, sizeof(*items));
        UInt32 size = count * sizeof(*items);
        s = items ? AudioFileStreamGetProperty(host, id, &size, items) : (OSStatus)kAudio_MemFullError;
        if (!s) {
            count = size / sizeof(*items);
            for (UInt32 k = 0; k < count; ++k) {
                struct g_format_list_item g = {items[k].mASBD, items[k].mChannelLayoutTag};
                memcpy(g2h(out + k * sizeof(g)), &g, sizeof(g));
            }
            gw32(size_ptr, count * sizeof(struct g_format_list_item));
        }
        free(items);
    } else if (file_frame_packet_property(id)) {
        struct g_frame_packet g;
        memcpy(&g, g2h(out), sizeof(g));
        AudioFramePacketTranslation t = {g.frame, g.packet, g.offset};
        UInt32 size = sizeof(t);
        s = AudioFileStreamGetProperty(host, id, &size, &t);
        if (!s) {
            g.frame = t.mFrame;
            g.packet = t.mPacket;
            g.offset = t.mFrameOffsetInPacket;
            memcpy(g2h(out), &g, sizeof(g));
            gw32(size_ptr, sizeof(g));
        }
    } else {
        UInt32 size = gr32(size_ptr);
        s = AudioFileStreamGetProperty(host, id, &size, gp(out));
        if (!s) gw32(size_ptr, size);
    }
    R32(c, (uint32_t)s);
}

struct component_file {
    AudioFileComponent host;
    struct afile *callbacks;
    struct component_file *next;
};

static pthread_mutex_t component_files_lock = PTHREAD_MUTEX_INITIALIZER;
static struct component_file *component_files;

static void attach_callbacks(AudioFileComponent host, struct afile *f)
{
    struct component_file *k = calloc(1, sizeof(*k));
    if (!k) return;
    k->host = host;
    k->callbacks = f;
    pthread_mutex_lock(&component_files_lock);
    k->next = component_files;
    component_files = k;
    pthread_mutex_unlock(&component_files_lock);
}

static void detach_callbacks(AudioFileComponent host)
{
    pthread_mutex_lock(&component_files_lock);
    struct component_file **p = &component_files;
    while (*p) {
        struct component_file *k = *p;
        if (k->host == host) {
            *p = k->next;
            free_afile(k->callbacks);
            free(k);
        } else {
            p = &k->next;
        }
    }
    pthread_mutex_unlock(&component_files_lock);
}

#define COMPONENT(i) ((AudioFileComponent)s32_au_unit_host(A(c, i)))
#define badComponentSelector ((OSStatus)0x80008002)

enum { SNIFF_BYTES = 65536 };

static OSStatus component_callbacks(struct gcall *c, int initialize)
{
    AudioFileComponent comp = COMPONENT(0);
    if (!comp) return kAudio_ParamError;
    struct afile *f = callback_file(A(c, 1), A(c, 2), A(c, 3), A(c, 4), A(c, 5));
    if (!f) return kAudio_MemFullError;
    OSStatus s;
    if (initialize) {
        s = AudioFileComponentInitializeWithCallbacks(comp, f, f->read ? file_read : NULL, f->write ? file_write : NULL,
                                                      f->get_size ? file_get_size : NULL,
                                                      f->set_size ? file_set_size : NULL, A(c, 6), AP(c, 7), A(c, 8));
    } else {
        s = AudioFileComponentOpenWithCallbacks(comp, f, f->read ? file_read : NULL, f->write ? file_write : NULL,
                                                f->get_size ? file_get_size : NULL,
                                                f->set_size ? file_set_size : NULL);
    }
    if (s) {
        free_afile(f);
        return s;
    }
    detach_callbacks(comp);
    attach_callbacks(comp, f);
    return noErr;
}

BRIDGE(b_AudioFileComponentOpenWithCallbacks) { R32(c, (uint32_t)component_callbacks(c, 0)); }
BRIDGE(b_AudioFileComponentInitializeWithCallbacks) { R32(c, (uint32_t)component_callbacks(c, 1)); }

BRIDGE(b_AudioFileComponentDataIsThisFormat)
{
    AudioFileComponent comp = COMPONENT(0);
    if (!comp) {
        R32(c, (uint32_t)kAudio_ParamError);
        return;
    }
    struct afile *f = callback_file(A(c, 1), A(c, 2), A(c, 3), A(c, 4), A(c, 5));
    if (!f) {
        R32(c, (uint32_t)kAudio_MemFullError);
        return;
    }
    UInt32 result = 0;
    OSStatus s = AudioFileComponentDataIsThisFormat(comp, f, f->read ? file_read : NULL, f->write ? file_write : NULL,
                                                    f->get_size ? file_get_size : NULL,
                                                    f->set_size ? file_set_size : NULL, &result);
    if (s == badComponentSelector && f->read) {
        uint8_t *head = malloc(SNIFF_BYTES);
        UInt32 have = 0;
        while (head && have < SNIFF_BYTES) {
            UInt32 got = 0;
            OSStatus r = file_read(f, have, SNIFF_BYTES - have, head + have, &got);
            have += got;
            if (r || !got) break;
        }
        s = head ? AudioFileComponentFileDataIsThisFormat(comp, have, head, &result) : (OSStatus)kAudio_MemFullError;
        free(head);
    }
    free_afile(f);
    if (!s && A(c, 6)) gw32(A(c, 6), result);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioFileComponentCreateURL)
{
    AudioFileComponent comp = COMPONENT(0);
    CFURLRef url = audio_host_cf(A(c, 1));
    R32(c, comp ? (uint32_t)AudioFileComponentCreateURL(comp, url, AP(c, 2), A(c, 3)) : (uint32_t)kAudio_ParamError);
}

BRIDGE(b_AudioFileComponentOpenURL)
{
    AudioFileComponent comp = COMPONENT(0);
    CFURLRef url = audio_host_cf(A(c, 1));
    R32(c, comp ? (uint32_t)AudioFileComponentOpenURL(comp, url, (SInt8)A(c, 2), (int)A(c, 3))
                : (uint32_t)kAudio_ParamError);
}

BRIDGE(b_AudioFileComponentCreate)
{
    AudioFileComponent comp = COMPONENT(0);
    char path[1024];
    OSStatus s = comp ? child_path(A(c, 1), A(c, 2), path, sizeof(path)) : kAudio_ParamError;
    if (!s && exists(path)) s = S32_ERR_DUPLICATE;
    if (!s) {
        CFURLRef url = url_for_path(path);
        s = url ? AudioFileComponentCreateURL(comp, url, AP(c, 3), A(c, 4)) : (OSStatus)kAudio_ParamError;
        if (url) CFRelease(url);
    }
    if (!s && A(c, 5)) s32_fsref_store(A(c, 5), path);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioFileComponentInitialize)
{
    AudioFileComponent comp = COMPONENT(0);
    const char *path = A(c, 1) ? s32_fsref_path(A(c, 1)) : NULL;
    OSStatus s = comp ? (path ? noErr : (OSStatus)S32_ERR_NOT_FOUND) : kAudio_ParamError;
    if (!s) {
        char copy[1024];
        snprintf(copy, sizeof(copy), "%s", path);
        if (exists(copy) && unlink(copy)) s = s32_errno_oserr(errno);
        CFURLRef url = s ? NULL : url_for_path(copy);
        if (!s) s = url ? AudioFileComponentCreateURL(comp, url, AP(c, 2), A(c, 3)) : (OSStatus)kAudio_ParamError;
        if (url) CFRelease(url);
    }
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioFileComponentOpenFile)
{
    AudioFileComponent comp = COMPONENT(0);
    const char *path = A(c, 1) ? s32_fsref_path(A(c, 1)) : NULL;
    if (!comp || !path) {
        R32(c, (uint32_t)(comp ? S32_ERR_NOT_FOUND : kAudio_ParamError));
        return;
    }
    CFURLRef url = url_for_path(path);
    OSStatus s = url ? AudioFileComponentOpenURL(comp, url, (SInt8)A(c, 2), -1) : (OSStatus)kAudio_ParamError;
    if (url) CFRelease(url);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioFileComponentCloseFile)
{
    AudioFileComponent comp = COMPONENT(0);
    if (!comp) {
        R32(c, (uint32_t)kAudio_ParamError);
        return;
    }
    OSStatus s = AudioFileComponentCloseFile(comp);
    detach_callbacks(comp);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioFileComponentOptimize)
{
    AudioFileComponent comp = COMPONENT(0);
    R32(c, comp ? (uint32_t)AudioFileComponentOptimize(comp) : (uint32_t)kAudio_ParamError);
}

BRIDGE(b_AudioFileComponentReadBytes)
{
    AudioFileComponent comp = COMPONENT(0);
    if (!comp || !A(c, 4)) {
        R32(c, (uint32_t)(comp ? kAudio_ParamError : kAudio_ParamError));
        return;
    }
    UInt32 bytes = gr32(A(c, 4));
    OSStatus s = AudioFileComponentReadBytes(comp, (Boolean)A(c, 1), AQ(c, 2), &bytes, AP(c, 5));
    gw32(A(c, 4), bytes);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioFileComponentWriteBytes)
{
    AudioFileComponent comp = COMPONENT(0);
    if (!comp || !A(c, 4)) {
        R32(c, (uint32_t)(comp ? kAudio_ParamError : kAudio_ParamError));
        return;
    }
    UInt32 bytes = gr32(A(c, 4));
    OSStatus s = AudioFileComponentWriteBytes(comp, (Boolean)A(c, 1), AQ(c, 2), &bytes, AP(c, 5));
    gw32(A(c, 4), bytes);
    R32(c, (uint32_t)s);
}

static void component_read_packets(struct gcall *c, int data)
{
    AudioFileComponent comp = COMPONENT(0);
    if (!comp || !A(c, 6)) {
        R32(c, (uint32_t)(comp ? kAudio_ParamError : kAudio_ParamError));
        return;
    }
    UInt32 bytes = A(c, 2) ? gr32(A(c, 2)) : 0;
    UInt32 packets = gr32(A(c, 6));
    OSStatus s = data ? AudioFileComponentReadPacketData(comp, (Boolean)A(c, 1), &bytes, AP(c, 3), AQ(c, 4), &packets,
                                                         AP(c, 7))
                      : AudioFileComponentReadPackets(comp, (Boolean)A(c, 1), &bytes, AP(c, 3), AQ(c, 4), &packets,
                                                      AP(c, 7));
    if (A(c, 2)) gw32(A(c, 2), bytes);
    gw32(A(c, 6), packets);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioFileComponentReadPackets) { component_read_packets(c, 0); }
BRIDGE(b_AudioFileComponentReadPacketData) { component_read_packets(c, 1); }

BRIDGE(b_AudioFileComponentWritePackets)
{
    AudioFileComponent comp = COMPONENT(0);
    if (!comp || !A(c, 6)) {
        R32(c, (uint32_t)(comp ? kAudio_ParamError : kAudio_ParamError));
        return;
    }
    UInt32 packets = gr32(A(c, 6));
    OSStatus s = AudioFileComponentWritePackets(comp, (Boolean)A(c, 1), A(c, 2), AP(c, 3), AQ(c, 4), &packets, AP(c, 7));
    gw32(A(c, 6), packets);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioFileComponentGetPropertyInfo)
{
    AudioFileComponent comp = COMPONENT(0);
    R32(c, comp ? (uint32_t)property_info(&component_props, comp, A(c, 1), A(c, 2), A(c, 3))
                : (uint32_t)kAudio_ParamError);
}

BRIDGE(b_AudioFileComponentGetProperty)
{
    AudioFileComponent comp = COMPONENT(0);
    R32(c, comp ? (uint32_t)property_get(&component_props, comp, A(c, 1), A(c, 2), A(c, 3))
                : (uint32_t)kAudio_ParamError);
}

BRIDGE(b_AudioFileComponentSetProperty)
{
    AudioFileComponent comp = COMPONENT(0);
    R32(c, comp ? (uint32_t)property_set(&component_props, comp, A(c, 1), A(c, 2), A(c, 3))
                : (uint32_t)kAudio_ParamError);
}

BRIDGE(b_AudioFileComponentCountUserData)
{
    AudioFileComponent comp = COMPONENT(0);
    UInt32 count = 0;
    OSStatus s = comp ? AudioFileComponentCountUserData(comp, A(c, 1), &count) : kAudio_ParamError;
    if (!s && A(c, 2)) gw32(A(c, 2), count);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioFileComponentGetUserDataSize)
{
    AudioFileComponent comp = COMPONENT(0);
    UInt32 size = 0;
    OSStatus s = comp ? AudioFileComponentGetUserDataSize(comp, A(c, 1), A(c, 2), &size) : kAudio_ParamError;
    if (!s && A(c, 3)) gw32(A(c, 3), size);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioFileComponentGetUserData)
{
    AudioFileComponent comp = COMPONENT(0);
    if (!comp || !A(c, 3)) {
        R32(c, (uint32_t)(comp ? kAudio_ParamError : kAudio_ParamError));
        return;
    }
    UInt32 size = gr32(A(c, 3));
    OSStatus s = AudioFileComponentGetUserData(comp, A(c, 1), A(c, 2), &size, AP(c, 4));
    if (!s) gw32(A(c, 3), size);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioFileComponentSetUserData)
{
    AudioFileComponent comp = COMPONENT(0);
    R32(c, comp ? (uint32_t)AudioFileComponentSetUserData(comp, A(c, 1), A(c, 2), A(c, 3), AP(c, 4))
                : (uint32_t)kAudio_ParamError);
}

BRIDGE(b_AudioFileComponentRemoveUserData)
{
    AudioFileComponent comp = COMPONENT(0);
    R32(c, comp ? (uint32_t)AudioFileComponentRemoveUserData(comp, A(c, 1), A(c, 2)) : (uint32_t)kAudio_ParamError);
}

BRIDGE(b_AudioFileComponentExtensionIsThisFormat)
{
    AudioFileComponent comp = COMPONENT(0);
    UInt32 result = 0;
    OSStatus s = comp ? AudioFileComponentExtensionIsThisFormat(comp, audio_host_cf(A(c, 1)), &result)
                      : kAudio_ParamError;
    if (!s && A(c, 2)) gw32(A(c, 2), result);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioFileComponentFileDataIsThisFormat)
{
    AudioFileComponent comp = COMPONENT(0);
    UInt32 result = 0;
    OSStatus s = comp ? AudioFileComponentFileDataIsThisFormat(comp, A(c, 1), AP(c, 2), &result) : kAudio_ParamError;
    if (!s && A(c, 3)) gw32(A(c, 3), result);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioFileComponentFileIsThisFormat)
{
    AudioFileComponent comp = COMPONENT(0);
    if (!comp) {
        R32(c, (uint32_t)kAudio_ParamError);
        return;
    }
    int fd = s32_fork_fd((int16_t)A(c, 1));
    if (fd < 0) {
        R32(c, (uint32_t)S32_ERR_REFNUM);
        return;
    }
    uint8_t *head = malloc(SNIFF_BYTES);
    ssize_t got = head ? pread(fd, head, SNIFF_BYTES, 0) : -1;
    UInt32 result = 0;
    OSStatus s = got < 0 ? (OSStatus)S32_ERR_IO : AudioFileComponentFileDataIsThisFormat(comp, (UInt32)got, head, &result);
    free(head);
    if (!s && A(c, 2)) gw32(A(c, 2), result);
    R32(c, (uint32_t)s);
}

BRIDGE(b_AudioFileComponentGetGlobalInfoSize)
{
    AudioFileComponent comp = COMPONENT(0);
    R32(c, comp ? (uint32_t)global_size(comp, A(c, 1), A(c, 2), A(c, 3), A(c, 4)) : (uint32_t)kAudio_ParamError);
}

BRIDGE(b_AudioFileComponentGetGlobalInfo)
{
    AudioFileComponent comp = COMPONENT(0);
    R32(c, comp ? (uint32_t)global_get(comp, A(c, 1), A(c, 2), A(c, 3), A(c, 4), A(c, 5))
                : (uint32_t)kAudio_ParamError);
}

void *s32_toolbox_host(uint32_t handle)
{
    struct afile *f = afile_of(handle);
    if (f) return f->host;
    struct extfile *e = extfile_of(handle);
    if (e) return e->host;
    struct converter *k = converter_of(handle);
    return k ? k->host : NULL;
}

void *s32_extfile_host(uint32_t handle)
{
    struct extfile *e = extfile_of(handle);
    return e ? e->host : NULL;
}

static const struct bridge_def defs[] = {
    BFN("_AudioConverterNew", b_AudioConverterNew),
    BFN("_AudioConverterNewSpecific", b_AudioConverterNewSpecific),
    BFN("_AudioConverterDispose", b_AudioConverterDispose),
    BFN("_AudioConverterReset", b_AudioConverterReset),
    BFN("_AudioConverterGetPropertyInfo", b_AudioConverterGetPropertyInfo),
    BFN("_AudioConverterGetProperty", b_AudioConverterGetProperty),
    BFN("_AudioConverterSetProperty", b_AudioConverterSetProperty),
    BFN("_AudioConverterConvertBuffer", b_AudioConverterConvertBuffer),
    BFN("_AudioConverterConvertComplexBuffer", b_AudioConverterConvertComplexBuffer),
    BFN("_AudioConverterFillComplexBuffer", b_AudioConverterFillComplexBuffer),
    BFN("_AudioConverterFillBuffer", b_AudioConverterFillBuffer),
    BFN("_AudioFileOpenURL", b_AudioFileOpenURL),
    BFN("_AudioFileOpen", b_AudioFileOpen),
    BFN("_AudioFileOpenWithCallbacks", b_AudioFileOpenWithCallbacks),
    BFN("_AudioFileClose", b_AudioFileClose),
    BFN("_AudioFileReadBytes", b_AudioFileReadBytes),
    BFN("_AudioFileReadPackets", b_AudioFileReadPackets),
    BFN("_AudioFileReadPacketData", b_AudioFileReadPacketData),
    BFN("_AudioFileGetPropertyInfo", b_AudioFileGetPropertyInfo),
    BFN("_AudioFileGetProperty", b_AudioFileGetProperty),
    BFN("_AudioFileSetProperty", b_AudioFileSetProperty),
    BFN("_AudioFileGetGlobalInfoSize", b_AudioFileGetGlobalInfoSize),
    BFN("_AudioFileGetGlobalInfo", b_AudioFileGetGlobalInfo),
    BFN("_ExtAudioFileWrapAudioFileID", b_ExtAudioFileWrapAudioFileID),
    BFN("_ExtAudioFileOpenURL", b_ExtAudioFileOpenURL),
    BFN("_ExtAudioFileOpen", b_ExtAudioFileOpen),
    BFN("_ExtAudioFileDispose", b_ExtAudioFileDispose),
    BFN("_ExtAudioFileRead", b_ExtAudioFileRead),
    BFN("_ExtAudioFileWrite", b_ExtAudioFileWrite),
    BFN("_ExtAudioFileSeek", b_ExtAudioFileSeek),
    BFN("_ExtAudioFileTell", b_ExtAudioFileTell),
    BFN("_ExtAudioFileGetPropertyInfo", b_ExtAudioFileGetPropertyInfo),
    BFN("_ExtAudioFileGetProperty", b_ExtAudioFileGetProperty),
    BFN("_ExtAudioFileSetProperty", b_ExtAudioFileSetProperty),
    BFN("_AudioFormatGetPropertyInfo", b_AudioFormatGetPropertyInfo),
    BFN("_AudioFormatGetProperty", b_AudioFormatGetProperty),
    BFN("_AudioFileCreateWithURL", b_AudioFileCreateWithURL),
    BFN("_AudioFileCreate", b_AudioFileCreate),
    BFN("_AudioFileInitialize", b_AudioFileInitialize),
    BFN("_AudioFileInitializeWithCallbacks", b_AudioFileInitializeWithCallbacks),
    BFN("_AudioFileWriteBytes", b_AudioFileWriteBytes),
    BFN("_AudioFileWritePackets", b_AudioFileWritePackets),
    BFN("_AudioFileOptimize", b_AudioFileOptimize),
    BFN("_AudioFileCountUserData", b_AudioFileCountUserData),
    BFN("_AudioFileGetUserDataSize", b_AudioFileGetUserDataSize),
    BFN("_AudioFileGetUserData", b_AudioFileGetUserData),
    BFN("_AudioFileSetUserData", b_AudioFileSetUserData),
    BFN("_AudioFileRemoveUserData", b_AudioFileRemoveUserData),
    BFN("_ExtAudioFileCreateWithURL", b_ExtAudioFileCreateWithURL),
    BFN("_ExtAudioFileCreateNew", b_ExtAudioFileCreateNew),
    BFN("_ExtAudioFileWriteAsync", b_ExtAudioFileWriteAsync),
    BFN("_GetNameFromSoundBank", b_GetNameFromSoundBank),
    BFN("_AudioFileStreamOpen", b_AudioFileStreamOpen),
    BFN("_AudioFileStreamClose", b_AudioFileStreamClose),
    BFN("_AudioFileStreamGetPropertyInfo", b_AudioFileStreamGetPropertyInfo),
    BFN("_AudioFileStreamGetProperty", b_AudioFileStreamGetProperty),
    BFN("_AudioFileComponentOpenWithCallbacks", b_AudioFileComponentOpenWithCallbacks),
    BFN("_AudioFileComponentInitializeWithCallbacks", b_AudioFileComponentInitializeWithCallbacks),
    BFN("_AudioFileComponentDataIsThisFormat", b_AudioFileComponentDataIsThisFormat),
    BFN("_AudioFileComponentCreateURL", b_AudioFileComponentCreateURL),
    BFN("_AudioFileComponentOpenURL", b_AudioFileComponentOpenURL),
    BFN("_AudioFileComponentCreate", b_AudioFileComponentCreate),
    BFN("_AudioFileComponentInitialize", b_AudioFileComponentInitialize),
    BFN("_AudioFileComponentOpenFile", b_AudioFileComponentOpenFile),
    BFN("_AudioFileComponentCloseFile", b_AudioFileComponentCloseFile),
    BFN("_AudioFileComponentOptimize", b_AudioFileComponentOptimize),
    BFN("_AudioFileComponentReadBytes", b_AudioFileComponentReadBytes),
    BFN("_AudioFileComponentWriteBytes", b_AudioFileComponentWriteBytes),
    BFN("_AudioFileComponentReadPackets", b_AudioFileComponentReadPackets),
    BFN("_AudioFileComponentReadPacketData", b_AudioFileComponentReadPacketData),
    BFN("_AudioFileComponentWritePackets", b_AudioFileComponentWritePackets),
    BFN("_AudioFileComponentGetPropertyInfo", b_AudioFileComponentGetPropertyInfo),
    BFN("_AudioFileComponentGetProperty", b_AudioFileComponentGetProperty),
    BFN("_AudioFileComponentSetProperty", b_AudioFileComponentSetProperty),
    BFN("_AudioFileComponentCountUserData", b_AudioFileComponentCountUserData),
    BFN("_AudioFileComponentGetUserDataSize", b_AudioFileComponentGetUserDataSize),
    BFN("_AudioFileComponentGetUserData", b_AudioFileComponentGetUserData),
    BFN("_AudioFileComponentSetUserData", b_AudioFileComponentSetUserData),
    BFN("_AudioFileComponentRemoveUserData", b_AudioFileComponentRemoveUserData),
    BFN("_AudioFileComponentExtensionIsThisFormat", b_AudioFileComponentExtensionIsThisFormat),
    BFN("_AudioFileComponentFileDataIsThisFormat", b_AudioFileComponentFileDataIsThisFormat),
    BFN("_AudioFileComponentFileIsThisFormat", b_AudioFileComponentFileIsThisFormat),
    BFN("_AudioFileComponentGetGlobalInfoSize", b_AudioFileComponentGetGlobalInfoSize),
    BFN("_AudioFileComponentGetGlobalInfo", b_AudioFileComponentGetGlobalInfo),
};

void bridge_audio_toolbox_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
