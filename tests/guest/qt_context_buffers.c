// A visual context gives images of the size and pixel format in its pixel buffer attributes, like a Core Video pool.
#include <CoreVideo/CoreVideo.h>
#include <stdio.h>
#include <stdlib.h>
#include "qt_decls.h"
#include "audio_check.h"

static const unsigned char colors[2][4] = {{0xFF, 0xFF, 0, 0}, {0xFF, 0, 0, 0xFF}};

static int near(const unsigned char *p, int a, int b, int c, int d)
{
    const int want[4] = {a, b, c, d};
    for (int k = 0; k < 4; ++k)
        if (want[k] >= 0 && abs(p[k] - want[k]) > 3) return 0;
    return 1;
}

static void ask(Movie movie, const char *name, OSType format, int width, int height)
{
    int f = (int)format;
    const void *keys[3] = {kCVPixelBufferPixelFormatTypeKey, kCVPixelBufferWidthKey, kCVPixelBufferHeightKey};
    const void *values[3] = {CFNumberCreate(NULL, kCFNumberIntType, &f), CFNumberCreate(NULL, kCFNumberIntType, &width),
                             CFNumberCreate(NULL, kCFNumberIntType, &height)};
    CFDictionaryRef pixels = CFDictionaryCreate(NULL, keys, values, width ? 3 : 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    const void *key = kQTVisualContextPixelBufferAttributesKey, *value = pixels;
    CFDictionaryRef attributes = CFDictionaryCreate(NULL, &key, &value, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    QTVisualContextRef context = NULL;
    OSStatus made = QTPixelBufferContextCreate(NULL, attributes, &context), attached = SetMovieVisualContext(movie, context);
    CVImageBufferRef image = NULL;
    SetMovieTimeValue(movie, 30);
    MoviesTask(movie, 0);
    QTVisualContextTask(context);
    QTVisualContextCopyImageForTime(context, NULL, NULL, &image);
    printf("%s: %d %d", name, (int)made, (int)attached);
    if (image) {
        CVPixelBufferLockBaseAddress(image, kCVPixelBufferLock_ReadOnly);
        const unsigned char *p = CVPixelBufferIsPlanar(image) ? CVPixelBufferGetBaseAddressOfPlane(image, 0) : CVPixelBufferGetBaseAddress(image);
        size_t w = CVPixelBufferGetWidth(image), h = CVPixelBufferGetHeight(image);
        const unsigned char *last = p + (h - 1) * (CVPixelBufferIsPlanar(image) ? CVPixelBufferGetBytesPerRowOfPlane(image, 0) : CVPixelBufferGetBytesPerRow(image));
        int blue = format == 'BGRA' ? near(p, 255, 0, 0, 255) && near(last + 4 * (w - 1), 255, 0, 0, 255)
                 : format == 32 ? near(p, 255, 0, 0, 255) && near(last + 4 * (w - 1), 255, 0, 0, 255)
                 : format == '2vuy' ? near(p, 240, 41, 110, 41) && near(last + 2 * (w - 2), 240, 41, 110, 41)
                 : format == 'yuvs' ? near(p, 41, 240, 41, 110) && near(last + 2 * (w - 2), 41, 240, 41, 110)
                 : near(p, 41, 41, -1, -1) && near(last, 41, 41, -1, -1);
        printf(", %lux%lu, format %s, blue %d", (unsigned long)w, (unsigned long)h, CVPixelBufferGetPixelFormatType(image) == format ? "as asked" : "another", blue);
        CVPixelBufferUnlockBaseAddress(image, kCVPixelBufferLock_ReadOnly);
        CVBufferRelease(image);
    }
    printf("\n");
    SetMovieVisualContext(movie, NULL);
    QTVisualContextRelease(context);
}

int main(void)
{
    if (!audio_check_muted()) return 1;
    EnterMovies();
    Movie movie = qt_color_movie(64, 32, colors, 2, 30);
    ask(movie, "BGRA", 'BGRA', 0, 0);
    ask(movie, "BGRA of 128x72", 'BGRA', 128, 72);
    ask(movie, "ARGB of 32x16", 32, 32, 16);
    ask(movie, "2vuy", '2vuy', 0, 0);
    ask(movie, "2vuy of 128x64", '2vuy', 128, 64);
    ask(movie, "yuvs", 'yuvs', 0, 0);
    ask(movie, "y420 of 48x48", 'y420', 48, 48);
    DisposeMovie(movie);
    ExitMovies();
    return 0;
}
