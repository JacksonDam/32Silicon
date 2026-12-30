// framework: AudioToolbox
// framework: AudioUnit
// framework: CoreServices
/* odd sample rates (a plane's sound in Call of Duty 2 has 16538 Hz) go on for as long as the program asks */
#include <AudioToolbox/AudioToolbox.h>
#include <AudioUnit/AudioUnit.h>
#include <CoreServices/CoreServices.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

enum { FRAMES = 512 };
static unsigned long position, calls;
static int resetting;
static short source[8192];
static float floats[8192];

static OSStatus complex_input(AudioConverterRef converter, UInt32 *packets, AudioBufferList *io,
                              AudioStreamPacketDescription **descriptions, void *user)
{
    if (++calls > 100) return 'many';
    if (resetting && calls > 1) AudioConverterReset(converter);
    if (*packets > 8192) *packets = 8192;
    for (UInt32 k = 0; k < *packets; ++k) source[k] = (short)(8000 * sin((position + k) * .1));
    position += *packets;
    for (UInt32 k = 0; k < io->mNumberBuffers; ++k) {
        io->mBuffers[k].mData = source;
        io->mBuffers[k].mDataByteSize = *packets * 2;
    }
    return noErr;
}

static OSStatus simple_input(AudioConverterRef converter, UInt32 *bytes, void **data, void *user)
{
    if (++calls > 100) return 'many';
    UInt32 frames = *bytes / 2 > 8192 ? 8192 : *bytes / 2;
    for (UInt32 k = 0; k < frames; ++k) source[k] = (short)(8000 * sin((position + k) * .1));
    position += frames;
    *bytes = frames * 2;
    *data = source;
    return noErr;
}

static OSStatus render(void *user, AudioUnitRenderActionFlags *flags, const AudioTimeStamp *time, UInt32 bus, UInt32 frames,
                       AudioBufferList *io)
{
    if (++calls > 100) return 'many';
    for (UInt32 k = 0; k < frames; ++k) floats[k] = (float)(.25 * sin((position + k) * .1));
    position += frames;
    for (UInt32 k = 0; k < io->mNumberBuffers; ++k) memcpy(io->mBuffers[k].mData, floats, frames * 4);
    return noErr;
}

/* in a sine each value follows from the two before it */
static double before[2];
static long off;
static void follow(const float *out, UInt32 frames, double rate, int skip)
{
    double w = 2 * cos(.1 * rate / 44100);
    for (UInt32 k = 0; k < frames; ++k) {
        if (!skip && fabs(w * before[1] - before[0] - out[k]) > .001) ++off;
        before[0] = before[1];
        before[1] = out[k];
    }
}

static void convert(double rate, int renders, int planes, int simple)
{
    AudioStreamBasicDescription in = {rate, kAudioFormatLinearPCM, planes > 1 ? 0x2c : 0xc, 2, 1, 2, planes, 16, 0};
    AudioStreamBasicDescription out = {44100, kAudioFormatLinearPCM, 9, 4, 1, 4, 1, 32, 0};
    AudioConverterRef converter;
    if (AudioConverterNew(&in, &out, &converter)) return;
    int full = 0;
    position = 0;
    off = 0;
    for (int k = 0; k < renders; ++k) {
        float made[FRAMES + 1];
        made[FRAMES] = 5;
        calls = 0;
        OSStatus s;
        UInt32 size = simple ? sizeof(float) * FRAMES : FRAMES;
        if (simple) {
            s = AudioConverterFillBuffer(converter, simple_input, NULL, &size, made);
            size /= 4;
        } else {
            AudioBufferList list = {1, {{1, sizeof(float) * FRAMES, made}}};
            s = AudioConverterFillComplexBuffer(converter, complex_input, NULL, &size, &list, NULL);
            if (list.mBuffers[0].mDataByteSize != size * 4) printf("%u bytes for %u frames\n", (unsigned)list.mBuffers[0].mDataByteSize, (unsigned)size);
        }
        if (s) {
            printf("buffer %d: status %d after %u frames\n", k, (int)s, (unsigned)size);
            break;
        }
        full += size == FRAMES && made[FRAMES] == 5;
        follow(made, FRAMES, rate, k < 2);
    }
    double needed = (double)renders * FRAMES * rate / 44100;
    printf("%s %.0f Hz: %d of %d buffers full, %ld frames off, %s\n", simple ? "simple" : "complex", rate, full, renders, off,
           position >= needed && position < needed + 100 ? "read as much as needed" : "read something else");
    AudioConverterDispose(converter);
}

/* a list with too many buffers is refused, and the input function may reset the converter it serves */
static void planar(double rate, int renders, int reset)
{
    AudioStreamBasicDescription in = {rate, kAudioFormatLinearPCM, 0x2c, 2, 1, 2, 2, 16, 0};
    AudioStreamBasicDescription out = {44100, kAudioFormatLinearPCM, 0x29, 4, 1, 4, 2, 32, 0};
    AudioConverterRef converter;
    if (AudioConverterNew(&in, &out, &converter)) return;
    int full = 0, refused = 0, same = 0;
    position = 0;
    resetting = reset;
    for (int k = 0; k < renders; ++k) {
        static float made[6][FRAMES];
        struct { UInt32 count; AudioBuffer buffers[6]; } list = {6};
        for (int n = 0; n < 6; ++n) list.buffers[n] = (AudioBuffer){1, sizeof(made[n]), made[n]};
        UInt32 frames = FRAMES;
        calls = 0;
        refused += AudioConverterFillComplexBuffer(converter, complex_input, NULL, &frames, (AudioBufferList *)&list, NULL) == -50 && !calls;
        list.count = 2;
        for (int n = 0; n < 6; ++n) list.buffers[n].mDataByteSize = sizeof(made[n]);
        frames = FRAMES;
        full += !AudioConverterFillComplexBuffer(converter, complex_input, NULL, &frames, (AudioBufferList *)&list, NULL) && frames == FRAMES;
        same += !memcmp(made[0], made[1], sizeof(made[0]));
    }
    printf("planar %.0f Hz%s: %d of %d buffers full, %d the same on both sides, 6 buffers refused %d times\n", rate,
           reset ? " with resets" : "", full, renders, same, refused);
    resetting = 0;
    AudioConverterDispose(converter);
}

static OSStatus count_up(void *user, AudioUnitRenderActionFlags *flags, const AudioTimeStamp *time, UInt32 bus, UInt32 frames,
                         AudioBufferList *io)
{
    ++calls;
    for (UInt32 k = 0; k < frames; ++k) ((float *)io->mBuffers[0].mData)[k] = (float)++position;
    return noErr;
}

static void single_frames(void)
{
    ComponentDescription d = {'aufc', 'conv', 'appl', 0, 0};
    AudioUnit u;
    if (OpenAComponent(FindNextComponent(NULL, &d), &u)) return;
    AudioStreamBasicDescription format = {44100, kAudioFormatLinearPCM, 0x29, 4, 1, 4, 1, 32, 0};
    AURenderCallbackStruct callback = {count_up, NULL};
    AudioUnitSetProperty(u, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &format, sizeof(format));
    AudioUnitSetProperty(u, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Output, 0, &format, sizeof(format));
    AudioUnitSetProperty(u, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &callback, sizeof(callback));
    AudioUnitInitialize(u);
    int wrong = 0;
    float expected = 0;
    AudioTimeStamp time = {0};
    time.mFlags = kAudioTimeStampSampleTimeValid;
    calls = position = 0;
    for (int k = 0; k < 60; ++k) {
        float made[64] = {0};
        UInt32 frames = k ? 1 : 64;
        AudioBufferList list = {1, {{1, frames * 4, made}}};
        AudioUnitRenderActionFlags flags = 0;
        AudioUnitRender(u, &flags, &time, 0, frames, &list);
        time.mSampleTime += frames;
        for (UInt32 n = 0; n < frames; ++n) wrong += made[n] != ++expected;
    }
    printf("unit one frame at a time: %lu calls, %d samples wrong\n", calls, wrong);
    CloseComponent(u);
}

static void unit(double rate, int renders)
{
    ComponentDescription d = {'aufc', 'conv', 'appl', 0, 0};
    AudioUnit u;
    if (OpenAComponent(FindNextComponent(NULL, &d), &u)) return;
    AudioStreamBasicDescription in = {rate, kAudioFormatLinearPCM, 0x29, 4, 1, 4, 1, 32, 0}, out = in;
    out.mSampleRate = 44100;
    AURenderCallbackStruct callback = {render, NULL};
    AudioUnitSetProperty(u, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &in, sizeof(in));
    AudioUnitSetProperty(u, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Output, 0, &out, sizeof(out));
    AudioUnitSetProperty(u, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &callback, sizeof(callback));
    AudioUnitInitialize(u);
    int good = 0;
    for (int k = 0; k < renders; ++k) {
        float made[FRAMES];
        AudioBufferList list = {1, {{1, sizeof(made), made}}};
        AudioTimeStamp time = {0};
        AudioUnitRenderActionFlags flags = 0;
        time.mSampleTime = (double)k * FRAMES;
        time.mFlags = kAudioTimeStampSampleTimeValid;
        calls = 0;
        good += !AudioUnitRender(u, &flags, &time, 0, FRAMES, &list);
    }
    printf("unit %.0f Hz: %d of %d renders\n", rate, good, renders);
    CloseComponent(u);
}

int main(void)
{
    convert(38404, 400, 2, 0);
    convert(27668, 400, 1, 0);
    convert(35293, 400, 1, 1);
    convert(16538, 2700, 2, 0);
    convert(22050, 400, 1, 0);
    unit(38404, 400);
    unit(22050, 100);
    single_frames();
    planar(22050, 400, 0);
    planar(38404, 400, 0);
    planar(38404, 400, 1);
    return 0;
}
