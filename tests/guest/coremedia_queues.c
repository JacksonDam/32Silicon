// framework: CoreMedia
// framework: CoreAudio
// framework: CoreFoundation
// target: 10.13
// Bytes of block buffers, lists of audio buffers, and the two kinds of queues.
#include <CoreMedia/CoreMedia.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int calls;

static CMTime duration(CMBufferRef buffer, void *context)
{
    ++calls;
    return CMTimeMake(CFDataGetLength(buffer), *(int *)context);
}
static CMTime when(CMBufferRef buffer, void *context) { return CMTimeMake(CFDataGetBytePtr(buffer)[0], *(int *)context); }
static CFComparisonResult order(CMBufferRef a, CMBufferRef b, void *context)
{
    const int x = CFDataGetBytePtr(a)[0], y = CFDataGetBytePtr(b)[0];
    return x < y ? kCFCompareLessThan : x > y ? kCFCompareGreaterThan : kCFCompareEqualTo;
}
static size_t size_of(CMBufferRef buffer, void *context) { return CFDataGetLength(buffer) * 10; }

static CFDataRef data(int first, int length)
{
    UInt8 bytes[16] = {(UInt8)first};
    return CFDataCreate(NULL, bytes, length);
}

static void blocks(void)
{
    CMBlockBufferRef a = NULL, joined = NULL;
    size_t here = 0, total = 0;
    char *bytes = NULL, space[16] = "";
    OSStatus r = CMBlockBufferCreateWithMemoryBlock(NULL, NULL, 16, NULL, NULL, 0, 16, kCMBlockBufferAssureMemoryNowFlag, &a);
    OSStatus q = CMBlockBufferGetDataPointer(a, 0, &here, &total, &bytes);
    printf("pointer %d %d, %d of %d\n", (int)r, (int)q, (int)here, (int)total);
    strcpy(bytes, "written there");
    char back[8] = "";
    CMBlockBufferCopyDataBytes(a, 8, 5, back);
    printf("read \"%s\"\n", back);
    char *more = malloc(6);
    memcpy(more, "-tail", 6);
    r = CMBlockBufferAppendMemoryBlock(a, more, 6, kCFAllocatorMalloc, NULL, 0, 6, 0);
    q = CMBlockBufferGetDataPointer(a, 4, &here, &total, &bytes);
    printf("appended %d, %d of %d\n", (int)r, (int)here, (int)total);
    char *seen = NULL;
    r = CMBlockBufferAccessDataBytes(a, 10, 8, space, &seen);
    printf("across %d, in the space given %d, \"%.3s\" \"%s\"\n", (int)r, seen == space, seen, seen + 6);
    r = CMBlockBufferCreateContiguous(NULL, a, NULL, NULL, 0, 0, 0, &joined);
    q = CMBlockBufferGetDataPointer(joined, 0, &here, &total, &bytes);
    printf("joined %d, %d of %d, \"%s\" \"%s\"\n", (int)r, (int)here, (int)total, bytes, bytes + 16);
    printf("beyond %d\n", (int)CMBlockBufferGetDataPointer(joined, 99, &here, &total, &bytes));
    CFRelease(joined);
    CFRelease(a);
}

static void sound(void)
{
    AudioStreamBasicDescription pcm = {44100, kAudioFormatLinearPCM, kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked, 4, 1, 4, 2, 16, 0};
    AudioChannelLayout layout = {kAudioChannelLayoutTag_Stereo};
    CMAudioFormatDescriptionRef format = NULL;
    OSStatus r = CMAudioFormatDescriptionCreate(NULL, &pcm, sizeof(layout), &layout, 0, NULL, NULL, &format);
    size_t size = 0;
    const AudioChannelLayout *back = CMAudioFormatDescriptionGetChannelLayout(format, &size);
    printf("format %d, layout %d\n", (int)r, back && back->mChannelLayoutTag == kAudioChannelLayoutTag_Stereo);
    const AudioFormatListItem *items = CMAudioFormatDescriptionGetFormatList(format, &size);
    printf("%d formats, rate %.0f\n", (int)(size / sizeof(*items)), items ? items[0].mASBD.mSampleRate : 0);
    items = CMAudioFormatDescriptionGetMostCompatibleFormat(format);
    printf("most compatible %d channels\n", items ? (int)items->mASBD.mChannelsPerFrame : 0);

    short frames[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    CMSampleBufferRef sample = NULL;
    CMSampleTimingInfo timing = {CMTimeMake(1, 44100), CMTimeMake(100, 44100), kCMTimeInvalid};
    size_t each = 4;
    r = CMSampleBufferCreate(NULL, NULL, false, NULL, NULL, format, 4, 1, &timing, 1, &each, &sample);
    AudioBufferList list = {1, {{2, sizeof(frames), frames}}};
    OSStatus q = CMSampleBufferSetDataBufferFromAudioBufferList(sample, NULL, NULL, 0, &list);
    printf("sample %d, filled %d, %d bytes\n", (int)r, (int)q, (int)CMSampleBufferGetTotalSampleSize(sample));
    size_t sizes[4] = {0};
    CMItemCount needed = 0;
    r = CMSampleBufferGetSampleSizeArray(sample, 4, sizes, &needed);
    printf("sizes %d, %d of %d\n", (int)r, (int)sizes[0], (int)needed);
    AudioBufferList out = {0};
    CMBlockBufferRef holder = NULL;
    r = CMSampleBufferGetAudioBufferListWithRetainedBlockBuffer(sample, &size, NULL, 0, NULL, NULL, 0, NULL);
    printf("list %d needs one %d", (int)r, size == sizeof(out));
    r = CMSampleBufferGetAudioBufferListWithRetainedBlockBuffer(sample, NULL, &out, sizeof(out), NULL, NULL, kCMSampleBufferFlag_AudioBufferList_Assure16ByteAlignment, &holder);
    const short *samples = out.mBuffers[0].mData;
    printf(", got %d: %d buffer, %d channels, %d bytes, last %d, kept %d\n", (int)r, (int)out.mNumberBuffers, (int)out.mBuffers[0].mNumberChannels,
           (int)out.mBuffers[0].mDataByteSize, samples ? samples[7] : -1, holder != NULL);
    if (holder) CFRelease(holder);
    short copied[4] = {0};
    AudioBufferList into = {1, {{2, sizeof(copied), copied}}};
    r = CMSampleBufferCopyPCMDataIntoAudioBufferList(sample, 1, 2, &into);
    printf("copied %d: %d %d %d %d\n", (int)r, copied[0], copied[1], copied[2], copied[3]);
    CFRelease(sample);
    CFRelease(format);
}

static void video(void)
{
    static const uint8_t sps[] = {0x67, 0x42, 0x00, 0x0a, 0xf8, 0x41, 0xa2}, pps[] = {0x68, 0xce, 0x38, 0x80};
    const uint8_t *const sets[] = {sps, pps};
    const size_t sizes[] = {sizeof(sps), sizeof(pps)};
    CMFormatDescriptionRef format = NULL;
    OSStatus r = CMVideoFormatDescriptionCreateFromH264ParameterSets(NULL, 2, sets, sizes, 4, &format);
    CMVideoDimensions d = format ? CMVideoFormatDescriptionGetDimensions(format) : (CMVideoDimensions){0, 0};
    printf("h264 %d, %d x %d\n", (int)r, (int)d.width, (int)d.height);
    if (!format) return;
    const uint8_t *set = NULL;
    size_t size = 0, count = 0;
    int header = 0;
    r = CMVideoFormatDescriptionGetH264ParameterSetAtIndex(format, 1, &set, &size, &count, &header);
    printf("set %d, %d bytes of %d sets, header %d, same %d\n", (int)r, (int)size, (int)count, header, size == sizeof(pps) && !memcmp(set, pps, size));
    CFRelease(format);
}

static void queues(void)
{
    CMSimpleQueueRef simple = NULL;
    int a = 1, b = 2, c = 3;
    OSStatus r = CMSimpleQueueCreate(NULL, 2, &simple);
    printf("simple %d: %d %d, full %d", (int)r, (int)CMSimpleQueueEnqueue(simple, &a), (int)CMSimpleQueueEnqueue(simple, &b), (int)CMSimpleQueueEnqueue(simple, &c));
    printf(", head %d", *(const int *)CMSimpleQueueGetHead(simple));
    const int *first = CMSimpleQueueDequeue(simple), *second = CMSimpleQueueDequeue(simple);
    printf(", %d %d, empty %d\n", *first, *second, CMSimpleQueueDequeue(simple) == NULL);
    CFRelease(simple);

    int scale = 10;
    CMBufferCallbacks callbacks = {1, &scale, NULL, when, duration, NULL, order, NULL, size_of};
    CMBufferQueueRef queue = NULL;
    r = CMBufferQueueCreate(NULL, 0, &callbacks, &queue);
    int firsts[] = {5, 1, 3};
    for (int k = 0; k < 3; ++k) {
        CFDataRef d = data(firsts[k], k + 2);
        CMBufferQueueEnqueue(queue, d);
        CFRelease(d);
    }
    CMTime total = CMBufferQueueGetDuration(queue), min = CMBufferQueueGetMinPresentationTimeStamp(queue);
    printf("queue %d: %d buffers, %d/%d long, first at %d, size %d, asked %d\n", (int)r, (int)CMBufferQueueGetBufferCount(queue), (int)total.value,
           (int)total.timescale, (int)min.value, (int)CMBufferQueueGetTotalSize(queue), calls >= 3);
    CFDataRef d;
    while ((d = CMBufferQueueDequeueAndRetain(queue))) {
        printf("%d ", CFDataGetBytePtr(d)[0]);
        CFRelease(d);
    }
    printf("empty %d\n", CMBufferQueueIsEmpty(queue));
    CFRelease(queue);

    const CMBufferCallbacks *ready = CMBufferQueueGetCallbacksForUnsortedSampleBuffers();
    const CMBufferCallbacks *sorted = CMBufferQueueGetCallbacksForSampleBuffersSortedByOutputPTS();
    printf("ready-made: version %d, compares %d %d\n", (int)ready->version, ready->compare != NULL, sorted->compare != NULL);
    CMBufferCallbacks changed = *sorted;
    for (int pass = 0; pass < 2; ++pass) {
        r = CMBufferQueueCreate(NULL, 0, pass ? &changed : sorted, &queue);
        for (int k = 0; k < 3; ++k) {
            CMSampleBufferRef sample = NULL;
            CMSampleTimingInfo timing = {CMTimeMake(1, 30), CMTimeMake(firsts[k], 30), kCMTimeInvalid};
            CMSampleBufferCreate(NULL, NULL, true, NULL, NULL, NULL, 1, 1, &timing, 0, NULL, &sample);
            CMBufferQueueEnqueue(queue, sample);
            CFRelease(sample);
        }
        printf("sorted %d:", (int)r);
        CMSampleBufferRef sample;
        while ((sample = (CMSampleBufferRef)CMBufferQueueDequeueAndRetain(queue))) {
            printf(" %d", (int)CMSampleBufferGetPresentationTimeStamp(sample).value);
            CFRelease(sample);
        }
        printf("\n");
        CFRelease(queue);
    }
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    blocks();
    sound();
    video();
    queues();
    return 0;
}
