// framework: OpenGL
// A film keeps its visual context: the program lets go of it as soon as it is attached and asks the film for it at every frame.
#include <CoreVideo/CoreVideo.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <stdio.h>
#include <stdlib.h>
#include "qt_decls.h"
#include "audio_check.h"

extern OSStatus GetMovieVisualContext(Movie movie, QTVisualContextRef *visualContext);
extern void SetMovieGWorld(Movie movie, CGrafPtr port, GDHandle gdh);
extern OSStatus QTOpenGLTextureContextCreate(CFAllocatorRef allocator, CGLContextObj context, CGLPixelFormatObj format, CFDictionaryRef attributes,
                                             QTVisualContextRef *made);

static const unsigned char colors[3][4] = {{0xFF, 0xFF, 0, 0}, {0xFF, 0, 0, 0xFF}, {0xFF, 0, 0xFF, 0}};
static const unsigned char packed[3][4] = {{90, 81, 240, 81}, {240, 41, 110, 41}, {54, 145, 34, 145}};

static QTVisualContextRef pixels(void)
{
    int format = '2vuy';
    const void *key = kCVPixelBufferPixelFormatTypeKey, *value = CFNumberCreate(NULL, kCFNumberIntType, &format);
    CFDictionaryRef buffers = CFDictionaryCreate(NULL, &key, &value, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    key = kQTVisualContextPixelBufferAttributesKey, value = buffers;
    CFDictionaryRef attributes = CFDictionaryCreate(NULL, &key, &value, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    QTVisualContextRef context = NULL;
    QTPixelBufferContextCreate(NULL, attributes, &context);
    return context;
}

static CVImageBufferRef frame(Movie movie, int k)
{
    QTVisualContextRef context = NULL;
    CVImageBufferRef image = NULL;
    GetMovieVisualContext(movie, &context);
    SetMovieTimeValue(movie, 30 * k);
    for (int tries = 0; tries < 3 && !QTVisualContextIsNewImageAvailable(context, NULL); ++tries) MoviesTask(NULL, 0);
    OSStatus copied = QTVisualContextCopyImageForTime(context, NULL, NULL, &image);
    printf(" %d", (int)copied);
    return image;
}

int main(void)
{
    if (!audio_check_muted()) return 1;
    EnterMovies();
    Movie movie = qt_color_movie(64, 32, colors, 3, 30);
    QTVisualContextRef context = pixels(), other = pixels(), now = NULL;
    SetMovieVisualContext(movie, context);
    QTVisualContextRelease(context);
    printf("pixel buffers:");
    for (int k = 0; k < 3; ++k) {
        CVImageBufferRef image = frame(movie, k);
        int right = 0;
        if (image && !CVPixelBufferLockBaseAddress(image, 0)) {
            const unsigned char *p = CVPixelBufferGetBaseAddress(image);
            right = p != NULL;
            for (int i = 0; p && i < 4; ++i) right &= abs(p[i] - packed[k][i]) < 4;
            CVPixelBufferUnlockBaseAddress(image, 0);
        }
        CVPixelBufferRelease(image);
        printf(" %s", right ? "right" : "wrong");
    }
    printf("\nsame context %d %d\n", (int)GetMovieVisualContext(movie, &now), now == context);

    CFIndex alone = CFGetRetainCount(other);
    SetMovieVisualContext(movie, other);
    printf("kept %d", CFGetRetainCount(other) > alone);
    SetMovieVisualContext(movie, NULL);
    printf(", let go %d", CFGetRetainCount(other) == alone);
    SetMovieVisualContext(movie, other);
    SetMovieVisualContext(movie, other);
    SetMovieGWorld(movie, NULL, NULL);
    printf(", for a graphics world %d", CFGetRetainCount(other) == alone);
    SetMovieVisualContext(movie, other);
    DisposeMovie(movie);
    printf(", with the film %d\n", CFGetRetainCount(other) == alone);
    QTVisualContextRelease(other);

    CGLPixelFormatAttribute attributes[] = {kCGLPFAColorSize, 24, 0};
    CGLPixelFormatObj format;
    CGLContextObj gl;
    GLint n = 0;
    CGLChoosePixelFormat(attributes, &format, &n);
    CGLCreateContext(format, NULL, &gl);
    CGLSetCurrentContext(gl);
    movie = qt_color_movie(64, 32, colors, 3, 30);
    QTOpenGLTextureContextCreate(NULL, gl, format, NULL, &context);
    SetMovieVisualContext(movie, context);
    QTVisualContextRelease(context);
    printf("textures:");
    for (int k = 0; k < 3; ++k) {
        static unsigned char out[64 * 32 * 4];
        CVImageBufferRef image = frame(movie, k);
        if (image) {
            glBindTexture(CVOpenGLTextureGetTarget(image), CVOpenGLTextureGetName(image));
            glGetTexImage(CVOpenGLTextureGetTarget(image), 0, GL_RGBA, GL_UNSIGNED_BYTE, out);
        }
        int right = image != NULL;
        for (int i = 0; i < 3; ++i) right &= abs(out[i] - colors[k][i + 1]) < 4;
        CVOpenGLTextureRelease(image);
        printf(" %s", right ? "right" : "wrong");
    }
    printf(", error %x\n", glGetError());
    CGLSetCurrentContext(NULL);
    CGLDestroyContext(gl);
    CGLDestroyPixelFormat(format);
    DisposeMovie(movie);

    CVImageBufferRef image = (CVImageBufferRef)&image;
    OSStatus none = QTVisualContextCopyImageForTime(NULL, NULL, NULL, &image);
    printf("no context: failed %d, image %s\n", none != noErr, image ? "left over" : "none");
    ExitMovies();
    return 0;
}
