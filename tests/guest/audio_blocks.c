// target: 10.8
// framework: CoreAudio
// framework: AudioToolbox
// framework: AudioUnit
// Audio devices with blocks, and audio units that process buffers without a graph.
#include <AudioToolbox/AudioToolbox.h>
#include <CoreAudio/CoreAudio.h>
#include <dispatch/dispatch.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "audio_check.h"

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

static void devices(void)
{
    AudioObjectPropertyAddress address = {kAudioHardwarePropertyDefaultOutputDevice, kAudioObjectPropertyScopeGlobal, 0};
    AudioObjectID device = 0;
    UInt32 size = sizeof(device);
    AudioObjectGetPropertyData(kAudioObjectSystemObject, &address, 0, NULL, &size, &device);
    dispatch_queue_t queue = dispatch_queue_create("audio", NULL);
    __block unsigned calls = 0, bad = 0;
    AudioDeviceIOProcID proc = NULL;
    static char mark;
    dispatch_queue_set_specific(queue, &mark, &mark, NULL);
    OSStatus s = AudioDeviceCreateIOProcIDWithBlock(&proc, device, queue, ^(const AudioTimeStamp *now, const AudioBufferList *input,
        const AudioTimeStamp *input_time, AudioBufferList *output, const AudioTimeStamp *output_time) {
      if (!now || !output || !output->mNumberBuffers || !output->mBuffers[0].mData || dispatch_get_specific(&mark) != &mark ||
          !(output_time->mFlags & kAudioTimeStampSampleTimeValid))
          ++bad;
      for (UInt32 k = 0; k < output->mNumberBuffers; ++k) memset(output->mBuffers[k].mData, 0, output->mBuffers[k].mDataByteSize);
      ++calls;
    });
    printf("block for a device: %d %d\n", (int)s, proc != NULL);
    printf("start %d\n", (int)AudioDeviceStart(device, proc));
    for (int k = 0; k < 400 && calls < 5; ++k) usleep(10000);
    printf("stop %d\n", (int)AudioDeviceStop(device, proc));
    printf("destroy %d\n", (int)AudioDeviceDestroyIOProcID(device, proc));
    printf("called %d, bad %u\n", calls >= 5, bad);

    __block int heard = 0;
    AudioObjectPropertyListenerBlock listener = ^(UInt32 count, const AudioObjectPropertyAddress *addresses) { heard += (int)count; };
    address.mSelector = kAudioDevicePropertyNominalSampleRate;
    printf("listener %d\n", (int)AudioObjectAddPropertyListenerBlock(device, &address, queue, listener));
    printf("no such object %d\n", AudioObjectAddPropertyListenerBlock(0x7ffffff0, &address, queue, listener) != 0);
    printf("removed %d\n", (int)AudioObjectRemovePropertyListenerBlock(device, &address, queue, listener));
    dispatch_sync(queue, ^{});
    printf("heard %d\n", heard);
    dispatch_release(queue);
}

static void processing(void)
{
    AudioComponentDescription wanted = {kAudioUnitType_Effect, kAudioUnitSubType_LowPassFilter, kAudioUnitManufacturer_Apple, 0, 0};
    AudioComponent found = AudioComponentFindNext(NULL, &wanted);
    AudioUnit unit = NULL;
    printf("effect %d %d\n", found != NULL, (int)AudioComponentInstanceNew(found, &unit));
    CFDictionaryRef info = NULL;
    OSStatus s = AudioComponentCopyConfigurationInfo(found, &info);
    printf("configuration %d %d\n", (int)s, info && CFGetTypeID(info) == CFDictionaryGetTypeID());
    if (info) CFRelease(info);
    AudioStreamBasicDescription format = {44100, kAudioFormatLinearPCM, kAudioFormatFlagsNativeFloatPacked | kAudioFormatFlagIsNonInterleaved,
                                          4, 1, 4, 2, 32, 0};
    AudioUnitSetProperty(unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &format, sizeof(format));
    AudioUnitSetProperty(unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Output, 0, &format, sizeof(format));
    AudioUnitSetParameter(unit, kLowPassParam_CutoffFrequency, kAudioUnitScope_Global, 0, 500, 0);
    printf("ready %d\n", (int)AudioUnitInitialize(unit));
    static float samples[2][512];
    for (int k = 0; k < 512; ++k) {
        samples[0][k] = k & 1 ? 0.5f : -0.5f;
        samples[1][k] = 0.25f;
    }
    struct { UInt32 count; AudioBuffer buffers[2]; } list = {2, {{1, sizeof(samples[0]), samples[0]}, {1, sizeof(samples[1]), samples[1]}}};
    AudioTimeStamp time = {0};
    time.mFlags = kAudioTimeStampSampleTimeValid;
    AudioUnitRenderActionFlags flags = 0;
    s = AudioUnitProcess(unit, &flags, &time, 512, (AudioBufferList *)&list);
    float high = 0;
    for (int k = 300; k < 512; ++k) high = samples[0][k] > high ? samples[0][k] : high;
    printf("processed %d: the high tone is gone %d, the steady level stays %d\n", (int)s, high < 0.01f,
           samples[1][511] > 0.2f && samples[1][511] < 0.3f);
    AudioComponentInstanceDispose(unit);
}

int main(void)
{
    if (!audio_check_muted()) return 1;
    devices();
    processing();
    return 0;
}
