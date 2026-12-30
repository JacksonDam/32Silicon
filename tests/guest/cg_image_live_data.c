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

int main(void)
{
    setbuf(stdout, NULL);
    check("the whole size", W * H * 4);
    parts();
    mask();
#ifdef __i386__
    check("a size of one byte per pixel", W * H);
#endif
    return 0;
}
