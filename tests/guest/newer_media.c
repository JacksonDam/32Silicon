// target: 10.9
// CoreMedia times, clocks, timebases and buffers, and VideoToolbox sessions with callbacks and blocks.
#include <CoreMedia/CoreMedia.h>
#include <VideoToolbox/VideoToolbox.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void show(const char *label, CMTime t)
{
    printf("%s: %lld/%d flags %u epoch %lld\n", label, t.value, (int)t.timescale, (unsigned)t.flags, t.epoch);
}

static void show_range(const char *label, CMTimeRange r)
{
    printf("%s: %lld/%d for %lld/%d\n", label, r.start.value, (int)r.start.timescale, r.duration.value, (int)r.duration.timescale);
}

static void times(void)
{
    CMTime a = CMTimeMake(3, 2), b = CMTimeMake(-7, 5);
    CMTimeRange r = CMTimeRangeMake(CMTimeMake(1, 1), CMTimeMake(4, 1)), s = CMTimeRangeMake(CMTimeMake(3, 1), CMTimeMake(9, 1));
    show("multiply", CMTimeMultiply(a, 4));
    show("multiply by a number", CMTimeMultiplyByFloat64(a, 0.5));
    show("absolute", CMTimeAbsoluteValue(b));
    show("maximum", CMTimeMaximum(a, b));
    show("minimum", CMTimeMinimum(a, b));
    show("with epoch", CMTimeMakeWithEpoch(5, 6, 7));
    show("clamped", CMTimeClampToRange(CMTimeMake(90, 1), r));
    show("mapped", CMTimeMapTimeFromRangeToRange(CMTimeMake(2, 1), r, s));
    show("end", CMTimeRangeGetEnd(r));
    show_range("union", CMTimeRangeGetUnion(r, s));
    show_range("intersection", CMTimeRangeGetIntersection(r, s));
    show_range("from to", CMTimeRangeFromTimeToTime(CMTimeMake(1, 4), CMTimeMake(3, 4)));
    printf("contains %d %d, equal %d %d\n", CMTimeRangeContainsTime(r, a), CMTimeRangeContainsTimeRange(r, s),
           CMTimeRangeEqual(r, r), CMTimeRangeEqual(r, s));
    CFDictionaryRef d = CMTimeCopyAsDictionary(a, NULL);
    show("through a dictionary", CMTimeMakeFromDictionary(d));
    CFRelease(d);
    CFDictionaryRef e = CMTimeRangeCopyAsDictionary(s, NULL);
    show_range("range through a dictionary", CMTimeRangeMakeFromDictionary(e));
    CFRelease(e);
}

static void sources(void)
{
    CMTimebaseRef first = NULL, second = NULL;
    CMClockRef clock = CMClockGetHostTimeClock();
    printf("from a clock %d", (int)CMTimebaseCreateWithSourceClock(NULL, clock, &first));
    printf(", from a timebase %d\n", (int)CMTimebaseCreateWithSourceTimebase(NULL, first, &second));
    CMClockRef of_first = CMTimebaseCopySourceClock(first), last = CMTimebaseCopyUltimateSourceClock(second);
    CMTimebaseRef of_second = CMTimebaseCopySourceTimebase(second);
    CMClockOrTimebaseRef any = CMTimebaseCopySource(second);
    printf("sources %d %d %d %d\n", of_first == clock, last == clock, of_second == first, any == (CMClockOrTimebaseRef)first);
    CFRelease(any);
    CFRelease(of_first);
    CFRelease(of_second);
    CFRelease(last);
    printf("changed %d", (int)CMTimebaseSetSourceClock(second, clock));
    of_first = CMTimebaseCopySourceClock(second);
    printf(" %d", of_first == clock);
    CFRelease(of_first);
    printf(" %d", (int)CMTimebaseSetSourceTimebase(second, first));
    of_second = CMTimebaseCopySourceTimebase(second);
    printf(" %d\n", of_second == first);
    CFRelease(of_second);
    CFRelease(second);
    CFRelease(first);
}

static void hevc(void)
{
    static const uint8_t video[] = {0x40, 0x01, 0x0c, 0x01, 0xff, 0xff, 0x01, 0x60, 0x00, 0x00, 0x03, 0x00, 0xb0, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00, 0x1e, 0x15, 0xc0, 0x90},
                         sequence[] = {0x42, 0x01, 0x01, 0x01, 0x60, 0x00, 0x00, 0x03, 0x00, 0xb0, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00, 0x1e, 0xa0, 0x14, 0x20, 0x61, 0xc2, 0x3e, 0x20, 0x57, 0xb9, 0x16, 0x54, 0x40},
                         picture[] = {0x44, 0x01, 0xc0, 0x2c, 0xbc, 0x14, 0xc9};
    const uint8_t *sets[3] = {video, sequence, picture}, *set = NULL;
    const size_t sizes[3] = {sizeof(video), sizeof(sequence), sizeof(picture)};
    CMFormatDescriptionRef format = NULL;
    printf("HEVC %d", (int)CMVideoFormatDescriptionCreateFromHEVCParameterSets(NULL, 3, sets, sizes, 4, NULL, &format));
    CMVideoDimensions size = CMVideoFormatDescriptionGetDimensions(format);
    printf(" %d %d %d\n", size.width, size.height, CMFormatDescriptionGetMediaSubType(format) == kCMVideoCodecType_HEVC);
    size_t length = 0, count = 0;
    int header = 0;
    printf("second set %d", (int)CMVideoFormatDescriptionGetHEVCParameterSetAtIndex(format, 1, &set, &length, &count, &header));
    printf(" %d of %d, header %d, same %d\n", (int)length, (int)count, header, length == sizeof(sequence) && !memcmp(set, sequence, length));
    CFRelease(format);
    VTRegisterProfessionalVideoWorkflowVideoEncoders();
}

static void clocks(void)
{
    CMTimebaseRef base = NULL;
    CMClockRef clock = CMClockGetHostTimeClock();
    CMTime now = CMClockGetTime(clock), later;
    printf("clock runs %d\n", now.value > 0 && CMTIME_IS_NUMERIC(now));
    printf("timebase %d\n", (int)CMTimebaseCreateWithMasterClock(NULL, clock, &base));
    printf("set %d %d\n", (int)CMTimebaseSetTime(base, CMTimeMake(30, 10)), (int)CMTimebaseSetRate(base, 0));
    show("timebase time", CMTimebaseGetTime(base));
    printf("rate %g", CMTimebaseGetRate(base));
    CMTimebaseSetRateAndAnchorTime(base, 2, CMTimeMake(100, 1), now);
    double rate = 0;
    CMTime at = kCMTimeInvalid;
    printf(", then %d", (int)CMTimebaseGetTimeAndRate(base, &at, &rate));
    later = CMClockGetTime(clock);
    double passed = CMTimeGetSeconds(at) - 100, bound = 2 * CMTimeGetSeconds(CMTimeSubtract(later, now));
    printf(" %g, in step with the clock %d\n", rate, passed >= 0 && passed <= bound + 0.001);
    printf("same clock %d\n", CMTimebaseGetMasterClock(base) == clock);
    CFRelease(base);
}

static int samples_seen;

static OSStatus each_sample(CMSampleBufferRef sample, CMItemCount index, void *context)
{
    printf("  sample %d of %s: size %d\n", (int)index, (char *)context, (int)CMSampleBufferGetSampleSize(sample, 0));
    ++samples_seen;
    return 0;
}

static void buffers(void)
{
    CMBlockBufferRef whole = NULL, part = NULL, all = NULL;
    char bytes[16], text[8] = "";
    printf("empty block %d", (int)CMBlockBufferCreateEmpty(NULL, 2, 0, &all));
    printf(" %d\n", CMBlockBufferIsEmpty(all));
    CMBlockBufferCreateWithMemoryBlock(NULL, NULL, 16, kCFAllocatorDefault, NULL, 0, 16, kCMBlockBufferAssureMemoryNowFlag, &whole);
    printf("fill %d %d\n", (int)CMBlockBufferFillDataBytes('a', whole, 0, 16), (int)CMBlockBufferReplaceDataBytes("xyz", whole, 4, 3));
    printf("reference %d %d\n", (int)CMBlockBufferCreateWithBufferReference(NULL, whole, 3, 5, 0, &part),
           (int)CMBlockBufferAppendBufferReference(all, part, 0, 0, 0));
    CMBlockBufferCopyDataBytes(all, 0, 5, text);
    printf("contents %s, contiguous %d\n", text, CMBlockBufferIsRangeContiguous(all, 0, 5));
    CMBlockBufferCopyDataBytes(whole, 0, 16, bytes);
    printf("all %.16s\n", bytes);

    CMFormatDescriptionRef format = NULL;
    printf("format %d", (int)CMVideoFormatDescriptionCreate(NULL, kCMVideoCodecType_JPEG, 320, 200, NULL, &format));
    CMVideoDimensions size = CMVideoFormatDescriptionGetDimensions(format);
    CGSize shown = CMVideoFormatDescriptionGetPresentationDimensions(format, true, true);
    printf(" %dx%d shown %gx%g type %d\n", (int)size.width, (int)size.height, shown.width, shown.height,
           CMFormatDescriptionGetMediaSubType(format) == kCMVideoCodecType_JPEG);
    CMSampleTimingInfo timing[3], back[3];
    for (int k = 0; k < 3; ++k) {
        timing[k].duration = CMTimeMake(1, 30);
        timing[k].presentationTimeStamp = CMTimeMake(k, 30);
        timing[k].decodeTimeStamp = kCMTimeInvalid;
    }
    const size_t sizes[3] = {4, 6, 6};
    CMSampleBufferRef sample = NULL, moved = NULL, range = NULL;
    printf("sample %d", (int)CMSampleBufferCreate(NULL, whole, true, NULL, NULL, format, 3, 3, timing, 3, sizes, &sample));
    printf(" total %d, ready %d, valid %d\n", (int)CMSampleBufferGetTotalSampleSize(sample), CMSampleBufferDataIsReady(sample),
           CMSampleBufferIsValid(sample));
    CMItemCount needed = 0;
    printf("timing %d", (int)CMSampleBufferGetSampleTimingInfoArray(sample, 3, back, &needed));
    printf(" needs %d, the third at %lld\n", (int)needed, back[2].presentationTimeStamp.value);
    printf("one timing %d at %lld\n", (int)CMSampleBufferGetSampleTimingInfo(sample, 1, back), back[0].presentationTimeStamp.value);
    for (int k = 0; k < 3; ++k) timing[k].presentationTimeStamp = CMTimeMake(100 + k, 30);
    printf("new timing %d", (int)CMSampleBufferCreateCopyWithNewTiming(NULL, sample, 3, timing, &moved));
    show(", first", CMSampleBufferGetPresentationTimeStamp(moved));
    printf("range %d", (int)CMSampleBufferCopySampleBufferForRange(NULL, sample, CFRangeMake(1, 2), &range));
    printf(" of %d\n", (int)CMSampleBufferGetNumSamples(range));
    CMSampleBufferCallForEachSample(sample, each_sample, "three");
    __block int blocks = 0;
    CMSampleBufferCallBlockForEachSample(sample, ^OSStatus(CMSampleBufferRef one, CMItemCount index) {
        blocks += 10 * (int)index + (int)CMSampleBufferGetNumSamples(one);
        return 0;
    });
    printf("seen %d, by block %d\n", samples_seen, blocks);
    CMSetAttachment(sample, CFSTR("note"), CFSTR("kept"), kCMAttachmentMode_ShouldPropagate);
    CMAttachmentMode mode = 0;
    CFStringRef note = CMGetAttachment(sample, CFSTR("note"), &mode);
    printf("attachment %d mode %d\n", note && CFEqual(note, CFSTR("kept")), (int)mode);
    CFRelease(range);
    CFRelease(moved);
    CFRelease(sample);
    CFRelease(format);
    CFRelease(part);
    CFRelease(whole);
    CFRelease(all);
}

static CMSampleBufferRef encoded[8];
static int encoded_count, decoded_count;

static void took_encoded(void *context, void *frame, OSStatus status, VTEncodeInfoFlags flags, CMSampleBufferRef sample)
{
    if (status || !sample || encoded_count == 8) return;
    int index = (int)(size_t)frame;
    if (strcmp(context, "encoder") || index != encoded_count) printf("  wrong context or frame %d\n", index);
    encoded[encoded_count++] = (CMSampleBufferRef)CFRetain(sample);
}

static void took_decoded(void *context, void *frame, OSStatus status, VTDecodeInfoFlags flags, CVImageBufferRef image, CMTime at,
                         CMTime duration)
{
    printf("  %s frame %d: status %d, %dx%d at %lld/%d for %lld/%d\n", (char *)context, (int)(size_t)frame, (int)status,
           (int)CVPixelBufferGetWidth(image), (int)CVPixelBufferGetHeight(image), at.value, (int)at.timescale, duration.value,
           (int)duration.timescale);
    ++decoded_count;
}

static void sessions(void)
{
    VTCompressionSessionRef encoder = NULL;
    OSStatus r = VTCompressionSessionCreate(NULL, 320, 240, kCMVideoCodecType_JPEG, NULL, NULL, NULL, took_encoded, "encoder", &encoder);
    printf("encoder %d\n", (int)r);
    if (r) return;
    float quality = 0.5f;
    CFNumberRef number = CFNumberCreate(NULL, kCFNumberFloatType, &quality), read = NULL;
    r = VTSessionSetProperty(encoder, kVTCompressionPropertyKey_Quality, number);
    printf("quality %d", (int)r);
    r = VTSessionCopyProperty(encoder, kVTCompressionPropertyKey_Quality, NULL, &read);
    printf(" %d %d\n", (int)r, read && CFEqual(read, number));
    CFRelease(number);
    if (read) CFRelease(read);
    for (int k = 0; k < 3; ++k) {
        CVPixelBufferRef image = NULL;
        CVPixelBufferCreate(NULL, 320, 240, kCVPixelFormatType_422YpCbCr8, NULL, &image);
        CVPixelBufferLockBaseAddress(image, 0);
        memset(CVPixelBufferGetBaseAddress(image), 0x80, CVPixelBufferGetBytesPerRow(image) * 240);
        CVPixelBufferUnlockBaseAddress(image, 0);
        r = VTCompressionSessionEncodeFrame(encoder, image, CMTimeMake(k, 25), CMTimeMake(1, 25), NULL, (void *)(size_t)k, NULL);
        if (r) printf("encode %d\n", (int)r);
        CFRelease(image);
    }
    printf("complete %d, encoded %d\n", (int)VTCompressionSessionCompleteFrames(encoder, kCMTimeInvalid), encoded_count);
    VTCompressionSessionInvalidate(encoder);
    CFRelease(encoder);
    if (!encoded_count) return;
    VTDecompressionSessionRef decoder = NULL;
    VTDecompressionOutputCallbackRecord record = {took_decoded, "decoder"};
    r = VTDecompressionSessionCreate(NULL, CMSampleBufferGetFormatDescription(encoded[0]), NULL, NULL, &record, &decoder);
    printf("decoder %d\n", (int)r);
    for (int k = 0; k < encoded_count; ++k) {
        r = VTDecompressionSessionDecodeFrame(decoder, encoded[k], 0, (void *)(size_t)(k + 5), NULL);
        if (r) printf("decode %d\n", (int)r);
        CFRelease(encoded[k]);
    }
    VTDecompressionSessionWaitForAsynchronousFrames(decoder);
    printf("decoded %d\n", decoded_count);
    VTDecompressionSessionInvalidate(decoder);
    CFRelease(decoder);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    times();
    clocks();
    sources();
    hevc();
    buffers();
    sessions();
    return 0;
}
