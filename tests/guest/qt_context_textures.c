// framework: OpenGL
// A film through an OpenGL texture context: every image has the asked size and its colour, whatever stays bound.
#include <CoreVideo/CoreVideo.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <stdio.h>
#include <string.h>
#include "qt_decls.h"
#include "audio_check.h"

extern OSStatus QTOpenGLTextureContextCreate(CFAllocatorRef allocator, CGLContextObj context, CGLPixelFormatObj format, CFDictionaryRef attributes,
                                             QTVisualContextRef *made);

static const unsigned char colors[3][4] = {{0xFF, 0xFF, 0, 0}, {0xFF, 0, 0, 0xFF}, {0xFF, 0, 0xFF, 0}};
static CGLPixelFormatObj format;
static CGLContextObj gl;

static void put(CFMutableDictionaryRef d, CFStringRef key, int value)
{
    if (!value) return;
    CFNumberRef number = CFNumberCreate(NULL, kCFNumberIntType, &value);
    CFDictionarySetValue(d, key, number);
    CFRelease(number);
}

static int channel(int value) { return value < 8 ? 0 : value > 247 ? 1 : 9; }

static void film(Movie movie, const char *name, OSType type, int width, int height, int frames)
{
    static unsigned char out[128 * 72 * 4];
    CFMutableDictionaryRef pixels = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    put(pixels, kCVPixelBufferPixelFormatTypeKey, (int)type);
    put(pixels, kCVPixelBufferWidthKey, width);
    put(pixels, kCVPixelBufferHeightKey, height);
    const void *key = kQTVisualContextPixelBufferAttributesKey, *value = pixels;
    CFDictionaryRef attributes = CFDictionaryCreate(NULL, &key, &value, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    QTVisualContextRef context = NULL;
    OSStatus made = QTOpenGLTextureContextCreate(NULL, gl, format, attributes, &context);
    printf("%s: %d %d", name, (int)made, (int)SetMovieVisualContext(movie, context));
    for (int k = 0; k < frames; ++k) {
        CVImageBufferRef image = NULL;
        GLint w = 0, h = 0;
        SetMovieTimeValue(movie, 30 * ((k + 1) % 3));
        MoviesTask(movie, 0);
        QTVisualContextTask(context);
        QTVisualContextCopyImageForTime(context, NULL, NULL, &image);
        if (!image) {
            printf(", none");
            continue;
        }
        GLenum target = CVOpenGLTextureGetTarget(image);
        glBindTexture(target, CVOpenGLTextureGetName(image));
        glGetTexLevelParameteriv(target, 0, GL_TEXTURE_WIDTH, &w);
        glGetTexLevelParameteriv(target, 0, GL_TEXTURE_HEIGHT, &h);
        memset(out, 100, sizeof(out));
        if (w > 0 && w <= 128 && h > 0 && h <= 72) glGetTexImage(target, 0, GL_RGBA, GL_UNSIGNED_BYTE, out);
        const unsigned char *last = out + (w > 0 && h > 0 ? (w * h - 1) * 4 : 0);
        if (!k) printf(", %dx%d", (int)w, (int)h);
        printf(", %d%d%d %d%d%d", channel(out[0]), channel(out[1]), channel(out[2]), channel(last[0]), channel(last[1]), channel(last[2]));
        CVBufferRelease(image);
        QTVisualContextTask(context);
    }
    printf("\n");
    SetMovieVisualContext(movie, NULL);
    QTVisualContextRelease(context);
    CFRelease(attributes);
    CFRelease(pixels);
}

int main(void)
{
    if (!audio_check_muted()) return 1;
    CGLPixelFormatAttribute attributes[] = {kCGLPFAColorSize, 24, 0};
    GLint n = 0;
    CGLChoosePixelFormat(attributes, &format, &n);
    CGLCreateContext(format, NULL, &gl);
    printf("context %d\n", CGLSetCurrentContext(gl) == kCGLNoError);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    EnterMovies();
    Movie movie = qt_color_movie(64, 32, colors, 3, 30);
    film(movie, "any", 0, 0, 0, 6);
    film(movie, "any of 128x72", 0, 128, 72, 1);
    film(movie, "BGRA", 'BGRA', 0, 0, 1);
    film(movie, "BGRA of 62x30", 'BGRA', 62, 30, 1);
    film(movie, "24-bit RGB", 24, 0, 0, 1);
    film(movie, "24-bit RGB of 126x70", 24, 126, 70, 1);
    film(movie, "2vuy", '2vuy', 0, 0, 6);
    printf("error %x\n", glGetError());
    DisposeMovie(movie);
    ExitMovies();
    CGLSetCurrentContext(NULL);
    CGLDestroyContext(gl);
    CGLDestroyPixelFormat(format);
    return 0;
}
