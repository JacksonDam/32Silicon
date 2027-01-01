// framework: OpenGL
// A film is opened and its frames copied while another OpenGL context is current, on the main thread and on a second one
// while the main thread draws: the pictures are right, and the other context stays current and keeps its state.
#include <CoreVideo/CoreVideo.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include "qt_decls.h"
#include "audio_check.h"

extern OSErr EnterMoviesOnThread(UInt32 flags);
extern OSErr ExitMoviesOnThread(void);
extern OSStatus GetMovieVisualContext(Movie movie, QTVisualContextRef *visualContext);
extern OSStatus QTOpenGLTextureContextCreate(CFAllocatorRef allocator, CGLContextObj context, CGLPixelFormatObj format, CFDictionaryRef attributes,
                                             QTVisualContextRef *made);

static const unsigned char colors[3][4] = {{0xFF, 0xFF, 0, 0}, {0xFF, 0, 0, 0xFF}, {0xFF, 0, 0xFF, 0}};
static const unsigned char packed[3][4] = {{90, 81, 240, 81}, {240, 41, 110, 41}, {54, 145, 34, 145}};
static const unsigned char gray[4] = {100, 101, 102, 255};

static CGLPixelFormatObj format;

typedef struct {
    CGLContextObj gl;
    GLuint texture, drawn, frame;
    int fine;
} Other;

static Other other(void)
{
    Other o = {NULL, 0, 0, 0, 1};
    CGLCreateContext(format, NULL, &o.gl);
    CGLSetCurrentContext(o.gl);
    glGenTextures(1, &o.texture);
    glBindTexture(GL_TEXTURE_2D, o.texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, gray);
    glGenTextures(1, &o.drawn);
    glBindTexture(GL_TEXTURE_2D, o.drawn);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glGenFramebuffersEXT(1, &o.frame);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, o.frame);
    glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, o.drawn, 0);
    glBindTexture(GL_TEXTURE_2D, o.texture);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 7);
    return o;
}

static void look(Other *o, int k)
{
    unsigned char pixel[4] = {0}, clear[4] = {0};
    GLint texture = 0, row = 0, frame = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
    glGetIntegerv(GL_UNPACK_ROW_LENGTH, &row);
    glGetIntegerv(GL_FRAMEBUFFER_BINDING_EXT, &frame);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
    glClearColor(k & 1, 0, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glReadPixels(3, 3, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, clear);
    o->fine &= CGLGetCurrentContext() == o->gl && texture == (GLint)o->texture && row == 7 && frame == (GLint)o->frame && !memcmp(pixel, gray, 4) &&
               clear[0] == (k & 1 ? 255 : 0) && clear[2] == 255 && glGetError() == GL_NO_ERROR;
}

static QTVisualContextRef pixels(void)
{
    int type = '2vuy';
    const void *key = kCVPixelBufferPixelFormatTypeKey, *value = CFNumberCreate(NULL, kCFNumberIntType, &type);
    CFDictionaryRef buffers = CFDictionaryCreate(NULL, &key, &value, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    key = kQTVisualContextPixelBufferAttributesKey, value = buffers;
    CFDictionaryRef attributes = CFDictionaryCreate(NULL, &key, &value, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    QTVisualContextRef context = NULL;
    QTPixelBufferContextCreate(NULL, attributes, &context);
    return context;
}

static int right_buffer(CVImageBufferRef image, int k)
{
    int right = image && !CVPixelBufferLockBaseAddress(image, 0);
    const unsigned char *p = right ? CVPixelBufferGetBaseAddress(image) : NULL;
    for (int i = 0; i < 4; ++i) right &= p && abs(p[i] - packed[k][i]) < 4;
    if (p) CVPixelBufferUnlockBaseAddress(image, 0);
    return right;
}

static int right_texture(CVImageBufferRef image, int k, CGLContextObj gl)
{
    static unsigned char read[4096 * 4];
    if (!image) return 0;
    CGLContextObj now = CGLGetCurrentContext();
    CGLSetCurrentContext(gl);
    GLenum target = CVOpenGLTextureGetTarget(image);
    GLint w = 0, h = 0;
    glBindTexture(target, CVOpenGLTextureGetName(image));
    glGetTexLevelParameteriv(target, 0, GL_TEXTURE_WIDTH, &w);
    glGetTexLevelParameteriv(target, 0, GL_TEXTURE_HEIGHT, &h);
    int right = w > 0 && h > 0 && w * h <= 4096;
    if (right) glGetTexImage(target, 0, GL_RGBA, GL_UNSIGNED_BYTE, read);
    for (int i = 0; i < 3; ++i) right &= abs(read[i] - colors[k][i + 1]) < 4;
    right &= glGetError() == GL_NO_ERROR;
    CGLSetCurrentContext(now);
    return right;
}

static void film(const char *label, int textures)
{
    Other o = other();
    CGLContextObj gl = NULL;
    CGLCreateContext(format, NULL, &gl);
    Movie movie = qt_color_movie(64, 32, colors, 3, 30);
    QTVisualContextRef context = NULL;
    if (textures) QTOpenGLTextureContextCreate(NULL, gl, format, NULL, &context);
    else context = pixels();
    SetMovieVisualContext(movie, context);
    QTVisualContextRelease(context);
    look(&o, 0);
    int right = 0;
    for (int k = 0; k < 30; ++k) {
        CVImageBufferRef image = NULL;
        GetMovieVisualContext(movie, &context);
        SetMovieTimeValue(movie, 20 * (k % 3) + 5);
        for (int tries = 0; tries < 3 && !QTVisualContextIsNewImageAvailable(context, NULL); ++tries) MoviesTask(NULL, 0);
        QTVisualContextCopyImageForTime(context, NULL, NULL, &image);
        look(&o, k);
        right += textures ? right_texture(image, k % 3, gl) : right_buffer(image, k % 3);
        CVBufferRelease(image);
        QTVisualContextTask(context);
        look(&o, k + 1);
    }
    DisposeMovie(movie);
    look(&o, 0);
    printf("%s, %s: %d of 30 right, other context %s\n", label, textures ? "textures" : "pixel buffers", right, o.fine ? "as before" : "CHANGED");
    CGLSetCurrentContext(NULL);
    CGLDestroyContext(gl);
    CGLDestroyContext(o.gl);
}

static volatile int done;

static void *second(void *unused)
{
    printf("second thread %d\n", EnterMoviesOnThread(0));
    film("second thread", 0);
    film("second thread", 1);
    ExitMoviesOnThread();
    done = 1;
    return NULL;
}

int main(void)
{
    if (!audio_check_muted()) return 1;
    CGLPixelFormatAttribute wanted[] = {kCGLPFAAccelerated, kCGLPFAColorSize, 24, 0};
    GLint count = 0;
    CGLChoosePixelFormat(wanted, &format, &count);
    EnterMovies();
    film("main thread", 0);
    film("main thread", 1);

    Other o = other();
    pthread_t thread;
    pthread_create(&thread, NULL, second, NULL);
    for (int k = 0; !done; ++k) {
        look(&o, k);
        usleep(1000);
    }
    pthread_join(thread, NULL);
    printf("main thread's context meanwhile %s\n", o.fine ? "as before" : "CHANGED");
    return 0;
}
