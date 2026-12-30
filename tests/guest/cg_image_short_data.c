// framework: ApplicationServices
/* An image whose data is said to be smaller than its rows: Scrabble gives width x height for pixels of four bytes. */
#include <ApplicationServices/ApplicationServices.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int released;

static void release(void *info, const void *data, size_t size)
{
    (void)data;
    printf("released %s, %lu bytes\n", (char *)info, (unsigned long)size);
    ++released;
}

int main(void)
{
    enum { W = 40, H = 30 };
    unsigned *pixels = malloc(W * H * 4), out[W * H];
    int k, wrong = 0;
    for (k = 0; k < W * H; ++k) pixels[k] = 0xff000000u | (unsigned)(k * 2654435761u >> 8);
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGBitmapInfo info = kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little;
    CGDataProviderRef provider = CGDataProviderCreateWithData("pixels", pixels, W * H, release);
    CGImageRef image = CGImageCreate(W, H, 8, 32, W * 4, space, info, provider, NULL, false, kCGRenderingIntentDefault);
    printf("image %s\n", image ? "made" : "refused");
    CGDataProviderRelease(provider);
    printf("released %d times while the image lives\n", released);
    memset(out, 0, sizeof(out));
    CGContextRef context = CGBitmapContextCreate(out, W, H, 8, W * 4, space, info);
    CGContextDrawImage(context, CGRectMake(0, 0, W, H), image);
    for (k = 0; k < W * H; ++k) wrong += out[k] != pixels[k];
    printf("%d pixels differ\n", wrong);
    CGImageRelease(image);
    printf("released %d times after it\n", released);
    CGContextRelease(context);
    CGColorSpaceRelease(space);
    free(pixels);
    return 0;
}
