#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#pragma clang diagnostic ignored "-Wobjc-designated-initializers"

#import <AVFoundation/AVFoundation.h>
#import <AppKit/AppKit.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>

#include "qt_texts.h"
#include "audio.h"
#include "longtail.h"
#include "objc.h"
#include "qt_qtkit.h"
#include "window.h"

#include <mach/mach_time.h>
#include <math.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <pthread.h>
#include <stdatomic.h>
#include <sys/stat.h>

#define CAPTURE_OWN_NAMES(X)                                                                                          \
    X(QTCaptureConnectionFormatDescriptionWillChangeNotification)                                                     \
    X(QTCaptureConnectionFormatDescriptionDidChangeNotification)                                                      \
    X(QTCaptureConnectionAttributeWillChangeNotification) X(QTCaptureConnectionAttributeDidChangeNotification)        \
    X(QTCaptureConnectionChangedAttributeKey) X(QTCaptureDeviceWasConnectedNotification)                              \
    X(QTCaptureDeviceWasDisconnectedNotification) X(QTCaptureDeviceFormatDescriptionsWillChangeNotification)          \
    X(QTCaptureDeviceFormatDescriptionsDidChangeNotification) X(QTCaptureDeviceAttributeWillChangeNotification)       \
    X(QTCaptureDeviceAttributeDidChangeNotification) X(QTCaptureDeviceChangedAttributeKey)                            \
    X(QTCaptureSessionRuntimeErrorNotification) X(QTCaptureSessionErrorKey) X(QTErrorCaptureInputKey)                 \
    X(QTErrorCaptureOutputKey) X(QTErrorDeviceKey) X(QTErrorExcludingDeviceKey) X(QTErrorTimeKey)                     \
    X(QTErrorFileSizeKey) X(QTErrorRecordingSuccesfullyFinishedKey) X(QTSampleBufferExplicitSceneChange)              \
    X(QTSampleBufferTimeStampDiscontinuitySceneChange)

#define CAPTURE_KVC_NAMES(X)                                                                                          \
    X(QTCaptureDeviceSuspendedAttribute, suspended) X(QTCaptureDeviceLinkedDevicesAttribute, linkedDevices)           \
    X(QTCaptureDeviceAvailableInputSourcesAttribute, availableInputSources)                                           \
    X(QTCaptureDeviceInputSourceIdentifierAttribute, inputSourceIdentifier)                                           \
    X(QTCaptureDeviceInputSourceIdentifierKey, identifier)                                                            \
    X(QTCaptureDeviceInputSourceLocalizedDisplayNameKey, localizedDisplayName)                                        \
    X(QTCaptureDeviceLegacySequenceGrabberAttribute, legacySequenceGrabber)                                           \
    X(QTCaptureDeviceAVCTransportControlsAttribute, AVCTransportControls)                                             \
    X(QTCaptureDeviceAVCTransportControlsPlaybackModeKey, playbackMode)                                               \
    X(QTCaptureDeviceAVCTransportControlsSpeedKey, speed)                                                             \
    X(QTCaptureConnectionAudioAveragePowerLevelsAttribute, audioAveragePowerLevels)                                   \
    X(QTCaptureConnectionAudioPeakHoldLevelsAttribute, audioPeakHoldLevels)                                           \
    X(QTCaptureConnectionAudioMasterVolumeAttribute, audioMasterVolume)                                               \
    X(QTCaptureConnectionAudioVolumesAttribute, audioVolumes)                                                         \
    X(QTCaptureConnectionEnabledAudioChannelsAttribute, enabledAudioChannels)                                         \
    X(QTFormatDescriptionAudioStreamBasicDescriptionAttribute, audioStreamBasicDescription)                           \
    X(QTFormatDescriptionAudioMagicCookieAttribute, audioMagicCookie)                                                 \
    X(QTFormatDescriptionAudioChannelLayoutAttribute, audioChannelLayout)                                             \
    X(QTFormatDescriptionVideoCleanApertureDisplaySizeAttribute, videoCleanApertureDisplaySize)                       \
    X(QTFormatDescriptionVideoProductionApertureDisplaySizeAttribute, videoProductionApertureDisplaySize)             \
    X(QTFormatDescriptionVideoEncodedPixelsSizeAttribute, videoEncodedPixelsSize)                                     \
    X(QTSampleBufferSMPTETimeAttribute, SMPTETime) X(QTSampleBufferDateRecordedAttribute, dateRecorded)               \
    X(QTSampleBufferHostTimeAttribute, hostTime) X(QTSampleBufferSceneChangeTypeAttribute, sceneChangeType)

#define OWN_STRING(name) NSString *const name = @TEXT_##name;
#define KVC_STRING(name, value) NSString *const name = @#value;
CAPTURE_OWN_NAMES(OWN_STRING)
CAPTURE_KVC_NAMES(KVC_STRING)

enum {
    QTErrorNoDataCaptured = 1200,
    QTErrorSessionConfigurationChanged = 1201,
    QTErrorDiskFull = 1202,
    QTErrorDeviceWasDisconnected = 1203,
    QTErrorMaximumDurationReached = 1205,
    QTErrorMaximumFileSizeReached = 1206,
    QTErrorDeviceNotConnected = 1300,
    QTErrorDeviceInUseByAnotherApplication = 1301,
    KIND_TEST_CAMERA = 1,
    KIND_TEST_MICROPHONE,
    KIND_HOST,
    FORMAT_2VUY = QT_FOURCC('2', 'v', 'u', 'y'),
    FORMAT_LPCM = QT_FOURCC('l', 'p', 'c', 'm'),
    TEST_WIDTH = 320,
    TEST_HEIGHT = 240,
    TEST_RATE = 44100,
    TEST_FRAMES = 1024,
    VIDEO_SCALE = 600,
};

@class QTCaptureSession, QTCaptureDevice, QTCaptureConnection, QTCaptureOutput, QTCaptureDeviceInput;

static NSError *capture_error(NSInteger code, NSDictionary *info)
{
    return [NSError errorWithDomain:QTKitErrorDomain code:code userInfo:info];
}

static void raise_argument(NSString *text) { [NSException raise:NSInvalidArgumentException format:@"%@", text]; }

static int same_string(NSString *a, NSString *b) { return [a isKindOfClass:[NSString class]] && [a isEqualToString:b]; }

@interface S32Media : NSObject {
@public
    NSData *bytes;
    BOOL video;
    int width, height;
    uint32_t format;
    double rate;
    int channels;
    uint32_t frames;
    uint64_t host_time;
    double seconds;
}
@end

@implementation S32Media
- (void)dealloc
{
    [bytes release];
    [super dealloc];
}
@end

static void yuv_to_argb(const uint8_t *src, int width, int height, size_t src_row, uint8_t *dst, size_t dst_row)
{
    for (int y = 0; y < height; ++y) {
        const uint8_t *s = src + (size_t)y * src_row;
        uint8_t *d = dst + (size_t)y * dst_row;
        for (int x = 0; x + 1 < width + 1; x += 2) {
            int cb = s[2 * x] - 128, y0 = s[2 * x + 1], cr = s[2 * x + 2] - 128, y1 = s[2 * x + 3];
            for (int k = 0; k < 2 && x + k < width; ++k) {
                int l = k ? y1 : y0;
                int r = l + (int)lround(1.402 * cr), g = l - (int)lround(0.344 * cb + 0.714 * cr), b = l + (int)lround(1.772 * cb);
                uint8_t *p = d + 4 * (size_t)(x + k);
                p[0] = 255;
                p[1] = (uint8_t)(r < 0 ? 0 : r > 255 ? 255 : r);
                p[2] = (uint8_t)(g < 0 ? 0 : g > 255 ? 255 : g);
                p[3] = (uint8_t)(b < 0 ? 0 : b > 255 ? 255 : b);
            }
        }
    }
}

static void argb_to_yuv(const uint8_t *src, int width, int height, size_t src_row, uint8_t *dst, size_t dst_row)
{
    for (int y = 0; y < height; ++y) {
        const uint8_t *s = src + (size_t)y * src_row;
        uint8_t *d = dst + (size_t)y * dst_row;
        for (int x = 0; x < width; x += 2) {
            const uint8_t *a = s + 4 * (size_t)x, *b = x + 1 < width ? a + 4 : a;
            double l0 = 0.299 * a[1] + 0.587 * a[2] + 0.114 * a[3], l1 = 0.299 * b[1] + 0.587 * b[2] + 0.114 * b[3];
            double r = (a[1] + b[1]) / 2.0, g = (a[2] + b[2]) / 2.0, bl = (a[3] + b[3]) / 2.0, l = (l0 + l1) / 2;
            (void)g;
            int cb = (int)lround((bl - l) / 1.772 + 128), cr = (int)lround((r - l) / 1.402 + 128);
            d[2 * x] = (uint8_t)(cb < 0 ? 0 : cb > 255 ? 255 : cb);
            d[2 * x + 1] = (uint8_t)lround(l0);
            d[2 * x + 2] = (uint8_t)(cr < 0 ? 0 : cr > 255 ? 255 : cr);
            d[2 * x + 3] = (uint8_t)lround(l1);
        }
    }
}

static uint8_t *media_argb(S32Media *m, int width, int height)
{
    size_t row = (size_t)m->width * 4;
    uint8_t *full = malloc(row * (size_t)m->height);
    if (!full) return NULL;
    yuv_to_argb([m->bytes bytes], m->width, m->height, (size_t)m->width * 2, full, row);
    if (width == m->width && height == m->height) return full;
    uint8_t *out = malloc((size_t)width * 4 * (size_t)height);
    for (int y = 0; out && y < height; ++y) {
        int sy = (int)((int64_t)y * m->height / height);
        for (int x = 0; x < width; ++x) {
            int sx = (int)((int64_t)x * m->width / width);
            memcpy(out + ((size_t)y * (size_t)width + (size_t)x) * 4, full + (size_t)sy * row + (size_t)sx * 4, 4);
        }
    }
    free(full);
    return out;
}

static CVPixelBufferRef make_pixel_buffer(S32Media *m, NSDictionary *attributes)
{
    OSType format = kCVPixelFormatType_32ARGB;
    id wanted = [attributes objectForKey:(id)kCVPixelBufferPixelFormatTypeKey];
    NSArray *list = [wanted isKindOfClass:[NSArray class]] ? wanted : wanted ? [NSArray arrayWithObject:wanted] : nil;
    for (id f in list) {
        if (![f respondsToSelector:@selector(unsignedIntValue)]) continue;
        OSType t = [f unsignedIntValue];
        if (t == kCVPixelFormatType_32ARGB || t == kCVPixelFormatType_32BGRA || t == kCVPixelFormatType_422YpCbCr8) {
            format = t;
            break;
        }
    }
    id w = [attributes objectForKey:(id)kCVPixelBufferWidthKey], h = [attributes objectForKey:(id)kCVPixelBufferHeightKey];
    int width = [w respondsToSelector:@selector(intValue)] && [w intValue] > 0 ? [w intValue] : m->width;
    int height = [h respondsToSelector:@selector(intValue)] && [h intValue] > 0 ? [h intValue] : m->height;
    CVPixelBufferRef pb = NULL;
    if (CVPixelBufferCreate(NULL, (size_t)width, (size_t)height, format, NULL, &pb) != kCVReturnSuccess) return NULL;
    uint8_t *argb = media_argb(m, width, height);
    CVPixelBufferLockBaseAddress(pb, 0);
    uint8_t *base = CVPixelBufferGetBaseAddress(pb);
    size_t row = CVPixelBufferGetBytesPerRow(pb);
    for (int y = 0; argb && base && y < height; ++y) {
        const uint8_t *s = argb + (size_t)y * (size_t)width * 4;
        uint8_t *d = base + (size_t)y * row;
        if (format == kCVPixelFormatType_32ARGB) memcpy(d, s, (size_t)width * 4);
        else if (format == kCVPixelFormatType_32BGRA)
            for (int x = 0; x < width; ++x) {
                d[4 * x] = s[4 * x + 3];
                d[4 * x + 1] = s[4 * x + 2];
                d[4 * x + 2] = s[4 * x + 1];
                d[4 * x + 3] = s[4 * x];
            }
    }
    if (argb && base && format == kCVPixelFormatType_422YpCbCr8) argb_to_yuv(argb, width, height, (size_t)width * 4, base, row);
    CVPixelBufferUnlockBaseAddress(pb, 0);
    free(argb);
    return pb;
}

static CGImageRef media_image(S32Media *m)
{
    uint8_t *argb = media_argb(m, m->width, m->height);
    if (!argb) return NULL;
    CFDataRef data = CFDataCreateWithBytesNoCopy(NULL, argb, (CFIndex)m->width * 4 * m->height, kCFAllocatorMalloc);
    CGDataProviderRef provider = CGDataProviderCreateWithCFData(data);
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGImageRef image = CGImageCreate((size_t)m->width, (size_t)m->height, 8, 32, (size_t)m->width * 4, space,
                                     kCGImageAlphaNoneSkipFirst | kCGBitmapByteOrder32Big, provider, NULL, false,
                                     kCGRenderingIntentDefault);
    CGColorSpaceRelease(space);
    CGDataProviderRelease(provider);
    CFRelease(data);
    return image;
}

static NSData *image_description(uint32_t codec, int width, int height, int depth)
{
    uint8_t d[86];
    memset(d, 0, sizeof(d));
    uint32_t size = 86, res = 72u << 16;
    uint16_t w = (uint16_t)width, h = (uint16_t)height, one = 1, dataref = 1, bits = (uint16_t)depth;
    int16_t clut = -1;
    memcpy(d, &size, 4);
    memcpy(d + 4, &codec, 4);
    memcpy(d + 14, &dataref, 2);
    memcpy(d + 32, &w, 2);
    memcpy(d + 34, &h, 2);
    memcpy(d + 36, &res, 4);
    memcpy(d + 40, &res, 4);
    memcpy(d + 48, &one, 2);
    memcpy(d + 82, &bits, 2);
    memcpy(d + 84, &clut, 2);
    return [NSData dataWithBytes:d length:sizeof(d)];
}

static NSData *sound_description(uint32_t format, int channels, int bits, double rate)
{
    uint8_t d[36];
    memset(d, 0, sizeof(d));
    uint32_t size = 36, fixed = rate < 65536 ? (uint32_t)lround(rate * 65536.0) : 0;
    uint16_t dataref = 1, ch = (uint16_t)channels, b = (uint16_t)bits;
    memcpy(d, &size, 4);
    memcpy(d + 4, &format, 4);
    memcpy(d + 14, &dataref, 2);
    memcpy(d + 24, &ch, 2);
    memcpy(d + 26, &b, 2);
    memcpy(d + 32, &fixed, 4);
    return [NSData dataWithBytes:d length:sizeof(d)];
}

static AudioStreamBasicDescription float_format(double rate, int channels)
{
    AudioStreamBasicDescription a;
    memset(&a, 0, sizeof(a));
    a.mSampleRate = rate;
    a.mFormatID = kAudioFormatLinearPCM;
    a.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
    a.mBytesPerPacket = a.mBytesPerFrame = 4 * (UInt32)channels;
    a.mFramesPerPacket = 1;
    a.mChannelsPerFrame = (UInt32)channels;
    a.mBitsPerChannel = 32;
    return a;
}

@interface QTFormatDescription : NSObject {
@public
    NSString *_media;
    uint32_t _type;
    NSData *_description;
    NSDictionary *_attributes;
    NSString *_summary;
}
@end

@implementation QTFormatDescription

+ (QTFormatDescription *)s32video:(uint32_t)type width:(int)width height:(int)height
{
    QTFormatDescription *f = [[[self alloc] init] autorelease];
    f->_media = [QTMediaTypeVideo retain];
    f->_type = type;
    f->_description = [image_description(type, width, height, 24) retain];
    NSValue *size = [NSValue valueWithSize:NSMakeSize(width, height)];
    f->_attributes = [[NSDictionary alloc]
        initWithObjectsAndKeys:size, QTFormatDescriptionVideoEncodedPixelsSizeAttribute, size,
                               QTFormatDescriptionVideoCleanApertureDisplaySizeAttribute, size,
                               QTFormatDescriptionVideoProductionApertureDisplaySizeAttribute, nil];
    const char *name = type == FORMAT_2VUY ? "Component Y'CbCr 8-bit 4:2:2" : "Video";
    f->_summary = [[NSString alloc] initWithFormat:@"%d × %d, %s", width, height, name];
    return f;
}

+ (QTFormatDescription *)s32soundRate:(double)rate channels:(int)channels
{
    QTFormatDescription *f = [[[self alloc] init] autorelease];
    f->_media = [QTMediaTypeSound retain];
    f->_type = FORMAT_LPCM;
    f->_description = [sound_description(FORMAT_LPCM, channels, 32, rate) retain];
    AudioStreamBasicDescription asbd = float_format(rate, channels);
    AudioChannelLayout layout;
    memset(&layout, 0, sizeof(layout));
    layout.mChannelLayoutTag = channels == 2 ? kAudioChannelLayoutTag_Stereo : channels == 1 ? kAudioChannelLayoutTag_Mono
                                                                                               : kAudioChannelLayoutTag_UseChannelBitmap;
    f->_attributes = [[NSDictionary alloc]
        initWithObjectsAndKeys:[NSValue valueWithBytes:&asbd objCType:@encode(AudioStreamBasicDescription)],
                               QTFormatDescriptionAudioStreamBasicDescriptionAttribute,
                               [NSData dataWithBytes:&layout length:sizeof(layout)], QTFormatDescriptionAudioChannelLayoutAttribute,
                               nil];
    f->_summary = [[NSString alloc] initWithFormat:@"%.0f Hz, %d channel%s, Linear PCM, 32-bit float", rate, channels,
                                                   channels == 1 ? "" : "s"];
    return f;
}

- (void)dealloc
{
    [_media release];
    [_description release];
    [_attributes release];
    [_summary release];
    [super dealloc];
}

- (NSString *)mediaType { return _media; }
- (UInt32)formatType { return _type; }
- (NSString *)localizedFormatSummary { return _summary; }
- (NSData *)quickTimeSampleDescription { return _description; }
- (NSDictionary *)formatDescriptionAttributes { return _attributes; }
- (id)attributeForKey:(NSString *)key { return key ? [_attributes objectForKey:key] : nil; }

- (BOOL)isEqualToFormatDescription:(QTFormatDescription *)other
{
    if (![other isKindOfClass:[QTFormatDescription class]]) return NO;
    return [_media isEqualToString:other->_media] && _type == other->_type && [_description isEqualToData:other->_description];
}

- (BOOL)isEqual:(id)other { return [self isEqualToFormatDescription:other]; }
- (NSUInteger)hash { return [_description hash]; }
@end

@interface QTSampleBuffer : NSObject {
@public
    uint32_t _bytes;
    uint32_t _length;
    QTFormatDescription *_format;
    QTKitTime _time, _duration;
    NSUInteger _samples;
    NSDictionary *_attributes;
    atomic_int _use;
    BOOL _video;
    int _channels;
    uint32_t _list;
}
@end

@implementation QTSampleBuffer

+ (QTSampleBuffer *)s32buffer:(S32Media *)m format:(QTFormatDescription *)format time:(QTKitTime)time duration:(QTKitTime)duration
                        drop:(BOOL)drop
{
    QTSampleBuffer *b = [[[self alloc] init] autorelease];
    b->_format = [format retain];
    b->_time = time;
    b->_duration = duration;
    b->_video = m->video;
    b->_channels = m->channels;
    b->_samples = m->video ? 1 : m->frames;
    b->_length = drop ? 0 : (uint32_t)[m->bytes length];
    if (!drop && b->_length) {
        b->_bytes = gmemalign(16, b->_length);
        if (b->_bytes) memcpy(g2h(b->_bytes), [m->bytes bytes], b->_length);
    }
    mach_timebase_info_data_t base;
    mach_timebase_info(&base);
    double age = (double)(mach_absolute_time() - m->host_time) * base.numer / base.denom / 1e9;
    b->_attributes = [[NSDictionary alloc]
        initWithObjectsAndKeys:[NSNumber numberWithUnsignedLongLong:s32_time_to_guest(m->host_time)], QTSampleBufferHostTimeAttribute,
                               [NSDate dateWithTimeIntervalSinceNow:-age], QTSampleBufferDateRecordedAttribute, nil];
    atomic_store(&b->_use, 1);
    return b;
}

- (void)s32free
{
    if (_bytes) gfree(_bytes);
    if (_list) gfree(_list);
    _bytes = _list = 0;
}

- (void)dealloc
{
    [self s32free];
    [_format release];
    [_attributes release];
    [super dealloc];
}

- (void)s32check
{
    if (atomic_load(&_use) <= 0)
        [NSException raise:NSInternalInconsistencyException format:@"the sample buffer's use count is 0"];
}

- (void *)bytesForAllSamples
{
    [self s32check];
    return _bytes ? g2h(_bytes) : NULL;
}

- (NSUInteger)lengthForAllSamples
{
    [self s32check];
    return _length;
}

- (QTFormatDescription *)formatDescription { return _format; }
- (QTKitTime)duration { return _duration; }
- (QTKitTime)decodeTime { return _time; }
- (QTKitTime)presentationTime { return _time; }
- (NSUInteger)numberOfSamples { return _samples; }
- (NSDictionary *)sampleBufferAttributes { return _attributes; }
- (id)attributeForKey:(NSString *)key { return key ? [_attributes objectForKey:key] : nil; }
- (NSUInteger)sampleUseCount { return (NSUInteger)atomic_load(&_use); }
- (void)incrementSampleUseCount { atomic_fetch_add(&_use, 1); }

- (void)decrementSampleUseCount
{
    if (atomic_fetch_sub(&_use, 1) == 1) [self s32free];
}

- (void *)audioBufferListWithOptions:(NSUInteger)options
{
    [self s32check];
    if (_video) [NSException raise:NSInternalInconsistencyException format:@"not an audio sample buffer"];
    if (!_list) {
        _list = gmemalign(16, 32);
        if (!_list) return NULL;
        gw32(_list, 1);
        gw32(_list + 4, (uint32_t)_channels);
        gw32(_list + 8, _length);
        gw32(_list + 12, _bytes);
    }
    return g2h(_list);
}

- (BOOL)getAudioStreamPacketDescriptions:(void *)descriptions inRange:(NSRange)range
{
    if (range.location > _samples || range.length > _samples - range.location)
        [NSException raise:NSRangeException format:@"the range is beyond the sample buffer"];
    return NO;
}
@end

@interface QTCaptureConnection : NSObject {
@public
    id _owner;
    NSString *_media;
    QTFormatDescription *_format;
    BOOL _enabled;
    QTCaptureConnection *_source;
    int _channels;
    float _master;
    NSMutableArray *_volumes;
    NSIndexSet *_enabledChannels;
    NSArray *_average, *_peak;
    QTKitTime _next;
    BOOL _started;
}
@end

@implementation QTCaptureConnection

- (id)s32initOwner:(id)owner media:(NSString *)media format:(QTFormatDescription *)format channels:(int)channels
{
    self = [super init];
    if (!self) return nil;
    _owner = owner;
    _media = [media retain];
    _format = [format retain];
    _enabled = YES;
    _channels = channels;
    _master = 1.0f;
    _volumes = [[NSMutableArray alloc] init];
    NSMutableArray *silence = [NSMutableArray array];
    for (int k = 0; k < channels; ++k) {
        [_volumes addObject:[NSNumber numberWithFloat:1.0f]];
        [silence addObject:[NSNumber numberWithFloat:-120.0f]];
    }
    _enabledChannels = [[NSIndexSet alloc] initWithIndexesInRange:NSMakeRange(0, (NSUInteger)channels)];
    _average = [silence copy];
    _peak = [silence copy];
    return self;
}

- (void)dealloc
{
    [_media release];
    [_format release];
    [_volumes release];
    [_enabledChannels release];
    [_average release];
    [_peak release];
    [_source release];
    [super dealloc];
}

- (id)owner { return _owner; }
- (NSString *)mediaType { return _media; }
- (QTFormatDescription *)formatDescription { return _source ? [_source formatDescription] : _format; }
- (BOOL)isEnabled { return _enabled; }
- (void)setEnabled:(BOOL)enabled { _enabled = enabled != NO; }
- (BOOL)s32sound { return [_media isEqualToString:QTMediaTypeSound]; }

- (NSDictionary *)connectionAttributes
{
    if (![self s32sound]) return [NSDictionary dictionary];
    @synchronized(self) {
        return [NSDictionary dictionaryWithObjectsAndKeys:_average, QTCaptureConnectionAudioAveragePowerLevelsAttribute, _peak,
                                                          QTCaptureConnectionAudioPeakHoldLevelsAttribute,
                                                          [NSNumber numberWithFloat:_master],
                                                          QTCaptureConnectionAudioMasterVolumeAttribute,
                                                          [[_volumes copy] autorelease], QTCaptureConnectionAudioVolumesAttribute,
                                                          _enabledChannels, QTCaptureConnectionEnabledAudioChannelsAttribute, nil];
    }
}

- (BOOL)attributeIsReadOnly:(NSString *)key
{
    if (![self s32sound]) return YES;
    return !(same_string(key, QTCaptureConnectionAudioMasterVolumeAttribute) ||
             same_string(key, QTCaptureConnectionAudioVolumesAttribute) ||
             same_string(key, QTCaptureConnectionEnabledAudioChannelsAttribute));
}

- (id)attributeForKey:(NSString *)key { return key ? [[self connectionAttributes] objectForKey:key] : nil; }

- (BOOL)s32valid:(id)value forKey:(NSString *)key
{
    if ([self attributeIsReadOnly:key]) return NO;
    if (same_string(key, QTCaptureConnectionAudioMasterVolumeAttribute)) return [value respondsToSelector:@selector(floatValue)];
    if (same_string(key, QTCaptureConnectionAudioVolumesAttribute)) return [value isKindOfClass:[NSArray class]];
    return [value isKindOfClass:[NSIndexSet class]];
}

- (void)s32set:(id)value forKey:(NSString *)key
{
    NSDictionary *info = [NSDictionary dictionaryWithObject:key forKey:QTCaptureConnectionChangedAttributeKey];
    qtk_post(self, QTCaptureConnectionAttributeWillChangeNotification, info);
    @synchronized(self) {
        if (same_string(key, QTCaptureConnectionAudioMasterVolumeAttribute)) _master = [value floatValue];
        else if (same_string(key, QTCaptureConnectionAudioVolumesAttribute)) [_volumes setArray:value];
        else {
            [_enabledChannels release];
            _enabledChannels = [value copy];
        }
    }
    qtk_post(self, QTCaptureConnectionAttributeDidChangeNotification, info);
}

- (void)setAttribute:(id)value forKey:(NSString *)key
{
    if (![self s32valid:value forKey:key]) raise_argument(@"the attribute is read-only or not supported");
    [self s32set:value forKey:key];
}

- (void)setConnectionAttributes:(NSDictionary *)attributes
{
    for (NSString *key in attributes)
        if (![self s32valid:[attributes objectForKey:key] forKey:key]) raise_argument(@"the attribute is read-only or not supported");
    for (NSString *key in attributes) [self s32set:[attributes objectForKey:key] forKey:key];
}

- (void)s32mixSound:(float *)samples frames:(uint32_t)frames
{
    float master, volumes[32];
    BOOL on[32];
    int n = _channels < 32 ? _channels : 32;
    @synchronized(self) {
        master = _master;
        for (int k = 0; k < n; ++k) {
            volumes[k] = k < (int)[_volumes count] ? [[_volumes objectAtIndex:(NSUInteger)k] floatValue] : 1.0f;
            on[k] = [_enabledChannels containsIndex:(NSUInteger)k];
        }
    }
    NSMutableArray *average = [NSMutableArray array], *peak = [NSMutableArray array];
    for (int k = 0; k < n; ++k) {
        double sum = 0, top = 0;
        for (uint32_t f = 0; f < frames; ++f) {
            float *s = samples + (size_t)f * (size_t)_channels + (size_t)k;
            *s = on[k] ? *s * master * volumes[k] : 0;
            sum += (double)*s * *s;
            if (fabs(*s) > top) top = fabs(*s);
        }
        double rms = frames ? sqrt(sum / frames) : 0;
        [average addObject:[NSNumber numberWithFloat:rms > 1e-6 ? (float)(20 * log10(rms)) : -120.0f]];
        [peak addObject:[NSNumber numberWithFloat:top > 1e-6 ? (float)(20 * log10(top)) : -120.0f]];
    }
    @synchronized(self) {
        [_average release];
        [_peak release];
        _average = [average copy];
        _peak = [peak copy];
    }
}
@end

@interface QTCaptureDevice : NSObject <NSCoding> {
@public
    NSString *_uid, *_model, *_name, *_media;
    int _kind;
    AVCaptureDevice *_host;
    NSInteger _opens;
    BOOL _connected;
    NSArray *_formats;
    NSMutableArray *_listeners;
    dispatch_queue_t _queue;
    dispatch_source_t _timer;
    AVCaptureSession *_av;
    id _avDelegate;
}
- (void)s32deliver:(S32Media *)media;
@end

@interface QTCaptureSession : NSObject {
@public
    NSMutableArray *_inputs, *_outputs;
    BOOL _running;
}
- (void)s32media:(S32Media *)media fromDevice:(QTCaptureDevice *)device;
- (void)s32rebuild;
@end

@interface QTCaptureInput : NSObject {
@public
    NSMutableArray *_connections;
    QTCaptureSession *_session;
}
@end

@implementation QTCaptureInput
- (id)init
{
    self = [super init];
    if (self) _connections = [[NSMutableArray alloc] init];
    return self;
}
- (void)dealloc
{
    [_connections release];
    [super dealloc];
}
- (NSArray *)connections { return [[_connections copy] autorelease]; }
@end

@interface QTCaptureDeviceInput : QTCaptureInput {
@public
    QTCaptureDevice *_device;
}
@end

@interface QTCaptureOutput : NSObject {
@public
    NSMutableArray *_connections;
    QTCaptureSession *_session;
    dispatch_queue_t _queue;
    id _delegate;
    atomic_int _inflight;
}
- (BOOL)s32reads:(NSString *)media;
- (void)s32receive:(S32Media *)media connection:(QTCaptureConnection *)connection time:(QTKitTime)time duration:(QTKitTime)duration;
- (void)s32sessionChanged;
@end

static pthread_mutex_t devices_lock = PTHREAD_MUTEX_INITIALIZER;
static NSMutableArray *known_devices, *connected_devices;
static int devices_ready, asked_video, asked_audio;

static QTCaptureDevice *new_device(int kind, NSString *uid, NSString *model, NSString *name, NSString *media, NSArray *formats)
{
    QTCaptureDevice *d = [[QTCaptureDevice alloc] init];
    d->_kind = kind;
    d->_uid = [uid copy];
    d->_model = [model copy];
    d->_name = [name copy];
    d->_media = [media retain];
    d->_formats = [formats retain];
    d->_connected = YES;
    d->_listeners = [[NSMutableArray alloc] init];
    d->_queue = dispatch_queue_create("32silicon.capture.device", DISPATCH_QUEUE_SERIAL);
    return [d autorelease];
}

static QTCaptureDevice *known_device(NSString *uid)
{
    for (QTCaptureDevice *d in known_devices)
        if ([d->_uid isEqualToString:uid]) return d;
    return nil;
}

static NSArray *host_formats(AVCaptureDevice *device, NSString *media)
{
    CMFormatDescriptionRef f = [[device activeFormat] formatDescription];
    if ([media isEqualToString:QTMediaTypeSound]) {
        const AudioStreamBasicDescription *a = f ? CMAudioFormatDescriptionGetStreamBasicDescription(f) : NULL;
        return [NSArray arrayWithObject:[QTFormatDescription s32soundRate:a && a->mSampleRate > 0 ? a->mSampleRate : 44100
                                                                 channels:a && a->mChannelsPerFrame ? (int)a->mChannelsPerFrame : 2]];
    }
    CMVideoDimensions dims = f ? CMVideoFormatDescriptionGetDimensions(f) : (CMVideoDimensions){640, 480};
    QTFormatDescription *video = [QTFormatDescription s32video:FORMAT_2VUY width:dims.width height:dims.height];
    if ([media isEqualToString:QTMediaTypeMuxed])
        return [NSArray arrayWithObjects:video, [QTFormatDescription s32soundRate:48000 channels:2], nil];
    return [NSArray arrayWithObject:video];
}

static void add_host_device(AVCaptureDevice *av, NSString *media, BOOL announce)
{
    NSString *uid = [av uniqueID];
    QTCaptureDevice *d = known_device(uid);
    if (d && [connected_devices containsObject:d]) return;
    if (!d) {
        d = new_device(KIND_HOST, uid, [av modelID], [av localizedName], media, host_formats(av, media));
        d->_host = [av retain];
        [known_devices addObject:d];
    }
    d->_connected = YES;
    [connected_devices addObject:d];
    if (announce) qtk_post(d, QTCaptureDeviceWasConnectedNotification, nil);
}

static void list_host_type(NSString *avtype, NSString *media, BOOL announce)
{
    for (AVCaptureDevice *av in [AVCaptureDevice devicesWithMediaType:avtype]) add_host_device(av, media, announce);
}

static void host_disconnected(NSNotification *note)
{
    AVCaptureDevice *av = [note object];
    pthread_mutex_lock(&devices_lock);
    QTCaptureDevice *d = [av isKindOfClass:[AVCaptureDevice class]] ? known_device([av uniqueID]) : nil;
    BOOL was = d && [connected_devices containsObject:d];
    if (was) {
        d->_connected = NO;
        d->_opens = 0;
        [connected_devices removeObject:d];
    }
    pthread_mutex_unlock(&devices_lock);
    if (was) qtk_post(d, QTCaptureDeviceWasDisconnectedNotification, nil);
}

static void ask_host(NSString *avtype, int *asked)
{
    AVAuthorizationStatus status = [AVCaptureDevice authorizationStatusForMediaType:avtype];
    if (status == AVAuthorizationStatusAuthorized) {
        list_host_type(avtype, [avtype isEqualToString:AVMediaTypeVideo] ? QTMediaTypeVideo : QTMediaTypeSound, NO);
        if ([avtype isEqualToString:AVMediaTypeVideo]) list_host_type(AVMediaTypeMuxed, QTMediaTypeMuxed, NO);
        return;
    }
    if (status != AVAuthorizationStatusNotDetermined || *asked) return;
    *asked = 1;
    [AVCaptureDevice requestAccessForMediaType:avtype
                             completionHandler:^(BOOL granted) {
                               if (!granted) return;
                               s32_main_turn(^{
                                 pthread_mutex_lock(&devices_lock);
                                 NSUInteger before = [connected_devices count];
                                 list_host_type(avtype, [avtype isEqualToString:AVMediaTypeVideo] ? QTMediaTypeVideo : QTMediaTypeSound, NO);
                                 if ([avtype isEqualToString:AVMediaTypeVideo]) list_host_type(AVMediaTypeMuxed, QTMediaTypeMuxed, NO);
                                 NSArray *added = [connected_devices subarrayWithRange:NSMakeRange(before, [connected_devices count] - before)];
                                 pthread_mutex_unlock(&devices_lock);
                                 for (QTCaptureDevice *d in added) qtk_post(d, QTCaptureDeviceWasConnectedNotification, nil);
                               });
                             }];
}

static void ensure_devices(void)
{
    pthread_mutex_lock(&devices_lock);
    if (!devices_ready) {
        devices_ready = 1;
        known_devices = [[NSMutableArray alloc] init];
        connected_devices = [[NSMutableArray alloc] init];
        if (getenv("S32_CAPTURE_TEST_DEVICES")) {
            QTCaptureDevice *camera = new_device(KIND_TEST_CAMERA, @"S32TestCamera", @"S32TestCameraModel", @"32Silicon Test Camera",
                                                 QTMediaTypeVideo,
                                                 [NSArray arrayWithObject:[QTFormatDescription s32video:FORMAT_2VUY
                                                                                                  width:TEST_WIDTH
                                                                                                 height:TEST_HEIGHT]]);
            QTCaptureDevice *microphone = new_device(KIND_TEST_MICROPHONE, @"S32TestMicrophone", @"S32TestMicrophoneModel",
                                                     @"32Silicon Test Microphone", QTMediaTypeSound,
                                                     [NSArray arrayWithObject:[QTFormatDescription s32soundRate:TEST_RATE channels:2]]);
            [known_devices addObject:camera];
            [known_devices addObject:microphone];
            [connected_devices addObject:camera];
            [connected_devices addObject:microphone];
        }
        if (!s32_headless())
            [[NSNotificationCenter defaultCenter] addObserverForName:AVCaptureDeviceWasDisconnectedNotification
                                                              object:nil
                                                               queue:nil
                                                          usingBlock:^(NSNotification *note) {
                                                            host_disconnected(note);
                                                          }];
    }
    if (!s32_headless()) {
        ask_host(AVMediaTypeVideo, &asked_video);
        ask_host(AVMediaTypeAudio, &asked_audio);
    }
    pthread_mutex_unlock(&devices_lock);
}

@interface S32HostCapture : NSObject <AVCaptureVideoDataOutputSampleBufferDelegate, AVCaptureAudioDataOutputSampleBufferDelegate> {
@public
    QTCaptureDevice *_device;
}
@end

@implementation S32HostCapture
- (void)captureOutput:(AVCaptureOutput *)output didOutputSampleBuffer:(CMSampleBufferRef)buffer fromConnection:(AVCaptureConnection *)c
{
    S32Media *m = [[S32Media alloc] init];
    m->host_time = mach_absolute_time();
    CMTime length = CMSampleBufferGetDuration(buffer);
    m->seconds = CMTIME_IS_NUMERIC(length) ? CMTimeGetSeconds(length) : 0;
    CVImageBufferRef image = CMSampleBufferGetImageBuffer(buffer);
    if (image) {
        CVPixelBufferLockBaseAddress(image, kCVPixelBufferLock_ReadOnly);
        int w = (int)CVPixelBufferGetWidth(image), h = (int)CVPixelBufferGetHeight(image);
        size_t row = CVPixelBufferGetBytesPerRow(image);
        const uint8_t *base = CVPixelBufferGetBaseAddress(image);
        NSMutableData *bytes = [NSMutableData dataWithLength:(NSUInteger)w * 2 * (NSUInteger)h];
        for (int y = 0; base && y < h; ++y) memcpy((uint8_t *)[bytes mutableBytes] + (size_t)y * (size_t)w * 2, base + (size_t)y * row, (size_t)w * 2);
        CVPixelBufferUnlockBaseAddress(image, kCVPixelBufferLock_ReadOnly);
        m->video = YES;
        m->width = w;
        m->height = h;
        m->format = FORMAT_2VUY;
        m->bytes = [bytes retain];
    } else {
        CMFormatDescriptionRef f = CMSampleBufferGetFormatDescription(buffer);
        const AudioStreamBasicDescription *a = f ? CMAudioFormatDescriptionGetStreamBasicDescription(f) : NULL;
        AudioBufferList list;
        CMBlockBufferRef block = NULL;
        if (!a || CMSampleBufferGetAudioBufferListWithRetainedBlockBuffer(buffer, NULL, &list, sizeof(list), NULL, NULL, 0, &block)) {
            [m release];
            return;
        }
        m->rate = a->mSampleRate;
        m->channels = (int)a->mChannelsPerFrame;
        m->frames = (uint32_t)CMSampleBufferGetNumSamples(buffer);
        m->format = FORMAT_LPCM;
        m->bytes = [[NSData alloc] initWithBytes:list.mBuffers[0].mData length:list.mBuffers[0].mDataByteSize];
        if (block) CFRelease(block);
    }
    [_device s32deliver:m];
    [m release];
}
@end

@implementation QTCaptureDevice

+ (NSArray *)inputDevices
{
    ensure_devices();
    pthread_mutex_lock(&devices_lock);
    NSArray *list = [[connected_devices copy] autorelease];
    pthread_mutex_unlock(&devices_lock);
    return list;
}

+ (NSArray *)inputDevicesWithMediaType:(NSString *)media
{
    NSMutableArray *out = [NSMutableArray array];
    for (QTCaptureDevice *d in [self inputDevices])
        if ([d hasMediaType:media]) [out addObject:d];
    return out;
}

+ (QTCaptureDevice *)defaultInputDeviceWithMediaType:(NSString *)media
{
    NSArray *list = [self inputDevicesWithMediaType:media];
    if (!s32_headless() && [media isEqualToString:QTMediaTypeSound]) {
        AVCaptureDevice *preferred = [AVCaptureDevice defaultDeviceWithMediaType:AVMediaTypeAudio];
        for (QTCaptureDevice *d in list)
            if (d->_host && [[d->_host uniqueID] isEqualToString:[preferred uniqueID]]) return d;
    }
    return [list count] ? [list objectAtIndex:0] : nil;
}

+ (QTCaptureDevice *)deviceWithUniqueID:(NSString *)uid
{
    ensure_devices();
    pthread_mutex_lock(&devices_lock);
    QTCaptureDevice *d = [uid isKindOfClass:[NSString class]] ? known_device(uid) : nil;
    pthread_mutex_unlock(&devices_lock);
    return d;
}

- (void)dealloc
{
    [_uid release];
    [_model release];
    [_name release];
    [_media release];
    [_formats release];
    [_listeners release];
    [_host release];
    [super dealloc];
}

- (id)initWithCoder:(NSCoder *)coder
{
    NSString *uid = [coder allowsKeyedCoding] ? [coder decodeObjectForKey:@"uniqueID"] : [coder decodeObject];
    QTCaptureDevice *d = [QTCaptureDevice deviceWithUniqueID:uid];
    [self release];
    return [d retain];
}

- (void)encodeWithCoder:(NSCoder *)coder
{
    if ([coder allowsKeyedCoding]) [coder encodeObject:_uid forKey:@"uniqueID"];
    else [coder encodeObject:_uid];
}

- (NSString *)uniqueID { return _uid; }
- (NSString *)modelUniqueID { return _model; }
- (NSString *)localizedDisplayName { return _name; }
- (NSString *)description { return [NSString stringWithFormat:@"<QTCaptureDevice %@ \"%@\">", _uid, _name]; }
- (NSArray *)formatDescriptions { return _formats; }

- (BOOL)hasMediaType:(NSString *)media
{
    if (![media isKindOfClass:[NSString class]]) return NO;
    if ([media isEqualToString:_media]) return YES;
    return [_media isEqualToString:QTMediaTypeMuxed] && ([media isEqualToString:QTMediaTypeVideo] || [media isEqualToString:QTMediaTypeSound]);
}

- (BOOL)s32suspended { return _host ? [_host isSuspended] : NO; }

- (NSDictionary *)deviceAttributes
{
    NSMutableDictionary *a = [NSMutableDictionary dictionaryWithObject:[NSNumber numberWithBool:[self s32suspended]]
                                                                forKey:QTCaptureDeviceSuspendedAttribute];
    NSArray *sources = _host ? [_host inputSources] : nil;
    if ([sources count] > 1) {
        NSMutableArray *list = [NSMutableArray array];
        for (AVCaptureDeviceInputSource *s in sources)
            [list addObject:[NSDictionary dictionaryWithObjectsAndKeys:[s inputSourceID], QTCaptureDeviceInputSourceIdentifierKey,
                                                                       [s localizedName],
                                                                       QTCaptureDeviceInputSourceLocalizedDisplayNameKey, nil]];
        [a setObject:list forKey:QTCaptureDeviceAvailableInputSourcesAttribute];
        id active = [[_host activeInputSource] inputSourceID];
        if (active) [a setObject:active forKey:QTCaptureDeviceInputSourceIdentifierAttribute];
    }
    return a;
}

- (BOOL)attributeIsReadOnly:(NSString *)key
{
    return !(same_string(key, QTCaptureDeviceInputSourceIdentifierAttribute) && [[_host inputSources] count] > 1);
}

- (id)attributeForKey:(NSString *)key { return key ? [[self deviceAttributes] objectForKey:key] : nil; }

- (void)s32set:(id)value forKey:(NSString *)key
{
    NSDictionary *info = [NSDictionary dictionaryWithObject:key forKey:QTCaptureDeviceChangedAttributeKey];
    qtk_post(self, QTCaptureDeviceAttributeWillChangeNotification, info);
    for (AVCaptureDeviceInputSource *s in [_host inputSources]) {
        if (![[s inputSourceID] isEqual:value]) continue;
        if ([_host lockForConfiguration:NULL]) {
            [_host setActiveInputSource:s];
            [_host unlockForConfiguration];
        }
    }
    qtk_post(self, QTCaptureDeviceAttributeDidChangeNotification, info);
}

- (void)setAttribute:(id)value forKey:(NSString *)key
{
    if ([self attributeIsReadOnly:key]) raise_argument(@"the attribute is read-only or not supported");
    [self s32set:value forKey:key];
}

- (void)setDeviceAttributes:(NSDictionary *)attributes
{
    for (NSString *key in attributes)
        if ([self attributeIsReadOnly:key]) raise_argument(@"the attribute is read-only or not supported");
    for (NSString *key in attributes) [self s32set:[attributes objectForKey:key] forKey:key];
}

- (id)valueForKey:(NSString *)key
{
    if ([key isEqualToString:QTCaptureDeviceSuspendedAttribute] || [key isEqualToString:QTCaptureDeviceAvailableInputSourcesAttribute] ||
        [key isEqualToString:QTCaptureDeviceInputSourceIdentifierAttribute])
        return [self attributeForKey:key];
    return [super valueForKey:key];
}

- (void)setValue:(id)value forKey:(NSString *)key
{
    if ([key isEqualToString:QTCaptureDeviceInputSourceIdentifierAttribute] || [key isEqualToString:QTCaptureDeviceSuspendedAttribute]) {
        [self setAttribute:value forKey:key];
        return;
    }
    [super setValue:value forKey:key];
}

- (BOOL)isConnected { return _connected; }
- (BOOL)isInUseByAnotherApplication { return _host ? [_host isInUseByAnotherApplication] : NO; }
- (BOOL)isOpen { return _opens > 0; }

- (BOOL)open:(NSError **)error
{
    if (!_connected) {
        if (error) *error = capture_error(QTErrorDeviceNotConnected, nil);
        return NO;
    }
    if (_host && [_host isInUseByAnotherApplication] && !_opens) {
        if (error) *error = capture_error(QTErrorDeviceInUseByAnotherApplication, nil);
        return NO;
    }
    ++_opens;
    return YES;
}

- (void)close
{
    if (_opens > 0) --_opens;
}

- (void)s32deliver:(S32Media *)media
{
    NSArray *listeners;
    @synchronized(self) {
        listeners = [[_listeners copy] autorelease];
    }
    for (QTCaptureSession *s in listeners) [s s32media:media fromDevice:self];
}

- (void)s32testTick
{
    S32Media *m = [[S32Media alloc] init];
    m->host_time = mach_absolute_time();
    if (_kind == KIND_TEST_CAMERA) {
        NSMutableData *bytes = [NSMutableData dataWithLength:TEST_WIDTH * 2 * TEST_HEIGHT];
        memset([bytes mutableBytes], 0x80, [bytes length]);
        m->video = YES;
        m->width = TEST_WIDTH;
        m->height = TEST_HEIGHT;
        m->format = FORMAT_2VUY;
        m->bytes = [bytes retain];
    } else {
        m->rate = TEST_RATE;
        m->channels = 2;
        m->frames = TEST_FRAMES;
        m->format = FORMAT_LPCM;
        m->bytes = [[NSMutableData alloc] initWithLength:TEST_FRAMES * 2 * 4];
    }
    [self s32deliver:m];
    [m release];
}

- (void)s32startHost
{
    AVCaptureSession *session = [[AVCaptureSession alloc] init];
    AVCaptureDeviceInput *input = [AVCaptureDeviceInput deviceInputWithDevice:_host error:NULL];
    if (!input || ![session canAddInput:input]) {
        [session release];
        return;
    }
    [session addInput:input];
    S32HostCapture *delegate = [[S32HostCapture alloc] init];
    delegate->_device = self;
    if ([self hasMediaType:QTMediaTypeVideo]) {
        AVCaptureVideoDataOutput *video = [[[AVCaptureVideoDataOutput alloc] init] autorelease];
        [video setVideoSettings:[NSDictionary dictionaryWithObject:[NSNumber numberWithUnsignedInt:kCVPixelFormatType_422YpCbCr8]
                                                             forKey:(id)kCVPixelBufferPixelFormatTypeKey]];
        [video setSampleBufferDelegate:delegate queue:_queue];
        if ([session canAddOutput:video]) [session addOutput:video];
    }
    if ([self hasMediaType:QTMediaTypeSound]) {
        AVCaptureAudioDataOutput *audio = [[[AVCaptureAudioDataOutput alloc] init] autorelease];
        [audio setAudioSettings:[NSDictionary dictionaryWithObjectsAndKeys:[NSNumber numberWithUnsignedInt:kAudioFormatLinearPCM],
                                                                           AVFormatIDKey, [NSNumber numberWithInt:32],
                                                                           AVLinearPCMBitDepthKey, [NSNumber numberWithBool:YES],
                                                                           AVLinearPCMIsFloatKey, [NSNumber numberWithBool:NO],
                                                                           AVLinearPCMIsNonInterleaved, nil]];
        [audio setSampleBufferDelegate:delegate queue:_queue];
        if ([session canAddOutput:audio]) [session addOutput:audio];
    }
    _av = session;
    _avDelegate = delegate;
    [session startRunning];
}

- (void)s32addListener:(QTCaptureSession *)session
{
    BOOL start = NO;
    @synchronized(self) {
        if (![_listeners containsObject:session]) [_listeners addObject:session];
        start = [_listeners count] == 1;
    }
    if (!start) return;
    if (_kind == KIND_HOST) {
        if (!s32_headless()) [self s32startHost];
        return;
    }
    _timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, _queue);
    uint64_t interval = _kind == KIND_TEST_CAMERA ? NSEC_PER_SEC / 15 : (uint64_t)TEST_FRAMES * NSEC_PER_SEC / TEST_RATE;
    dispatch_source_set_timer(_timer, dispatch_time(DISPATCH_TIME_NOW, (int64_t)interval), interval, interval / 10);
    QTCaptureDevice *device = self;
    dispatch_source_set_event_handler(_timer, ^{
      @autoreleasepool {
          [device s32testTick];
      }
    });
    dispatch_resume(_timer);
}

- (void)s32removeListener:(QTCaptureSession *)session
{
    BOOL stop = NO;
    @synchronized(self) {
        if (![_listeners containsObject:session]) return;
        [_listeners removeObject:session];
        stop = [_listeners count] == 0;
    }
    if (!stop) return;
    if (_timer) {
        dispatch_source_cancel(_timer);
        dispatch_release(_timer);
        _timer = NULL;
    }
    if (_av) {
        [_av stopRunning];
        [_av release];
        [_avDelegate release];
        _av = nil;
        _avDelegate = nil;
    }
}
@end

@implementation QTCaptureDeviceInput

+ (id)deviceInputWithDevice:(QTCaptureDevice *)device { return [[[self alloc] initWithDevice:device] autorelease]; }

- (id)initWithDevice:(QTCaptureDevice *)device
{
    if (![device isKindOfClass:[QTCaptureDevice class]] || ![device isOpen]) {
        [self release];
        raise_argument(@"the device must have been opened with open:");
    }
    self = [super init];
    if (!self) return nil;
    _device = [device retain];
    for (QTFormatDescription *f in [device formatDescriptions]) {
        int channels = 0;
        if ([[f mediaType] isEqualToString:QTMediaTypeSound]) {
            AudioStreamBasicDescription a;
            memset(&a, 0, sizeof(a));
            [[f attributeForKey:QTFormatDescriptionAudioStreamBasicDescriptionAttribute] getValue:&a];
            channels = (int)a.mChannelsPerFrame;
        }
        QTCaptureConnection *c = [[QTCaptureConnection alloc] s32initOwner:self media:[f mediaType] format:f channels:channels];
        [_connections addObject:c];
        [c release];
    }
    return self;
}

- (void)dealloc
{
    [_device release];
    [super dealloc];
}

- (QTCaptureDevice *)device { return _device; }
@end

@implementation QTCaptureOutput

- (id)init
{
    self = [super init];
    if (!self) return nil;
    _connections = [[NSMutableArray alloc] init];
    _queue = dispatch_queue_create("32silicon.capture.output", DISPATCH_QUEUE_SERIAL);
    return self;
}

- (void)dealloc
{
    [_connections release];
    dispatch_release(_queue);
    [super dealloc];
}

- (NSArray *)connections
{
    @synchronized(self) {
        return [[_connections copy] autorelease];
    }
}

- (id)delegate { return _delegate; }
- (void)setDelegate:(id)delegate { _delegate = delegate; }
- (BOOL)s32reads:(NSString *)media { return NO; }
- (void)s32sessionChanged {}

- (void)s32process:(S32Media *)media connection:(QTCaptureConnection *)connection time:(QTKitTime)time duration:(QTKitTime)duration
{
}

- (BOOL)s32mayDrop { return NO; }

- (void)s32dropped:(S32Media *)media connection:(QTCaptureConnection *)connection time:(QTKitTime)time duration:(QTKitTime)duration
{
}

- (void)s32receive:(S32Media *)media connection:(QTCaptureConnection *)connection time:(QTKitTime)time duration:(QTKitTime)duration
{
    if (media->video && [self s32mayDrop] && atomic_load(&_inflight) > 0) {
        [self retain];
        [media retain];
        [connection retain];
        dispatch_async(_queue, ^{
          @autoreleasepool {
              [self s32dropped:media connection:connection time:time duration:duration];
          }
          [media release];
          [connection release];
          [self release];
        });
        return;
    }
    atomic_fetch_add(&_inflight, 1);
    [self retain];
    [media retain];
    [connection retain];
    dispatch_async(_queue, ^{
      @autoreleasepool {
          [self s32process:media connection:connection time:time duration:duration];
      }
      atomic_fetch_sub(&_inflight, 1);
      [media release];
      [connection release];
      [self release];
    });
}
@end

@interface QTCaptureDecompressedVideoOutput : QTCaptureOutput {
@public
    NSDictionary *_attributes;
    NSTimeInterval _interval;
    BOOL _drops;
    double _last;
    BOOL _seen;
}
@end

@implementation QTCaptureDecompressedVideoOutput

- (void)dealloc
{
    [_attributes release];
    [super dealloc];
}

- (BOOL)s32reads:(NSString *)media { return [media isEqualToString:QTMediaTypeVideo]; }

- (NSDictionary *)pixelBufferAttributes
{
    @synchronized(self) {
        return [[_attributes retain] autorelease];
    }
}

- (void)setPixelBufferAttributes:(NSDictionary *)attributes
{
    @synchronized(self) {
        [_attributes release];
        _attributes = [attributes copy];
    }
}

- (NSTimeInterval)minimumVideoFrameInterval { return _interval; }
- (void)setMinimumVideoFrameInterval:(NSTimeInterval)interval { _interval = interval; }
- (BOOL)automaticallyDropsLateVideoFrames { return _drops; }
- (void)setAutomaticallyDropsLateVideoFrames:(BOOL)drops { _drops = drops != NO; }
- (BOOL)s32mayDrop { return _drops; }

- (void)outputVideoFrame:(CVImageBufferRef)frame withSampleBuffer:(QTSampleBuffer *)buffer fromConnection:(QTCaptureConnection *)connection
{
    SEL sel = @selector(captureOutput:didOutputVideoFrame:withSampleBuffer:fromConnection:);
    id delegate = _delegate;
    if ([delegate respondsToSelector:sel])
        ((void (*)(id, SEL, id, CVImageBufferRef, id, id))objc_msgSend)(delegate, sel, self, frame, buffer, connection);
}

- (void)s32dropped:(S32Media *)media connection:(QTCaptureConnection *)connection time:(QTKitTime)time duration:(QTKitTime)duration
{
    SEL sel = @selector(captureOutput:didDropVideoFrameWithSampleBuffer:fromConnection:);
    if (![_delegate respondsToSelector:sel]) return;
    QTSampleBuffer *buffer = [QTSampleBuffer s32buffer:media format:[connection formatDescription] time:time duration:duration drop:YES];
    ((void (*)(id, SEL, id, id, id))objc_msgSend)(_delegate, sel, self, buffer, connection);
}

- (void)s32process:(S32Media *)media connection:(QTCaptureConnection *)connection time:(QTKitTime)time duration:(QTKitTime)duration
{
    double now = time.scale > 0 ? (double)time_value(time) / time.scale : 0;
    if (_interval > 0 && _seen && now - _last < _interval) return;
    _seen = YES;
    _last = now;
    CVPixelBufferRef frame = make_pixel_buffer(media, [self pixelBufferAttributes]);
    if (!frame) return;
    QTSampleBuffer *buffer = [QTSampleBuffer s32buffer:media format:[connection formatDescription] time:time duration:duration drop:NO];
    [self outputVideoFrame:frame withSampleBuffer:buffer fromConnection:connection];
    [buffer decrementSampleUseCount];
    CVPixelBufferRelease(frame);
}
@end

@interface QTCaptureVideoPreviewOutput : QTCaptureOutput {
@public
    NSDictionary *_attributes;
    NSMutableDictionary *_contexts;
    void (^_frames)(S32Media *);
}
@end

@implementation QTCaptureVideoPreviewOutput

- (id)init
{
    self = [super init];
    if (self) _contexts = [[NSMutableDictionary alloc] init];
    return self;
}

- (void)dealloc
{
    [_attributes release];
    for (NSNumber *context in [_contexts allValues]) qt_toolbox("_QTVisualContextRelease", (const uint32_t[]){[context unsignedIntValue]}, 1);
    [_contexts release];
    if (_frames) Block_release(_frames);
    [super dealloc];
}

- (BOOL)s32reads:(NSString *)media { return [media isEqualToString:QTMediaTypeVideo]; }
- (BOOL)s32mayDrop { return YES; }

- (void)s32setFrames:(void (^)(S32Media *))frames
{
    @synchronized(self) {
        if (_frames) Block_release(_frames);
        _frames = frames ? Block_copy(frames) : NULL;
    }
}

- (NSDictionary *)pixelBufferAttributes
{
    @synchronized(self) {
        return [[_attributes retain] autorelease];
    }
}

- (void)setPixelBufferAttributes:(NSDictionary *)attributes
{
    @synchronized(self) {
        [_attributes release];
        _attributes = [attributes copy];
    }
}

- (uint32_t)visualContextForConnection:(QTCaptureConnection *)connection
{
    @synchronized(self) {
        return connection ? [[_contexts objectForKey:[NSValue valueWithNonretainedObject:connection]] unsignedIntValue] : 0;
    }
}

- (void)setVisualContext:(uint32_t)context forConnection:(QTCaptureConnection *)connection
{
    if (!connection) return;
    uint32_t old;
    if (context) context = qt_toolbox("_QTVisualContextRetain", &context, 1);
    @synchronized(self) {
        NSValue *key = [NSValue valueWithNonretainedObject:connection];
        old = [[_contexts objectForKey:key] unsignedIntValue];
        if (context) [_contexts setObject:[NSNumber numberWithUnsignedInt:context] forKey:key];
        else [_contexts removeObjectForKey:key];
    }
    if (old) qt_toolbox("_QTVisualContextRelease", &old, 1);
}

- (void)outputVideoFrame:(CVImageBufferRef)frame withSampleBuffer:(QTSampleBuffer *)buffer fromConnection:(QTCaptureConnection *)connection
{
    SEL sel = @selector(captureOutput:didOutputVideoFrame:withSampleBuffer:fromConnection:);
    id delegate = _delegate;
    if ([delegate respondsToSelector:sel])
        ((void (*)(id, SEL, id, CVImageBufferRef, id, id))objc_msgSend)(delegate, sel, self, frame, buffer, connection);
}

- (void)s32process:(S32Media *)media connection:(QTCaptureConnection *)connection time:(QTKitTime)time duration:(QTKitTime)duration
{
    void (^frames)(S32Media *) = NULL;
    @synchronized(self) {
        if (_frames) frames = Block_copy(_frames);
    }
    if (frames) {
        frames(media);
        Block_release(frames);
    }
    uint32_t context = [self visualContextForConnection:connection];
    if (context) {
        struct qt_image img;
        memset(&img, 0, sizeof(img));
        if (qt_image_alloc(&img, media->width, media->height)) {
            yuv_to_argb([media->bytes bytes], media->width, media->height, (size_t)media->width * 2, img.argb, (size_t)img.row_bytes);
            qt_visual_context_put(context, &img);
            qt_image_free(&img);
        }
    }
    if (!_delegate) return;
    CVPixelBufferRef frame = make_pixel_buffer(media, [self pixelBufferAttributes]);
    if (!frame) return;
    QTSampleBuffer *buffer = [QTSampleBuffer s32buffer:media format:[connection formatDescription] time:time duration:duration drop:NO];
    [self outputVideoFrame:frame withSampleBuffer:buffer fromConnection:connection];
    [buffer decrementSampleUseCount];
    CVPixelBufferRelease(frame);
}
@end

@interface QTCaptureDecompressedAudioOutput : QTCaptureOutput
@end

@implementation QTCaptureDecompressedAudioOutput

- (BOOL)s32reads:(NSString *)media { return [media isEqualToString:QTMediaTypeSound]; }

- (void)outputAudioSampleBuffer:(QTSampleBuffer *)buffer fromConnection:(QTCaptureConnection *)connection
{
    SEL sel = @selector(captureOutput:didOutputAudioSampleBuffer:fromConnection:);
    id delegate = _delegate;
    if ([delegate respondsToSelector:sel]) ((void (*)(id, SEL, id, id, id))objc_msgSend)(delegate, sel, self, buffer, connection);
}

- (void)s32process:(S32Media *)media connection:(QTCaptureConnection *)connection time:(QTKitTime)time duration:(QTKitTime)duration
{
    QTSampleBuffer *buffer = [QTSampleBuffer s32buffer:media format:[connection formatDescription] time:time duration:duration drop:NO];
    [self outputAudioSampleBuffer:buffer fromConnection:connection];
    [buffer decrementSampleUseCount];
}
@end

@interface QTCaptureAudioPreviewOutput : QTCaptureOutput {
@public
    NSString *_device;
    float _volume;
    struct audio_output _out;
    BOOL _open;
    float *_ring;
    uint32_t _ring_frames, _read, _write;
    int _channels;
    pthread_mutex_t _lock;
}
@end

static OSStatus preview_render(void *refcon, AudioUnitRenderActionFlags *flags, const AudioTimeStamp *time, UInt32 bus,
                               UInt32 frames, AudioBufferList *io)
{
    QTCaptureAudioPreviewOutput *p = refcon;
    float *out = io->mBuffers[0].mData;
    pthread_mutex_lock(&p->_lock);
    for (UInt32 f = 0; f < frames; ++f) {
        for (int ch = 0; ch < p->_channels; ++ch) {
            float v = 0;
            if (p->_read != p->_write) v = p->_ring[(size_t)p->_read * (size_t)p->_channels + (size_t)ch] * fmaxf(p->_volume, 0);
            out[(size_t)f * (size_t)p->_channels + (size_t)ch] = v;
        }
        if (p->_read != p->_write) p->_read = (p->_read + 1) % p->_ring_frames;
    }
    pthread_mutex_unlock(&p->_lock);
    return noErr;
}

@implementation QTCaptureAudioPreviewOutput

- (id)init
{
    self = [super init];
    if (!self) return nil;
    pthread_mutex_init(&_lock, NULL);
    return self;
}

- (void)dealloc
{
    if (_open) audio_output_close(&_out);
    free(_ring);
    [_device release];
    pthread_mutex_destroy(&_lock);
    [super dealloc];
}

- (BOOL)s32reads:(NSString *)media { return [media isEqualToString:QTMediaTypeSound]; }
- (NSString *)outputDeviceUniqueID { return _device; }

- (void)setOutputDeviceUniqueID:(NSString *)uid
{
    [_device release];
    _device = [uid copy];
}

- (float)volume { return _volume; }
- (void)setVolume:(float)volume { _volume = volume; }

- (void)s32select
{
    if (!_device) return;
    AudioObjectPropertyAddress address = {kAudioHardwarePropertyTranslateUIDToDevice, kAudioObjectPropertyScopeGlobal,
                                          kAudioObjectPropertyElementMain};
    CFStringRef uid = (CFStringRef)_device;
    AudioDeviceID device = kAudioObjectUnknown;
    UInt32 size = sizeof(device);
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &address, sizeof(uid), &uid, &size, &device) || device == kAudioObjectUnknown)
        return;
    AudioUnitSetProperty(_out.unit, kAudioOutputUnitProperty_CurrentDevice, kAudioUnitScope_Global, 0, &device, sizeof(device));
}

- (void)s32process:(S32Media *)media connection:(QTCaptureConnection *)connection time:(QTKitTime)time duration:(QTKitTime)duration
{
    if (!_open) {
        AudioStreamBasicDescription f = float_format(media->rate, media->channels);
        _channels = media->channels;
        _ring_frames = (uint32_t)media->rate;
        _ring = calloc((size_t)_ring_frames * (size_t)_channels, sizeof(float));
        if (!_ring || audio_output_open(&_out, &f, preview_render, self, "capture preview")) return;
        [self s32select];
        _open = YES;
        audio_output_start(&_out);
    }
    if (media->channels != _channels) return;
    const float *in = [media->bytes bytes];
    pthread_mutex_lock(&_lock);
    for (uint32_t k = 0; k < media->frames; ++k) {
        uint32_t next = (_write + 1) % _ring_frames;
        if (next == _read) break;
        memcpy(_ring + (size_t)_write * (size_t)_channels, in + (size_t)k * (size_t)_channels, sizeof(float) * (size_t)_channels);
        _write = next;
    }
    pthread_mutex_unlock(&_lock);
}

- (void)s32sessionChanged
{
    if (_open && !(_session && _session->_running)) {
        audio_output_stop(&_out);
        audio_output_close(&_out);
        _open = NO;
        free(_ring);
        _ring = NULL;
        _read = _write = 0;
    }
}
@end

@interface QTCompressionOptions : NSObject {
@public
    NSString *_identifier, *_media, *_name, *_summary;
    uint32_t _codec;
    int _width, _height;
}
@end

static NSArray *video_identifiers(void)
{
    return [NSArray arrayWithObjects:@"QTCompressionOptionsJPEGVideo", @"QTCompressionOptions120SizeH264Video",
                                     @"QTCompressionOptions240SizeH264Video", @"QTCompressionOptionsSD480SizeH264Video",
                                     @"QTCompressionOptionsHD720SizeH264Video", nil];
}

static NSArray *sound_identifiers(void)
{
    return [NSArray arrayWithObjects:@"QTCompressionOptionsHighQualityAACAudio", @"QTCompressionOptionsVoiceQualityAACAudio",
                                     @"QTCompressionOptionsLosslessALACAudio", nil];
}

@implementation QTCompressionOptions

+ (NSArray *)compressionOptionsIdentifiersForMediaType:(NSString *)media
{
    if (same_string(media, QTMediaTypeVideo)) return video_identifiers();
    if (same_string(media, QTMediaTypeSound)) return sound_identifiers();
    return [NSArray array];
}

+ (id)compressionOptionsWithIdentifier:(NSString *)identifier
{
    if (![identifier isKindOfClass:[NSString class]]) return nil;
    QTCompressionOptions *o = nil;
    NSString *name = nil, *summary = nil;
    uint32_t codec = 0;
    int width = 0, height = 0;
    NSString *media = QTMediaTypeVideo;
    if ([identifier isEqualToString:@"QTCompressionOptionsJPEGVideo"]) {
        codec = QT_FOURCC('j', 'p', 'e', 'g');
        name = @"JPEG High Quality";
        summary = @"Compression: Photo - JPEG";
    } else if ([identifier isEqualToString:@"QTCompressionOptions120SizeH264Video"]) {
        codec = QT_FOURCC('a', 'v', 'c', '1');
        width = 160;
        height = 120;
    } else if ([identifier isEqualToString:@"QTCompressionOptions240SizeH264Video"]) {
        codec = QT_FOURCC('a', 'v', 'c', '1');
        width = 320;
        height = 240;
    } else if ([identifier isEqualToString:@"QTCompressionOptionsSD480SizeH264Video"]) {
        codec = QT_FOURCC('a', 'v', 'c', '1');
        width = 720;
        height = 480;
    } else if ([identifier isEqualToString:@"QTCompressionOptionsHD720SizeH264Video"]) {
        codec = QT_FOURCC('a', 'v', 'c', '1');
        width = 1280;
        height = 720;
    } else if ([identifier isEqualToString:@"QTCompressionOptionsHighQualityAACAudio"]) {
        media = QTMediaTypeSound;
        codec = kAudioFormatMPEG4AAC;
        name = @"AAC High Quality";
        summary = @"Format: AAC\nBit rate: 128 kbps per channel";
    } else if ([identifier isEqualToString:@"QTCompressionOptionsVoiceQualityAACAudio"]) {
        media = QTMediaTypeSound;
        codec = kAudioFormatMPEG4AAC;
        name = @"AAC Voice Quality";
        summary = @"Format: AAC\nBit rate: 32 kbps per channel\nSample rate: 22.050 kHz";
    } else if ([identifier isEqualToString:@"QTCompressionOptionsLosslessALACAudio"]) {
        media = QTMediaTypeSound;
        codec = kAudioFormatAppleLossless;
        name = @"Apple Lossless";
        summary = @"Format: Apple Lossless";
    } else {
        return nil;
    }
    if (codec == QT_FOURCC('a', 'v', 'c', '1')) {
        name = height == 480   ? @"H.264 SD"
               : height == 720 ? @"H.264 HD 720"
                               : [NSString stringWithFormat:@"H.264 %d×%d", width, height];
        summary = [NSString stringWithFormat:@"Compression: H.264\nMaximum size: %d × %d", width, height];
    }
    o = [[[self alloc] init] autorelease];
    o->_identifier = [identifier copy];
    o->_media = [media retain];
    o->_name = [name copy];
    o->_summary = [summary copy];
    o->_codec = codec;
    o->_width = width;
    o->_height = height;
    return o;
}

- (void)dealloc
{
    [_identifier release];
    [_media release];
    [_name release];
    [_summary release];
    [super dealloc];
}

- (NSString *)mediaType { return _media; }
- (NSString *)localizedDisplayName { return _name; }
- (NSString *)localizedCompressionOptionsSummary { return _summary; }

- (BOOL)isEqualToCompressionOptions:(QTCompressionOptions *)other
{
    return [other isKindOfClass:[QTCompressionOptions class]] && [_identifier isEqualToString:other->_identifier];
}

- (BOOL)isEqual:(id)other { return [self isEqualToCompressionOptions:other]; }
- (NSUInteger)hash { return [_identifier hash]; }
@end

struct wtrack {
    QTCaptureConnection *connection;
    uint32_t track, media, desc;
    int video, width, height, channels;
    int32_t scale;
    int64_t duration;
    uint32_t codec;
    void *session;
};

@interface QTCaptureFileOutput : QTCaptureOutput {
@public
    NSURL *_url;
    NSURL *_writing;
    NSUInteger _destination;
    BOOL _paused, _pausedWriting;
    NSMutableDictionary *_options;
    NSSize _maxSize;
    NSTimeInterval _interval;
    QTKitTime _maxDuration;
    UInt64 _maxBytes;
    QTKitTime _recorded;
    UInt64 _bytes;
    uint32_t _movie, _handler, _ref;
    struct wtrack _tracks[16];
    int _ntracks;
    int64_t _written;
    NSArray *_writingConnections;
    NSURL *_armed;
    double _lastVideo;
    BOOL _seenVideo;
}
@end

static uint32_t tb(const char *name, const uint32_t *args, unsigned count) { return qt_toolbox(name, args, count); }

@implementation QTCaptureFileOutput

- (id)init
{
    self = [super init];
    if (!self) return nil;
    _options = [[NSMutableDictionary alloc] init];
    _maxDuration = make_time(0, 1, 0);
    _recorded = make_time(0, VIDEO_SCALE, 0);
    _destination = 1;
    return self;
}

- (void)dealloc
{
    [_url release];
    [_writing release];
    [_options release];
    [_writingConnections release];
    [_armed release];
    [super dealloc];
}

- (BOOL)s32reads:(NSString *)media { return [media isEqualToString:QTMediaTypeVideo] || [media isEqualToString:QTMediaTypeSound]; }

- (NSURL *)outputFileURL
{
    @synchronized(self) {
        return [[_url retain] autorelease];
    }
}

- (void)recordToOutputFileURL:(NSURL *)url bufferDestination:(NSUInteger)destination
{
    if (url && (![url isKindOfClass:[NSURL class]] || ![url isFileURL])) raise_argument(@"the URL is not a valid file URL");
    @synchronized(self) {
        [_url release];
        _url = [url copy];
        _destination = destination;
    }
    [self retain];
    dispatch_async(_queue, ^{
      @autoreleasepool {
          [self s32sync:nil];
      }
      [self release];
    });
}

- (void)recordToOutputFileURL:(NSURL *)url { [self recordToOutputFileURL:url bufferDestination:1]; }
- (BOOL)isRecordingPaused { return _paused; }

- (void)pauseRecording
{
    if (![self outputFileURL] || _paused) return;
    _paused = YES;
    [self retain];
    dispatch_async(_queue, ^{
      if (self->_writing) {
          SEL sel = @selector(captureOutput:didPauseRecordingToOutputFileAtURL:forConnections:);
          if ([self->_delegate respondsToSelector:sel])
              ((void (*)(id, SEL, id, id, id))objc_msgSend)(self->_delegate, sel, self, self->_writing, self->_writingConnections);
      }
      [self release];
    });
}

- (void)resumeRecording
{
    if (![self outputFileURL] || !_paused) return;
    _paused = NO;
    [self retain];
    dispatch_async(_queue, ^{
      if (self->_writing) {
          SEL sel = @selector(captureOutput:didResumeRecordingToOutputFileAtURL:forConnections:);
          if ([self->_delegate respondsToSelector:sel])
              ((void (*)(id, SEL, id, id, id))objc_msgSend)(self->_delegate, sel, self, self->_writing, self->_writingConnections);
      }
      [self release];
    });
}

- (QTCompressionOptions *)compressionOptionsForConnection:(QTCaptureConnection *)connection
{
    @synchronized(self) {
        return connection ? [[[_options objectForKey:[NSValue valueWithNonretainedObject:connection]] retain] autorelease] : nil;
    }
}

- (void)setCompressionOptions:(QTCompressionOptions *)options forConnection:(QTCaptureConnection *)connection
{
    if (!connection) return;
    @synchronized(self) {
        NSValue *key = [NSValue valueWithNonretainedObject:connection];
        if (options) [_options setObject:options forKey:key];
        else [_options removeObjectForKey:key];
    }
}

- (NSSize)maximumVideoSize { return _maxSize; }
- (void)setMaximumVideoSize:(NSSize)size { _maxSize = size; }
- (NSTimeInterval)minimumVideoFrameInterval { return _interval; }
- (void)setMinimumVideoFrameInterval:(NSTimeInterval)interval { _interval = interval; }
- (QTKitTime)maximumRecordedDuration { return _maxDuration; }
- (void)setMaximumRecordedDuration:(QTKitTime)duration { _maxDuration = duration; }
- (UInt64)maximumRecordedFileSize { return _maxBytes; }
- (void)setMaximumRecordedFileSize:(UInt64)size { _maxBytes = size; }

- (QTKitTime)recordedDuration
{
    @synchronized(self) {
        return _recorded;
    }
}

- (UInt64)recordedFileSize
{
    @synchronized(self) {
        return _bytes;
    }
}

- (void)s32tell:(SEL)sel url:(NSURL *)url error:(NSError *)error
{
    if (![_delegate respondsToSelector:sel]) return;
    if (error || sel == @selector(captureOutput:willFinishRecordingToOutputFileAtURL:forConnections:dueToError:) ||
        sel == @selector(captureOutput:didFinishRecordingToOutputFileAtURL:forConnections:dueToError:))
        ((void (*)(id, SEL, id, id, id, id))objc_msgSend)(_delegate, sel, self, url, _writingConnections, error);
    else ((void (*)(id, SEL, id, id, id))objc_msgSend)(_delegate, sel, self, url, _writingConnections);
}

- (void)s32finish:(NSError *)error
{
    if (!_writing) return;
    NSURL *url = [[_writing retain] autorelease];
    if (!_written && !error) error = capture_error(QTErrorNoDataCaptured, nil);
    [self s32tell:@selector(captureOutput:willFinishRecordingToOutputFileAtURL:forConnections:dueToError:) url:url error:error];
    if (_movie) {
        for (int k = 0; k < _ntracks; ++k) {
            struct wtrack *t = &_tracks[k];
            tb("_EndMediaEdits", &t->media, 1);
            if (t->duration > 0) {
                const uint32_t insert[] = {t->track, 0, 0, (uint32_t)t->duration, 0x10000};
                tb("_InsertMediaIntoTrack", insert, 5);
            }
            if (t->desc) s32_handle_dispose(t->desc);
            if (t->session) qt_encode_end(t->session);
            [t->connection release];
        }
        const uint32_t save[] = {_movie, _handler};
        tb("_AddMovieToStorage", save, 2);
        tb("_CloseMovieStorage", &_handler, 1);
        tb("_DisposeMovie", &_movie, 1);
        s32_handle_dispose(_ref);
        struct stat st;
        @synchronized(self) {
            if (stat([[url path] fileSystemRepresentation], &st) == 0) _bytes = (UInt64)st.st_size;
        }
    }
    _movie = _handler = _ref = 0;
    _ntracks = 0;
    [_writing release];
    _writing = nil;
    [self s32tell:@selector(captureOutput:didFinishRecordingToOutputFileAtURL:forConnections:dueToError:) url:url error:error];
    [_writingConnections release];
    _writingConnections = nil;
}

- (void)s32sync:(S32Media *)media
{
    NSURL *want = [self outputFileURL];
    if (_writing && ![want isEqual:_writing]) [self s32finish:nil];
    if (!_writing && _armed && ![want isEqual:_armed]) {
        NSError *error = capture_error(QTErrorNoDataCaptured, nil);
        _writingConnections = [[self connections] retain];
        [self s32tell:@selector(captureOutput:willFinishRecordingToOutputFileAtURL:forConnections:dueToError:) url:_armed error:error];
        [self s32tell:@selector(captureOutput:didFinishRecordingToOutputFileAtURL:forConnections:dueToError:) url:_armed error:error];
        [_writingConnections release];
        _writingConnections = nil;
    }
    [_armed release];
    _armed = want && ![want isEqual:_writing] ? [want retain] : nil;
}

- (BOOL)s32start:(NSURL *)url
{
    [_armed release];
    _armed = nil;
    _writingConnections = [[self connections] retain];
    _writing = [url retain];
    _written = 0;
    _seenVideo = NO;
    @synchronized(self) {
        _recorded = make_time(0, VIDEO_SCALE, 0);
        _bytes = 0;
    }
    [self s32tell:@selector(captureOutput:willStartRecordingToOutputFileAtURL:forConnections:) url:url error:nil];
    const char *path = [[url path] fileSystemRepresentation];
    _ref = qt_dataref_for_path(path);
    uint32_t out = gcalloc(1, 8);
    const uint32_t create[] = {_ref, QT_FOURCC('a', 'l', 'i', 's'), QT_FOURCC('T', 'V', 'O', 'D'), (uint32_t)-1, 0x80000000u, out, out + 4};
    int16_t err = (int16_t)tb("_CreateMovieStorage", create, 7);
    _handler = gr32(out);
    _movie = gr32(out + 4);
    gfree(out);
    if (err || !_movie) {
        if (_handler) tb("_CloseMovieStorage", &_handler, 1);
        _movie = _handler = 0;
        s32_handle_dispose(_ref);
        _ref = 0;
        [self s32finish:capture_error(QTErrorDiskFull, [NSDictionary dictionaryWithObject:[NSNumber numberWithBool:NO]
                                                                                     forKey:QTErrorRecordingSuccesfullyFinishedKey])];
        return NO;
    }
    const uint32_t scale[] = {_movie, VIDEO_SCALE};
    tb("_SetMovieTimeScale", scale, 2);
    return YES;
}

- (struct wtrack *)s32track:(QTCaptureConnection *)connection media:(S32Media *)m
{
    for (int k = 0; k < _ntracks; ++k)
        if (_tracks[k].connection == connection) return &_tracks[k];
    if (_ntracks == 16) return NULL;
    struct wtrack *t = &_tracks[_ntracks];
    memset(t, 0, sizeof(*t));
    t->video = m->video;
    QTCompressionOptions *options = [self compressionOptionsForConnection:connection];
    if (m->video) {
        int w = m->width, h = m->height;
        if (_maxSize.width > 0 && _maxSize.height > 0 && (w > _maxSize.width || h > _maxSize.height)) {
            double f = fmin(_maxSize.width / w, _maxSize.height / h);
            w = (int)lround(w * f) & ~1;
            h = (int)lround(h * f);
        }
        if (options && options->_codec == QT_FOURCC('a', 'v', 'c', '1') && (w > options->_width || h > options->_height)) {
            double f = fmin((double)options->_width / w, (double)options->_height / h);
            w = (int)lround(w * f) & ~1;
            h = (int)lround(h * f) & ~1;
        }
        t->width = w > 1 ? w : 2;
        t->height = h > 0 ? h : 1;
        t->codec = options && [options->_media isEqualToString:QTMediaTypeVideo] && qt_codec_can_encode(options->_codec) ? options->_codec : 0;
        t->scale = VIDEO_SCALE;
        const uint32_t track_args[] = {_movie, (uint32_t)t->width << 16, (uint32_t)t->height << 16, 0};
        t->track = tb("_NewMovieTrack", track_args, 4);
        const uint32_t media_args[] = {t->track, QT_FOURCC('v', 'i', 'd', 'e'), VIDEO_SCALE, 0, 0};
        t->media = t->track ? tb("_NewTrackMedia", media_args, 5) : 0;
        NSData *d = image_description(FORMAT_2VUY, t->width, t->height, 24);
        t->desc = t->codec ? s32_handle_new(0, 0) : qt_handle_from([d bytes], (uint32_t)[d length]);
        if (t->codec) t->session = qt_encode_session(t->codec, t->width, t->height, 0x200, 30, 0, 15, 0);
    } else {
        t->channels = m->channels;
        t->scale = (int32_t)lround(m->rate);
        const uint32_t track_args[] = {_movie, 0, 0, 0x100};
        t->track = tb("_NewMovieTrack", track_args, 4);
        const uint32_t media_args[] = {t->track, QT_FOURCC('s', 'o', 'u', 'n'), (uint32_t)t->scale, 0, 0};
        t->media = t->track ? tb("_NewTrackMedia", media_args, 5) : 0;
        NSData *d = sound_description(QT_FOURCC('s', 'o', 'w', 't'), m->channels, 16, m->rate);
        t->desc = qt_handle_from([d bytes], (uint32_t)[d length]);
    }
    if (!t->media) return NULL;
    t->connection = [connection retain];
    tb("_BeginMediaEdits", &t->media, 1);
    ++_ntracks;
    return t;
}

- (void)s32write:(S32Media *)m track:(struct wtrack *)t
{
    uint32_t h = 0, size = 0, count = 1, duration = 1;
    if (t->video) {
        uint8_t *argb = media_argb(m, t->width, t->height);
        if (!argb) return;
        if (t->codec) {
            struct qt_image img;
            memset(&img, 0, sizeof(img));
            img.argb = argb;
            img.width = t->width;
            img.height = t->height;
            img.row_bytes = t->width * 4;
            uint8_t *data = NULL;
            int sync = 1;
            if (qt_encode_image(t->codec, &img, 24, 0x200, 30, &t->session, !t->duration, &data, &size, t->desc, &sync, 0) == noErr) {
                h = qt_handle_from(data, size);
                free(data);
            }
        } else {
            size = (uint32_t)t->width * 2 * (uint32_t)t->height;
            h = s32_handle_new(size, 0);
            if (h) argb_to_yuv(argb, t->width, t->height, (size_t)t->width * 4, g2h(gr32(h)), (size_t)t->width * 2);
        }
        free(argb);
        duration = m->seconds > 0 ? (uint32_t)llround(m->seconds * VIDEO_SCALE) : 40;
        if (!duration) duration = 1;
    } else {
        count = m->frames;
        size = m->frames * (uint32_t)m->channels * 2;
        h = s32_handle_new(size ? size : 1, 0);
        const float *in = [m->bytes bytes];
        int16_t *out = h ? g2h(gr32(h)) : NULL;
        for (uint32_t k = 0; out && k < m->frames * (uint32_t)m->channels; ++k) {
            float v = in[k] * 32767.0f;
            out[k] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
        }
    }
    if (!h) return;
    const uint32_t args[] = {t->media, h, 0, size, duration, t->desc, count, 0, 0};
    tb("_AddMediaSample", args, 9);
    s32_handle_dispose(h);
    t->duration += (int64_t)duration * (t->video ? 1 : count);
    ++_written;
}

- (void)s32limit:(NSInteger)code
{
    SEL sel = @selector(captureOutput:shouldChangeOutputFileAtURL:forConnections:dueToError:);
    NSError *error = capture_error(code, [NSDictionary dictionaryWithObject:[NSNumber numberWithBool:YES]
                                                                     forKey:QTErrorRecordingSuccesfullyFinishedKey]);
    NSURL *before = [self outputFileURL];
    BOOL change = YES;
    if ([_delegate respondsToSelector:sel])
        change = ((BOOL (*)(id, SEL, id, id, id, id))objc_msgSend)(_delegate, sel, self, _writing, _writingConnections, error);
    if (!change) return;
    NSURL *after = [self outputFileURL];
    if ([after isEqual:before]) {
        @synchronized(self) {
            [_url release];
            _url = nil;
        }
    }
    [self s32finish:error];
}

- (void)s32process:(S32Media *)m connection:(QTCaptureConnection *)connection time:(QTKitTime)time duration:(QTKitTime)duration
{
    [self s32sync:m];
    NSURL *want = [self outputFileURL];
    if (!want || _paused) return;
    if (m->video && _interval > 0) {
        double now = time.scale > 0 ? (double)time_value(time) / time.scale : 0;
        if (_seenVideo && now - _lastVideo < _interval) return;
        _seenVideo = YES;
        _lastVideo = now;
    }
    BOOL first = !_writing;
    if (first && ![self s32start:want]) return;
    struct wtrack *t = [self s32track:connection media:m];
    if (!t) return;
    [self s32write:m track:t];
    int64_t longest = 0;
    for (int k = 0; k < _ntracks; ++k) {
        int64_t d = _tracks[k].scale > 0 ? qt_rescale(_tracks[k].duration, _tracks[k].scale, VIDEO_SCALE) : 0;
        if (d > longest) longest = d;
    }
    struct stat st;
    @synchronized(self) {
        _recorded = make_time(longest, VIDEO_SCALE, 0);
        if (stat([[_writing path] fileSystemRepresentation], &st) == 0) _bytes = (UInt64)st.st_size;
    }
    if (first) [self s32tell:@selector(captureOutput:didStartRecordingToOutputFileAtURL:forConnections:) url:_writing error:nil];
    SEL sel = @selector(captureOutput:didOutputSampleBuffer:fromConnection:);
    if ([_delegate respondsToSelector:sel]) {
        QTSampleBuffer *buffer = [QTSampleBuffer s32buffer:m format:[connection formatDescription] time:time duration:duration drop:NO];
        ((void (*)(id, SEL, id, id, id))objc_msgSend)(_delegate, sel, self, buffer, connection);
        [buffer decrementSampleUseCount];
    }
    if (time_value(_maxDuration) > 0 && compare_time([self recordedDuration], _maxDuration) >= 0) [self s32limit:QTErrorMaximumDurationReached];
    else if (_maxBytes && [self recordedFileSize] >= _maxBytes) [self s32limit:QTErrorMaximumFileSizeReached];
}

- (void)s32sessionChanged
{
    [self retain];
    dispatch_async(_queue, ^{
      @autoreleasepool {
          if (self->_writing)
              [self s32finish:capture_error(QTErrorSessionConfigurationChanged,
                                            [NSDictionary dictionaryWithObject:[NSNumber numberWithBool:YES]
                                                                        forKey:QTErrorRecordingSuccesfullyFinishedKey])];
      }
      [self release];
    });
}
@end

@interface QTCaptureMovieFileOutput : QTCaptureFileOutput
@end

@implementation QTCaptureMovieFileOutput
@end

@implementation QTCaptureSession

- (id)init
{
    self = [super init];
    if (!self) return nil;
    _inputs = [[NSMutableArray alloc] init];
    _outputs = [[NSMutableArray alloc] init];
    return self;
}

- (void)dealloc
{
    [self stopRunning];
    for (QTCaptureInput *i in _inputs) i->_session = nil;
    for (QTCaptureOutput *o in _outputs) o->_session = nil;
    [_inputs release];
    [_outputs release];
    [super dealloc];
}

- (NSArray *)inputs
{
    @synchronized(self) {
        return [[_inputs copy] autorelease];
    }
}

- (NSArray *)outputs
{
    @synchronized(self) {
        return [[_outputs copy] autorelease];
    }
}

- (void)s32rebuild
{
    NSMutableArray *sources = [NSMutableArray array];
    for (QTCaptureInput *input in _inputs) [sources addObjectsFromArray:input->_connections];
    for (QTCaptureOutput *output in _outputs) {
        @synchronized(output) {
            NSMutableArray *kept = [NSMutableArray array];
            for (QTCaptureConnection *source in sources) {
                if (![output s32reads:[source mediaType]]) continue;
                QTCaptureConnection *found = nil;
                for (QTCaptureConnection *c in output->_connections)
                    if (c->_source == source) found = c;
                if (!found) {
                    found = [[[QTCaptureConnection alloc] s32initOwner:output media:[source mediaType] format:nil channels:source->_channels] autorelease];
                    found->_source = [source retain];
                }
                [kept addObject:found];
            }
            [output->_connections setArray:kept];
        }
    }
}

- (void)s32listen:(BOOL)on input:(QTCaptureInput *)input
{
    if (![input isKindOfClass:[QTCaptureDeviceInput class]]) return;
    QTCaptureDevice *device = ((QTCaptureDeviceInput *)input)->_device;
    if (on) {
        if (![device isOpen] || ![device isConnected]) {
            NSError *error = capture_error(QTErrorDeviceNotConnected, [NSDictionary dictionaryWithObject:input forKey:QTErrorCaptureInputKey]);
            qtk_post(self, QTCaptureSessionRuntimeErrorNotification, [NSDictionary dictionaryWithObject:error forKey:QTCaptureSessionErrorKey]);
            return;
        }
        for (QTCaptureConnection *c in input->_connections) c->_started = NO;
        [device s32addListener:self];
    } else {
        [device s32removeListener:self];
    }
}

static BOOL attach(QTCaptureSession *session, id item, QTCaptureSession **owner, NSMutableArray *list)
{
    if (!item) raise_argument(@"nil is not an input or output");
    if (*owner == session) return YES;
    if (*owner) raise_argument(@"the input or output is already in another session");
    *owner = session;
    @synchronized(session) {
        [list addObject:item];
        [session s32rebuild];
    }
    return YES;
}

- (BOOL)addInput:(QTCaptureInput *)input error:(NSError **)error
{
    if (![input isKindOfClass:[QTCaptureInput class]]) raise_argument(@"not a capture input");
    BOOL already = input->_session == self;
    attach(self, input, &input->_session, _inputs);
    if (!already && _running) {
        [self s32listen:YES input:input];
        for (QTCaptureOutput *o in [self outputs]) [o s32sessionChanged];
    }
    return YES;
}

- (BOOL)addOutput:(QTCaptureOutput *)output error:(NSError **)error
{
    if (![output isKindOfClass:[QTCaptureOutput class]]) raise_argument(@"not a capture output");
    BOOL already = output->_session == self;
    attach(self, output, &output->_session, _outputs);
    if (!already && _running)
        for (QTCaptureOutput *o in [self outputs])
            if (o != output) [o s32sessionChanged];
    return YES;
}

- (void)removeInput:(QTCaptureInput *)input
{
    if (![input isKindOfClass:[QTCaptureInput class]] || input->_session != self) return;
    if (_running) [self s32listen:NO input:input];
    [[input retain] autorelease];
    @synchronized(self) {
        [_inputs removeObject:input];
        input->_session = nil;
        [self s32rebuild];
    }
    if (_running)
        for (QTCaptureOutput *o in [self outputs]) [o s32sessionChanged];
}

- (void)removeOutput:(QTCaptureOutput *)output
{
    if (![output isKindOfClass:[QTCaptureOutput class]] || output->_session != self) return;
    [[output retain] autorelease];
    @synchronized(self) {
        [_outputs removeObject:output];
        output->_session = nil;
        @synchronized(output) {
            [output->_connections removeAllObjects];
        }
    }
    [output s32sessionChanged];
    if (_running)
        for (QTCaptureOutput *o in [self outputs]) [o s32sessionChanged];
}

- (BOOL)isRunning { return _running; }

- (void)startRunning
{
    if (_running) return;
    _running = YES;
    for (QTCaptureInput *input in [self inputs]) [self s32listen:YES input:input];
}

- (void)stopRunning
{
    if (!_running) return;
    _running = NO;
    for (QTCaptureInput *input in [self inputs]) [self s32listen:NO input:input];
    for (QTCaptureOutput *o in [self outputs]) [o s32sessionChanged];
}

- (void)s32media:(S32Media *)media fromDevice:(QTCaptureDevice *)device
{
    if (!_running) return;
    NSArray *inputs, *outputs;
    @synchronized(self) {
        inputs = [[_inputs copy] autorelease];
        outputs = [[_outputs copy] autorelease];
    }
    NSString *type = media->video ? QTMediaTypeVideo : QTMediaTypeSound;
    for (QTCaptureInput *input in inputs) {
        if (![input isKindOfClass:[QTCaptureDeviceInput class]] || ((QTCaptureDeviceInput *)input)->_device != device) continue;
        for (QTCaptureConnection *source in input->_connections) {
            if (![[source mediaType] isEqualToString:type] || ![source isEnabled]) continue;
            S32Media *use = media;
            if (!media->video) {
                use = [[[S32Media alloc] init] autorelease];
                use->video = NO;
                use->rate = media->rate;
                use->channels = media->channels;
                use->frames = media->frames;
                use->format = media->format;
                use->host_time = media->host_time;
                use->seconds = media->seconds;
                NSMutableData *copy = [[media->bytes mutableCopy] autorelease];
                if (source->_channels == media->channels) [source s32mixSound:[copy mutableBytes] frames:media->frames];
                use->bytes = [copy retain];
            }
            QTKitTime at, length;
            @synchronized(source) {
                if (!source->_started) {
                    source->_next = make_time(0, media->video ? VIDEO_SCALE : (int32_t)lround(media->rate), 0);
                    source->_started = YES;
                }
                at = source->_next;
                int64_t ticks = media->seconds > 0 ? llround(media->seconds * VIDEO_SCALE) : 40;
                length = media->video ? make_time(ticks > 0 ? ticks : 1, VIDEO_SCALE, 0) : make_time(media->frames, at.scale, 0);
                source->_next = make_time(time_value(at) + time_value(length), at.scale, 0);
            }
            for (QTCaptureOutput *output in outputs) {
                NSArray *connections = [output connections];
                for (QTCaptureConnection *c in connections)
                    if (c->_source == source && [c isEnabled]) [output s32receive:use connection:c time:at duration:length];
            }
        }
    }
}
@end

@interface QTCaptureView : NSView {
@public
    QTCaptureSession *_session;
    QTCaptureVideoPreviewOutput *_preview;
    QTCaptureConnection *_chosen;
    NSColor *_fill;
    BOOL _aspect;
    id _delegate;
    CGImageRef _image;
    NSSize _imageSize;
}
@end

@implementation QTCaptureView

- (void)s32setup
{
    _preview = [[QTCaptureVideoPreviewOutput alloc] init];
    _fill = [[NSColor blackColor] retain];
    _aspect = YES;
    QTCaptureView *view = self;
    [_preview s32setFrames:^(S32Media *m) {
      CGImageRef image = media_image(m);
      NSSize size = NSMakeSize(m->width, m->height);
      s32_main_turn(^{
        if (view->_image) CGImageRelease(view->_image);
        view->_image = image;
        view->_imageSize = size;
        [view setNeedsDisplay:YES];
      });
    }];
}

- (id)initWithFrame:(NSRect)frame
{
    self = [super initWithFrame:frame];
    if (self) [self s32setup];
    return self;
}

- (id)initWithCoder:(NSCoder *)coder
{
    self = [super initWithCoder:coder];
    if (self) [self s32setup];
    return self;
}

- (void)dealloc
{
    [_preview s32setFrames:nil];
    [_session removeOutput:_preview];
    [_session release];
    [_preview release];
    [_fill release];
    if (_image) CGImageRelease(_image);
    [super dealloc];
}

- (QTCaptureSession *)captureSession { return _session; }

- (void)setCaptureSession:(QTCaptureSession *)session
{
    if (session == _session) return;
    [_session removeOutput:_preview];
    [session retain];
    [_session release];
    _session = session;
    _chosen = nil;
    if (session) [session addOutput:_preview error:NULL];
    [self setNeedsDisplay:YES];
}

- (NSArray *)availableVideoPreviewConnections { return [_preview connections]; }

- (QTCaptureConnection *)videoPreviewConnection
{
    NSArray *list = [self availableVideoPreviewConnections];
    if (_chosen && [list containsObject:_chosen]) return _chosen;
    return [list count] ? [list objectAtIndex:0] : nil;
}

- (void)setVideoPreviewConnection:(QTCaptureConnection *)connection
{
    if (connection && ![[self availableVideoPreviewConnections] containsObject:connection])
        raise_argument(@"the connection is not one of the view's preview connections");
    _chosen = connection;
    for (QTCaptureConnection *c in [self availableVideoPreviewConnections]) [c setEnabled:!connection || c == connection];
}

- (NSColor *)fillColor { return _fill; }

- (void)setFillColor:(NSColor *)color
{
    [color retain];
    [_fill release];
    _fill = color;
    [self setNeedsDisplay:YES];
}

- (BOOL)preservesAspectRatio { return _aspect; }

- (void)setPreservesAspectRatio:(BOOL)flag
{
    _aspect = flag != NO;
    [self setNeedsDisplay:YES];
}

- (id)delegate { return _delegate; }
- (void)setDelegate:(id)delegate { _delegate = delegate; }

- (NSRect)previewBounds
{
    NSRect b = [self bounds];
    if (!_aspect) return b;
    NSSize video = [[[[self videoPreviewConnection] formatDescription] attributeForKey:QTFormatDescriptionVideoEncodedPixelsSizeAttribute] sizeValue];
    if (video.width <= 0 || video.height <= 0) return b;
    double ratio = video.width / video.height;
    NSRect r = b;
    if (b.size.width / b.size.height > ratio) r.size.width = b.size.height * ratio;
    else r.size.height = b.size.width / ratio;
    r.origin.x = NSMinX(b) + (b.size.width - r.size.width) / 2;
    r.origin.y = NSMinY(b) + (b.size.height - r.size.height) / 2;
    return r;
}

- (void)drawRect:(NSRect)dirty
{
    [(_fill ? _fill : [NSColor blackColor]) set];
    NSRectFill([self bounds]);
    if (!_image) return;
    CGImageRef image = CGImageRetain(_image);
    SEL sel = @selector(view:willDisplayImage:);
    Class ci = objc_getClass("CIImage");
    if ([_delegate respondsToSelector:sel] && ci) {
        id input = ((id (*)(id, SEL, CGImageRef))objc_msgSend)(ci, sel_registerName("imageWithCGImage:"), image);
        id output = ((id (*)(id, SEL, id, id))objc_msgSend)(_delegate, sel, self, input);
        if (output && output != input) {
            NSCIImageRep *rep = [NSCIImageRep imageRepWithCIImage:output];
            [rep drawInRect:[self previewBounds]];
            CGImageRelease(image);
            return;
        }
    }
    CGContextRef context = [[NSGraphicsContext currentContext] CGContext];
    CGContextDrawImage(context, NSRectToCGRect([self previewBounds]), image);
    CGImageRelease(image);
}
@end

static char layer_session_key, layer_preview_key, layer_movie_key, layer_timer_key;

static QTCaptureVideoPreviewOutput *layer_preview(id layer)
{
    QTCaptureVideoPreviewOutput *p = objc_getAssociatedObject(layer, &layer_preview_key);
    if (!p) {
        p = [[[QTCaptureVideoPreviewOutput alloc] init] autorelease];
        objc_setAssociatedObject(layer, &layer_preview_key, p, OBJC_ASSOCIATION_RETAIN);
        id target = layer;
        [p s32setFrames:^(S32Media *m) {
          CGImageRef image = media_image(m);
          s32_main_turn(^{
            ((void (*)(id, SEL, id))objc_msgSend)(target, sel_registerName("setContents:"), (id)image);
            if (image) CGImageRelease(image);
          });
        }];
    }
    return p;
}

static void capture_layer_set_session(id self, SEL _cmd, QTCaptureSession *session)
{
    QTCaptureSession *old = objc_getAssociatedObject(self, &layer_session_key);
    if (old == session) return;
    QTCaptureVideoPreviewOutput *p = layer_preview(self);
    [old removeOutput:p];
    objc_setAssociatedObject(self, &layer_session_key, session, OBJC_ASSOCIATION_RETAIN);
    if (session) [session addOutput:p error:NULL];
}

static QTCaptureSession *capture_layer_session(id self, SEL _cmd) { return objc_getAssociatedObject(self, &layer_session_key); }

static id capture_layer_init(id self, SEL _cmd, QTCaptureSession *session)
{
    struct objc_super up = {self, class_getSuperclass(objc_getClass("QTCaptureLayer"))};
    self = ((id (*)(struct objc_super *, SEL))objc_msgSendSuper)(&up, @selector(init));
    if (self) capture_layer_set_session(self, NULL, session);
    return self;
}

static id capture_layer_make(id cls, SEL _cmd, QTCaptureSession *session)
{
    id layer = ((id (*)(id, SEL))objc_msgSend)(cls, @selector(alloc));
    layer = capture_layer_init(layer, NULL, session);
    return [layer autorelease];
}

static void capture_layer_dealloc(id self, SEL _cmd)
{
    QTCaptureVideoPreviewOutput *p = objc_getAssociatedObject(self, &layer_preview_key);
    [p s32setFrames:nil];
    [(QTCaptureSession *)objc_getAssociatedObject(self, &layer_session_key) removeOutput:p];
    struct objc_super up = {self, class_getSuperclass(objc_getClass("QTCaptureLayer"))};
    ((void (*)(struct objc_super *, SEL))objc_msgSendSuper)(&up, @selector(dealloc));
}

@interface S32MovieLayerTimer : NSObject {
@public
    id _layer;
    NSTimer *_timer;
    int64_t _last;
}
@end

static void movie_layer_refresh(id layer, int force);

@implementation S32MovieLayerTimer
- (void)tick:(NSTimer *)timer { movie_layer_refresh(_layer, 0); }
- (void)invalidate
{
    [_timer invalidate];
    _timer = nil;
}
@end

static void movie_layer_refresh(id layer, int force)
{
    QTMovie *movie = objc_getAssociatedObject(layer, &layer_movie_key);
    S32MovieLayerTimer *t = objc_getAssociatedObject(layer, &layer_timer_key);
    struct qt_movie *m = movie ? qt_movie_of([movie quickTimeMovie]) : NULL;
    if (!m) {
        ((void (*)(id, SEL, id))objc_msgSend)(layer, sel_registerName("setContents:"), nil);
        return;
    }
    int32_t bounds[4];
    qt_movie_natural_bounds(m, bounds);
    int w = (int)lround((bounds[2] - bounds[0]) / 65536.0), h = (int)lround((bounds[3] - bounds[1]) / 65536.0);
    QTKitTime now = [movie currentTime];
    int64_t at = time_value(rescale_time(now, m->scale));
    if (!force && t && t->_last == at) return;
    if (t) t->_last = at;
    if (w <= 0 || h <= 0) return;
    struct qt_image img;
    memset(&img, 0, sizeof(img));
    if (qt_movie_frame(m, at, w, h, &img)) return;
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGContextRef bitmap = CGBitmapContextCreate(img.argb, (size_t)img.width, (size_t)img.height, 8, (size_t)img.row_bytes, space,
                                                kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Big);
    CGImageRef image = bitmap ? CGBitmapContextCreateImage(bitmap) : NULL;
    if (bitmap) CGContextRelease(bitmap);
    CGColorSpaceRelease(space);
    qt_image_free(&img);
    ((void (*)(id, SEL, id))objc_msgSend)(layer, sel_registerName("setContents:"), (id)image);
    if (image) CGImageRelease(image);
}

static void movie_layer_set_movie(id self, SEL _cmd, QTMovie *movie)
{
    objc_setAssociatedObject(self, &layer_movie_key, movie, OBJC_ASSOCIATION_RETAIN);
    S32MovieLayerTimer *t = objc_getAssociatedObject(self, &layer_timer_key);
    if (!t && movie && [NSThread isMainThread]) {
        t = [[[S32MovieLayerTimer alloc] init] autorelease];
        t->_layer = self;
        t->_last = -1;
        t->_timer = [NSTimer scheduledTimerWithTimeInterval:1.0 / 30 target:t selector:@selector(tick:) userInfo:nil repeats:YES];
        objc_setAssociatedObject(self, &layer_timer_key, t, OBJC_ASSOCIATION_RETAIN);
    }
    movie_layer_refresh(self, 1);
}

static QTMovie *movie_layer_movie(id self, SEL _cmd) { return objc_getAssociatedObject(self, &layer_movie_key); }

static id movie_layer_init(id self, SEL _cmd, QTMovie *movie)
{
    struct objc_super up = {self, class_getSuperclass(objc_getClass("QTMovieLayer"))};
    self = ((id (*)(struct objc_super *, SEL))objc_msgSendSuper)(&up, @selector(init));
    if (!self) return nil;
    if ([movie isKindOfClass:[QTMovie class]]) {
        [movie gotoBeginning];
        [movie play];
    }
    movie_layer_set_movie(self, NULL, [movie isKindOfClass:[QTMovie class]] ? movie : nil);
    return self;
}

static id movie_layer_make(id cls, SEL _cmd, QTMovie *movie)
{
    id layer = ((id (*)(id, SEL))objc_msgSend)(cls, @selector(alloc));
    return [movie_layer_init(layer, NULL, movie) autorelease];
}

static void movie_layer_dealloc(id self, SEL _cmd)
{
    [(S32MovieLayerTimer *)objc_getAssociatedObject(self, &layer_timer_key) invalidate];
    struct objc_super up = {self, class_getSuperclass(objc_getClass("QTMovieLayer"))};
    ((void (*)(struct objc_super *, SEL))objc_msgSendSuper)(&up, @selector(dealloc));
}

static void make_layers(void)
{
    Class layer = objc_lookUpClass("CALayer");
    if (!layer) return;
    if (!objc_lookUpClass("QTCaptureLayer")) {
        Class c = objc_allocateClassPair(layer, "QTCaptureLayer", 0);
        class_addMethod(c, sel_registerName("initWithSession:"), (IMP)capture_layer_init, "@@:@");
        class_addMethod(c, sel_registerName("setSession:"), (IMP)capture_layer_set_session, "v@:@");
        class_addMethod(c, sel_registerName("session"), (IMP)capture_layer_session, "@@:");
        class_addMethod(c, @selector(dealloc), (IMP)capture_layer_dealloc, "v@:");
        class_addMethod(object_getClass(c), sel_registerName("layerWithSession:"), (IMP)capture_layer_make, "@@:@");
        objc_registerClassPair(c);
    }
    if (!objc_lookUpClass("QTMovieLayer")) {
        Class c = objc_allocateClassPair(layer, "QTMovieLayer", 0);
        class_addMethod(c, sel_registerName("initWithMovie:"), (IMP)movie_layer_init, "@@:@");
        class_addMethod(c, sel_registerName("setMovie:"), (IMP)movie_layer_set_movie, "v@:@");
        class_addMethod(c, sel_registerName("movie"), (IMP)movie_layer_movie, "@@:");
        class_addMethod(c, @selector(dealloc), (IMP)movie_layer_dealloc, "v@:");
        class_addMethod(object_getClass(c), sel_registerName("layerWithMovie:"), (IMP)movie_layer_make, "@@:@");
        objc_registerClassPair(c);
    }
}

static NSValue *value_with_smpte(id self, SEL _cmd, SMPTETime time)
{
    return [NSValue valueWithBytes:&time objCType:@encode(SMPTETime)];
}

static SMPTETime smpte_value(NSValue *self, SEL _cmd)
{
    SMPTETime t;
    memset(&t, 0, sizeof(t));
    if (!strcmp([self objCType], @encode(SMPTETime))) [self getValue:&t];
    return t;
}

static void smpte_pack(const SMPTETime *t, uint8_t out[24])
{
    uint8_t *p = out;
    uint16_t s[2] = {(uint16_t)t->mSubframes, (uint16_t)t->mSubframeDivisor};
    for (int k = 0; k < 2; ++k, p += 2) {
        p[0] = (uint8_t)(s[k] >> 8);
        p[1] = (uint8_t)s[k];
    }
    uint32_t w[3] = {t->mCounter, t->mType, t->mFlags};
    for (int k = 0; k < 3; ++k, p += 4) qt_put32(p, w[k]);
    uint16_t h[4] = {(uint16_t)t->mHours, (uint16_t)t->mMinutes, (uint16_t)t->mSeconds, (uint16_t)t->mFrames};
    for (int k = 0; k < 4; ++k, p += 2) {
        p[0] = (uint8_t)(h[k] >> 8);
        p[1] = (uint8_t)h[k];
    }
}

static SMPTETime smpte_unpack(const uint8_t *p)
{
    SMPTETime t;
    t.mSubframes = (SInt16)(p[0] << 8 | p[1]);
    t.mSubframeDivisor = (SInt16)(p[2] << 8 | p[3]);
    t.mCounter = qt_be32(p + 4);
    t.mType = qt_be32(p + 8);
    t.mFlags = qt_be32(p + 12);
    t.mHours = (SInt16)(p[16] << 8 | p[17]);
    t.mMinutes = (SInt16)(p[18] << 8 | p[19]);
    t.mSeconds = (SInt16)(p[20] << 8 | p[21]);
    t.mFrames = (SInt16)(p[22] << 8 | p[23]);
    return t;
}

static void encode_smpte(NSCoder *self, SEL _cmd, SMPTETime time, NSString *key)
{
    uint8_t bytes[24];
    smpte_pack(&time, bytes);
    if ([self allowsKeyedCoding]) [self encodeBytes:bytes length:sizeof(bytes) forKey:key];
    else [self encodeBytes:bytes length:sizeof(bytes)];
}

static SMPTETime decode_smpte(NSCoder *self, SEL _cmd, NSString *key)
{
    NSUInteger length = 0;
    const uint8_t *bytes = [self allowsKeyedCoding] ? [self decodeBytesForKey:key returnedLength:&length]
                                                    : [self decodeBytesWithReturnedLength:&length];
    SMPTETime t;
    memset(&t, 0, sizeof(t));
    if (bytes && length == 24) t = smpte_unpack(bytes);
    return t;
}

static int has_own_method(Class cls, SEL sel)
{
    for (Class c = cls; c; c = class_getSuperclass(c)) {
        unsigned n = 0;
        Method *list = class_copyMethodList(c, &n);
        int found = 0;
        for (unsigned k = 0; k < n && !found; ++k) found = method_getName(list[k]) == sel;
        free(list);
        if (found) return 1;
    }
    return 0;
}

#define OWN_INIT(name)                                                                                                 \
    static void init_##name(uint32_t address) { gw32(address, s32_objc_to_guest(name)); }
#define KVC_INIT(name, value) OWN_INIT(name)
CAPTURE_OWN_NAMES(OWN_INIT)
CAPTURE_KVC_NAMES(KVC_INIT)
#define OWN_ENTRY(name) BDATA("_" #name, 4, init_##name),
#define KVC_ENTRY(name, value) OWN_ENTRY(name)

static const struct bridge_def defs[] = {CAPTURE_OWN_NAMES(OWN_ENTRY) CAPTURE_KVC_NAMES(KVC_ENTRY)};

void qt_capture_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
    make_layers();
    Class value = objc_lookUpClass("NSValue"), coder = objc_lookUpClass("NSCoder");
    char smpte[64];
    snprintf(smpte, sizeof(smpte), "@@:%s", @encode(SMPTETime));
    if (!has_own_method(object_getClass(value), sel_registerName("valueWithSMPTETime:")))
        class_addMethod(object_getClass(value), sel_registerName("valueWithSMPTETime:"), (IMP)value_with_smpte, smpte);
    snprintf(smpte, sizeof(smpte), "%s@:", @encode(SMPTETime));
    if (!has_own_method(value, sel_registerName("SMPTETimeValue")))
        class_addMethod(value, sel_registerName("SMPTETimeValue"), (IMP)smpte_value, smpte);
    snprintf(smpte, sizeof(smpte), "v@:%s@", @encode(SMPTETime));
    if (!has_own_method(coder, sel_registerName("encodeSMPTETime:forKey:")))
        class_addMethod(coder, sel_registerName("encodeSMPTETime:forKey:"), (IMP)encode_smpte, smpte);
    snprintf(smpte, sizeof(smpte), "%s@:@", @encode(SMPTETime));
    if (!has_own_method(coder, sel_registerName("decodeSMPTETimeForKey:")))
        class_addMethod(coder, sel_registerName("decodeSMPTETimeForKey:"), (IMP)decode_smpte, smpte);
}
