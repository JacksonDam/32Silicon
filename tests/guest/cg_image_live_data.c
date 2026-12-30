// framework: ApplicationServices
/* An image reads its provider's memory whenever it is drawn: a game makes one image of its picture and draws it after each change. */
#include <ApplicationServices/ApplicationServices.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { W = 320, H = 200 };
static unsigned out[W * H];

static void fill(unsigned *pixels, unsigned value)
{
    int k;
    for (k = 0; k < W * H; ++k) pixels[k] = value;
}

static void draw(const char *label, CGImageRef image, CGColorSpaceRef space, double scale)
{
    memset(out, 0, sizeof(out));
    CGContextRef context = CGBitmapContextCreate(out, W, H, 8, W * 4, space, kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Host);
    CGContextDrawImage(context, CGRectMake(0, 0, W * scale, H * scale), image);
    printf("%s: %08x\n", label, out[(H - 10) * W + 10]);
    CGContextRelease(context);
}

static void released(void *info, const void *data, size_t size)
{
    printf("released %lu bytes at the %s address\n", (unsigned long)size, data == *(void **)info ? "same" : "other");
}

static void check(const char *label, size_t size)
{
    unsigned *pixels = calloc(1, W * H * 4);
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGBitmapInfo info = kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Host;
    CGDataProviderRef provider = CGDataProviderCreateWithData(&pixels, pixels, size, released);
    CGImageRef image = CGImageCreate(W, H, 8, 32, W * 4, space, info, provider, NULL, false, kCGRenderingIntentDefault);
    CGContextRef into = CGBitmapContextCreate(pixels, W, H, 8, W * 4, space, info);
    printf("%s\n", label);
    draw("empty", image, space, 1);
    fill(pixels, 0xff102030);
    draw("written", image, space, 1);
    CGContextSetRGBFillColor(into, 1, 0, 0, 1);
    CGContextFillRect(into, CGRectMake(0, 0, W, H));
    draw("painted", image, space, 1);
    fill(pixels, 0xff405060);
    draw("smaller", image, space, .5);
    CGDataProviderRelease(provider);
    CGContextRelease(into);
    CGImageRelease(image);
    CGColorSpaceRelease(space);
    free(pixels);
}

static void parts(void)
{
    unsigned *pixels = calloc(1, W * H * 4);
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGBitmapInfo info = kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Host;
    CGDataProviderRef provider = CGDataProviderCreateWithData(&pixels, pixels, W * H * 4, released);
    CGImageRef image = CGImageCreate(W, H, 8, 32, W * 4, space, info, provider, NULL, false, kCGRenderingIntentDefault);
    CGImageRef part = CGImageCreateWithImageInRect(image, CGRectMake(0, H / 2, W, H / 2)), copy = CGImageCreateCopy(image);
    int k;
    printf("parts\n");
    draw("lower half", part, space, 1);
    for (k = 0; k < W * H / 2; ++k) pixels[k] = 0xff00ff00;
    draw("other half written", part, space, 1);
    for (; k < W * H; ++k) pixels[k] = 0xff0000ff;
    draw("written", part, space, 1);
    draw("copy", copy, space, 1);
    printf("same provider: %d\n", CGImageGetDataProvider(image) == provider);
    CFDataRef data = CGDataProviderCopyData(provider);
    printf("data: %d bytes, %08x to %08x\n", (int)CFDataGetLength(data), *(unsigned *)CFDataGetBytePtr(data),
           ((unsigned *)CFDataGetBytePtr(data))[W * H - 1]);
    CFRelease(data);
    CGImageRelease(copy);
    CGDataProviderRelease(provider);
    CGImageRelease(image);
    printf("the part is left\n");
    fill(pixels, 0xffffff00);
    draw("written", part, space, 1);
    CGImageRelease(part);
    CGColorSpaceRelease(space);
    free(pixels);
}

static unsigned first_of(CGImageRef image, unsigned *last)
{
    CFDataRef data = CGDataProviderCopyData(CGImageGetDataProvider(image));
    unsigned count = CFDataGetLength(data) / 4, first = *(unsigned *)CFDataGetBytePtr(data);
    *last = ((unsigned *)CFDataGetBytePtr(data))[count - 1];
    printf("%u pixels, ", count);
    CFRelease(data);
    return first;
}

static void number(unsigned *pixels, unsigned value)
{
    int k;
    for (k = 0; k < W * H; ++k) pixels[k] = value + k;
}

/* The provider of a copy is the image's; that of a part has the image's rows from the part's first pixel to its last. */
static void providers(const char *label, CGBitmapInfo info)
{
    unsigned *pixels = calloc(1, W * H * 4), first, last, k;
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGDataProviderRef provider = CGDataProviderCreateWithData(NULL, pixels, W * H * 4, NULL);
    CGImageRef image = CGImageCreate(W, H, 8, 32, W * 4, space, info, provider, NULL, false, kCGRenderingIntentDefault);
    printf("%s\n", label);
    number(pixels, 0xff000000);
    draw("drawn", image, space, 1);
    CGImageRef copy = CGImageCreateCopy(image), part = CGImageCreateWithImageInRect(image, CGRectMake(10, 5, 100, 50));
    CGImageRef inner = CGImageCreateWithImageInRect(part, CGRectMake(1, 1, 20, 20)), again = CGImageCreateCopy(part);
    CGImageRef images[] = {copy, part, inner, again};
    static const char *names[] = {"copy", "part", "part of the part", "copy of the part"};
    number(pixels, 0xaa000000);
    for (k = 0; k < 4; ++k) {
        printf("%s: %d x %d, ", names[k], (int)CGImageGetWidth(images[k]), (int)CGImageGetHeight(images[k]));
        first = first_of(images[k], &last);
        printf("%08x to %08x, the program's provider %d, the part's %d\n", first, last, CGImageGetDataProvider(images[k]) == provider,
               CGImageGetDataProvider(images[k]) == CGImageGetDataProvider(part));
    }
    CGDataProviderRef kept = CGDataProviderRetain(CGImageGetDataProvider(inner));
    for (k = 0; k < 4; ++k) CGImageRelease(images[k]);
    CGImageRelease(image);
    CGDataProviderRelease(provider);
    number(pixels, 0xbb000000);
    CFDataRef data = CGDataProviderCopyData(kept);
    printf("the inner part's provider is left: %08x\n", *(unsigned *)CFDataGetBytePtr(data));
    CFRelease(data);
    CGDataProviderRelease(kept);
    CGColorSpaceRelease(space);
    free(pixels);
}

static void nothing(void)
{
    unsigned *pixels = calloc(1, W * H * 4);
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGBitmapInfo info = kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Host;
    CGDataProviderRef provider = CGDataProviderCreateWithData(NULL, pixels, W * H * 4, NULL);
    CGImageRef image = CGImageCreate(W, H, 8, 32, W * 4, space, info, provider, NULL, false, kCGRenderingIntentDefault);
    CGContextRef context = CGBitmapContextCreate(NULL, 20, 20, 8, 80, space, info);
    CGImageRef plain = CGBitmapContextCreateImage(context);
    CGRect apart = CGRectIntersection(CGRectMake(0, 0, 10, 10), CGRectMake(40, 40, 10, 10));
    printf("the part in two rectangles that do not meet: %d, of a context's image: %d\n", CGImageCreateWithImageInRect(image, apart) != NULL,
           CGImageCreateWithImageInRect(plain, apart) != NULL);
    printf("an empty part: %d, one outside: %d\n", CGImageCreateWithImageInRect(image, CGRectZero) != NULL,
           CGImageCreateWithImageInRect(image, CGRectMake(W, H, 5, 5)) != NULL);
    CGImageRelease(plain);
    CGContextRelease(context);
    CGImageRelease(image);
    CGDataProviderRelease(provider);
    CGColorSpaceRelease(space);
    free(pixels);
}

/* The rows that cast the shadow are not those inside the clip. */
static void shadows(void)
{
    static const struct {
        const char *name;
        CGRect clip, at;
        CGSize offset;
    } cases[] = {
        {"the shadow of an image beside the clip", {{0, 0}, {W, H}}, {{-W - 50, 0}, {W, H}}, {W + 50, 0}},
        {"the shadow of its upper half", {{0, 0}, {W, 20}}, {{0, 0}, {W, H}}, {0, -H / 2}},
    };
    unsigned *pixels = calloc(1, W * H * 4), k;
    CGFloat parts[] = {1, 0, 0, 1};
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGColorRef red = CGColorCreate(space, parts);
    for (k = 0; k < 2; ++k) {
        memset(pixels, 0, W * H * 4);
        CGDataProviderRef provider = CGDataProviderCreateWithData(NULL, pixels, W * H * 4, NULL);
        CGImageRef image = CGImageCreate(W, H, 8, 32, W * 4, space, kCGImageAlphaPremultipliedLast, provider, NULL, false, kCGRenderingIntentDefault);
        draw("clear", image, space, 1);
        memset(pixels, 0xff, W * H / 2 * 4);
        memset(out, 0, sizeof(out));
        CGContextRef context = CGBitmapContextCreate(out, W, H, 8, W * 4, space, kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Host);
        CGContextClipToRect(context, cases[k].clip);
        CGContextSetShadowWithColor(context, cases[k].offset, 0, red);
        CGContextDrawImage(context, cases[k].at, image);
        CGContextRelease(context);
        printf("%s: %08x %08x\n", cases[k].name, out[W * 10 + 100], out[W * (H - 10) + 100]);
        CGImageRelease(image);
        CGDataProviderRelease(provider);
    }
    CGColorRelease(red);
    CGColorSpaceRelease(space);
    free(pixels);
}

static void mask(void)
{
    unsigned char *bits = malloc(W * H);
    memset(bits, 255, W * H);
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGDataProviderRef provider = CGDataProviderCreateWithData(NULL, bits, W * H, NULL);
    CGImageRef image = CGImageMaskCreate(W, H, 8, 8, W, provider, NULL, false);
    printf("a mask\n");
    draw("closed", image, space, 1);
    memset(bits, 0, W * H);
    draw("open", image, space, 1);
    CGContextRef context = CGBitmapContextCreate(out, W, H, 8, W * 4, space, kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Host);
    CGContextClipToMask(context, CGRectMake(0, 0, W, H), image);
    CGContextSetRGBFillColor(context, 0, 1, 0, 1);
    CGContextFillRect(context, CGRectMake(0, 0, W, H));
    CGContextRelease(context);
    printf("filled through it: %08x\n", out[W * 20 + 20]);
    CGImageRelease(image);
    CGDataProviderRelease(provider);
    CGColorSpaceRelease(space);
    free(bits);
}

/* Pixels that have to be converted for the context, in memory the program frees itself. */
static void formats(void)
{
    static const struct {
        const char *name;
        int depth, pixel, space;
        CGBitmapInfo info;
    } formats[] = {
        {"other byte order", 8, 32, 0, kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Big},
        {"alpha last", 8, 32, 0, kCGImageAlphaPremultipliedLast},
        {"no alpha", 8, 32, 0, kCGImageAlphaNoneSkipFirst | kCGBitmapByteOrder32Host},
        {"straight alpha", 8, 32, 0, kCGImageAlphaFirst | kCGBitmapByteOrder32Host},
        {"another colour space", 8, 32, 1, kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Host},
        {"24 bits", 8, 24, 0, kCGImageAlphaNone},
        {"15 bits", 5, 16, 0, kCGImageAlphaNoneSkipFirst | kCGBitmapByteOrder16Host},
        {"gray", 8, 8, 2, kCGImageAlphaNone},
    };
    static const unsigned char values[] = {0x11, 0xff, 0x33, 0xee};
    CGColorSpaceRef spaces[] = {CGColorSpaceCreateDeviceRGB(), CGColorSpaceCreateWithName(kCGColorSpaceGenericRGB), CGColorSpaceCreateDeviceGray()};
    unsigned k, n;
    for (k = 0; k < sizeof(formats) / sizeof(*formats); ++k) {
        size_t row = W * formats[k].pixel / 8;
        unsigned char *bytes = malloc(row * H);
        CGDataProviderRef provider = CGDataProviderCreateWithData(NULL, bytes, row * H, NULL);
        CGImageRef image = CGImageCreate(W, H, formats[k].depth, formats[k].pixel, row, spaces[formats[k].space], formats[k].info, provider, NULL,
                                         false, kCGRenderingIntentDefault);
        CGContextRef context = CGBitmapContextCreate(out, W, H, 8, W * 4, spaces[0], kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Host);
        unsigned last = 0, seen = 0;
        for (n = 0; n < sizeof(values); ++n) {
            memset(bytes, values[n], row * H);
            CGContextClearRect(context, CGRectMake(0, 0, W, H));
            CGContextDrawImage(context, CGRectMake(0, 0, W, H), image);
            seen += out[W * 20 + 20] != last;
            last = out[W * 20 + 20];
        }
        printf("%s: %u of 4 changes seen\n", formats[k].name, seen);
        CGContextRelease(context);
        CGImageRelease(image);
        CGDataProviderRelease(provider);
        free(bytes);
    }
    for (k = 0; k < 3; ++k) CGColorSpaceRelease(spaces[k]);
}

int main(void)
{
    check("the whole size", W * H * 4);
    parts();
    providers("providers", kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Host);
    providers("providers, alpha last", kCGImageAlphaPremultipliedLast);
    nothing();
    shadows();
    mask();
    formats();
#ifdef __i386__
    check("a size of one byte per pixel", W * H);
#endif
    return 0;
}
