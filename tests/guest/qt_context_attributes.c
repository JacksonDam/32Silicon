// The images of a visual context follow its attributes when a program replaces or removes them.
#include <CoreVideo/CoreVideo.h>
#include <stdio.h>
#include "qt_decls.h"
#include "audio_check.h"

extern OSStatus QTVisualContextSetAttribute(QTVisualContextRef context, CFStringRef key, CFTypeRef value);
extern OSStatus QTVisualContextGetAttribute(QTVisualContextRef context, CFStringRef key, CFTypeRef *value);
extern const CFStringRef kQTVisualContextTargetDimensionsKey, kQTVisualContextTargetDimensions_WidthKey, kQTVisualContextTargetDimensions_HeightKey;

static const unsigned char colors[2][4] = {{0xFF, 0xFF, 0, 0}, {0xFF, 0, 0, 0xFF}};
static Movie movie;
static QTVisualContextRef context;

static void put(CFMutableDictionaryRef d, CFStringRef key, int value)
{
    if (!value) return;
    CFNumberRef number = CFNumberCreate(NULL, kCFNumberIntType, &value);
    CFDictionarySetValue(d, key, number);
    CFRelease(number);
}

static CFMutableDictionaryRef dictionary(void)
{
    return CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
}

static CFDictionaryRef pixels(OSType format, int width, int height)
{
    CFMutableDictionaryRef d = dictionary();
    put(d, kCVPixelBufferPixelFormatTypeKey, (int)format);
    put(d, kCVPixelBufferWidthKey, width);
    put(d, kCVPixelBufferHeightKey, height);
    return d;
}

static CFDictionaryRef target(int width, int height)
{
    CFMutableDictionaryRef d = dictionary();
    put(d, kQTVisualContextTargetDimensions_WidthKey, width);
    put(d, kQTVisualContextTargetDimensions_HeightKey, height);
    return d;
}

static void set(const char *name, CFStringRef key, CFDictionaryRef value)
{
    static int turn;
    CFTypeRef now = NULL;
    CVImageBufferRef image = NULL;
    OSStatus status = QTVisualContextSetAttribute(context, key, value);
    QTVisualContextGetAttribute(context, key, &now);
    SetMovieTimeValue(movie, 30 * (++turn & 1));
    MoviesTask(movie, 0);
    QTVisualContextTask(context);
    if (QTVisualContextIsNewImageAvailable(context, NULL)) QTVisualContextCopyImageForTime(context, NULL, NULL, &image);
    printf("%s: %d, attribute %d, ", name, (int)status, now != NULL);
    if (image) {
        OSType f = CVPixelBufferGetPixelFormatType(image);
        printf("%lux%lu %s\n", (unsigned long)CVPixelBufferGetWidth(image), (unsigned long)CVPixelBufferGetHeight(image),
               f == 'BGRA' ? "BGRA" : f == '2vuy' ? "2vuy" : f == 32 ? "ARGB" : "another format");
        CVBufferRelease(image);
    } else {
        printf("no image\n");
    }
    if (now) CFRelease(now);
    if (value) CFRelease(value);
}

int main(void)
{
    if (!audio_check_muted()) return 1;
    EnterMovies();
    movie = qt_color_movie(64, 32, colors, 2, 30);
    OSStatus made = QTPixelBufferContextCreate(NULL, NULL, &context), attached = SetMovieVisualContext(movie, context);
    printf("context %d %d\n", (int)made, (int)attached);
    set("BGRA of 128x72", kQTVisualContextPixelBufferAttributesKey, pixels('BGRA', 128, 72));
    set("2vuy without a size", kQTVisualContextPixelBufferAttributesKey, pixels('2vuy', 0, 0));
    set("48x16 without a format", kQTVisualContextPixelBufferAttributesKey, pixels(0, 48, 16));
    set("removed", kQTVisualContextPixelBufferAttributesKey, NULL);
    set("rows too long", kQTVisualContextPixelBufferAttributesKey, pixels('BGRA', 0x20000001, 4));
    set("rows of nothing", kQTVisualContextPixelBufferAttributesKey, pixels('2vuy', 0x40000000, 4));
    set("removed", kQTVisualContextPixelBufferAttributesKey, NULL);
    set("target too long", kQTVisualContextTargetDimensionsKey, target(0x20000001, 4));
    set("removed", kQTVisualContextTargetDimensionsKey, NULL);
    SetMovieVisualContext(movie, NULL);
    QTVisualContextRelease(context);
    DisposeMovie(movie);
    ExitMovies();
    return 0;
}
