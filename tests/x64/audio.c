// link: -framework AudioToolbox -framework AudioUnit -framework CoreFoundation
/* The ways a program hands over its sound callbacks. Everything is rendered into memory. */
#include <AudioToolbox/AudioToolbox.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

enum { FRAMES = 64 };

static AudioStreamBasicDescription floats(int channels)
{
    AudioStreamBasicDescription d = {44100, kAudioFormatLinearPCM, kAudioFormatFlagsNativeFloatPacked | kAudioFormatFlagIsNonInterleaved, 4, 1, 4, (UInt32)channels, 32, 0};
    return d;
}

struct tone {
    double phase, step;
    int calls;
    UInt32 bus;
    double time;
};

static OSStatus give(void *info, AudioUnitRenderActionFlags *flags, const AudioTimeStamp *time, UInt32 bus, UInt32 frames, AudioBufferList *data)
{
    struct tone *t = info;
    (void)flags;
    ++t->calls;
    t->bus = bus;
    t->time = time->mSampleTime;
    for (UInt32 k = 0; k < frames; ++k) {
        for (UInt32 b = 0; b < data->mNumberBuffers; ++b) ((float *)data->mBuffers[b].mData)[k] = (float)(sin(t->phase) * (b + 1) / 4);
        t->phase += t->step;
    }
    return noErr;
}

static int before, after;

static OSStatus notify(void *info, AudioUnitRenderActionFlags *flags, const AudioTimeStamp *time, UInt32 bus, UInt32 frames, AudioBufferList *data)
{
    (void)time, (void)bus, (void)data;
    if (*flags & kAudioUnitRenderAction_PreRender) ++before;
    if (*flags & kAudioUnitRenderAction_PostRender) ++after;
    return *(int *)info == 7 && frames == FRAMES ? noErr : -1;
}

static AudioComponent find(OSType type, OSType kind)
{
    AudioComponentDescription d = {type, kind, kAudioUnitManufacturer_Apple, 0, 0};
    return AudioComponentFindNext(NULL, &d);
}

static void rendered(const char *title, AudioUnit unit)
{
    struct { AudioBufferList list; AudioBuffer second; } out;
    float left[FRAMES], right[FRAMES];
    double sum = 0;
    OSStatus e = noErr;
    for (int round = 0; round < 3 && !e; ++round) {
        AudioUnitRenderActionFlags flags = 0;
        AudioTimeStamp time = {.mSampleTime = round * FRAMES, .mFlags = kAudioTimeStampSampleTimeValid};
        memset(left, 0, sizeof(left));
        memset(right, 0, sizeof(right));
        out.list.mNumberBuffers = 2;
        out.list.mBuffers[0] = (AudioBuffer){1, sizeof(left), left};
        out.list.mBuffers[1] = (AudioBuffer){1, sizeof(right), right};
        e = AudioUnitRender(unit, &flags, &time, 0, FRAMES, &out.list);
        for (int k = 0; k < FRAMES; ++k) sum += left[k] * left[k] + right[k] * right[k];
    }
    printf("%s: %d, %.4f %.4f %.4f sum %.3f\n", title, (int)e, left[1], right[1], left[FRAMES - 1], sum);
}

static void output_unit(void)
{
    AudioUnit unit;
    struct tone t = {0, 0.1, 0, 9, -1};
    int seven = 7;
    AudioStreamBasicDescription d = floats(2);
    AURenderCallbackStruct callback = {give, &t}, back = {0};
    UInt32 size = sizeof(back);
    printf("new %d\n", (int)AudioComponentInstanceNew(find(kAudioUnitType_Output, kAudioUnitSubType_GenericOutput), &unit));
    printf("format %d\n", (int)AudioUnitSetProperty(unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &d, sizeof(d)));
    printf("format %d\n", (int)AudioUnitSetProperty(unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Output, 0, &d, sizeof(d)));
    printf("callback %d\n", (int)AudioUnitSetProperty(unit, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &callback, sizeof(callback)));
    printf("unchanged %d\n", callback.inputProc == give && callback.inputProcRefCon == &t);
    printf("get %d\n", (int)AudioUnitGetProperty(unit, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &back, &size) == noErr && back.inputProc == give);
    printf("notify %d\n", (int)AudioUnitAddRenderNotify(unit, notify, &seven));
    printf("initialize %d\n", (int)AudioUnitInitialize(unit));
    rendered("unit", unit);
    printf("calls %d bus %u time %.0f before %d after %d\n", t.calls, t.bus, t.time, before, after);
    printf("remove %d\n", (int)AudioUnitRemoveRenderNotify(unit, notify, &seven));
    rendered("without", unit);
    printf("before %d after %d\n", before, after);
    callback.inputProc = NULL;
    printf("none %d\n", (int)AudioUnitSetProperty(unit, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &callback, sizeof(callback)));
    printf("dispose %d\n", (int)AudioComponentInstanceDispose(unit));
}

static void graph(void)
{
    AUGraph g;
    AUNode mixer, output;
    AudioUnit mix, out;
    AudioComponentDescription m = {kAudioUnitType_Mixer, kAudioUnitSubType_MultiChannelMixer, kAudioUnitManufacturer_Apple, 0, 0};
    AudioComponentDescription o = {kAudioUnitType_Output, kAudioUnitSubType_GenericOutput, kAudioUnitManufacturer_Apple, 0, 0};
    struct tone one = {0, 0.05, 0, 9, -1}, two = {0, 0.2, 0, 9, -1};
    AURenderCallbackStruct a = {give, &one}, b = {give, &two};
    AudioStreamBasicDescription d = floats(2);
    UInt32 buses = 2;
    OSStatus e = NewAUGraph(&g);
    e |= AUGraphAddNode(g, &m, &mixer) | AUGraphAddNode(g, &o, &output) | AUGraphOpen(g);
    e |= AUGraphNodeInfo(g, mixer, NULL, &mix) | AUGraphNodeInfo(g, output, NULL, &out);
    e |= AudioUnitSetProperty(mix, kAudioUnitProperty_ElementCount, kAudioUnitScope_Input, 0, &buses, sizeof(buses));
    for (UInt32 k = 0; k < 2; ++k) e |= AudioUnitSetProperty(mix, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, k, &d, sizeof(d));
    e |= AudioUnitSetProperty(mix, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Output, 0, &d, sizeof(d));
    e |= AudioUnitSetProperty(out, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Output, 0, &d, sizeof(d));
    e |= AUGraphConnectNodeInput(g, mixer, 0, output, 0);
    e |= AUGraphSetNodeInputCallback(g, mixer, 0, &a) | AUGraphSetNodeInputCallback(g, mixer, 1, &b);
    for (UInt32 k = 0; k < 2; ++k) e |= AudioUnitSetParameter(mix, kMultiChannelMixerParam_Volume, kAudioUnitScope_Input, k, 1, 0);
    e |= AudioUnitSetParameter(mix, kMultiChannelMixerParam_Volume, kAudioUnitScope_Output, 0, 1, 0);
    e |= AUGraphInitialize(g);
    printf("graph %d\n", (int)e);
    rendered("graph", out);
    printf("buses %u %u called %d\n", one.bus, two.bus, one.calls > 0 && one.calls == two.calls);
    printf("dispose %d\n", (int)DisposeAUGraph(g));
}

static OSStatus feed(AudioConverterRef converter, UInt32 *packets, AudioBufferList *data, AudioStreamPacketDescription **descriptions, void *info)
{
    static SInt16 samples[256];
    int *left = info;
    (void)converter, (void)descriptions;
    if (*packets > 256) *packets = 256;
    if (*packets > (UInt32)*left) *packets = (UInt32)*left;
    for (UInt32 k = 0; k < *packets; ++k) samples[k] = (SInt16)(100 * (*left - (int)k));
    *left -= (int)*packets;
    data->mBuffers[0] = (AudioBuffer){1, *packets * 2, samples};
    return noErr;
}

static void converter(void)
{
    AudioConverterRef c;
    AudioStreamBasicDescription from = {22050, kAudioFormatLinearPCM, kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked, 2, 1, 2, 1, 16, 0}, to = floats(1);
    float out[256];
    int left = 128;
    AudioBufferList list = {1, {{1, sizeof(out), out}}};
    UInt32 packets = 256;
    to.mSampleRate = 22050;
    printf("converter %d\n", (int)AudioConverterNew(&from, &to, &c));
    OSStatus e = AudioConverterFillComplexBuffer(c, feed, &left, &packets, &list, NULL);
    printf("filled %d packets %u left %d: %.5f %.5f %.5f\n", (int)e, packets, left, out[0], out[1], out[127]);
    printf("dispose %d\n", (int)AudioConverterDispose(c));
}

static int asked;

static void more(void *info, AudioQueueRef queue, AudioQueueBufferRef buffer)
{
    ++asked;
    *(int *)info += (int)buffer->mAudioDataByteSize;
    AudioQueueEnqueueBuffer(queue, buffer, 0, NULL);
}

static void queue(void)
{
    AudioQueueRef q;
    AudioQueueBufferRef buffer[2], out;
    AudioStreamBasicDescription d = {44100, kAudioFormatLinearPCM, kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked, 4, 1, 4, 2, 16, 0};
    AudioChannelLayout layout = {.mChannelLayoutTag = kAudioChannelLayoutTag_Stereo};
    int bytes = 0;
    printf("queue %d\n", (int)AudioQueueNewOutput(&d, more, &bytes, NULL, NULL, 0, &q));
    printf("offline %d\n", (int)AudioQueueSetOfflineRenderFormat(q, &d, &layout));
    for (int k = 0; k < 2; ++k) {
        AudioQueueAllocateBuffer(q, 1024, &buffer[k]);
        for (int j = 0; j < 512; ++j) ((SInt16 *)buffer[k]->mAudioData)[j] = (SInt16)(k + 1);
        buffer[k]->mAudioDataByteSize = 1024;
        AudioQueueEnqueueBuffer(q, buffer[k], 0, NULL);
    }
    AudioQueueAllocateBuffer(q, 4096, &out);
    AudioTimeStamp time = {.mFlags = kAudioTimeStampSampleTimeValid};
    printf("start %d\n", (int)AudioQueueStart(q, NULL));
    printf("render %d\n", (int)AudioQueueOfflineRender(q, &time, out, 0));
    int sum = 0;
    for (int round = 0; round < 20 && asked < 3; ++round) {
        OSStatus e = AudioQueueOfflineRender(q, &time, out, 256);
        if (e) printf("render %d\n", (int)e);
        time.mSampleTime += 256;
        for (UInt32 k = 0; k < out->mAudioDataByteSize / 2; ++k) sum += ((SInt16 *)out->mAudioData)[k] != 0;
        usleep(20000);
    }
    printf("asked %d bytes %d samples %d\n", asked >= 3, bytes == asked * 1024, sum > 0);
    AudioQueueStop(q, true);
    printf("dispose %d\n", (int)AudioQueueDispose(q, true));
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    output_unit();
    graph();
    converter();
    queue();
    return 0;
}
