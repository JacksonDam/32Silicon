#include "cf.h"
#include "qt_internal.h"
#include "qt_sorenson.h"
#include "qd_internal.h"

#include <CoreGraphics/CoreGraphics.h>
#include <ImageIO/ImageIO.h>
#include <math.h>
#include <pthread.h>
#include <stdlib.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

enum {
    IMAGE_DESC_SIZE = 86,
    CODEC_INFO_SIZE = 72,
    NAME_SPEC_SIZE = 44,
    compressorComponentType = QT_FOURCC('i', 'm', 'c', 'o'),
    decompressorComponentType = QT_FOURCC('i', 'm', 'd', 'c'),
    codecLosslessQuality = 0x400,
    codecMaxQuality = 0x3ff,
    noCodecErr = -8961,
    codecErr = -8960,
    codecBadDataErr = -8969,
    codecExtensionNotFoundErr = -8971,
    codecSizeErr = -8963,
    codecInfoDoes1 = 1 << 0,
    codecInfoDoes2 = 1 << 1,
    codecInfoDoes4 = 1 << 2,
    codecInfoDoes8 = 1 << 3,
    codecInfoDoes16 = 1 << 4,
    codecInfoDoes32 = 1 << 5,
    codecInfoDoesStretch = 1 << 7,
    codecInfoDoesShrink = 1 << 8,
    codecInfoDoesMask = 1 << 9,
    codecInfoDepth1 = 1 << 0,
    codecInfoDepth8 = 1 << 3,
    codecInfoDepth16 = 1 << 4,
    codecInfoDepth32 = 1 << 5,
    codecInfoDepth24 = 1 << 6,
    codecInfoDepth33 = 1 << 7,
    codecInfoDepth40 = 1 << 10,
    codecInfoDoesLossless = 1 << 12,
    srcCopy = 0,
    kQTPropertyClass_ImageDescription = QT_FOURCC('i', 'd', 's', 'c'),
    kComponentPropertyFlagCanSetNow = 1 << 1,
    kComponentPropertyFlagCanGetNow = 1 << 3,
    kComponentPropertyFlagValueMustBeReleased = 1 << 5,
    kComponentPropertyFlagValueIsCFTypeRef = 1 << 6,
};

int qt_image_alloc(struct qt_image *img, int width, int height)
{
    memset(img, 0, sizeof(*img));
    if (width <= 0 || height <= 0 || width > INT32_MAX / 4 / height) return 0;
    img->width = width;
    img->height = height;
    img->row_bytes = width * 4;
    img->argb = calloc((size_t)height, (size_t)img->row_bytes);
    return img->argb != NULL;
}

void qt_image_free(struct qt_image *img)
{
    free(img->argb);
    memset(img, 0, sizeof(*img));
}

void qt_image_view(const struct qt_image *img, struct qt_pixels *out)
{
    memset(out, 0, sizeof(*out));
    out->base = img->argb;
    out->row_bytes = img->row_bytes;
    out->bounds[2] = (int16_t)img->height;
    out->bounds[3] = (int16_t)img->width;
    out->format = k32ARGBPixelFormat;
}

static void unpremultiply(uint8_t *p)
{
    if (p[0] == 255 || !p[0]) return;
    for (int k = 1; k < 4; ++k) {
        int v = (p[k] * 255 + p[0] / 2) / p[0];
        p[k] = (uint8_t)(v > 255 ? 255 : v);
    }
}

static int copy_exact(CGImageRef image, struct qt_image *out)
{
    size_t bpc = CGImageGetBitsPerComponent(image), bpp = CGImageGetBitsPerPixel(image);
    size_t bpr = CGImageGetBytesPerRow(image);
    CGBitmapInfo info = CGImageGetBitmapInfo(image);
    CGImageAlphaInfo alpha = (CGImageAlphaInfo)(info & kCGBitmapAlphaInfoMask);
    uint32_t order = info & kCGBitmapByteOrderMask;
    CGColorSpaceRef space = CGImageGetColorSpace(image);
    CGColorSpaceModel model = space ? CGColorSpaceGetModel(space) : kCGColorSpaceModelUnknown;
    if (bpc != 8 || (info & kCGBitmapFloatComponents)) return 0;
    int rgb = model == kCGColorSpaceModelRGB && (bpp == 24 || bpp == 32);
    int gray = model == kCGColorSpaceModelMonochrome && (bpp == 8 || bpp == 16);
    int indexed = model == kCGColorSpaceModelIndexed && bpp == 8;
    if (!rgb && !gray && !indexed) return 0;
    uint8_t table[256 * 3] = {0};
    size_t entries = 0;
    if (indexed) {
        CGColorSpaceRef base = CGColorSpaceGetBaseColorSpace(space);
        entries = CGColorSpaceGetColorTableCount(space);
        if (!base || CGColorSpaceGetModel(base) != kCGColorSpaceModelRGB || entries > 256) return 0;
        CGColorSpaceGetColorTable(space, table);
    }
    CFDataRef data = CGDataProviderCopyData(CGImageGetDataProvider(image));
    if (!data) return 0;
    const uint8_t *bytes = CFDataGetBytePtr(data);
    size_t length = (size_t)CFDataGetLength(data);
    if (length < bpr * (out->height - 1) + bpp / 8 * out->width) {
        CFRelease(data);
        return 0;
    }
    int first = alpha == kCGImageAlphaFirst || alpha == kCGImageAlphaPremultipliedFirst || alpha == kCGImageAlphaNoneSkipFirst;
    int has_alpha = alpha == kCGImageAlphaFirst || alpha == kCGImageAlphaLast || alpha == kCGImageAlphaPremultipliedFirst ||
                    alpha == kCGImageAlphaPremultipliedLast || alpha == kCGImageAlphaOnly;
    int premultiplied = alpha == kCGImageAlphaPremultipliedFirst || alpha == kCGImageAlphaPremultipliedLast;
    int swap = order == kCGBitmapByteOrder32Little || order == kCGBitmapByteOrder16Little;
    out->alpha = has_alpha;
    for (int y = 0; y < out->height; ++y) {
        const uint8_t *row = bytes + bpr * (size_t)y;
        uint8_t *d = out->argb + (size_t)out->row_bytes * (size_t)y;
        for (int x = 0; x < out->width; ++x, d += 4) {
            uint8_t a = 255, r = 0, g = 0, b = 0;
            if (rgb && bpp == 32) {
                uint8_t s[4];
                memcpy(s, row + 4 * x, 4);
                if (swap) {
                    uint8_t t0 = s[0], t1 = s[1];
                    s[0] = s[3];
                    s[1] = s[2];
                    s[2] = t1;
                    s[3] = t0;
                }
                if (first) {
                    a = s[0];
                    r = s[1];
                    g = s[2];
                    b = s[3];
                } else {
                    r = s[0];
                    g = s[1];
                    b = s[2];
                    a = s[3];
                }
                if (!has_alpha) a = 255;
            } else if (rgb) {
                r = row[3 * x];
                g = row[3 * x + 1];
                b = row[3 * x + 2];
            } else if (gray) {
                if (bpp == 16) {
                    uint8_t v0 = row[2 * x], v1 = row[2 * x + 1];
                    r = g = b = first ? v1 : v0;
                    a = has_alpha ? (first ? v0 : v1) : 255;
                } else {
                    r = g = b = row[x];
                }
            } else {
                size_t i = row[x] < entries ? row[x] : 0;
                r = table[3 * i];
                g = table[3 * i + 1];
                b = table[3 * i + 2];
            }
            d[0] = a;
            d[1] = r;
            d[2] = g;
            d[3] = b;
            if (premultiplied) unpremultiply(d);
        }
    }
    CFRelease(data);
    return 1;
}

static int render(CGImageRef image, struct qt_image *out)
{
    CGColorSpaceRef space = CGImageGetColorSpace(image);
    CGColorSpaceRef draw = space && CGColorSpaceGetModel(space) == kCGColorSpaceModelRGB ? CGColorSpaceRetain(space)
                                                                                         : CGColorSpaceCreateDeviceRGB();
    CGContextRef context = CGBitmapContextCreate(out->argb, (size_t)out->width, (size_t)out->height, 8,
                                                 (size_t)out->row_bytes, draw,
                                                 kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Big);
    CGColorSpaceRelease(draw);
    if (!context) return 0;
    CGContextSetBlendMode(context, kCGBlendModeCopy);
    CGContextDrawImage(context, CGRectMake(0, 0, out->width, out->height), image);
    CGContextRelease(context);
    CGImageAlphaInfo alpha = CGImageGetAlphaInfo(image);
    out->alpha = alpha != kCGImageAlphaNone && alpha != kCGImageAlphaNoneSkipFirst && alpha != kCGImageAlphaNoneSkipLast;
    for (int y = 0; y < out->height; ++y) {
        uint8_t *d = out->argb + (size_t)out->row_bytes * (size_t)y;
        for (int x = 0; x < out->width; ++x) unpremultiply(d + 4 * x);
    }
    return 1;
}

static int32_t image_from_cg(CGImageRef image, struct qt_image *out)
{
    if (!image) return codecBadDataErr;
    int width = (int)CGImageGetWidth(image), height = (int)CGImageGetHeight(image);
    if (!qt_image_alloc(out, width, height)) return memFullErr;
    if (!copy_exact(image, out) && !render(image, out)) {
        qt_image_free(out);
        return codecBadDataErr;
    }
    return noErr;
}

int32_t qt_cgimage_to_image(const void *cgimage, struct qt_image *out)
{
    return image_from_cg((CGImageRef)cgimage, out);
}

static CGImageSourceRef source_for(const void *bytes, size_t size)
{
    if (!bytes || !size) return NULL;
    CFDataRef data = CFDataCreateWithBytesNoCopy(NULL, bytes, (CFIndex)size, kCFAllocatorNull);
    CGImageSourceRef source = CGImageSourceCreateWithData(data, NULL);
    CFRelease(data);
    return source;
}

int32_t qt_imageio_decode(const void *bytes, size_t size, size_t index, struct qt_image *out)
{
    memset(out, 0, sizeof(*out));
    CGImageSourceRef source = source_for(bytes, size);
    if (!source) return codecBadDataErr;
    CGImageRef image = index < CGImageSourceGetCount(source) ? CGImageSourceCreateImageAtIndex(source, index, NULL) : NULL;
    CFRelease(source);
    int32_t err = image_from_cg(image, out);
    if (image) CGImageRelease(image);
    return err;
}

size_t qt_imageio_count(const void *bytes, size_t size)
{
    CGImageSourceRef source = source_for(bytes, size);
    if (!source) return 0;
    size_t count = CGImageSourceGetCount(source);
    CFRelease(source);
    return count;
}

void *qt_image_cgimage_in(const struct qt_image *img, int alpha, const void *target)
{
    CFDataRef data = CFDataCreate(NULL, img->argb, (CFIndex)img->row_bytes * img->height);
    CGDataProviderRef provider = CGDataProviderCreateWithCFData(data);
    CGColorSpaceRef space = target && CGColorSpaceGetModel((CGColorSpaceRef)target) == kCGColorSpaceModelRGB
                                ? CGColorSpaceRetain((CGColorSpaceRef)target)
                                : CGColorSpaceCreateDeviceRGB();
    CGImageRef image = CGImageCreate((size_t)img->width, (size_t)img->height, 8, 32, (size_t)img->row_bytes, space,
                                     (alpha ? kCGImageAlphaFirst : kCGImageAlphaNoneSkipFirst) | kCGBitmapByteOrder32Big,
                                     provider, NULL, false, kCGRenderingIntentDefault);
    CGColorSpaceRelease(space);
    CGDataProviderRelease(provider);
    CFRelease(data);
    return (void *)image;
}

void *qt_image_cgimage(const struct qt_image *img, int alpha) { return qt_image_cgimage_in(img, alpha, NULL); }

static CGImageRef opaque_cgimage(const struct qt_image *img)
{
    size_t row = (size_t)img->width * 3;
    CFMutableDataRef data = CFDataCreateMutable(NULL, 0);
    CFDataSetLength(data, (CFIndex)(row * (size_t)img->height));
    for (int y = 0; y < img->height; ++y) {
        const uint8_t *from = img->argb + (size_t)img->row_bytes * (size_t)y;
        uint8_t *to = CFDataGetMutableBytePtr(data) + row * (size_t)y;
        for (int x = 0; x < img->width; ++x) memcpy(to + 3 * x, from + 4 * x + 1, 3);
    }
    CGDataProviderRef provider = CGDataProviderCreateWithCFData(data);
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGImageRef image = CGImageCreate((size_t)img->width, (size_t)img->height, 8, 24, row, space, kCGImageAlphaNone, provider, NULL, false,
                                     kCGRenderingIntentDefault);
    CGColorSpaceRelease(space);
    CGDataProviderRelease(provider);
    CFRelease(data);
    return image;
}

uint8_t *qt_imageio_encode(const struct qt_image *img, const char *uti, double quality, int alpha, double dpi,
                           size_t *size)
{
    *size = 0;
    CGImageRef image = alpha ? qt_image_cgimage(img, 1) : opaque_cgimage(img);
    if (!image) return NULL;
    CFMutableDataRef data = CFDataCreateMutable(NULL, 0);
    CFStringRef type = CFStringCreateWithCString(NULL, uti, kCFStringEncodingASCII);
    CGImageDestinationRef dest = CGImageDestinationCreateWithData(data, type, 1, NULL);
    CFRelease(type);
    uint8_t *result = NULL;
    if (dest) {
        CFMutableDictionaryRef props = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks,
                                                                 &kCFTypeDictionaryValueCallBacks);
        if (quality >= 0) {
            CFNumberRef q = CFNumberCreate(NULL, kCFNumberDoubleType, &quality);
            CFDictionarySetValue(props, kCGImageDestinationLossyCompressionQuality, q);
            CFRelease(q);
        }
        if (dpi > 0) {
            CFNumberRef d = CFNumberCreate(NULL, kCFNumberDoubleType, &dpi);
            CFDictionarySetValue(props, kCGImagePropertyDPIWidth, d);
            CFDictionarySetValue(props, kCGImagePropertyDPIHeight, d);
            CFRelease(d);
        }
        CGImageDestinationAddImage(dest, image, props);
        CFRelease(props);
        if (CGImageDestinationFinalize(dest)) {
            *size = (size_t)CFDataGetLength(data);
            result = malloc(*size ? *size : 1);
            if (result) memcpy(result, CFDataGetBytePtr(data), *size);
        }
        CFRelease(dest);
    }
    CFRelease(data);
    CGImageRelease(image);
    return result;
}

static int imageio_can(const char *uti, int write)
{
    CFArrayRef types = write ? CGImageDestinationCopyTypeIdentifiers() : CGImageSourceCopyTypeIdentifiers();
    CFStringRef wanted = CFStringCreateWithCString(NULL, uti, kCFStringEncodingASCII);
    int found = types && CFArrayContainsValue(types, CFRangeMake(0, CFArrayGetCount(types)), wanted);
    CFRelease(wanted);
    if (types) CFRelease(types);
    return found;
}

static uint32_t rd32(uint32_t a) { return gr32(a); }
static int16_t rd16(uint32_t a) { return (int16_t)gr16(a); }

struct codec {
    uint32_t type;
    const char *name;
    const char *uti;
    int kind;
    int lossless;
    int encode, decode;
    uint32_t compressor, decompressor;
    int width, height, temporal;
};

enum { KIND_RAW, KIND_YUV, KIND_IMAGEIO, KIND_VT, KIND_EFFECT, KIND_CURVE, KIND_PIXELS };

struct qt_vt;
struct qt_vtenc;
CGColorSpaceRef qt_described_space(const uint8_t *colr, uint32_t size);
struct qt_vt *qt_vt_open(uint32_t type, int width, int height, const uint8_t *desc, uint32_t size);
void qt_vt_close(struct qt_vt *vt);
int32_t qt_vt_decode(struct qt_vt *vt, const uint8_t *data, uint32_t size, struct qt_image *out);
int qt_vt_can_decode(uint32_t type, int width, int height);
int qt_vt_can_encode(uint32_t type, int width, int height);
struct qt_vtenc *qt_vtenc_open(uint32_t type, int width, int height, uint32_t quality, int32_t key_rate, unsigned dv,
                               uint32_t data_rate, double fps);
void qt_vtenc_close(struct qt_vtenc *e);
void qt_vtenc_set_depth(struct qt_vtenc *e, int depth);
uint32_t qd_standard_table(int id);
int qt_vtenc_similarity(const struct qt_vtenc *e, int sync);
int32_t qt_vtenc_encode(struct qt_vtenc *e, const struct qt_image *img, int key, uint8_t **data, uint32_t *size,
                        uint8_t **extension, uint32_t *extension_size, uint32_t *extension_type, int *sync);

static struct codec codecs[] = {
    {QT_FOURCC('r', 'a', 'w', ' '), "None", NULL, KIND_RAW, 1, 1, 1, 0, 0, 0, 0, 0},
    {QT_FOURCC('j', 'p', 'e', 'g'), "Photo - JPEG", "public.jpeg", KIND_IMAGEIO, 0, 1, 1, 0, 0, 0, 0, 0},
    {QT_FOURCC('p', 'n', 'g', ' '), "PNG", "public.png", KIND_IMAGEIO, 1, 1, 1, 0, 0, 0, 0, 0},
    {QT_FOURCC('t', 'i', 'f', 'f'), "TIFF", "public.tiff", KIND_IMAGEIO, 1, 1, 1, 0, 0, 0, 0, 0},
    {QT_FOURCC('g', 'i', 'f', ' '), "GIF", "com.compuserve.gif", KIND_IMAGEIO, 1, 0, 1, 0, 0, 0, 0, 0},
    {QT_FOURCC('2', 'v', 'u', 'y'), "Component Y'CbCr 8-bit 4:2:2", NULL, KIND_YUV, 0, 1, 1, 0, 0, 0, 0, 0},
    {QT_FOURCC('y', 'u', 'v', '2'), "Component Video", NULL, KIND_YUV, 0, 1, 1, 0, 0, 0, 0, 0},
    {QT_FOURCC('a', 'v', 'c', '1'), "H.264", NULL, KIND_VT, 0, 1, 1, 0, 0, 0, 0, 1},
    {QT_FOURCC('m', 'p', '4', 'v'), "MPEG-4 Video", NULL, KIND_VT, 0, 1, 1, 0, 0, 0, 0, 1},
    {QT_FOURCC('h', '2', '6', '3'), "H.263", NULL, KIND_VT, 0, 0, 1, 0, 0, 0, 0, 1},
    {QT_FOURCC('h', 'v', 'c', '1'), "HEVC", NULL, KIND_VT, 0, 1, 1, 0, 0, 0, 0, 1},
    {QT_FOURCC('h', 'e', 'v', '1'), "HEVC", NULL, KIND_VT, 0, 0, 1, 0, 0, 0, 0, 1},
    {QT_FOURCC('r', 'l', 'e', ' '), "Animation", NULL, KIND_VT, 1, 1, 1, 0, 0, 0, 0, 1},
    {QT_FOURCC('c', 'v', 'i', 'd'), "Cinepak", NULL, KIND_VT, 0, 0, 1, 0, 0, 0, 0, 1},
    {QT_FOURCC('r', 'p', 'z', 'a'), "Video", NULL, KIND_VT, 0, 0, 1, 0, 0, 0, 0, 1},
    {QT_FOURCC('s', 'm', 'c', ' '), "Graphics", NULL, KIND_VT, 0, 0, 1, 0, 0, 0, 0, 1},
    {QT_FOURCC('S', 'V', 'Q', '1'), "Sorenson Video", NULL, KIND_VT, 0, 0, 1, 0, 0, 0, 0, 1},
    {QT_FOURCC('S', 'V', 'Q', '3'), "Sorenson Video 3", NULL, KIND_VT, 0, 0, 1, 0, 0, 0, 0, 1},
    {QT_FOURCC('d', 'v', 'c', ' '), "DV - NTSC", NULL, KIND_VT, 0, 1, 1, 0, 0, 720, 480, 0},
    {QT_FOURCC('d', 'v', 'c', 'p'), "DV - PAL", NULL, KIND_VT, 0, 1, 1, 0, 0, 720, 576, 0},
    {QT_FOURCC('d', 'v', '5', 'n'), "DVCPRO50 - NTSC", NULL, KIND_VT, 0, 1, 1, 0, 0, 720, 480, 0},
    {QT_FOURCC('d', 'v', '5', 'p'), "DVCPRO50 - PAL", NULL, KIND_VT, 0, 1, 1, 0, 0, 720, 576, 0},
    {QT_FOURCC('d', 'v', 'p', 'p'), "DVCPRO - PAL", NULL, KIND_VT, 0, 1, 1, 0, 0, 720, 576, 0},
    {QT_FOURCC('d', 'v', 'h', '5'), "DVCPRO HD 1080i50", NULL, KIND_VT, 0, 1, 1, 0, 0, 1440, 1080, 0},
    {QT_FOURCC('d', 'v', 'h', '6'), "DVCPRO HD 1080i60", NULL, KIND_VT, 0, 1, 1, 0, 0, 1280, 1080, 0},
    {QT_FOURCC('d', 'v', 'h', 'p'), "DVCPRO HD 720p60", NULL, KIND_VT, 0, 1, 1, 0, 0, 960, 720, 0},
    {QT_FOURCC('d', 'v', 'h', 'q'), "DVCPRO HD 720p50", NULL, KIND_VT, 0, 1, 1, 0, 0, 960, 720, 0},
    {QT_FOURCC('d', 'v', 'h', '3'), "DVCPRO HD 1080p30", NULL, KIND_VT, 0, 1, 1, 0, 0, 1280, 1080, 0},
    {QT_FOURCC('d', 'v', 'h', '2'), "DVCPRO HD 1080p25", NULL, KIND_VT, 0, 1, 1, 0, 0, 1440, 1080, 0},
    {QT_FOURCC('a', 'p', 'c', 'n'), "Apple ProRes 422", NULL, KIND_VT, 0, 0, 1, 0, 0, 0, 0, 0},
    {QT_FOURCC('a', 'p', 'c', 'h'), "Apple ProRes 422 (HQ)", NULL, KIND_VT, 0, 0, 1, 0, 0, 0, 0, 0},
    {QT_FOURCC('a', 'p', 'c', 's'), "Apple ProRes 422 (LT)", NULL, KIND_VT, 0, 0, 1, 0, 0, 0, 0, 0},
    {QT_FOURCC('a', 'p', 'c', 'o'), "Apple ProRes 422 (Proxy)", NULL, KIND_VT, 0, 0, 1, 0, 0, 0, 0, 0},
    {QT_FOURCC('a', 'p', '4', 'h'), "Apple ProRes 4444", NULL, KIND_VT, 0, 0, 1, 0, 0, 0, 0, 0},
    {QT_FOURCC('d', 's', 'l', 'v'), "Cross Fade", NULL, KIND_EFFECT, 0, 0, 1, 0, 0, 0, 0, 1},
    {QT_FOURCC('s', 'm', 'p', 't'), "Wipe", NULL, KIND_EFFECT, 0, 0, 1, 0, 0, 0, 0, 1},
    {QT_FOURCC('s', 'm', 'p', '2'), "Iris", NULL, KIND_EFFECT, 0, 0, 1, 0, 0, 0, 0, 1},
    {QT_FOURCC('s', 'm', 'p', '3'), "Radial", NULL, KIND_EFFECT, 0, 0, 1, 0, 0, 0, 0, 1},
    {QT_FOURCC('s', 'm', 'p', '4'), "Matrix Wipe", NULL, KIND_EFFECT, 0, 0, 1, 0, 0, 0, 0, 1},
    {QT_FOURCC('p', 'a', 't', 'h'), "Curve", NULL, KIND_CURVE, 0, 0, 1, 0, 0, 0, 0, 0},
    {QT_FOURCC('f', 'i', 'r', 'e'), "Fire", NULL, KIND_EFFECT, 0, 0, 1, 0, 0, 0, 0, 1},
};

enum { CODEC_COUNT = sizeof(codecs) / sizeof(codecs[0]) };

static pthread_once_t codecs_once = PTHREAD_ONCE_INIT;

static void probe_codecs(void)
{
    for (int k = 0; k < CODEC_COUNT; ++k) {
        if (codecs[k].kind == KIND_VT) {
            int hevc = codecs[k].type == QT_FOURCC('h', 'v', 'c', '1');
            if (codecs[k].encode || codecs[k].width)
                codecs[k].encode =
                    qt_vt_can_encode(codecs[k].type, hevc ? 640 : codecs[k].width, hevc ? 480 : codecs[k].height);
            if (qt_sorenson_knows(codecs[k].type)) codecs[k].decode = qt_sorenson_available();
            if (codecs[k].width) codecs[k].decode = qt_vt_can_decode(codecs[k].type, codecs[k].width, codecs[k].height);
            continue;
        }
        if (codecs[k].kind != KIND_IMAGEIO) continue;
        if (codecs[k].encode) codecs[k].encode = imageio_can(codecs[k].uti, 1);
        if (codecs[k].decode) codecs[k].decode = imageio_can(codecs[k].uti, 0);
    }
}

static int desc_ok(uint32_t desc) { return desc && gr32(desc) && s32_handle_size(desc) >= IMAGE_DESC_SIZE; }

static void coded_size(const struct codec *c, int *width, int *height)
{
    if (c->kind == KIND_VT && c->width && c->height) {
        *width = c->width;
        *height = c->height;
    }
}

struct codec_state {
    unsigned dv;
};

unsigned qt_codec_dv_flags(uint32_t component)
{
    struct qt_instance *i = component ? qt_instance_of(component) : NULL;
    struct codec_state *s = i ? i->state : NULL;
    uint32_t desc[5] = {0};
    if (i) qt_instance_description(i, desc);
    return s && (desc[0] == compressorComponentType || desc[0] == decompressorComponentType) ? s->dv : 0;
}

static struct codec *qt_codec_lookup(uint32_t type, uint32_t component)
{
    pthread_once(&codecs_once, probe_codecs);
    for (int k = 0; k < CODEC_COUNT; ++k) {
        struct codec *c = &codecs[k];
        if (!c->encode && !c->decode) continue;
        if (component && component != c->compressor && component != c->decompressor) continue;
        if (!type || c->type == type) return c;
    }
    return NULL;
}

static struct codec *pixel_codec(uint32_t type)
{
    static struct codec formats[] = {
        {k32BGRAPixelFormat, "BGRA", NULL, KIND_PIXELS, 1, 0, 1, 0, 0, 0, 0, 0},
        {k32ABGRPixelFormat, "ABGR", NULL, KIND_PIXELS, 1, 0, 1, 0, 0, 0, 0, 0},
        {k32RGBAPixelFormat, "RGBA", NULL, KIND_PIXELS, 1, 0, 1, 0, 0, 0, 0, 0},
        {k24BGRPixelFormat, "24BG", NULL, KIND_PIXELS, 1, 0, 1, 0, 0, 0, 0, 0},
    };
    for (size_t k = 0; k < sizeof(formats) / sizeof(formats[0]); ++k)
        if (formats[k].type == type) return &formats[k];
    return NULL;
}

static int32_t codec_component(struct qt_instance *self, int16_t selector, const uint32_t *args, unsigned words)
{
    struct codec_state *s = self->state;
    uint32_t desc[5];
    switch (selector) {
    case kComponentOpenSelect:
        self->state = calloc(1, sizeof(struct codec_state));
        return noErr;
    case kComponentCloseSelect:
        free(s);
        self->state = NULL;
        return noErr;
    case kComponentTargetSelect:
        return noErr;
    case kQTGetComponentPropertyInfoSelect:
    case kQTGetComponentPropertySelect:
    case kQTSetComponentPropertySelect: {
        qt_instance_description(self, desc);
        unsigned bit = words >= 2 && args[0] == kQTPropertyClass_DVCompressor
                           ? (args[1] == kDVCompressorPropertyID_AspectRatio16x9 ? QT_DV_WIDE
                              : args[1] == kDVCompressorPropertyID_ProgressiveScan ? QT_DV_PROGRESSIVE
                                                                                   : 0)
                           : 0;
        if (!bit || !s || desc[0] != compressorComponentType || !qt_is_dv_type(desc[1])) return kQTPropertyNotSupportedErr;
        if (selector == kQTGetComponentPropertyInfoSelect) {
            if (words > 2 && args[2]) gw32(args[2], QT_FOURCC('b', 'o', 'o', 'l'));
            if (words > 3 && args[3]) gw32(args[3], 1);
            if (words > 4 && args[4]) gw32(args[4], 3);
            return noErr;
        }
        if (words < 4 || !args[3] || args[2] < 1) return paramErr;
        if (selector == kQTGetComponentPropertySelect) {
            gw8(args[3], (uint8_t)((s->dv & bit) != 0));
            if (words > 4 && args[4]) gw32(args[4], 1);
        } else {
            s->dv = gr8(args[3]) ? s->dv | bit : s->dv & ~bit;
        }
        return noErr;
    }
    case kComponentVersionSelect:
        return 0x00010001;
    case kComponentCanDoSelect:
        qt_instance_description(self, desc);
        if (words && desc[1] == QT_FOURCC('p', 'a', 't', 'h') && (int16_t)args[0] >= 0x0100 && (int16_t)args[0] <= 0x010d) return 1;
        return words && ((int16_t)args[0] >= kComponentVersionSelect && (int16_t)args[0] <= kComponentOpenSelect);
    }
    qt_instance_description(self, desc);
    return desc[1] == QT_FOURCC('p', 'a', 't', 'h') ? qt_curve_call(selector, args, words) : badComponentSelector;
}

static void *prewarm_main(void *unused)
{
    (void)unused;
    pthread_once(&codecs_once, probe_codecs);
    return NULL;
}

void qt_codecs_prewarm(void)
{
    pthread_t thread;
    if (pthread_create(&thread, NULL, prewarm_main, NULL) == 0) pthread_detach(thread);
}

void qt_codecs_init(void)
{
    pthread_once(&codecs_once, probe_codecs);
    const uint32_t appl = QT_FOURCC('a', 'p', 'p', 'l');
    for (int k = 0; k < CODEC_COUNT; ++k) {
        struct codec *c = &codecs[k];
        if (c->encode)
            c->compressor = qt_register_builtin(compressorComponentType, c->type, appl, 0, c->name, c->name, codec_component);
        if (c->decode)
            c->decompressor =
                qt_register_builtin(decompressorComponentType, c->type, appl, 0, c->name, c->name, codec_component);
    }
}

static int standard_depth(int depth)
{
    switch (depth) {
    case 1:
    case 8:
    case 16:
    case 24:
    case 32:
    case 33:
    case 40:
        return depth;
    case 2:
    case 4:
        return 8;
    case 34:
    case 36:
        return 40;
    }
    return 32;
}

static int32_t raw_row_bytes(int width, int depth)
{
    int bits = depth > 32 ? depth - 32 : depth;
    return (int32_t)(((width * bits + 15) / 16) * 2);
}

static uint32_t raw_format(int depth)
{
    switch (depth) {
    case 1:
    case 33:
        return 1;
    case 8:
        return k8IndexedPixelFormat;
    case 40:
        return k8IndexedGrayPixelFormat;
    case 16:
        return k16BE555PixelFormat;
    case 24:
        return k24RGBPixelFormat;
    }
    return k32ARGBPixelFormat;
}

static uint32_t desc_ctab(uint32_t desc, int depth)
{
    uint8_t *d = qt_handle_data(desc);
    uint32_t size = s32_handle_size(desc);
    if (d && rd16(gr32(desc) + 84) == 0 && size >= IMAGE_DESC_SIZE + 8) {
        uint32_t entries = (uint32_t)(int16_t)rd16(gr32(desc) + IMAGE_DESC_SIZE + 6) + 1;
        if (size >= IMAGE_DESC_SIZE + 8 + 8 * entries) return qt_handle_from(d + IMAGE_DESC_SIZE, 8 + 8 * entries);
    }
    return 0;
}

static int ext_bytes(uint32_t desc, uint32_t type, uint8_t *out, uint32_t size);

static int32_t stored_row_bytes(uint32_t desc, int32_t least)
{
    uint8_t b[4];
    int32_t told = ext_bytes(desc, QT_FOURCC('r', 'o', 'w', 'b'), b, 4) ? (int32_t)qt_be32(b) : 0;
    return told > least ? told : least;
}

static int short_of_rows(uint32_t size, int32_t row_bytes, int32_t least, int height)
{
    return size && (uint64_t)row_bytes * (uint64_t)(height - 1) + (uint64_t)least > size;
}

static int32_t decode_pixels(uint32_t desc, uint32_t format, const uint8_t *data, uint32_t size, int width, int height, struct qt_image *out)
{
    int32_t least = width * qd_format_bits(format) / 8, rb = stored_row_bytes(desc, least);
    if (short_of_rows(size, rb, least, height)) return codecBadDataErr;
    if (!qt_image_alloc(out, width, height)) return memFullErr;
    struct qt_pixels src = {.base = (uint8_t *)data, .row_bytes = rb, .bounds = {0, 0, (int16_t)height, (int16_t)width}, .format = format}, dst;
    qt_image_view(out, &dst);
    qt_copy_pixels(&src, src.bounds, &dst, src.bounds, srcCopy, 0);
    out->alpha = format != k24BGRPixelFormat;
    return noErr;
}

static int32_t decode_raw(uint32_t desc, const uint8_t *data, uint32_t size, int width, int height, int depth,
                          struct qt_image *out)
{
    int32_t least = raw_row_bytes(width, depth), rb = stored_row_bytes(desc, least);
    if (short_of_rows(size, rb, least, height)) return codecBadDataErr;
    if (!qt_image_alloc(out, width, height)) return memFullErr;
    struct qt_pixels src = {0}, dst;
    uint8_t *temp = NULL;
    uint32_t owned = 0;
    src.base = (uint8_t *)data;
    src.row_bytes = rb;
    src.bounds[2] = (int16_t)height;
    src.bounds[3] = (int16_t)width;
    int bits = depth > 32 ? depth - 32 : depth;
    if (bits == 2 || bits == 4) {
        temp = calloc((size_t)height, (size_t)width);
        for (int y = 0; y < height; ++y) {
            for (int x = 0; x < width; ++x) {
                int per = 8 / bits, byte = data[(size_t)y * (size_t)rb + (size_t)(x / per)];
                int v = (byte >> (8 - bits * (x % per + 1))) & ((1 << bits) - 1);
                temp[(size_t)y * (size_t)width + (size_t)x] = (uint8_t)(depth > 32 ? v * 255 / ((1 << bits) - 1) : v);
            }
        }
        src.base = temp;
        src.row_bytes = width;
        depth = depth > 32 ? 40 : 8;
    }
    src.format = raw_format(depth);
    if (src.format == k8IndexedPixelFormat) {
        owned = desc_ctab(desc, depth);
        src.ctab = owned ? owned : qt_standard_ctab(0);
    } else if (src.format == k8IndexedGrayPixelFormat) {
        src.ctab = qt_standard_ctab(1);
    }
    qt_image_view(out, &dst);
    int16_t r[4] = {0, 0, (int16_t)height, (int16_t)width};
    qt_copy_pixels(&src, r, &dst, r, srcCopy, 0);
    out->alpha = depth == 32;
    free(temp);
    if (owned) s32_handle_dispose(owned);
    return noErr;
}

static int32_t decode_yuv(uint32_t desc, uint32_t type, const uint8_t *data, uint32_t size, int width, int height, struct qt_image *out)
{
    int32_t least = (int32_t)(((width + 1) / 2) * 4), rb = stored_row_bytes(desc, least);
    if (short_of_rows(size, rb, least, height)) return codecBadDataErr;
    if (!qt_image_alloc(out, width, height)) return memFullErr;
    uint8_t *copy = NULL;
    struct qt_pixels src = {0}, dst;
    src.base = (uint8_t *)data;
    src.row_bytes = rb;
    src.bounds[2] = (int16_t)height;
    src.bounds[3] = (int16_t)width;
    src.format = k2vuyPixelFormat;
    if (type == QT_FOURCC('y', 'u', 'v', '2')) {
        size_t bytes = (size_t)rb * (size_t)(height - 1) + (size_t)least;
        copy = malloc(bytes);
        memcpy(copy, data, bytes);
        for (size_t k = 0; k < bytes; k += 2) copy[k + 1] ^= 0x80;
        src.base = copy;
        src.format = kYUVSPixelFormat;
    }
    qt_image_view(out, &dst);
    int16_t r[4] = {0, 0, (int16_t)height, (int16_t)width};
    qt_copy_pixels(&src, r, &dst, r, srcCopy, 0);
    free(copy);
    return noErr;
}

static uint32_t jpeg_length(const uint8_t *p, uint32_t max)
{
    if (max < 4 || p[0] != 0xFF || p[1] != 0xD8) return 0;
    uint32_t at = 2;
    while (at + 2 <= max) {
        if (p[at] != 0xFF) return 0;
        uint8_t marker = p[at + 1];
        if (marker == 0xD9) return at + 2;
        if (marker == 0xFF) {
            ++at;
            continue;
        }
        if (marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7)) {
            at += 2;
            continue;
        }
        if (at + 4 > max) return 0;
        at += 2 + qt_be16(p + at + 2);
        if (marker != 0xDA) continue;
        while (at + 1 < max && !(p[at] == 0xFF && p[at + 1] && (p[at + 1] < 0xD0 || p[at + 1] > 0xD7))) ++at;
    }
    return 0;
}

static uint32_t implied_size(uint32_t d, const uint8_t *data)
{
    uint32_t type = rd32(d + 4);
    int width = rd16(d + 32), height = rd16(d + 34), depth = rd16(d + 82);
    if (!data || width <= 0 || height <= 0) return 0;
    if (qt_is_dv_type(type)) {
        int pal = data[0] == 0x1F && (data[1] & 0xF8) == 0 && data[2] == 0
                      ? (data[3] & 0x80) != 0
                      : type != QT_FOURCC('d', 'v', 'c', ' ') && type != QT_FOURCC('d', 'v', '5', 'n');
        uint32_t bytes = pal ? 144000 : 120000;
        return type == QT_FOURCC('d', 'v', '5', 'n') || type == QT_FOURCC('d', 'v', '5', 'p') ? 2 * bytes : bytes;
    }
    if (type == QT_FOURCC('r', 'a', 'w', ' ')) return (uint32_t)raw_row_bytes(width, depth ? depth : 32) * (uint32_t)height;
    if (type == QT_FOURCC('j', 'p', 'e', 'g')) return jpeg_length(data, (uint32_t)(width * height * 4 + 65536));
    return 0;
}

static int32_t decode_bitmap(const uint8_t *data, uint32_t size, int width, int height, int depth, struct qt_image *out)
{
    size_t bytes = (size_t)depth / 8, row = ((size_t)width * bytes + 3) & ~(size_t)3;
    if (depth != 24 && depth != 32) return codecUnimpErr;
    if (size && size < row * (size_t)height) return codecBadDataErr;
    if (!qt_image_alloc(out, width, height)) return memFullErr;
    for (int y = 0; y < height; ++y) {
        const uint8_t *from = data + row * (size_t)(height - 1 - y);
        uint8_t *to = out->argb + (size_t)out->row_bytes * (size_t)y;
        for (int x = 0; x < width; ++x, from += bytes, to += 4) {
            to[0] = 0xff;
            to[1] = from[2];
            to[2] = from[1];
            to[3] = from[0];
        }
    }
    return noErr;
}

int32_t qt_decode_frame(uint32_t desc, const uint8_t *data, uint32_t size, struct qt_image *out)
{
    memset(out, 0, sizeof(*out));
    uint32_t d = desc && gr32(desc) && s32_handle_size(desc) >= IMAGE_DESC_SIZE ? gr32(desc) : 0;
    if (!d || !data) return paramErr;
    uint32_t type = rd32(d + 4);
    int width = rd16(d + 32), height = rd16(d + 34), depth = rd16(d + 82);
    if (!size) size = rd32(d + 44);
    if (type == QT_FOURCC('W', 'R', 'L', 'E') && width > 0 && height > 0) return decode_bitmap(data, size, width, height, depth, out);
    if (!size) size = implied_size(d, data);
    if (type == QT_FOURCC('q', 'd', 'r', 'w')) return qt_picture_render(data, size, out);
    if (pixel_codec(type) && width > 0 && height > 0) return decode_pixels(desc, type, data, size, width, height, out);
    struct codec *c = qt_codec_lookup(type, 0);
    if (!c || !c->decode) return codecUnimpErr;
    if (width <= 0 || height <= 0) return codecBadDataErr;
    switch (c->kind) {
    case KIND_EFFECT: return codecUnimpErr;
    case KIND_CURVE: return qt_curve_draw(data, size, width, height, out);
    case KIND_RAW:
        return decode_raw(desc, data, size, width, height, depth ? depth : 32, out);
    case KIND_YUV:
        return decode_yuv(desc, type, data, size, width, height, out);
    case KIND_VT: {
        struct qt_vt *vt = qt_vt_open(type, width, height, qt_handle_data(desc), s32_handle_size(desc));
        if (!vt) return codecUnimpErr;
        int32_t err = qt_vt_decode(vt, data, size, out);
        qt_vt_close(vt);
        return err;
    }
    }
    return qt_imageio_decode(data, size, 0, out);
}

struct qt_decoder {
    uint32_t desc;
    struct qt_vt *vt;
};

int qt_codec_temporal(uint32_t type)
{
    struct codec *c = qt_codec_lookup(type, 0);
    return c && c->temporal;
}

struct qt_decoder *qt_decoder_open(uint32_t desc)
{
    if (!desc_ok(desc)) return NULL;
    struct qt_decoder *d = calloc(1, sizeof(*d));
    d->desc = qt_handle_from(qt_handle_data(desc), s32_handle_size(desc));
    uint32_t p = gr32(d->desc), type = rd32(p + 4);
    struct codec *c = qt_codec_lookup(type, 0);
    if (c && c->kind == KIND_VT && c->decode)
        d->vt = qt_vt_open(type, rd16(p + 32), rd16(p + 34), qt_handle_data(d->desc), s32_handle_size(d->desc));
    return d;
}

int32_t qt_decoder_decode(struct qt_decoder *d, const uint8_t *data, uint32_t size, struct qt_image *out)
{
    if (!d) return paramErr;
    if (d->vt) return qt_vt_decode(d->vt, data, size, out);
    if (!out) return noErr;
    return qt_decode_frame(d->desc, data, size, out);
}

void qt_decoder_close(struct qt_decoder *d)
{
    if (!d) return;
    qt_vt_close(d->vt);
    s32_handle_dispose(d->desc);
    free(d);
}

static void write_desc(uint32_t desc, const struct codec *c, int width, int height, int depth, uint32_t quality,
                       uint32_t size)
{
    if (s32_handle_size(desc) < IMAGE_DESC_SIZE) s32_handle_resize(desc, IMAGE_DESC_SIZE);
    uint32_t d = gr32(desc);
    memset(g2h(d), 0, IMAGE_DESC_SIZE);
    gw32(d, IMAGE_DESC_SIZE);
    gw32(d + 4, c->type);
    gw16(d + 16, c->kind == KIND_RAW ? 0 : 1);
    gw16(d + 18, 1);
    gw32(d + 20, QT_FOURCC('a', 'p', 'p', 'l'));
    gw32(d + 24, 0);
    gw32(d + 28, quality > codecLosslessQuality ? codecLosslessQuality : quality);
    gw16(d + 32, (uint16_t)width);
    gw16(d + 34, (uint16_t)height);
    gw32(d + 36, 72 << 16);
    gw32(d + 40, 72 << 16);
    gw32(d + 44, size);
    gw16(d + 48, 1);
    size_t n = strlen(c->name);
    gw8(d + 50, (uint8_t)n);
    memcpy(g2h(d + 51), c->name, n);
    gw16(d + 82, (uint16_t)depth);
    gw16(d + 84, 0xffff);
    if (s32_handle_size(desc) > IMAGE_DESC_SIZE) s32_handle_resize(desc, IMAGE_DESC_SIZE);
}

static int source_depth(const struct qt_pixels *p)
{
    switch (p->format) {
    case k32ARGBPixelFormat:
    case k32BGRAPixelFormat:
    case k32RGBAPixelFormat:
        return 32;
    case k24RGBPixelFormat:
        return 24;
    case k16BE555PixelFormat:
        return 16;
    case k8IndexedPixelFormat:
        return 8;
    case k8IndexedGrayPixelFormat:
        return 40;
    case 1:
        return 1;
    }
    return 32;
}

struct extension {
    uint8_t *bytes;
    uint32_t size, type;
};

static int32_t encode(const struct codec *c, const struct qt_pixels *src, const int16_t sr[4], int depth, uint32_t quality,
                      uint8_t **out, uint32_t *size, int *out_depth, struct qt_vtenc *session, int key,
                      struct extension *ext, int *sync, unsigned dv)
{
    if (ext) memset(ext, 0, sizeof(*ext));
    if (sync) *sync = 1;
    int width = sr[3] - sr[1], height = sr[2] - sr[0];
    if (width <= 0 || height <= 0) return paramErr;
    int16_t r[4] = {0, 0, (int16_t)height, (int16_t)width};
    if (c->kind == KIND_RAW || c->kind == KIND_YUV) {
        int d = c->kind == KIND_YUV ? 24 : standard_depth(depth ? depth : source_depth(src));
        struct qt_pixels dst = {0};
        dst.row_bytes = c->kind == KIND_YUV ? ((width + 1) / 2) * 4 : raw_row_bytes(width, d);
        dst.bounds[2] = (int16_t)height;
        dst.bounds[3] = (int16_t)width;
        dst.format = c->kind == KIND_YUV
                         ? (c->type == QT_FOURCC('y', 'u', 'v', '2') ? kYUVSPixelFormat : k2vuyPixelFormat)
                         : raw_format(d);
        dst.ctab = dst.format == k8IndexedPixelFormat ? (src->ctab ? src->ctab : qt_standard_ctab(0))
                   : dst.format == k8IndexedGrayPixelFormat ? qt_standard_ctab(1)
                                                            : 0;
        *size = (uint32_t)dst.row_bytes * (uint32_t)height;
        dst.base = *out = calloc(1, *size);
        if (!*out) return memFullErr;
        qt_copy_pixels(src, sr, &dst, r, srcCopy, 0);
        if (dst.format == kYUVSPixelFormat)
            for (uint32_t k = 0; k < *size; k += 2) (*out)[k + 1] ^= 0x80;
        *out_depth = d;
        return noErr;
    }
    if ((c->kind != KIND_IMAGEIO && c->kind != KIND_VT) || !c->encode) return codecUnimpErr;
    coded_size(c, &width, &height);
    r[2] = (int16_t)height;
    r[3] = (int16_t)width;
    struct qt_image img;
    struct qt_pixels view;
    if (!qt_image_alloc(&img, width, height)) return memFullErr;
    qt_image_view(&img, &view);
    qt_copy_pixels(src, sr, &view, r, srcCopy, 0);
    if (c->kind == KIND_VT) {
        struct qt_vtenc *e = session ? session : qt_vtenc_open(c->type, width, height, quality, 0, dv, 0, 0);
        if (!e) {
            qt_image_free(&img);
            return codecErr;
        }
        *out_depth = 24;
        if (c->lossless) {
            int d = depth ? depth : source_depth(src);
            *out_depth = d == 32 || (d >= 15 && d <= 16) ? (d == 32 ? 32 : 16) : 24;
            qt_vtenc_set_depth(e, *out_depth);
        }
        int32_t err = qt_vtenc_encode(e, &img, key || !session, out, size, ext ? &ext->bytes : NULL, ext ? &ext->size : NULL,
                                      ext ? &ext->type : NULL, sync);
        if (!session) qt_vtenc_close(e);
        qt_image_free(&img);
        return err;
    }
    int alpha = depth == 32 && c->lossless;
    double q = c->lossless ? -1 : (quality >= codecLosslessQuality ? 1.0 : quality / (double)codecMaxQuality);
    size_t n = 0;
    *out = qt_imageio_encode(&img, c->uti, q, alpha, 72, &n);
    qt_image_free(&img);
    if (!*out) return codecErr;
    *size = (uint32_t)n;
    *out_depth = alpha ? 32 : 24;
    return noErr;
}

static uint32_t extensions_start(uint32_t desc, uint32_t end)
{
    uint32_t d = gr32(desc);
    if (rd16(d + 84) || end < IMAGE_DESC_SIZE + 8) return IMAGE_DESC_SIZE;
    return IMAGE_DESC_SIZE + 8 + 8 * (uint32_t)(rd16(d + IMAGE_DESC_SIZE + 6) + 1);
}

static uint32_t extensions_end(uint32_t desc)
{
    uint32_t d = gr32(desc), id = gr32(d);
    if (id > s32_handle_size(desc)) id = s32_handle_size(desc);
    uint32_t offset = extensions_start(desc, id);
    while (offset + 8 <= id) {
        uint32_t s = qt_be32(g2h(d + offset));
        if (s < 8 || offset + s > id) break;
        offset += s;
    }
    return offset + 4 == id && !gr32(d + offset) ? offset : id;
}

static int append_extension(uint32_t desc, uint32_t type, const void *bytes, uint32_t size)
{
    uint32_t end = extensions_end(desc), header = type ? 8 : 0;
    if (s32_handle_resize(desc, end + header + size + 4)) return memFullErr;
    uint8_t *p = g2h(gr32(desc) + end);
    if (header) {
        qt_put32(p, 8 + size);
        qt_put32(p + 4, type);
    }
    if (size) memcpy(p + header, bytes, size);
    memset(p + header + size, 0, 4);
    gw32(gr32(desc), end + header + size + 4);
    return noErr;
}

static void add_extension(uint32_t desc, const struct extension *ext)
{
    if (ext->bytes) append_extension(desc, ext->type, ext->bytes, ext->size);
}

int32_t qt_encode_image(uint32_t type, const struct qt_image *img, int depth, uint32_t quality, int32_t key_rate,
                        void **session, int key, uint8_t **data, uint32_t *size, uint32_t desc, int *sync, unsigned dv)
{
    struct codec *k = qt_codec_lookup(type, 0);
    if (!k || !k->encode) return noCodecErr;
    int width = img->width, height = img->height;
    coded_size(k, &width, &height);
    if (k->kind == KIND_VT && session && !*session) *session = qt_vtenc_open(type, width, height, quality, key_rate, dv, 0, 0);
    struct qt_pixels view;
    qt_image_view(img, &view);
    int16_t r[4] = {0, 0, (int16_t)img->height, (int16_t)img->width};
    int out_depth = 24;
    struct extension ext;
    int32_t err = encode(k, &view, r, depth, quality, data, size, &out_depth, session ? *session : NULL, key, &ext, sync, dv);
    if (!err && desc) {
        write_desc(desc, k, width, height, out_depth, quality, *size);
        add_extension(desc, &ext);
    }
    free(ext.bytes);
    return err;
}

void qt_encode_end(void *session) { qt_vtenc_close(session); }

int qt_codec_can_encode(uint32_t type)
{
    struct codec *k = qt_codec_lookup(type, 0);
    return k && k->encode;
}

void *qt_encode_session(uint32_t type, int width, int height, uint32_t quality, int32_t key_rate, uint32_t data_rate,
                        double fps, unsigned dv)
{
    struct codec *k = qt_codec_lookup(type, 0);
    if (!k || !k->encode || k->kind != KIND_VT) return NULL;
    coded_size(k, &width, &height);
    return qt_vtenc_open(type, width, height, quality, key_rate, dv, data_rate, fps);
}

static uint32_t max_size(const struct codec *c, int width, int height, int depth)
{
    if (qt_is_dv_type(c->type)) {
        uint32_t bytes = c->height == 576 ? 144000 : 120000;
        return c->type == QT_FOURCC('d', 'v', '5', 'n') || c->type == QT_FOURCC('d', 'v', '5', 'p') ? 2 * bytes : bytes;
    }
    coded_size(c, &width, &height);
    if (c->kind == KIND_RAW) return (uint32_t)raw_row_bytes(width, standard_depth(depth ? depth : 32)) * (uint32_t)height;
    if (c->kind == KIND_YUV) return (uint32_t)(((width + 1) / 2) * 4 * height);
    return (uint32_t)(width * height * 4 + 65536);
}

static int specific_codec(uint32_t component) { return component && component < (uint32_t)-3; }

static int32_t find(uint32_t type, uint32_t component, struct codec **out)
{
    if (!specific_codec(component)) component = 0;
    struct qt_instance *i = component ? qt_instance_of(component) : NULL;
    if (i) {
        uint32_t desc[5];
        qt_instance_description(i, desc);
        if (!type) type = desc[1];
        component = 0;
    }
    *out = qt_codec_lookup(type, component);
    return *out ? noErr : noCodecErr;
}

BRIDGE(b_FindCodec)
{
    struct codec *k;
    int32_t err = find(A(c, 0), A(c, 1), &k);
    uint32_t compressor = err ? 0 : k->compressor, decompressor = err ? 0 : k->decompressor;
    if (err && A(c, 0)) {
        compressor = qt_find_component(0, QT_FOURCC('i', 'm', 'c', 'o'), A(c, 0), 0);
        decompressor = qt_find_component(0, QT_FOURCC('i', 'm', 'd', 'c'), A(c, 0), 0);
        if (compressor || decompressor) err = noErr;
    }
    if (A(c, 2)) gw32(A(c, 2), compressor);
    if (A(c, 3)) gw32(A(c, 3), decompressor);
    R32(c, (uint32_t)err);
}

BRIDGE(b_GetCodecInfo)
{
    struct codec *k;
    int32_t err = A(c, 0) ? find(A(c, 1), A(c, 2), &k) : paramErr;
    if (err) {
        R32(c, (uint32_t)err);
        return;
    }
    uint32_t info = A(c, 0);
    memset(g2h(info), 0, CODEC_INFO_SIZE);
    size_t n = strlen(k->name);
    gw8(info, (uint8_t)n);
    memcpy(g2h(info + 1), k->name, n);
    gw16(info + 32, 1);
    gw16(info + 34, 1);
    gw32(info + 36, QT_FOURCC('a', 'p', 'p', 'l'));
    uint32_t does = codecInfoDoes32 | codecInfoDoes16 | codecInfoDoes8 | codecInfoDoesStretch | codecInfoDoesShrink |
                    codecInfoDoesMask;
    if (k->kind == KIND_RAW) does |= codecInfoDoes1 | codecInfoDoes2 | codecInfoDoes4;
    gw32(info + 40, k->decode ? does : 0);
    gw32(info + 44, k->encode ? (codecInfoDoes32 | codecInfoDoes16 | codecInfoDoes8 | codecInfoDoes1) : 0);
    uint32_t formats = k->kind == KIND_RAW ? codecInfoDepth1 | codecInfoDepth8 | codecInfoDepth16 | codecInfoDepth24 |
                                                 codecInfoDepth32 | codecInfoDepth33 | codecInfoDepth40
                                           : codecInfoDepth24 | (k->lossless ? codecInfoDepth32 : 0);
    if (k->lossless) formats |= codecInfoDoesLossless;
    gw32(info + 48, formats);
    gw8(info + 52, k->lossless ? 100 : 80);
    gw8(info + 53, k->lossless ? 100 : 80);
    gw16(info + 54, 100);
    gw16(info + 56, 100);
    gw8(info + 58, k->lossless ? 10 : 80);
    gw16(info + 60, 1);
    gw16(info + 62, 1);
    R32(c, noErr);
}

BRIDGE(b_GetCodecNameList)
{
    if (!A(c, 0)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    pthread_once(&codecs_once, probe_codecs);
    int count = 0;
    for (int k = 0; k < CODEC_COUNT; ++k) count += codecs[k].encode || codecs[k].decode;
    uint32_t list = gcalloc(1, 2 + NAME_SPEC_SIZE * (uint32_t)count);
    gw16(list, (uint16_t)count);
    int i = 0;
    for (int k = 0; k < CODEC_COUNT; ++k) {
        struct codec *x = &codecs[k];
        if (!x->encode && !x->decode) continue;
        uint32_t e = list + 2 + NAME_SPEC_SIZE * (uint32_t)i++;
        gw32(e, x->compressor ? x->compressor : x->decompressor);
        gw32(e + 4, x->type);
        size_t n = strlen(x->name);
        gw8(e + 8, (uint8_t)n);
        memcpy(g2h(e + 9), x->name, n);
        uint8_t text[256];
        text[0] = (uint8_t)n;
        memcpy(text + 1, x->name, n);
        gw32(e + 40, qt_handle_from(text, (uint32_t)n + 1));
    }
    gw32(A(c, 0), list);
    R32(c, noErr);
}

BRIDGE(b_DisposeCodecNameList)
{
    uint32_t list = A(c, 0);
    if (list) {
        int count = (int16_t)gr16(list);
        for (int k = 0; k < count; ++k) s32_handle_dispose(gr32(list + 2 + NAME_SPEC_SIZE * (uint32_t)k + 40));
        gfree(list);
    }
    R32(c, noErr);
}

static void rect_or_bounds(uint32_t rect, const struct qt_pixels *p, int16_t r[4])
{
    if (rect)
        for (int k = 0; k < 4; ++k) r[k] = (int16_t)gr16(rect + 2 * (uint32_t)k);
    else
        memcpy(r, p->bounds, 8);
}

BRIDGE(b_GetMaxCompressionSize)
{
    struct codec *k;
    struct qt_pixels src;
    int32_t err = find(A(c, 4), A(c, 5), &k);
    if (!err && !k->encode) err = noCodecErr;
    if (err || !qt_pixmap_pixels(A(c, 0), &src)) {
        R32(c, (uint32_t)(err ? err : paramErr));
        return;
    }
    int16_t r[4];
    rect_or_bounds(A(c, 1), &src, r);
    if (A(c, 6)) gw32(A(c, 6), max_size(k, r[3] - r[1], r[2] - r[0], (int16_t)A(c, 2)));
    R32(c, noErr);
}

BRIDGE(b_GetCompressionTime)
{
    struct codec *k;
    int32_t err = find(A(c, 3), A(c, 4), &k);
    if (!err) {
        if (A(c, 5) && k->kind == KIND_RAW) gw32(A(c, 5), codecMaxQuality);
        else if (A(c, 5) && gr32(A(c, 5)) > codecLosslessQuality) gw32(A(c, 5), k->lossless ? codecLosslessQuality : codecMaxQuality);
        if (A(c, 6)) gw32(A(c, 6), 0);
        if (A(c, 7)) gw32(A(c, 7), 0);
    }
    R32(c, (uint32_t)err);
}

static int32_t compress_to(uint32_t pixmap, uint32_t rect, int depth, uint32_t quality, uint32_t type, uint32_t component,
                           uint32_t desc, uint32_t data, uint32_t room, uint32_t flush)
{
    struct codec *k;
    struct qt_pixels src;
    int32_t err = find(type, component, &k);
    if (!err && !k->encode) err = noCodecErr;
    if (err) return err;
    if (!desc || !data || !qt_pixmap_pixels(pixmap, &src)) return paramErr;
    int16_t r[4];
    rect_or_bounds(rect, &src, r);
    uint8_t *bytes = NULL;
    uint32_t size = 0;
    int out_depth = 32;
    struct extension ext;
    err = encode(k, &src, r, depth, quality, &bytes, &size, &out_depth, NULL, 1, &ext, NULL, qt_codec_dv_flags(component));
    if (err) return err;
    if (flush && gr32(flush)) {
        if (!room) room = 32768;
        for (uint32_t at = 0; at < size && !err; at += room) {
            uint32_t n = size - at < room ? size - at : room;
            memcpy(g2h(data), bytes + at, n);
            const uint32_t args[] = {data, n, gr32(flush + 4)};
            err = (int16_t)cpu_call(gr32(flush), args, 3);
        }
    } else {
        memcpy(g2h(data), bytes, size);
    }
    free(bytes);
    if (err) {
        free(ext.bytes);
        return err;
    }
    int width = r[3] - r[1], height = r[2] - r[0];
    coded_size(k, &width, &height);
    write_desc(desc, k, width, height, out_depth, quality, size);
    add_extension(desc, &ext);
    free(ext.bytes);
    return noErr;
}

BRIDGE(b_CompressImage)
{
    R32(c, (uint32_t)compress_to(A(c, 0), A(c, 1), 0, A(c, 2), A(c, 3), 0, A(c, 4), A(c, 5), 0, 0));
}

BRIDGE(b_FCompressImage)
{
    R32(c, (uint32_t)compress_to(A(c, 0), A(c, 1), (int16_t)A(c, 2), A(c, 3), A(c, 4), A(c, 5), A(c, 11), A(c, 12), A(c, 8), A(c, 9)));
}

static const uint8_t *frame_pixel(const struct qt_image *img, int x, int y)
{
    return img->argb + (ptrdiff_t)img->row_bytes * y + 4 * x;
}

static void double_frame(const struct qt_image *img, const int16_t sr[4], struct qt_image *out)
{
    int bytes = 4 * (sr[3] - sr[1]), height = sr[2] - sr[0];
    uint8_t *mixed = malloc((size_t)bytes + 4);
    for (int y = 0; y < 2 * height; ++y) {
        const uint8_t *a = frame_pixel(img, sr[1], sr[0] + y / 2), *b = (y & 1) && y / 2 + 1 < height ? a + img->row_bytes : a;
        for (int k = 0; k < bytes; ++k) mixed[k] = (uint8_t)((a[k] + b[k]) >> 1);
        memcpy(mixed + bytes, mixed + bytes - 4, 4);
        uint8_t *d = out->argb + (size_t)out->row_bytes * (size_t)y;
        for (int x = 0; x < bytes / 4; ++x)
            for (int k = 0; k < 4; ++k) {
                d[8 * x + k] = mixed[4 * x + k];
                d[8 * x + 4 + k] = (uint8_t)((mixed[4 * x + k] + mixed[4 * x + 4 + k]) >> 1);
            }
    }
    free(mixed);
}

struct sample_at {
    int from, next, weight;
};

static struct sample_at *sample_places(int from, int to, int smooth)
{
    struct sample_at *list = malloc(sizeof(*list) * (size_t)to);
    for (int k = 0; k < to; ++k) {
        int unit = smooth ? 16 : 1;
        int64_t at = to > 1 ? ((int64_t)k * (from - 1) * 2 * unit + (to - 1)) / (2 * (to - 1)) * (16 / unit) : 0;
        list[k].from = (int)(at / 16);
        list[k].weight = (int)(at % 16);
        list[k].next = list[k].from + (list[k].weight != 0);
    }
    return list;
}

static void stretch_frame(const struct qt_image *img, const int16_t sr[4], struct qt_image *out, int smooth)
{
    struct sample_at *columns = sample_places(sr[3] - sr[1], out->width, smooth);
    struct sample_at *rows = sample_places(sr[2] - sr[0], out->height, smooth);
    for (int y = 0; y < out->height; ++y) {
        uint8_t *d = out->argb + (size_t)out->row_bytes * (size_t)y;
        const uint8_t *a = frame_pixel(img, sr[1], sr[0] + rows[y].from), *b = frame_pixel(img, sr[1], sr[0] + rows[y].next);
        if (!smooth) {
            if (y && rows[y].from == rows[y - 1].from) memcpy(d, d - out->row_bytes, 4 * (size_t)out->width);
            else
                for (int x = 0; x < out->width; ++x) memcpy(d + 4 * x, a + 4 * columns[x].from, 4);
            continue;
        }
        int v = rows[y].weight;
        for (int x = 0; x < out->width; ++x) {
            int h = columns[x].weight, from = 4 * columns[x].from, next = 4 * columns[x].next;
            for (int k = 0; k < 4; ++k)
                d[4 * x + k] = (uint8_t)(((a[from + k] * (16 - h) + a[next + k] * h) * (16 - v) +
                                          (b[from + k] * (16 - h) + b[next + k] * h) * v + 128) >> 8);
        }
    }
    free(columns);
    free(rows);
}

enum {
    MODE_BLEND = 32,
    MODE_ADD_PIN,
    MODE_ADD_OVER,
    MODE_SUB_PIN,
    MODE_TRANSPARENT,
    MODE_ADD_MAX,
    MODE_SUB_OVER,
    MODE_ADD_MIN,
    MODE_STRAIGHT_ALPHA = 256,
    MODE_PRE_WHITE_ALPHA,
    MODE_PRE_BLACK_ALPHA,
    MODE_STRAIGHT_ALPHA_BLEND = 260,
};

int qt_mode_blends(int mode)
{
    mode &= ~QD_DITHER;
    return (mode > 0 && mode < 8) || (mode >= MODE_BLEND && mode <= MODE_ADD_MIN) ||
           (mode >= MODE_STRAIGHT_ALPHA && mode <= MODE_PRE_BLACK_ALPHA) || mode == MODE_STRAIGHT_ALPHA_BLEND;
}

static int pinned(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }

static int mix(int mode, int s, int d, int a, int limit)
{
    switch (mode) {
    case 1: return s & d;
    case 2: return ~(s ^ d) & 255;
    case 3: return (~s & 255) | d;
    case 4: return ~s & 255;
    case 5: return ~s & d & 255;
    case 6: return s ^ d;
    case 7: return s | d;
    case MODE_BLEND: a = limit; break;
    case MODE_ADD_PIN: return s + d < limit ? s + d : limit;
    case MODE_ADD_OVER: return (s + d) & 255;
    case MODE_SUB_PIN: return d - s > limit ? d - s : limit;
    case MODE_ADD_MAX: return s > d ? s : d;
    case MODE_SUB_OVER: return (d - s) & 255;
    case MODE_ADD_MIN: return s < d ? s : d;
    case MODE_STRAIGHT_ALPHA_BLEND: a = (a * limit + 127) / 255; break;
    case MODE_PRE_WHITE_ALPHA: return pinned(s - 255 + a + (d * (255 - a) + 127) / 255);
    case MODE_PRE_BLACK_ALPHA: return pinned(s + (d * (255 - a) + 127) / 255);
    }
    return (s * a + d * (255 - a) + 127) / 255;
}

static void mix_frame(int mode, const uint16_t op[3], const struct qt_image *top, struct qt_image *under)
{
    for (int y = 0; y < under->height; ++y) {
        const uint8_t *s = frame_pixel(top, 0, y);
        uint8_t *d = under->argb + (size_t)under->row_bytes * (size_t)y;
        for (int x = 0; x < under->width; ++x, s += 4, d += 4) {
            if (mode == MODE_TRANSPARENT) {
                if (s[1] != op[0] >> 8 || s[2] != op[1] >> 8 || s[3] != op[2] >> 8) memcpy(d, s, 4);
                continue;
            }
            for (int k = 1; k < 4; ++k) d[k] = (uint8_t)mix(mode, s[k], d[k], s[0], op[k - 1] >> 8);
            if (mode == MODE_BLEND) d[0] = s[0];
        }
    }
}

void qt_draw_frame(const struct qt_image *img, const int16_t sr[4], const struct qt_pixels *dst, const int16_t dr[4], int mode,
                   const uint16_t op[3], uint32_t mask, int smooth)
{
    int width = sr[3] - sr[1], height = sr[2] - sr[0], across = dr[3] - dr[1], down = dr[2] - dr[0];
    int inside = sr[0] >= 0 && sr[1] >= 0 && sr[2] <= img->height && sr[3] <= img->width && width > 0 && height > 0;
    int larger = across >= width && down >= height && (across > width || down > height);
    struct qt_pixels view;
    struct qt_image scaled;
    if (across <= 0 || down <= 0) return;
    if (qt_mode_blends(mode)) {
        struct qt_image under;
        if (!qt_image_alloc(&scaled, across, down)) return;
        if (!qt_image_alloc(&under, across, down)) {
            qt_image_free(&scaled);
            return;
        }
        qt_image_view(&scaled, &view);
        qt_draw_frame(img, sr, &view, view.bounds, 0, NULL, 0, smooth);
        qt_image_view(&under, &view);
        qt_copy_pixels(dst, dr, &view, view.bounds, 0, 0);
        mix_frame(mode & ~QD_DITHER, op, &scaled, &under);
        qt_copy_pixels(&view, view.bounds, dst, dr, 0, mask);
        qt_image_free(&under);
        qt_image_free(&scaled);
        return;
    }
    if (inside && larger && qt_image_alloc(&scaled, across, down)) {
        if (!smooth && across == 2 * width && down == 2 * height) double_frame(img, sr, &scaled);
        else stretch_frame(img, sr, &scaled, smooth);
        qt_image_view(&scaled, &view);
        qt_copy_pixels(&view, view.bounds, dst, dr, 0, mask);
        qt_image_free(&scaled);
        return;
    }
    qt_image_view(img, &view);
    qt_copy_pixels(&view, sr, dst, dr, 0, mask);
}

static void read_matrix(uint32_t address, int32_t m[9])
{
    if (!address) {
        qt_matrix_identity(m);
        return;
    }
    for (int k = 0; k < 9; ++k) m[k] = (int32_t)gr32(address + 4 * (uint32_t)k);
}

static void map_rect(const int32_t m[9], const int16_t in[4], int16_t out[4])
{
    int32_t fin[4] = {in[1] * 65536, in[0] * 65536, in[3] * 65536, in[2] * 65536}, fout[4];
    qt_matrix_transform_rect(m, fin, fout);
    out[0] = (int16_t)lround(fout[1] / 65536.0);
    out[1] = (int16_t)lround(fout[0] / 65536.0);
    out[2] = (int16_t)lround(fout[3] / 65536.0);
    out[3] = (int16_t)lround(fout[2] / 65536.0);
}

static int32_t decompress_to(uint32_t data, uint32_t size, uint32_t desc, const struct qt_pixels *dst, uint32_t src_rect,
                             const int16_t *dst_rect, const int32_t *matrix, int16_t mode, uint32_t mask, uint32_t quality,
                             int16_t drawn[4])
{
    if (!data) return paramErr;
    struct qt_image img;
    int32_t err = qt_decode_frame(desc, g2h(data), size, &img);
    if (err) return err;
    struct qt_pixels view;
    qt_image_view(&img, &view);
    int16_t sr[4], dr[4];
    rect_or_bounds(src_rect, &view, sr);
    if (dst_rect) memcpy(dr, dst_rect, 8);
    else map_rect(matrix, sr, dr);
    uint16_t op[3];
    uint32_t rec = qd_rec(qt_current_port());
    if ((mode & ~QD_DITHER) == MODE_TRANSPARENT) qd_port_bk_rgb(rec, op);
    else qd_port_op_rgb(rec, 0, op);
    qt_draw_frame(&img, sr, dst, dr, mode, op, mask, quality >= 0x300);
    if (drawn) memcpy(drawn, dr, 8);
    qt_image_free(&img);
    return noErr;
}

BRIDGE(b_DecompressImage)
{
    struct qt_pixels dst;
    if (!qt_pixmap_pixels(A(c, 2), &dst)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    int16_t dr[4];
    if (A(c, 4)) {
        for (int k = 0; k < 4; ++k) dr[k] = (int16_t)gr16(A(c, 4) + 2 * (uint32_t)k);
    } else {
        memcpy(dr, dst.bounds, 8);
    }
    R32(c, (uint32_t)decompress_to(A(c, 0), 0, A(c, 1), &dst, A(c, 3), dr, NULL, (int16_t)A(c, 5), A(c, 6), 0, NULL));
}

BRIDGE(b_FDecompressImage)
{
    struct qt_pixels dst;
    if (!qt_pixmap_pixels(A(c, 2), &dst)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    int32_t m[9];
    read_matrix(A(c, 4), m);
    R32(c, (uint32_t)decompress_to(A(c, 0), 0, A(c, 1), &dst, A(c, 3), NULL, m, (int16_t)A(c, 5), A(c, 6), A(c, 9), NULL));
}


BRIDGE(b_GetCompressedImageSize)
{
    uint32_t d = desc_ok(A(c, 0)) ? gr32(A(c, 0)) : 0;
    if (A(c, 4)) gw32(A(c, 4), d ? gr32(d + 44) : 0);
    R32(c, d ? noErr : (uint32_t)paramErr);
}

static uint32_t extension_at(uint32_t desc, uint32_t type, int32_t index, uint32_t *size)
{
    uint32_t d = gr32(desc);
    uint32_t total = s32_handle_size(desc), id = gr32(d);
    if (id > total) id = total;
    uint32_t offset = extensions_start(desc, id);
    int32_t seen = 0;
    while (offset + 8 <= id) {
        uint8_t *p = g2h(d + offset);
        uint32_t s = qt_be32(p), t = qt_be32(p + 4);
        if (s < 8 || offset + s > id) break;
        if (!type || t == type) {
            if (++seen == index) {
                *size = s;
                return d + offset;
            }
        }
        offset += s;
    }
    *size = (uint32_t)seen;
    return 0;
}


BRIDGE(b_AddImageDescriptionExtension)
{
    uint32_t desc = A(c, 0), ext = A(c, 1);
    R32(c, desc_ok(desc) && ext ? (uint32_t)append_extension(desc, A(c, 2), qt_handle_data(ext), s32_handle_size(ext))
                                : (uint32_t)paramErr);
}

BRIDGE(b_GetImageDescriptionExtension)
{
    uint32_t size = 0, at = desc_ok(A(c, 0)) ? extension_at(A(c, 0), A(c, 2), (int32_t)A(c, 3) ? (int32_t)A(c, 3) : 1, &size)
                                             : 0;
    if (!at) {
        if (A(c, 1)) gw32(A(c, 1), 0);
        R32(c, (uint32_t)codecExtensionNotFoundErr);
        return;
    }
    if (A(c, 1)) gw32(A(c, 1), qt_handle_from(g2h(at + 8), size - 8));
    R32(c, noErr);
}

BRIDGE(b_CountImageDescriptionExtensionType)
{
    uint32_t count = 0;
    if (desc_ok(A(c, 0))) extension_at(A(c, 0), A(c, 1), 0x7fffffff, &count);
    if (A(c, 2)) gw32(A(c, 2), count);
    R32(c, desc_ok(A(c, 0)) ? noErr : (uint32_t)paramErr);
}

BRIDGE(b_RemoveImageDescriptionExtension)
{
    uint32_t size = 0, desc = A(c, 0);
    uint32_t at = desc_ok(desc) ? extension_at(desc, A(c, 1), (int32_t)A(c, 2) ? (int32_t)A(c, 2) : 1, &size) : 0;
    if (!at) {
        R32(c, (uint32_t)codecExtensionNotFoundErr);
        return;
    }
    uint32_t d = gr32(desc), total = s32_handle_size(desc), offset = at - d;
    memmove(g2h(at), g2h(at + size), total - offset - size);
    gw32(d, gr32(d) - size);
    s32_handle_resize(desc, total - size);
    R32(c, noErr);
}

BRIDGE(b_GetNextImageDescriptionExtensionType)
{
    uint32_t desc = A(c, 0), slot = A(c, 1);
    if (!desc_ok(desc) || !slot) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    uint32_t current = gr32(slot), size = 0, next = 0;
    int passed = !current;
    for (int32_t i = 1; !next; ++i) {
        uint32_t at = extension_at(desc, 0, i, &size), t = at ? qt_be32(g2h(at + 4)) : 0;
        if (!at) break;
        int seen = 0;
        for (int32_t k = 1; k < i && !seen; ++k) seen = qt_be32(g2h(extension_at(desc, 0, k, &size) + 4)) == t;
        if (passed && !seen) next = t;
        if (t == current) passed = 1;
    }
    gw32(slot, next);
    R32(c, noErr);
}

BRIDGE(b_GetImageDescriptionCTable)
{
    uint32_t desc = A(c, 0);
    if (!desc_ok(desc) || !A(c, 1)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    int depth = rd16(gr32(desc) + 82);
    uint32_t table = desc_ctab(desc, depth);
    if (!table) {
        uint32_t standard = qt_standard_ctab(depth > 32);
        table = qt_handle_from(qt_handle_data(standard), s32_handle_size(standard));
    }
    gw32(A(c, 1), table);
    R32(c, noErr);
}

BRIDGE(b_SetImageDescriptionCTable)
{
    uint32_t desc = A(c, 0), table = A(c, 1);
    if (!desc_ok(desc)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    uint32_t d = gr32(desc), id = gr32(d), old = 0, tail;
    if (rd16(d + 84) == 0 && id >= IMAGE_DESC_SIZE + 8) old = 8 + 8 * (uint32_t)((int16_t)rd16(d + IMAGE_DESC_SIZE + 6) + 1);
    tail = id - IMAGE_DESC_SIZE - old;
    uint8_t *saved = malloc(tail ? tail : 1);
    memcpy(saved, g2h(d + IMAGE_DESC_SIZE + old), tail);
    uint32_t add = table && gr32(table) ? s32_handle_size(table) : 0, seed = add ? gr32(gr32(table)) : 0;
    int standard = add && seed && seed < 128 && qd_standard_table((int)seed);
    if (standard) add = 0;
    s32_handle_resize(desc, IMAGE_DESC_SIZE + add + tail);
    d = gr32(desc);
    if (add) memcpy(g2h(d + IMAGE_DESC_SIZE), qt_handle_data(table), add);
    memcpy(g2h(d + IMAGE_DESC_SIZE + add), saved, tail);
    free(saved);
    gw32(d, IMAGE_DESC_SIZE + add + tail);
    gw16(d + 84, standard ? (uint16_t)seed : add ? 0 : 0xffff);
    R32(c, noErr);
}

static int ext_bytes(uint32_t desc, uint32_t type, uint8_t *out, uint32_t size)
{
    uint32_t found = 0, at = extension_at(desc, type, 1, &found);
    if (!at || found - 8 < size) return 0;
    memcpy(out, g2h(at + 8), size);
    return 1;
}

static void set_ext(uint32_t desc, uint32_t type, const uint8_t *bytes, uint32_t size)
{
    uint32_t found = 0, at;
    while ((at = extension_at(desc, type, 1, &found))) {
        uint32_t d = gr32(desc), total = s32_handle_size(desc), offset = at - d;
        memmove(g2h(at), g2h(at + found), total - offset - found);
        gw32(d, gr32(d) - found);
        s32_handle_resize(desc, total - found);
    }
    if (size) append_extension(desc, type, bytes, size);
}

struct aperture {
    double width, height, h_spacing, v_spacing, left, top;
};

static void apertures(uint32_t desc, struct aperture *a)
{
    uint32_t d = gr32(desc);
    a->width = rd16(d + 32);
    a->height = rd16(d + 34);
    a->left = a->top = 0;
    uint8_t b[32];
    if (ext_bytes(desc, QT_FOURCC('c', 'l', 'a', 'p'), b, 32) && qt_be32(b + 4) && qt_be32(b + 12)) {
        a->width = (double)qt_be32(b) / qt_be32(b + 4);
        a->height = (double)qt_be32(b + 8) / qt_be32(b + 12);
        double h = qt_be32(b + 20) ? (double)(int32_t)qt_be32(b + 16) / qt_be32(b + 20) : 0;
        double v = qt_be32(b + 28) ? (double)(int32_t)qt_be32(b + 24) / qt_be32(b + 28) : 0;
        a->left = (rd16(d + 32) - a->width) / 2 + h;
        a->top = (rd16(d + 34) - a->height) / 2 + v;
    }
    a->h_spacing = a->v_spacing = 1;
    if (ext_bytes(desc, QT_FOURCC('p', 'a', 's', 'p'), b, 8) && qt_be32(b) && qt_be32(b + 4)) {
        a->h_spacing = qt_be32(b);
        a->v_spacing = qt_be32(b + 4);
    }
}

struct property {
    uint32_t id, type, size, flags;
};

enum {
    READ = kComponentPropertyFlagCanGetNow,
    WRITE = READ | kComponentPropertyFlagCanSetNow,
    GIVEN = kComponentPropertyFlagValueMustBeReleased,
    LONG = QT_FOURCC('l', 'o', 'n', 'g'),
    FIXED = QT_FOURCC('f', 'i', 'x', 'd'),
    FIXED_POINT = QT_FOURCC('f', 'p', 'n', 't'),
    MATRIX = QT_FOURCC('m', 'a', 't', 'r'),
};

static const struct property properties[] = {
    {QT_FOURCC('e', 'n', 'c', 'w'), LONG, 4, WRITE},
    {QT_FOURCC('e', 'n', 'c', 'h'), LONG, 4, WRITE},
    {QT_FOURCC('c', 'l', 'a', 'p'), QT_FOURCC('c', 'l', 'a', 'p'), 32, WRITE},
    {QT_FOURCC('p', 'a', 's', 'p'), QT_FOURCC('p', 'a', 's', 'p'), 8, WRITE},
    {QT_FOURCC('c', 'a', 'd', 'i'), FIXED_POINT, 8, READ},
    {QT_FOURCC('p', 'r', 'd', 'i'), FIXED_POINT, 8, READ},
    {QT_FOURCC('e', 'n', 'd', 'i'), FIXED_POINT, 8, READ},
    {QT_FOURCC('d', 'i', 's', 'w'), LONG, 4, READ},
    {QT_FOURCC('d', 'i', 's', 'h'), LONG, 4, READ},
    {QT_FOURCC('p', 'd', 's', 'w'), LONG, 4, READ},
    {QT_FOURCC('p', 'd', 's', 'h'), LONG, 4, READ},
    {QT_FOURCC('n', 'c', 'l', 'c'), QT_FOURCC('n', 'c', 'l', 'c'), 10, WRITE},
    {QT_FOURCC('c', 'g', 'c', 's'), QT_FOURCC('c', 'g', 'c', 's'), 4, READ | GIVEN | kComponentPropertyFlagValueIsCFTypeRef},
    {QT_FOURCC('i', 'c', 'c', 'p'), QT_FOURCC('c', 'f', 'd', 't'), 4, WRITE | GIVEN | kComponentPropertyFlagValueIsCFTypeRef},
    {QT_FOURCC('g', 'a', 'm', 'a'), FIXED, 4, WRITE},
    {QT_FOURCC('f', 'i', 'e', 'l'), QT_FOURCC('f', 'i', 'e', 'l'), 2, WRITE},
    {QT_FOURCC('r', 'o', 'w', 'b'), LONG, 4, WRITE},
    {QT_FOURCC('c', 'l', 'a', 'w'), FIXED, 4, READ},
    {QT_FOURCC('c', 'l', 'a', 'h'), FIXED, 4, READ},
    {QT_FOURCC('s', 't', 'e', 'p'), QT_FOURCC('t', 'r', 'c', 'd'), 16, WRITE},
    {QT_FOURCC('c', 'a', 'c', 'r'), QT_FOURCC('f', 'r', 'c', 't'), 16, READ},
    {QT_FOURCC('c', 'a', 'm', 'x'), MATRIX, 36, READ},
    {QT_FOURCC('p', 'a', 'm', 'x'), MATRIX, 36, READ},
    {QT_FOURCC('i', 's', 'u', 'm'), QT_FOURCC('c', 'f', 's', 't'), 4, READ | GIVEN | kComponentPropertyFlagValueIsCFTypeRef},
};

static const struct property *property_of(uint32_t cls, uint32_t id)
{
    if (cls != kQTPropertyClass_ImageDescription) return NULL;
    for (size_t k = 0; k < sizeof(properties) / sizeof(properties[0]); ++k)
        if (properties[k].id == id) return &properties[k];
    return NULL;
}

static int32_t fixed(double v) { return (int32_t)lround(v * 65536.0); }

static CGColorSpaceRef described_space(uint32_t desc)
{
    uint32_t size = 0, at = extension_at(desc, QT_FOURCC('c', 'o', 'l', 'r'), 1, &size);
    return at && size > 12 ? qt_described_space(g2h(at + 8), size - 8) : NULL;
}

static int32_t default_row_bytes(uint32_t desc)
{
    uint32_t d = gr32(desc), type = rd32(d + 4);
    return type == QT_FOURCC('2', 'v', 'u', 'y') || type == QT_FOURCC('y', 'u', 'v', '2') ? ((rd16(d + 32) + 1) / 2) * 4 : 0;
}

static const struct {
    uint32_t type;
    const char *name, *decompressor;
} format_names[] = {
    {QT_FOURCC('r', 'a', 'w', ' '), "None", "None"},
    {QT_FOURCC('r', 'l', 'e', ' '), "Animation", "Apple Animation"},
    {QT_FOURCC('c', 'v', 'i', 'd'), "Cinepak", "Apple Cinepak"},
    {QT_FOURCC('r', 'p', 'z', 'a'), "Video", "Apple Video"},
    {QT_FOURCC('s', 'm', 'c', ' '), "Graphics", "Apple Graphics"},
    {QT_FOURCC('j', 'p', 'e', 'g'), "Photo - JPEG", "Apple Photo - JPEG"},
    {QT_FOURCC('m', 'j', 'p', 'a'), "Motion JPEG A", NULL},
    {QT_FOURCC('m', 'j', 'p', 'b'), "Motion JPEG B", NULL},
    {QT_FOURCC('S', 'V', 'Q', '1'), "Sorenson Video", "Sorenson Video™ Decompressor"},
    {QT_FOURCC('S', 'V', 'Q', '3'), "Sorenson Video 3", "Sorenson Video 3 Decompressor"},
    {QT_FOURCC('8', 'B', 'P', 'S'), "Planar RGB", "Apple Planar RGB"},
    {QT_FOURCC('t', 'g', 'a', ' '), "TGA", "Apple TGA"},
    {QT_FOURCC('p', 'n', 'g', ' '), "PNG", "Apple PNG"},
    {QT_FOURCC('t', 'i', 'f', 'f'), "TIFF", "Apple TIFF"},
    {QT_FOURCC('g', 'i', 'f', ' '), "GIF", "Apple GIF"},
    {QT_FOURCC('q', 'd', 'r', 'w'), "QuickDraw", "Apple QuickDraw"},
    {QT_FOURCC('k', 'p', 'c', 'd'), "Photo CD", "Apple Photo CD"},
    {QT_FOURCC('h', '2', '6', '3'), "H.263", "H.263"},
    {QT_FOURCC('m', 'p', '4', 'v'), "MPEG-4 Video", "Apple MPEG4 Decompressor"},
    {QT_FOURCC('a', 'v', 'c', '1'), "H.264", NULL},
    {QT_FOURCC('y', 'u', 'v', '2'), "Component Video", "Apple Component Video - YUV422"},
    {QT_FOURCC('2', 'v', 'u', 'y'), "YUV422 codec", NULL},
    {QT_FOURCC('y', 'u', 'v', 's'), "YUV422 codec", NULL},
    {QT_FOURCC('W', 'R', 'L', 'E'), "BMP", "Apple BMP"},
    {QT_FOURCC('.', 'S', 'G', 'I'), "SGI", "Apple SGI"},
    {QT_FOURCC('P', 'N', 'T', 'G'), "MacPaint", "Apple MacPaint"},
    {QT_FOURCC('p', 'a', 't', 'h'), "Curve", "Apple Curve"},
    {QT_FOURCC('m', 'y', 'u', 'v'), "YUV420 codec", "Apple YUV420 Codec"},
    {QT_FOURCC('i', 'c', 'o', 'd'), "Apple Intermediate Codec", "Apple Intermediate Codec"},
    {QT_FOURCC('p', 'x', 'l', 't'), "Apple Pixlet Video", "Apple Pixlet Video"},
};

const char *qt_image_format_name(uint32_t type)
{
    for (size_t k = 0; k < sizeof(format_names) / sizeof(format_names[0]); ++k) {
        if (format_names[k].type == type) return format_names[k].name;
    }
    const struct codec *c = qt_codec_lookup(type, 0);
    return c ? c->name : NULL;
}

static const char *depth_text(int depth)
{
    switch (depth) {
    case 1:
    case 33: return "Black & White";
    case 2:
    case 34: return "4";
    case 4:
    case 36: return "16";
    case 8:
    case 40: return "256";
    case 16: return "Thousands";
    case 24: return "Millions";
    case 32: return "Millions+";
    }
    return "Unknown";
}

CFStringRef qt_image_summary(const uint8_t *desc, int multiplication_sign)
{
    uint32_t type;
    uint16_t width, height;
    int16_t depth;
    memcpy(&type, desc + 4, 4);
    memcpy(&width, desc + 32, 2);
    memcpy(&height, desc + 34, 2);
    memcpy(&depth, desc + 82, 2);
    const char *known = NULL;
    for (size_t k = 0; k < sizeof(format_names) / sizeof(format_names[0]); ++k) {
        if (format_names[k].type == type) known = format_names[k].decompressor;
    }
    CFStringRef name = NULL;
    if (type == QT_FOURCC('r', 'a', 'w', ' ')) known = NULL;
    if (!known && desc[50] && desc[50] < 32) name = CFStringCreateWithBytes(NULL, desc + 51, desc[50], kCFStringEncodingMacRoman, 0);
    if (!known) known = qt_image_format_name(type);
    if (!name && known) name = CFStringCreateWithCString(NULL, known, kCFStringEncodingUTF8);
    if (!name)
        name = CFStringCreateWithFormat(NULL, NULL, CFSTR("'%c%c%c%c'"), (int)(type >> 24), (int)(type >> 16 & 255),
                                        (int)(type >> 8 & 255), (int)(type & 255));
    CFStringRef text = CFStringCreateWithFormat(NULL, NULL, CFSTR("%@, %d %@ %d, %s"), name, width,
                                                multiplication_sign ? CFSTR("\u00d7") : CFSTR("x"), height, depth_text(depth));
    CFRelease(name);
    return text;
}

static int32_t get_property(uint32_t desc, const struct property *p, uint8_t value[36])
{
    uint32_t d = gr32(desc);
    struct aperture a;
    apertures(desc, &a);
    double aspect = a.h_spacing / a.v_spacing;
    int32_t v32;
    switch (p->id) {
    case QT_FOURCC('e', 'n', 'c', 'w'):
        v32 = rd16(d + 32);
        break;
    case QT_FOURCC('e', 'n', 'c', 'h'):
        v32 = rd16(d + 34);
        break;
    case QT_FOURCC('c', 'l', 'a', 'p'): {
        uint8_t b[32];
        uint32_t words[8];
        if (!ext_bytes(desc, p->id, b, 32)) return codecExtensionNotFoundErr;
        for (int k = 0; k < 8; ++k) words[k] = qt_be32(b + 4 * k);
        memcpy(value, words, 32);
        return noErr;
    }
    case QT_FOURCC('p', 'a', 's', 'p'): {
        uint8_t b[8];
        uint32_t words[2] = {1, 1};
        if (ext_bytes(desc, p->id, b, 8)) {
            words[0] = qt_be32(b);
            words[1] = qt_be32(b + 4);
        }
        memcpy(value, words, 8);
        return noErr;
    }
    case QT_FOURCC('c', 'a', 'd', 'i'):
    case QT_FOURCC('p', 'r', 'd', 'i'):
    case QT_FOURCC('e', 'n', 'd', 'i'): {
        double w = p->id == QT_FOURCC('c', 'a', 'd', 'i') ? a.width * aspect
                   : p->id == QT_FOURCC('p', 'r', 'd', 'i') ? rd16(d + 32) * aspect
                                                            : rd16(d + 32);
        double h = p->id == QT_FOURCC('c', 'a', 'd', 'i') ? a.height : rd16(d + 34);
        int32_t point[2] = {fixed(w), fixed(h)};
        memcpy(value, point, 8);
        return noErr;
    }
    case QT_FOURCC('d', 'i', 's', 'w'):
        v32 = (int32_t)lround(a.width * aspect);
        break;
    case QT_FOURCC('d', 'i', 's', 'h'):
        v32 = (int32_t)lround(a.height);
        break;
    case QT_FOURCC('p', 'd', 's', 'w'):
        v32 = (int32_t)lround(rd16(d + 32) * aspect);
        break;
    case QT_FOURCC('p', 'd', 's', 'h'):
        v32 = rd16(d + 34);
        break;
    case QT_FOURCC('c', 'l', 'a', 'w'):
        v32 = fixed(rd16(d + 32) * aspect);
        break;
    case QT_FOURCC('c', 'l', 'a', 'h'):
        v32 = fixed(rd16(d + 34));
        break;
    case QT_FOURCC('c', 'a', 'c', 'r'): {
        int32_t rect[4] = {fixed(a.left), fixed(a.top), fixed(a.left + a.width), fixed(a.top + a.height)};
        memcpy(value, rect, 16);
        return noErr;
    }
    case QT_FOURCC('c', 'a', 'm', 'x'):
    case QT_FOURCC('p', 'a', 'm', 'x'): {
        int32_t scale = fixed(aspect), m[9] = {scale, 0, 0, 0, 0x10000, 0, 0, 0, 0x40000000};
        if (p->id == QT_FOURCC('c', 'a', 'm', 'x')) {
            m[6] = (int32_t)lround(-a.left * scale);
            m[7] = fixed(-a.top);
        }
        memcpy(value, m, 36);
        return noErr;
    }
    case QT_FOURCC('s', 't', 'e', 'p'): {
        uint8_t b[12];
        uint32_t words[4] = {0};
        if (!ext_bytes(desc, p->id, b, 12)) return codecExtensionNotFoundErr;
        words[0] = qt_be32(b + 4);
        words[1] = qt_be32(b);
        words[2] = qt_be32(b + 8);
        memcpy(value, words, 16);
        return noErr;
    }
    case QT_FOURCC('n', 'c', 'l', 'c'): {
        uint8_t b[10];
        if (!ext_bytes(desc, QT_FOURCC('c', 'o', 'l', 'r'), b, 10) || qt_be32(b) != p->id) return codecExtensionNotFoundErr;
        uint32_t type = p->id;
        uint16_t prim = qt_be16(b + 4), func = qt_be16(b + 6), matrix = qt_be16(b + 8);
        memcpy(value, &type, 4);
        memcpy(value + 4, &prim, 2);
        memcpy(value + 6, &func, 2);
        memcpy(value + 8, &matrix, 2);
        return noErr;
    }
    case QT_FOURCC('i', 'c', 'c', 'p'): {
        uint32_t size = 0, at = extension_at(desc, QT_FOURCC('c', 'o', 'l', 'r'), 1, &size);
        if (at && size >= 12 && qt_be32(g2h(at + 8)) == QT_FOURCC('p', 'r', 'o', 'f')) {
            v32 = (int32_t)cf_give(CFDataCreate(NULL, g2h(at + 12), size - 12));
            break;
        }
        CGColorSpaceRef space = described_space(desc);
        CFDataRef data = space ? CGColorSpaceCopyICCData(space) : NULL;
        v32 = data ? (int32_t)cf_give(data) : 0;
        CGColorSpaceRelease(space);
        break;
    }
    case QT_FOURCC('c', 'g', 'c', 's'): {
        CGColorSpaceRef space = described_space(desc);
        v32 = space ? (int32_t)cf_give(space) : 0;
        memcpy(value, &v32, 4);
        return space ? noErr : kQTPropertyNotSupportedErr;
    }
    case QT_FOURCC('g', 'a', 'm', 'a'): {
        uint8_t b[4];
        if (!ext_bytes(desc, p->id, b, 4)) return codecExtensionNotFoundErr;
        v32 = (int32_t)qt_be32(b);
        break;
    }
    case QT_FOURCC('f', 'i', 'e', 'l'): {
        return ext_bytes(desc, p->id, value, 2) ? noErr : codecExtensionNotFoundErr;
    }
    case QT_FOURCC('r', 'o', 'w', 'b'): {
        uint8_t b[4];
        v32 = ext_bytes(desc, p->id, b, 4) ? (int32_t)qt_be32(b) : default_row_bytes(desc);
        break;
    }
    case QT_FOURCC('i', 's', 'u', 'm'): {
        v32 = (int32_t)cf_give(qt_image_summary(g2h(d), 0));
        break;
    }
    default:
        return kQTPropertyNotSupportedErr;
    }
    memcpy(value, &v32, 4);
    return noErr;
}

int qt_desc_dimensions(uint32_t desc, uint32_t id, int32_t out[2])
{
    if (!desc || s32_handle_size(desc) < 86) return 0;
    const struct property *p = property_of(kQTPropertyClass_ImageDescription, id);
    uint8_t value[36];
    if (!p || p->size != 8 || get_property(desc, p, value)) return 0;
    memcpy(out, value, 8);
    return 1;
}

BRIDGE(b_ICMImageDescriptionGetPropertyInfo)
{
    const struct property *p = desc_ok(A(c, 0)) ? property_of(A(c, 1), A(c, 2)) : NULL;
    if (!p) {
        R32(c, (uint32_t)(desc_ok(A(c, 0)) ? kQTPropertyNotSupportedErr : paramErr));
        return;
    }
    if (A(c, 3)) gw32(A(c, 3), p->type);
    if (A(c, 4)) gw32(A(c, 4), p->size);
    if (A(c, 5)) gw32(A(c, 5), p->flags);
    R32(c, noErr);
}

BRIDGE(b_ICMImageDescriptionGetProperty)
{
    const struct property *p = desc_ok(A(c, 0)) ? property_of(A(c, 1), A(c, 2)) : NULL;
    if (!p) {
        R32(c, (uint32_t)(desc_ok(A(c, 0)) ? kQTPropertyNotSupportedErr : paramErr));
        return;
    }
    if (A(c, 3) < p->size || !A(c, 4)) {
        R32(c, (uint32_t)(A(c, 4) ? kQTPropertyBadValueSizeErr : paramErr));
        return;
    }
    uint8_t value[36];
    int32_t err = get_property(A(c, 0), p, value);
    if (err && p->id == QT_FOURCC('c', 'g', 'c', 's')) gw32(A(c, 4), 0);
    if (!err) {
        memcpy(g2h(A(c, 4)), value, p->size);
        if (A(c, 5)) gw32(A(c, 5), p->size);
    }
    R32(c, (uint32_t)err);
}

BRIDGE(b_ICMImageDescriptionSetProperty)
{
    uint32_t desc = A(c, 0);
    const struct property *p = desc_ok(desc) ? property_of(A(c, 1), A(c, 2)) : NULL;
    if (!p) {
        R32(c, (uint32_t)(desc_ok(desc) ? kQTPropertyNotSupportedErr : paramErr));
        return;
    }
    if (!(p->flags & kComponentPropertyFlagCanSetNow)) {
        R32(c, (uint32_t)kQTPropertyReadOnlyErr);
        return;
    }
    if (A(c, 3) != p->size || !A(c, 4)) {
        R32(c, (uint32_t)(A(c, 4) ? kQTPropertyBadValueSizeErr : paramErr));
        return;
    }
    const uint8_t *v = g2h(A(c, 4));
    uint8_t b[32];
    switch (p->id) {
    case QT_FOURCC('e', 'n', 'c', 'w'):
    case QT_FOURCC('e', 'n', 'c', 'h'): {
        int32_t n;
        memcpy(&n, v, 4);
        gw16(gr32(desc) + (p->id == QT_FOURCC('e', 'n', 'c', 'w') ? 32 : 34), (uint16_t)n);
        break;
    }
    case QT_FOURCC('c', 'l', 'a', 'p'):
    case QT_FOURCC('p', 'a', 's', 'p'):
        for (uint32_t k = 0; k < p->size / 4; ++k) {
            uint32_t w;
            memcpy(&w, v + 4 * k, 4);
            qt_put32(b + 4 * k, w);
        }
        set_ext(desc, p->id, b, p->size);
        break;
    case QT_FOURCC('n', 'c', 'l', 'c'): {
        uint16_t prim, func, matrix;
        memcpy(&prim, v + 4, 2);
        memcpy(&func, v + 6, 2);
        memcpy(&matrix, v + 8, 2);
        qt_put32(b, p->id);
        qt_put16(b + 4, prim);
        qt_put16(b + 6, func);
        qt_put16(b + 8, matrix);
        set_ext(desc, QT_FOURCC('c', 'o', 'l', 'r'), b, 10);
        break;
    }
    case QT_FOURCC('i', 'c', 'c', 'p'): {
        CFDataRef data = (CFDataRef)s32_cf_from_guest(gr32(A(c, 4)));
        if (!data || CFGetTypeID(data) != CFDataGetTypeID()) {
            R32(c, (uint32_t)paramErr);
            return;
        }
        uint32_t n = (uint32_t)CFDataGetLength(data);
        uint8_t *bytes = malloc(n + 4);
        qt_put32(bytes, QT_FOURCC('p', 'r', 'o', 'f'));
        memcpy(bytes + 4, CFDataGetBytePtr(data), n);
        set_ext(desc, QT_FOURCC('c', 'o', 'l', 'r'), bytes, n + 4);
        free(bytes);
        break;
    }
    case QT_FOURCC('g', 'a', 'm', 'a'):
    case QT_FOURCC('r', 'o', 'w', 'b'): {
        uint32_t w;
        memcpy(&w, v, 4);
        qt_put32(b, w);
        set_ext(desc, p->id, b, w || p->id != QT_FOURCC('r', 'o', 'w', 'b') ? 4 : 0);
        break;
    }
    case QT_FOURCC('s', 't', 'e', 'p'): {
        uint32_t w[3];
        memcpy(w, v, 12);
        qt_put32(b, w[1]);
        qt_put32(b + 4, w[0]);
        qt_put32(b + 8, w[2]);
        set_ext(desc, p->id, b, w[0] || w[1] ? 12 : 0);
        break;
    }
    case QT_FOURCC('f', 'i', 'e', 'l'):
        set_ext(desc, p->id, v, 2);
        break;
    }
    R32(c, noErr);
}

struct sequence {
    uint32_t id;
    int compress;
    struct codec *codec;
    uint32_t desc;
    uint32_t pixmap;
    int16_t rect[4];
    int has_rect;
    int depth;
    uint32_t spatial, temporal;
    int32_t key_rate, frame;
    unsigned dv;
    uint32_t port, device;
    int32_t matrix[9];
    int16_t mode;
    uint16_t op[3];
    uint32_t mask;
    uint32_t flags;
    uint32_t accuracy;
    uint32_t data_proc;
    struct qt_vt *vt;
    struct qt_vtenc *enc;
    int extended;
    uint8_t rate[24];
    uint32_t flush_proc, flush_refcon;
    int32_t flush_size;
    uint32_t progress_proc, progress_refcon;
    uint32_t prev;
    int16_t prev_rect[4];
    uint32_t timebase;
    struct seq_memory *memory;
    int64_t ns_time;
    int32_t ns_scale, ns_direction;
    uint32_t weight, task_name, punt;
    struct qt_image matte;
    int has_matte;
    int32_t packet_size;
    struct qt_flames *flames;
    double effect_scale, effect_start, effect_length;
    struct sequence *next;
};

struct seq_memory {
    uint32_t pointer, gone, refcon;
    struct seq_memory *next;
};

struct seq_source {
    uint32_t id, sequence, type, input, description, transfer, refcon, data, queue;
    int32_t size;
    int changed;
    struct seq_source *next;
};

static struct seq_source *seq_sources;
static uint32_t next_source = 1;

static pthread_mutex_t sequences_lock = PTHREAD_MUTEX_INITIALIZER;
static struct sequence *sequences;
static uint32_t next_sequence = 1;

static struct sequence *new_sequence(int compress)
{
    struct sequence *s = calloc(1, sizeof(*s));
    s->compress = compress;
    s->ns_direction = 0x10000;
    qt_matrix_identity(s->matrix);
    pthread_mutex_lock(&sequences_lock);
    s->id = next_sequence++;
    s->next = sequences;
    sequences = s;
    pthread_mutex_unlock(&sequences_lock);
    return s;
}

static struct sequence *sequence_of(uint32_t id)
{
    pthread_mutex_lock(&sequences_lock);
    struct sequence *s = sequences;
    while (s && s->id != id) s = s->next;
    pthread_mutex_unlock(&sequences_lock);
    return s;
}

static void end_sequence(struct sequence *s)
{
    pthread_mutex_lock(&sequences_lock);
    for (struct sequence **p = &sequences; *p; p = &(*p)->next) {
        if (*p == s) {
            *p = s->next;
            break;
        }
    }
    for (struct seq_source **p = &seq_sources; *p;) {
        struct seq_source *src = *p;
        if (src->sequence != s->id) {
            p = &src->next;
            continue;
        }
        *p = src->next;
        free(src);
    }
    pthread_mutex_unlock(&sequences_lock);
    qt_image_free(&s->matte);
    while (s->memory) {
        struct seq_memory *m = s->memory;
        s->memory = m->next;
        if (m->gone) {
            uint32_t args[2] = {m->pointer, m->refcon};
            cpu_call(m->gone, args, 2);
        }
        gfree(m->pointer);
        free(m);
    }
    if (s->punt) s32_handle_dispose(s->punt);
    if (!s->compress && s->desc) s32_handle_dispose(s->desc);
    qt_vt_close(s->vt);
    qt_vtenc_close(s->enc);
    qt_effect_forget(s->flames);
    free(s);
}

static int32_t sequence_progress(struct sequence *s)
{
    if (!s->progress_proc) return noErr;
    static const int16_t messages[3] = {0, 1, 2};
    for (int k = 0; k < 3; ++k) {
        uint32_t args[3] = {(uint32_t)(int32_t)messages[k], k == 1 ? 0x10000u : 0u, s->progress_refcon};
        if ((int16_t)cpu_call(s->progress_proc, args, 3)) {
            if (k < 2) {
                uint32_t close[3] = {2, 0, s->progress_refcon};
                cpu_call(s->progress_proc, close, 3);
            }
            return -8967;
        }
    }
    return noErr;
}

static void read_rect16(uint32_t address, int16_t r[4])
{
    for (int k = 0; k < 4; ++k) r[k] = (int16_t)gr16(address + 2 * (uint32_t)k);
}

BRIDGE(b_CompressSequenceBegin)
{
    struct codec *k;
    int32_t err = find(A(c, 6), A(c, 7), &k);
    if (!err && !k->encode) err = noCodecErr;
    if (!err && A(c, 9) && !k->temporal && !specific_codec(A(c, 7))) err = noCodecErr;
    struct qt_pixels src;
    if (!err && (!A(c, 0) || !A(c, 13) || !qt_pixmap_pixels(A(c, 1), &src))) err = paramErr;
    if (err) {
        R32(c, (uint32_t)err);
        return;
    }
    struct sequence *s = new_sequence(1);
    s->codec = k;
    s->pixmap = A(c, 1);
    rect_or_bounds(A(c, 3), &src, s->rect);
    s->has_rect = A(c, 3) != 0;
    s->depth = (int16_t)A(c, 5);
    s->spatial = A(c, 8);
    s->temporal = A(c, 9);
    s->key_rate = (int32_t)A(c, 10);
    s->desc = A(c, 13);
    s->dv = qt_codec_dv_flags(A(c, 7));
    int width = s->rect[3] - s->rect[1], height = s->rect[2] - s->rect[0];
    coded_size(k, &width, &height);
    if (k->kind == KIND_VT) s->enc = qt_vtenc_open(k->type, width, height, s->spatial, s->key_rate, s->dv, 0, 0);
    write_desc(s->desc, k, width, height,
               k->kind == KIND_RAW ? standard_depth(s->depth ? s->depth : source_depth(&src))
               : s->depth == 32 && k->lossless                             ? 32
               : s->depth == 16 && k->type == QT_FOURCC('r', 'l', 'e', ' ') ? 16
                                                                            : 24,
               s->spatial, 0);
    gw32(gr32(s->desc) + 24, s->temporal);
    gw32(A(c, 0), s->id);
    R32(c, noErr);
}

BRIDGE(b_CompressSequenceFrame)
{
    struct sequence *s = sequence_of(A(c, 0));
    struct qt_pixels src;
    if (!s || !s->compress || !A(c, 4)) {
        R32(c, (uint32_t)(s ? paramErr : badComponentInstance));
        return;
    }
    uint32_t pixmap = A(c, 1) ? A(c, 1) : s->pixmap;
    if (!qt_pixmap_pixels(pixmap, &src)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    int16_t r[4];
    if (A(c, 2)) read_rect16(A(c, 2), r);
    else memcpy(r, s->rect, 8);
    uint8_t *bytes = NULL;
    uint32_t size = 0;
    int depth = 32, sync = 1;
    struct extension ext;
    int key = !s->frame || (s->key_rate > 0 && s->frame % s->key_rate == 0) || (A(c, 3) & (1 << 7));
    int32_t err = sequence_progress(s);
    if (!err) err = encode(s->codec, &src, r, s->depth, s->spatial, &bytes, &size, &depth, s->enc, key, &ext, &sync, s->dv);
    if (!err && s->flush_proc && s->flush_size > 0) {
        for (uint32_t at = 0; at < size && !err; at += (uint32_t)s->flush_size) {
            uint32_t n = size - at < (uint32_t)s->flush_size ? size - at : (uint32_t)s->flush_size;
            memcpy(g2h(A(c, 4)), bytes + at, n);
            uint32_t args[3] = {A(c, 4), n, s->flush_refcon};
            err = (int16_t)cpu_call(s->flush_proc, args, 3);
        }
        if (err) free(bytes);
    }
    if (!err) {
        if (!s->flush_proc || s->flush_size <= 0) memcpy(g2h(A(c, 4)), bytes, size);
        free(bytes);
        if (A(c, 5)) gw32(A(c, 5), size);
        if (A(c, 6)) gw8(A(c, 6), (uint8_t)qt_vtenc_similarity(s->enc, sync));
        if (gr32(s->desc)) gw32(gr32(s->desc) + 44, size);
        if (!s->extended && ext.bytes) {
            add_extension(s->desc, &ext);
            s->extended = 1;
        }
        free(ext.bytes);
        s->frame++;
    }
    R32(c, (uint32_t)err);
}

static int32_t begin_decompress(struct gcall *c, uint32_t out, uint32_t desc, uint32_t port, uint32_t device, uint32_t rect,
                                uint32_t matrix, int16_t mode, uint32_t mask, uint32_t flags, uint32_t accuracy,
                                uint32_t codec)
{
    if (!out || !desc_ok(desc)) return paramErr;
    struct codec *k;
    int32_t err = find(rd32(gr32(desc) + 4), codec, &k);
    if (err && (k = pixel_codec(rd32(gr32(desc) + 4)))) err = noErr;
    if (!err && !k->decode) err = codecUnimpErr;
    if (err) {
        gw32(out, 0);
        return err == noCodecErr ? codecUnimpErr : err;
    }
    struct sequence *s = new_sequence(0);
    s->codec = k;
    s->desc = qt_handle_from(qt_handle_data(desc), s32_handle_size(desc));
    s->port = port ? port : qt_current_port();
    s->device = device;
    if (rect) {
        read_rect16(rect, s->rect);
        s->has_rect = 1;
    }
    read_matrix(matrix, s->matrix);
    s->mode = mode;
    s->mask = mask;
    s->flags = flags;
    s->accuracy = accuracy;
    if (k->kind == KIND_VT) {
        uint32_t p = gr32(s->desc);
        s->vt = qt_vt_open(k->type, rd16(p + 32), rd16(p + 34), qt_handle_data(s->desc), s32_handle_size(s->desc));
    }
    gw32(out, s->id);
    return noErr;
}

BRIDGE(b_DecompressSequenceBegin)
{
    R32(c, (uint32_t)begin_decompress(c, A(c, 0), A(c, 1), A(c, 2), A(c, 3), A(c, 4), A(c, 5), (int16_t)A(c, 6), A(c, 7),
                                      A(c, 8), A(c, 9), A(c, 10)));
}

BRIDGE(b_DecompressSequenceBeginS)
{
    R32(c, (uint32_t)begin_decompress(c, A(c, 0), A(c, 1), A(c, 4), A(c, 5), A(c, 6), A(c, 7), (int16_t)A(c, 8), A(c, 9),
                                      A(c, 10), A(c, 11), A(c, 12)));
}

static void apply_matte(const struct sequence *s, const struct qt_pixels *dst, const int16_t dr[4], const struct qt_image *before)
{
    int width = dr[3] - dr[1], height = dr[2] - dr[0];
    int16_t r[4] = {0, 0, (int16_t)height, (int16_t)width};
    struct qt_image now;
    struct qt_pixels view;
    if (!qt_image_alloc(&now, width, height)) return;
    qt_image_view(&now, &view);
    qt_copy_pixels(dst, dr, &view, r, srcCopy, 0);
    for (int y = 0; y < height; ++y) {
        const uint8_t *m = s->matte.argb + (size_t)s->matte.row_bytes * (size_t)(y * s->matte.height / height);
        const uint8_t *b = before->argb + (size_t)before->row_bytes * (size_t)y;
        uint8_t *n = now.argb + (size_t)now.row_bytes * (size_t)y;
        for (int x = 0; x < width; ++x) {
            int hidden = m[4 * (x * s->matte.width / width)];
            for (int k = 0; k < 4; ++k) n[4 * x + k] = (uint8_t)((n[4 * x + k] * (255 - hidden) + b[4 * x + k] * hidden + 127) / 255);
        }
    }
    qt_copy_pixels(&view, r, dst, dr, srcCopy, 0);
    qt_image_free(&now);
}

static double effect_time(struct sequence *s, uint32_t when)
{
    double value = 0;
    if (when) {
        int64_t at = (int64_t)gr64(when), start = 0;
        int virtual_time = gr32(when + 32) & 1;
        s->effect_scale = gr32(when + 8) ? gr32(when + 8) : 1;
        s->effect_length = (int32_t)gr32(when + 16);
        if (virtual_time) start = (int64_t)gr64(when + 36), s->effect_length = (int32_t)gr32(when + 44);
        s->effect_start = (double)start;
        value = (double)at;
    }
    if (s->timebase && s->effect_scale > 0) {
        const uint32_t args[] = {s->timebase, (uint32_t)s->effect_scale, 0};
        value = (int32_t)qt_toolbox("_GetTimeBaseTime", args, 3);
    }
    return s->effect_length > 0 ? (value - s->effect_start) / s->effect_length : 1;
}

static int source_image(const struct sequence *s, uint32_t name, struct qt_image *out)
{
    uint32_t desc = 0, data = 0;
    int32_t size = 0;
    pthread_mutex_lock(&sequences_lock);
    for (struct seq_source *src = seq_sources; src; src = src->next)
        if (src->sequence == s->id && src->type == name) desc = src->description, data = src->data, size = src->size;
    pthread_mutex_unlock(&sequences_lock);
    return desc && data && !qt_decode_frame(desc, g2h(data), (uint32_t)size, out);
}

static int32_t effect_frame(struct sequence *s, uint32_t data, uint32_t size, uint32_t when, struct qt_image *out)
{
    struct qt_image from[2] = {{0}};
    if (!data) return paramErr;
    if (!qt_image_alloc(out, rd16(gr32(s->desc) + 32), rd16(gr32(s->desc) + 34))) return memFullErr;
    uint32_t container = qt_handle_from(g2h(data), size);
    for (uint32_t k = 0; k < 2; ++k) {
        uint32_t name = qt_effect_source(container, k + 1);
        if (name) source_image(s, name, &from[k]);
    }
    int32_t err = qt_effect_frame(s->codec->type, container, effect_time(s, when), &from[0], &from[1], &s->flames, out);
    for (int k = 0; k < 2; ++k) qt_image_free(&from[k]);
    s32_handle_dispose(container);
    return err;
}

static int32_t decompress_frame(uint32_t id, uint32_t data, uint32_t size, uint32_t out_flags, uint32_t when)
{
    struct sequence *s = sequence_of(id);
    if (!s || s->compress) return badComponentInstance;
    struct qt_pixels dst;
    if (!qt_port_pixels(s->port, &dst)) return paramErr;
    struct qt_image img;
    if (!size && gr32(s->desc)) size = gr32(gr32(s->desc) + 44);
    if (!size && gr32(s->desc)) size = implied_size(gr32(s->desc), data ? g2h(data) : NULL);
    int32_t err = sequence_progress(s);
    if (err) return err;
    err = s->codec->kind == KIND_EFFECT ? effect_frame(s, data, size, when, &img)
          : s->vt ? qt_vt_decode(s->vt, data ? g2h(data) : NULL, size, &img)
                : qt_decode_frame(s->desc, data ? g2h(data) : NULL, size, &img);
    if (err) return err;
    struct qt_pixels view;
    qt_image_view(&img, &view);
    int16_t sr[4], dr[4];
    if (s->has_rect) memcpy(sr, s->rect, 8);
    else memcpy(sr, view.bounds, 8);
    map_rect(s->matrix, sr, dr);
    struct qt_image before = {0};
    int matted = s->has_matte && dr[3] > dr[1] && dr[2] > dr[0] && qt_image_alloc(&before, dr[3] - dr[1], dr[2] - dr[0]);
    if (matted) {
        int16_t r[4] = {0, 0, (int16_t)(dr[2] - dr[0]), (int16_t)(dr[3] - dr[1])};
        struct qt_pixels kept;
        qt_image_view(&before, &kept);
        qt_copy_pixels(&dst, dr, &kept, r, srcCopy, 0);
    }
    qt_draw_frame(&img, sr, &dst, dr, s->mode, s->op, s->mask, s->accuracy >= 0x300);
    if (matted) apply_matte(s, &dst, dr, &before);
    qt_image_free(&before);
    qt_port_drawn(s->port, dr);
    qt_image_free(&img);
    if (out_flags) gw16(out_flags, 0);
    return noErr;
}

BRIDGE(b_DecompressSequenceFrame) { R32(c, (uint32_t)decompress_frame(A(c, 0), A(c, 1), 0, A(c, 3), 0)); }
BRIDGE(b_DecompressSequenceFrameS) { R32(c, (uint32_t)decompress_frame(A(c, 0), A(c, 1), A(c, 2), A(c, 4), 0)); }
BRIDGE(b_DecompressSequenceFrameWhen) { R32(c, (uint32_t)decompress_frame(A(c, 0), A(c, 1), A(c, 2), A(c, 4), A(c, 6))); }

BRIDGE(b_CDSequenceEnd)
{
    struct sequence *s = sequence_of(A(c, 0));
    if (s) end_sequence(s);
    R32(c, s ? noErr : (uint32_t)paramErr);
}

static struct sequence *sequence_arg(struct gcall *c)
{
    struct sequence *s = sequence_of(A(c, 0));
    R32(c, s ? noErr : (uint32_t)paramErr);
    return s;
}

BRIDGE(b_CDSequenceBusy)
{
    struct sequence *s = sequence_of(A(c, 0));
    R32(c, s ? 0 : (uint32_t)paramErr);
}

BRIDGE(b_CDSequenceNoOp) { sequence_arg(c); }

BRIDGE(b_SetDSequenceMatrix)
{
    struct sequence *s = sequence_arg(c);
    if (s) read_matrix(A(c, 1), s->matrix);
}

BRIDGE(b_GetDSequenceMatrix)
{
    struct sequence *s = sequence_arg(c);
    if (s && A(c, 1))
        for (int k = 0; k < 9; ++k) gw32(A(c, 1) + 4 * (uint32_t)k, (uint32_t)s->matrix[k]);
}

BRIDGE(b_SetDSequenceAccuracy)
{
    struct sequence *s = sequence_arg(c);
    if (s) s->accuracy = A(c, 1);
}

BRIDGE(b_SetDSequenceFlags)
{
    struct sequence *s = sequence_arg(c);
    if (s) s->flags = (s->flags & ~A(c, 2)) | (A(c, 1) & A(c, 2));
}

BRIDGE(b_SetDSequenceSrcRect)
{
    struct sequence *s = sequence_arg(c);
    if (!s) return;
    s->has_rect = A(c, 1) != 0;
    if (A(c, 1)) read_rect16(A(c, 1), s->rect);
}

BRIDGE(b_SetDSequenceMatte)
{
    struct sequence *s = sequence_arg(c);
    if (!s) return;
    qt_image_free(&s->matte);
    s->has_matte = 0;
    struct qt_pixels from, view;
    int16_t r[4];
    if (!A(c, 1) || !qt_pixmap_pixels(A(c, 1), &from)) return;
    rect_or_bounds(A(c, 2), &from, r);
    int16_t to[4] = {0, 0, (int16_t)(r[2] - r[0]), (int16_t)(r[3] - r[1])};
    if (to[2] <= 0 || to[3] <= 0 || !qt_image_alloc(&s->matte, to[3], to[2])) return;
    qt_image_view(&s->matte, &view);
    qt_copy_pixels(&from, r, &view, to, srcCopy, 0);
    int alpha = source_depth(&from) == 32;
    for (int y = 0; !alpha && y < to[2]; ++y) {
        uint8_t *p = s->matte.argb + (size_t)s->matte.row_bytes * (size_t)y;
        for (int x = 0; x < to[3]; ++x, p += 4) p[0] = (uint8_t)((p[1] * 77 + p[2] * 151 + p[3] * 28 + 128) >> 8);
    }
    s->has_matte = 1;
}

BRIDGE(b_SetDSequenceMask)
{
    struct sequence *s = sequence_arg(c);
    if (s) s->mask = A(c, 1);
}

BRIDGE(b_SetDSequenceTransferMode)
{
    struct sequence *s = sequence_arg(c);
    if (!s) return;
    s->mode = (int16_t)A(c, 1);
    if (A(c, 2))
        for (int k = 0; k < 3; ++k) s->op[k] = gr16(A(c, 2) + 2 * (uint32_t)k);
}

BRIDGE(b_SetCSequenceQuality)
{
    struct sequence *s = sequence_arg(c);
    if (s) {
        s->spatial = A(c, 1);
        s->temporal = A(c, 2);
    }
}

BRIDGE(b_SetCSequenceKeyFrameRate)
{
    struct sequence *s = sequence_arg(c);
    if (s) s->key_rate = (int32_t)A(c, 1);
}

BRIDGE(b_GetCSequenceKeyFrameRate)
{
    struct sequence *s = sequence_arg(c);
    if (s && A(c, 1)) gw32(A(c, 1), (uint32_t)s->key_rate);
}

BRIDGE(b_SetCSequenceFrameNumber)
{
    struct sequence *s = sequence_arg(c);
    if (s) s->frame = (int32_t)A(c, 1);
}

BRIDGE(b_SetDSequenceDataProc)
{
    struct sequence *s = sequence_arg(c);
    if (s) s->data_proc = A(c, 1);
}

BRIDGE(b_GetSequenceBuffer)
{
    struct sequence *s = sequence_arg(c);
    if (s) R32(c, (uint32_t)paramErr);
}

static struct sequence *seq_or_err(struct gcall *c, int want_compress)
{
    struct sequence *s = sequence_of(A(c, 0));
    if (!s || (want_compress >= 0 && s->compress != want_compress)) {
        R32(c, (uint32_t)paramErr);
        return NULL;
    }
    R32(c, noErr);
    return s;
}

BRIDGE(b_GetCSequenceFrameNumber)
{
    struct sequence *s = seq_or_err(c, 1);
    if (A(c, 1)) gw32(A(c, 1), s ? (uint32_t)s->frame : 0);
}

BRIDGE(b_SetCSequenceDataRateParams)
{
    struct sequence *s = seq_or_err(c, 1);
    if (!s || !A(c, 1)) {
        if (s) R32(c, (uint32_t)paramErr);
        return;
    }
    memcpy(s->rate, g2h(A(c, 1)), 24);
    int32_t data_rate = (int32_t)gr32(A(c, 1)), key = (int32_t)gr32(A(c, 1) + 12);
    if (key) s->key_rate = key;
    if (s->codec && s->codec->kind == KIND_VT && data_rate > 0) {
        int width = s->rect[3] - s->rect[1], height = s->rect[2] - s->rect[0];
        coded_size(s->codec, &width, &height);
        qt_vtenc_close(s->enc);
        s->enc = qt_vtenc_open(s->codec->type, width, height, s->spatial, s->key_rate, s->dv, (uint32_t)data_rate, 0);
    }
}

BRIDGE(b_GetCSequenceDataRateParams)
{
    struct sequence *s = seq_or_err(c, 1);
    if (A(c, 1)) {
        if (s) memcpy(g2h(A(c, 1)), s->rate, 24);
        else memset(g2h(A(c, 1)), 0, 24);
    }
}

BRIDGE(b_GetCSequenceMaxCompressionSize)
{
    struct sequence *s = seq_or_err(c, 1);
    struct qt_pixels src;
    if (!s || !qt_pixmap_pixels(A(c, 1), &src)) {
        if (s) R32(c, (uint32_t)paramErr);
        if (A(c, 2)) gw32(A(c, 2), 0);
        return;
    }
    int depth = s->depth ? s->depth : source_depth(&src);
    if (A(c, 2))
        gw32(A(c, 2), max_size(s->codec, src.bounds[3] - src.bounds[1], src.bounds[2] - src.bounds[0], depth));
}

BRIDGE(b_SetCSequenceFlushProc)
{
    struct sequence *s = seq_or_err(c, 1);
    if (!s) return;
    s->flush_proc = A(c, 1) ? gr32(A(c, 1)) : 0;
    s->flush_refcon = A(c, 1) ? gr32(A(c, 1) + 4) : 0;
    s->flush_size = (int32_t)A(c, 2);
}

BRIDGE(b_SetCSequencePrev)
{
    struct sequence *s = seq_or_err(c, 1);
    struct qt_pixels prev, src;
    if (!s) return;
    if (!A(c, 1) || !qt_pixmap_pixels(A(c, 1), &prev) || !qt_pixmap_pixels(s->pixmap, &src) ||
        qd_format_bits(prev.format) != qd_format_bits(src.format)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    s->prev = A(c, 1);
    rect_or_bounds(A(c, 2), &prev, s->prev_rect);
}

BRIDGE(b_SetSequenceProgressProc)
{
    struct sequence *s = seq_or_err(c, -1);
    if (!s) return;
    s->progress_proc = A(c, 1) ? gr32(A(c, 1)) : 0;
    s->progress_refcon = A(c, 1) ? gr32(A(c, 1) + 4) : 0;
}

BRIDGE(b_SetCSequencePreferredPacketSize)
{
    struct sequence *s = seq_or_err(c, 1);
    if (s) s->packet_size = (int32_t)A(c, 1);
}

static int same_decoding_desc(uint32_t a, uint32_t b)
{
    static const struct { uint8_t offset, size; } fields[] = {{4, 4}, {16, 4}, {24, 20}, {48, 2}, {82, 4}};
    if (!desc_ok(a) || !desc_ok(b)) return 0;
    const uint8_t *pa = g2h(gr32(a)), *pb = g2h(gr32(b));
    for (unsigned k = 0; k < sizeof(fields) / sizeof(fields[0]); ++k)
        if (memcmp(pa + fields[k].offset, pb + fields[k].offset, fields[k].size)) return 0;
    if (!qt_codec_temporal(rd32(gr32(a) + 4))) return 1;
    uint32_t na = extensions_end(a), nb = extensions_end(b);
    return na == nb && !memcmp(pa + IMAGE_DESC_SIZE, pb + IMAGE_DESC_SIZE, na - IMAGE_DESC_SIZE);
}

BRIDGE(b_ReplaceDSequenceImageDescription)
{
    struct sequence *s = seq_or_err(c, 0);
    uint32_t desc = A(c, 1);
    if (!s) return;
    if (!desc_ok(desc)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (!same_decoding_desc(s->desc, desc)) {
        R32(c, (uint32_t)invalidSampleDescription);
        return;
    }
    if (s->desc) s32_handle_dispose(s->desc);
    s->desc = qt_handle_from(qt_handle_data(desc), s32_handle_size(desc));
}

static void equivalent(struct gcall *c, int with_switch)
{
    struct sequence *s = seq_or_err(c, 0);
    int eq = s && same_decoding_desc(s->desc, A(c, 1));
    if (A(c, 2)) gw8(A(c, 2), (uint8_t)eq);
    if (with_switch && A(c, 3))
        gw8(A(c, 3), (uint8_t)(s && desc_ok(A(c, 1)) && s->codec && rd32(gr32(A(c, 1)) + 4) == s->codec->type));
}

BRIDGE(b_CDSequenceEquivalentImageDescription) { equivalent(c, 0); }
BRIDGE(b_CDSequenceEquivalentImageDescriptionS) { equivalent(c, 1); }

BRIDGE(b_CDSequenceSetTimeBase)
{
    struct sequence *s = seq_or_err(c, -1);
    if (s) s->timebase = A(c, 1);
}

BRIDGE(b_CDSequenceNewMemory)
{
    struct sequence *s = seq_or_err(c, -1);
    uint32_t out = A(c, 1);
    if (out) gw32(out, 0);
    if (!s) return;
    if (!out || (int32_t)A(c, 2) < 0) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    struct seq_memory *m = calloc(1, sizeof(*m));
    m->pointer = gcalloc(1, A(c, 2) ? A(c, 2) : 1);
    m->gone = A(c, 4);
    m->refcon = A(c, 5);
    m->next = s->memory;
    s->memory = m;
    gw32(out, m->pointer);
}

BRIDGE(b_CDSequenceDisposeMemory)
{
    struct sequence *s = seq_or_err(c, -1);
    if (!s) return;
    for (struct seq_memory **p = &s->memory; *p; p = &(*p)->next) {
        if ((*p)->pointer != A(c, 1)) continue;
        struct seq_memory *m = *p;
        *p = m->next;
        gfree(m->pointer);
        free(m);
        return;
    }
    R32(c, (uint32_t)paramErr);
}

static struct seq_source *source_of(uint32_t id)
{
    for (struct seq_source *src = seq_sources; src; src = src->next)
        if (src->id == id) return src;
    return NULL;
}

BRIDGE(b_CDSequenceNewDataSource)
{
    struct sequence *s = seq_or_err(c, -1);
    uint32_t out = A(c, 1);
    if (out) gw32(out, 0);
    if (!s) return;
    if (!out) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    struct seq_source *src = calloc(1, sizeof(*src));
    pthread_mutex_lock(&sequences_lock);
    src->id = next_source++;
    src->sequence = s->id;
    src->type = A(c, 2);
    src->input = A(c, 3);
    src->description = A(c, 4);
    src->transfer = A(c, 5);
    src->refcon = A(c, 6);
    src->next = seq_sources;
    seq_sources = src;
    pthread_mutex_unlock(&sequences_lock);
    gw32(out, src->id);
}

BRIDGE(b_CDSequenceGetDataSource)
{
    struct sequence *s = seq_or_err(c, -1);
    uint32_t out = A(c, 1);
    if (out) gw32(out, 0);
    if (!s) return;
    pthread_mutex_lock(&sequences_lock);
    struct seq_source *found = NULL;
    for (struct seq_source *src = seq_sources; src && !found; src = src->next)
        if (src->sequence == s->id && src->type == A(c, 2) && src->input == A(c, 3)) found = src;
    pthread_mutex_unlock(&sequences_lock);
    if (out && found) gw32(out, found->id);
}

BRIDGE(b_CDSequenceDisposeDataSource)
{
    pthread_mutex_lock(&sequences_lock);
    int32_t err = paramErr;
    for (struct seq_source **p = &seq_sources; *p; p = &(*p)->next) {
        if ((*p)->id != A(c, 0)) continue;
        struct seq_source *src = *p;
        *p = src->next;
        free(src);
        err = noErr;
        break;
    }
    pthread_mutex_unlock(&sequences_lock);
    R32(c, (uint32_t)err);
}

BRIDGE(b_CDSequenceSetSourceData)
{
    pthread_mutex_lock(&sequences_lock);
    struct seq_source *src = source_of(A(c, 0));
    if (src) {
        src->data = A(c, 1);
        src->size = (int32_t)A(c, 2);
        src->changed = 1;
    }
    pthread_mutex_unlock(&sequences_lock);
    R32(c, src ? noErr : (uint32_t)paramErr);
}

BRIDGE(b_CDSequenceChangedSourceData)
{
    pthread_mutex_lock(&sequences_lock);
    struct seq_source *src = source_of(A(c, 0));
    if (src) src->changed = 1;
    pthread_mutex_unlock(&sequences_lock);
    R32(c, src ? noErr : (uint32_t)paramErr);
}

BRIDGE(b_CDSequenceSetSourceDataQueue)
{
    pthread_mutex_lock(&sequences_lock);
    struct seq_source *src = source_of(A(c, 0));
    if (src) src->queue = A(c, 1);
    pthread_mutex_unlock(&sequences_lock);
    R32(c, src ? noErr : (uint32_t)paramErr);
}

static int32_t hit_test(struct gcall *c, uint32_t *hit)
{
    struct sequence *s = sequence_of(A(c, 0));
    *hit = 0;
    if (!s || s->compress || !A(c, 1)) return paramErr;
    struct qt_image img;
    uint32_t size = A(c, 2);
    int32_t err = s->vt ? qt_vt_decode(s->vt, g2h(A(c, 1)), size, &img) : qt_decode_frame(s->desc, g2h(A(c, 1)), size, &img);
    if (err) return err;
    int v = (int16_t)A(c, 3), h = (int16_t)(A(c, 3) >> 16);
    if (h >= 0 && v >= 0 && h < img.width && v < img.height)
        *hit = img.argb[(size_t)v * (size_t)img.row_bytes + 4 * (size_t)h] != 0;
    qt_image_free(&img);
    return noErr;
}

BRIDGE(b_PtInDSequenceData)
{
    uint32_t hit;
    int32_t err = hit_test(c, &hit);
    if (A(c, 4)) gw8(A(c, 4), (uint8_t)hit);
    R32(c, (uint32_t)err);
}

BRIDGE(b_HitTestDSequenceData)
{
    uint32_t hit;
    int32_t err = hit_test(c, &hit);
    if (A(c, 4)) gw32(A(c, 4), hit);
    R32(c, (uint32_t)err);
}

BRIDGE(b_ICMSequenceSetInfo)
{
    struct sequence *s = seq_or_err(c, -1);
    if (!s) return;
    uint32_t which = A(c, 1), data = A(c, 2), size = A(c, 3);
    if (!data || (which != QT_FOURCC('t', 'w', 'e', 'i') && which != QT_FOURCC('t', 'n', 'a', 'm') &&
                  which != QT_FOURCC('p', 'u', 'n', 't'))) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (which == QT_FOURCC('p', 'u', 'n', 't')) {
        if (s->punt) s32_handle_dispose(s->punt);
        uint32_t h = gr32(data);
        s->punt = h ? qt_handle_from(qt_handle_data(h), s32_handle_size(h)) : 0;
    } else if (size < 4) {
        R32(c, (uint32_t)paramErr);
    } else if (which == QT_FOURCC('t', 'w', 'e', 'i')) {
        s->weight = gr32(data);
    } else {
        s->task_name = gr32(data);
    }
}

BRIDGE(b_ICMSequenceGetInfo)
{
    struct sequence *s = seq_or_err(c, -1);
    if (!s) return;
    uint32_t which = A(c, 1), data = A(c, 2);
    if (!data) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (which == QT_FOURCC('t', 'w', 'e', 'i')) gw32(data, s->weight);
    else if (which == QT_FOURCC('t', 'n', 'a', 'm')) gw32(data, s->task_name);
    else if (which == QT_FOURCC('p', 'u', 'n', 't'))
        gw32(data, s->punt ? qt_handle_from(qt_handle_data(s->punt), s32_handle_size(s->punt)) : 0);
    else R32(c, (uint32_t)paramErr);
}

BRIDGE(b_ICMSequenceGetChainMember)
{
    struct sequence *s = seq_or_err(c, -1);
    if (!A(c, 1)) return;
    int32_t which = (int32_t)A(c, 2);
    gw32(A(c, 1), s && (which == 0 || which == 3) ? s->id : 0);
}

BRIDGE(b_ICMSequenceNoErr) { seq_or_err(c, -1); }

static void decompress_complete(struct gcall *c)
{
    uint32_t record = A(c, 3);
    if (record && gr32(record)) {
        uint32_t args[3] = {(uint32_t)(int32_t)(int16_t)A(c, 1), (uint32_t)(int32_t)(int16_t)A(c, 2), gr32(record + 4)};
        cpu_call(gr32(record), args, 3);
    }
}

BRIDGE(b_ICMDecompressComplete) { decompress_complete(c); }

BRIDGE(b_ICMDecompressCompleteS)
{
    decompress_complete(c);
    R32(c, noErr);
}

BRIDGE(b_SetDSequenceNonScheduledDisplayTime)
{
    struct sequence *s = seq_or_err(c, 0);
    if (!s) return;
    s->ns_time = (int64_t)AQ(c, 1);
    s->ns_scale = (int32_t)A(c, 3);
}

BRIDGE(b_GetDSequenceNonScheduledDisplayTime)
{
    struct sequence *s = seq_or_err(c, 0);
    if (A(c, 1)) gw64(A(c, 1), s ? (uint64_t)s->ns_time : 0);
    if (A(c, 2)) gw32(A(c, 2), s ? (uint32_t)s->ns_scale : 0);
}

BRIDGE(b_SetDSequenceNonScheduledDisplayDirection)
{
    struct sequence *s = seq_or_err(c, 0);
    if (s) s->ns_direction = (int32_t)A(c, 1);
}

BRIDGE(b_GetDSequenceNonScheduledDisplayDirection)
{
    struct sequence *s = seq_or_err(c, 0);
    if (A(c, 1)) gw32(A(c, 1), s ? (uint32_t)s->ns_direction : 0);
}

BRIDGE(b_GetDSequenceScreenBuffer)
{
    if (A(c, 1)) gw32(A(c, 1), 0);
    R32(c, (uint32_t)paramErr);
}

uint32_t qt_codec_max_size(uint32_t type, int width, int height, int depth)
{
    struct codec *k = qt_codec_lookup(type, 0);
    return k ? max_size(k, width, height, depth) : 0;
}

static const struct bridge_def defs[] = {
    BFN("_GetCSequenceFrameNumber", b_GetCSequenceFrameNumber),
    BFN("_SetCSequenceDataRateParams", b_SetCSequenceDataRateParams),
    BFN("_GetCSequenceDataRateParams", b_GetCSequenceDataRateParams),
    BFN("_GetCSequenceMaxCompressionSize", b_GetCSequenceMaxCompressionSize),
    BFN("_SetCSequenceFlushProc", b_SetCSequenceFlushProc),
    BFN("_SetCSequencePrev", b_SetCSequencePrev),
    BFN("_SetSequenceProgressProc", b_SetSequenceProgressProc),
    BFN("_SetCSequencePreferredPacketSize", b_SetCSequencePreferredPacketSize),
    BFN("_ReplaceDSequenceImageDescription", b_ReplaceDSequenceImageDescription),
    BFN("_CDSequenceEquivalentImageDescription", b_CDSequenceEquivalentImageDescription),
    BFN("_CDSequenceEquivalentImageDescriptionS", b_CDSequenceEquivalentImageDescriptionS),
    BFN("_CDSequenceSetTimeBase", b_CDSequenceSetTimeBase),
    BFN("_CDSequenceNewMemory", b_CDSequenceNewMemory),
    BFN("_CDSequenceDisposeMemory", b_CDSequenceDisposeMemory),
    BFN("_CDSequenceNewDataSource", b_CDSequenceNewDataSource),
    BFN("_CDSequenceGetDataSource", b_CDSequenceGetDataSource),
    BFN("_CDSequenceDisposeDataSource", b_CDSequenceDisposeDataSource),
    BFN("_CDSequenceSetSourceData", b_CDSequenceSetSourceData),
    BFN("_CDSequenceChangedSourceData", b_CDSequenceChangedSourceData),
    BFN("_CDSequenceSetSourceDataQueue", b_CDSequenceSetSourceDataQueue),
    BFN("_PtInDSequenceData", b_PtInDSequenceData),
    BFN("_HitTestDSequenceData", b_HitTestDSequenceData),
    BFN("_ICMSequenceSetInfo", b_ICMSequenceSetInfo),
    BFN("_ICMSequenceGetInfo", b_ICMSequenceGetInfo),
    BFN("_ICMSequenceGetChainMember", b_ICMSequenceGetChainMember),
    BFN("_ICMSequenceLockBits", b_ICMSequenceNoErr),
    BFN("_ICMSequenceUnlockBits", b_ICMSequenceNoErr),
    BFN("_ICMShieldSequenceCursor", b_ICMSequenceNoErr),
    BFN("_ICMDecompressComplete", b_ICMDecompressComplete),
    BFN("_ICMDecompressCompleteS", b_ICMDecompressCompleteS),
    BFN("_SetDSequenceNonScheduledDisplayTime", b_SetDSequenceNonScheduledDisplayTime),
    BFN("_GetDSequenceNonScheduledDisplayTime", b_GetDSequenceNonScheduledDisplayTime),
    BFN("_SetDSequenceNonScheduledDisplayDirection", b_SetDSequenceNonScheduledDisplayDirection),
    BFN("_GetDSequenceNonScheduledDisplayDirection", b_GetDSequenceNonScheduledDisplayDirection),
    BFN("_GetDSequenceScreenBuffer", b_GetDSequenceScreenBuffer),
    BFN("_FindCodec", b_FindCodec),
    BFN("_GetCodecInfo", b_GetCodecInfo),
    BFN("_GetCodecNameList", b_GetCodecNameList),
    BFN("_DisposeCodecNameList", b_DisposeCodecNameList),
    BFN("_GetMaxCompressionSize", b_GetMaxCompressionSize),
    BFN("_GetCompressionTime", b_GetCompressionTime),
    BFN("_GetCompressedImageSize", b_GetCompressedImageSize),
    BFN("_CompressImage", b_CompressImage),
    BFN("_FCompressImage", b_FCompressImage),
    BFN("_DecompressImage", b_DecompressImage),
    BFN("_FDecompressImage", b_FDecompressImage),
    BFN("_AddImageDescriptionExtension", b_AddImageDescriptionExtension),
    BFN("_GetImageDescriptionExtension", b_GetImageDescriptionExtension),
    BFN("_CountImageDescriptionExtensionType", b_CountImageDescriptionExtensionType),
    BFN("_RemoveImageDescriptionExtension", b_RemoveImageDescriptionExtension),
    BFN("_GetNextImageDescriptionExtensionType", b_GetNextImageDescriptionExtensionType),
    BFN("_GetImageDescriptionCTable", b_GetImageDescriptionCTable),
    BFN("_SetImageDescriptionCTable", b_SetImageDescriptionCTable),
    BFN("_ICMImageDescriptionGetPropertyInfo", b_ICMImageDescriptionGetPropertyInfo),
    BFN("_ICMImageDescriptionGetProperty", b_ICMImageDescriptionGetProperty),
    BFN("_ICMImageDescriptionSetProperty", b_ICMImageDescriptionSetProperty),
    BFN("_CompressSequenceBegin", b_CompressSequenceBegin),
    BFN("_CompressSequenceFrame", b_CompressSequenceFrame),
    BFN("_DecompressSequenceBegin", b_DecompressSequenceBegin),
    BFN("_DecompressSequenceBeginS", b_DecompressSequenceBeginS),
    BFN("_DecompressSequenceFrame", b_DecompressSequenceFrame),
    BFN("_DecompressSequenceFrameS", b_DecompressSequenceFrameS),
    BFN("_DecompressSequenceFrameWhen", b_DecompressSequenceFrameWhen),
    BFN("_CDSequenceEnd", b_CDSequenceEnd),
    BFN("_CDSequenceBusy", b_CDSequenceBusy),
    BFN("_CDSequenceInvalidate", b_CDSequenceNoOp),
    BFN("_CDSequenceFlush", b_CDSequenceNoOp),
    BFN("_SetDSequenceMatrix", b_SetDSequenceMatrix),
    BFN("_GetDSequenceMatrix", b_GetDSequenceMatrix),
    BFN("_SetDSequenceAccuracy", b_SetDSequenceAccuracy),
    BFN("_SetDSequenceFlags", b_SetDSequenceFlags),
    BFN("_SetDSequenceSrcRect", b_SetDSequenceSrcRect),
    BFN("_SetDSequenceMask", b_SetDSequenceMask),
    BFN("_SetDSequenceTransferMode", b_SetDSequenceTransferMode),
    BFN("_SetDSequenceMatte", b_SetDSequenceMatte),
    BFN("_SetDSequenceTimeCode", b_CDSequenceNoOp),
    BFN("_SetDSequenceDataProc", b_SetDSequenceDataProc),
    BFN("_SetCSequenceQuality", b_SetCSequenceQuality),
    BFN("_SetCSequenceKeyFrameRate", b_SetCSequenceKeyFrameRate),
    BFN("_GetCSequenceKeyFrameRate", b_GetCSequenceKeyFrameRate),
    BFN("_SetCSequenceFrameNumber", b_SetCSequenceFrameNumber),
    BFN("_GetDSequenceImageBuffer", b_GetSequenceBuffer),
    BFN("_GetCSequencePrevBuffer", b_GetSequenceBuffer),
};

void qt_codecs_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
