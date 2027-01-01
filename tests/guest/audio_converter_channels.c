// AudioConverterNew with a compressed output format whose mChannelsPerFrame is 0. GarageBand 3 makes its AAC converter this way
// and sets the channel layouts after that; the channels are those of the source.
#include <AudioToolbox/AudioToolbox.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static AudioStreamBasicDescription pcm(int channels)
{
    AudioStreamBasicDescription d;
    memset(&d, 0, sizeof(d));
    d.mSampleRate = 44100;
    d.mFormatID = kAudioFormatLinearPCM;
    d.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
    d.mFramesPerPacket = 1;
    d.mChannelsPerFrame = channels;
    d.mBitsPerChannel = 32;
    d.mBytesPerFrame = d.mBytesPerPacket = 4 * channels;
    return d;
}

static AudioStreamBasicDescription aac(int channels)
{
    AudioStreamBasicDescription d;
    memset(&d, 0, sizeof(d));
    d.mSampleRate = 44100;
    d.mFormatID = kAudioFormatMPEG4AAC;
    d.mFormatFlags = 2;
    d.mChannelsPerFrame = channels;
    return d;
}

static float samples[8192];
static int fed, source_channels;

static OSStatus feed(AudioConverterRef converter, UInt32 *packets, AudioBufferList *list, AudioStreamPacketDescription **descriptions, void *data)
{
    UInt32 room = sizeof(samples) / (4 * source_channels);
    if (*packets > room) *packets = room;
    list->mNumberBuffers = 1;
    list->mBuffers[0].mNumberChannels = source_channels;
    list->mBuffers[0].mData = samples;
    list->mBuffers[0].mDataByteSize = *packets * 4 * source_channels;
    fed += *packets;
    return 0;
}

static void try(const char *name, int from, int to)
{
    AudioStreamBasicDescription in = pcm(from), out = aac(to);
    AudioConverterRef converter = NULL;
    OSStatus s = AudioConverterNew(&in, &out, &converter);
    printf("%s: new %d", name, (int)s);
    if (s) {
        printf("\n");
        return;
    }
    AudioStreamBasicDescription now;
    UInt32 size = sizeof(now);
    memset(&now, 0, sizeof(now));
    s = AudioConverterGetProperty(converter, kAudioConverterCurrentOutputStreamDescription, &size, &now);
    printf(", output %d has %d channels, %d frames a packet", (int)s, (int)now.mChannelsPerFrame, (int)now.mFramesPerPacket);
    AudioChannelLayout layout;
    memset(&layout, 0, sizeof(layout));
    layout.mChannelLayoutTag = from == 2 ? kAudioChannelLayoutTag_Stereo : kAudioChannelLayoutTag_Mono;
    printf(", layouts %d %d", (int)AudioConverterSetProperty(converter, kAudioConverterInputChannelLayout, sizeof(layout), &layout),
           (int)AudioConverterSetProperty(converter, kAudioConverterOutputChannelLayout, sizeof(layout), &layout));
    static char bytes[16384];
    AudioStreamPacketDescription packets[4];
    AudioBufferList list;
    list.mNumberBuffers = 1;
    list.mBuffers[0].mNumberChannels = from;
    list.mBuffers[0].mData = bytes;
    list.mBuffers[0].mDataByteSize = sizeof(bytes);
    UInt32 count = 4;
    source_channels = from;
    fed = 0;
    s = AudioConverterFillComplexBuffer(converter, feed, NULL, &count, &list, packets);
    printf(", encoded %d: %d packets, %s\n", (int)s, (int)count, list.mBuffers[0].mDataByteSize > 100 && fed >= 4096 ? "with sound" : "empty");
    AudioConverterDispose(converter);
}

int main(void)
{
    int i;
    for (i = 0; i < 8192; ++i) samples[i] = 0.4f * sinf(i * 0.05f);
    try("two channels", 2, 2);
    try("none named, two in the source", 2, 0);
    try("none named, one in the source", 1, 0);
    AudioStreamBasicDescription in = pcm(2), out = pcm(2);
    out.mChannelsPerFrame = 0;
    AudioConverterRef converter = NULL;
    printf("none named in PCM: %s\n", AudioConverterNew(&in, &out, &converter) ? "refused" : "taken");
    return 0;
}
