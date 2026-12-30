#include "audio_fill.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

enum { STALLED = 0x73333273, MORE = 8 };

struct fed {
    AudioConverterComplexInputDataProc proc;
    void *user;
    int met;
};

static OSStatus feed(AudioConverterRef converter, UInt32 *packets, AudioBufferList *io,
                     AudioStreamPacketDescription **descriptions, void *user)
{
    struct fed *f = user;
    UInt32 asked = *packets;
    if (f->met && asked == 1) {
        *packets = 0;
        for (UInt32 i = 0; i < io->mNumberBuffers; ++i) io->mBuffers[i].mDataByteSize = 0;
        return STALLED;
    }
    OSStatus s = f->proc(converter, packets, io, descriptions, f->user);
    f->met = !s && *packets >= asked;
    return s;
}

static void look(AudioConverterRef converter, struct audio_ahead *a)
{
    AudioStreamBasicDescription in = {0}, out = {0};
    UInt32 size = sizeof(in);
    AudioConverterGetProperty(converter, kAudioConverterCurrentInputStreamDescription, &size, &in);
    size = sizeof(out);
    AudioConverterGetProperty(converter, kAudioConverterCurrentOutputStreamDescription, &size, &out);
    a->known = 1;
    a->bytes = out.mBytesPerFrame;
    a->buffers = out.mFormatFlags & kAudioFormatFlagIsNonInterleaved ? out.mChannelsPerFrame : 1;
    a->resamples = in.mFormatID == kAudioFormatLinearPCM && out.mFormatID == kAudioFormatLinearPCM &&
                   in.mSampleRate != out.mSampleRate && out.mBytesPerFrame;
}

void audio_ahead_drop(struct audio_ahead *a)
{
    free(a->data);
    memset(a, 0, sizeof(*a));
}

OSStatus audio_fill(AudioConverterRef converter, struct audio_ahead *a, AudioConverterComplexInputDataProc proc,
                    void *user, UInt32 *packets, AudioBufferList *out, AudioStreamPacketDescription *descriptions)
{
    if (!a->known) look(converter, a);
    UInt32 count = out->mNumberBuffers, bytes = a->bytes, want = *packets;
    int fits = a->resamples && count && count == a->buffers;
    for (UInt32 i = 0; fits && i < count; ++i) fits = want <= out->mBuffers[i].mDataByteSize / bytes;
    if (!fits) return AudioConverterFillComplexBuffer(converter, proc, user, packets, out, descriptions);
    size_t list_size = offsetof(AudioBufferList, mBuffers) + count * sizeof(AudioBuffer);
    uint64_t few[33];
    AudioBufferList *list = list_size <= sizeof(few) ? (AudioBufferList *)few : malloc(list_size);
    if (!list) return kAudio_MemFullError;
    memcpy(list, out, list_size);
    /* the program's function may reset the converter, which drops what a has */
    uint8_t *kept = a->data;
    UInt32 left = a->frames, done = left < want ? left : want;
    a->data = NULL;
    a->frames = 0;
    for (UInt32 i = 0; done && i < count; ++i) {
        uint8_t *from = kept + i * MORE * bytes;
        memcpy(out->mBuffers[i].mData, from, done * bytes);
        memmove(from, from + done * bytes, (left - done) * bytes);
    }
    left -= done;
    OSStatus s = noErr;
    uint8_t *spare = NULL;
    for (UInt32 more = 0; done < want && more < MORE; ++more) {
        UInt32 rest = want - done, n = rest + more;
        if (more) {
            uint8_t *room = realloc(spare, (size_t)n * bytes * count);
            if (room) spare = room;
            if (!kept) kept = malloc((size_t)MORE * bytes * count);
            if (!room || !kept) break;
        }
        for (UInt32 i = 0; i < count; ++i) {
            list->mBuffers[i].mData = more ? spare + (size_t)i * n * bytes : (uint8_t *)out->mBuffers[i].mData + done * bytes;
            list->mBuffers[i].mDataByteSize = n * bytes;
        }
        struct fed f = {proc, user, 0};
        UInt32 room = n;
        s = AudioConverterFillComplexBuffer(converter, feed, &f, &n, list, NULL);
        UInt32 used = n < rest ? n : rest;
        for (UInt32 i = 0; more && i < count; ++i) {
            uint8_t *made = spare + (size_t)i * room * bytes;
            memcpy((uint8_t *)out->mBuffers[i].mData + done * bytes, made, used * bytes);
            memcpy(kept + i * MORE * bytes, made + used * bytes, (n - used) * bytes);
        }
        left = n - used;
        done += used;
        if (s != STALLED) break;
        s = noErr;
    }
    free(spare);
    if (a->known && !a->data) a->data = kept, a->frames = left;
    else free(kept);
    if ((void *)list != few) free(list);
    for (UInt32 i = 0; i < count; ++i) out->mBuffers[i].mDataByteSize = done * bytes;
    *packets = done;
    return s;
}
