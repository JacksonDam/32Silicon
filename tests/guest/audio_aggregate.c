// target: 10.9
// framework: CoreAudio
// framework: CoreFoundation
// A description that is not enough for an aggregate device still belongs to the program afterwards.
#include <CoreAudio/CoreAudio.h>
#include <CoreFoundation/CoreFoundation.h>
#include <stdio.h>

int main(void)
{
    int one = 1;
    CFMutableDictionaryRef description = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFNumberRef number = CFNumberCreate(NULL, kCFNumberIntType, &one);
    CFDictionarySetValue(description, CFSTR(kAudioAggregateDeviceIsPrivateKey), number);
    CFRetain(description);
    AudioObjectID device = 0;
    OSStatus status = AudioHardwareCreateAggregateDevice(description, &device);
    printf("refused %d, no device %d, references %ld\n", status != 0, device == 0, (long)CFGetRetainCount(description));
    CFRelease(description);
    printf("still holds %ld\n", (long)CFDictionaryGetCount(description));
    CFRelease(description);
    CFRelease(number);
    return 0;
}
