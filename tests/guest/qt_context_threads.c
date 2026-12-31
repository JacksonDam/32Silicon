// framework: OpenGL
// A film copied on one thread, as from a display link, while another draws in the same context and releases the film's.
#include <CoreVideo/CoreVideo.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include "qt_decls.h"
#include "audio_check.h"

extern OSStatus QTOpenGLTextureContextCreate(CFAllocatorRef allocator, CGLContextObj context, CGLPixelFormatObj format, CFDictionaryRef attributes,
                                             QTVisualContextRef *made);

enum { FILMS = 40, FRAMES = 60 };
static const unsigned char colors[3][4] = {{0xFF, 0xFF, 0, 0}, {0xFF, 0, 0, 0xFF}, {0xFF, 0, 0xFF, 0}};
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static volatile QTVisualContextRef context;
static volatile CVImageBufferRef image;
static volatile int done, copied;

static void *copies(void *unused)
{
    while (!done) {
        QTVisualContextRef from = context;
        CVImageBufferRef next = NULL;
        if (!from || QTVisualContextCopyImageForTime(from, NULL, NULL, &next) || !next) continue;
        pthread_mutex_lock(&lock);
        CVImageBufferRef last = image;
        image = next;
        ++copied;
        pthread_mutex_unlock(&lock);
        CVBufferRelease(last);
    }
    return NULL;
}

static int one_color(void)
{
    unsigned char at[2][4];
    glReadPixels(1, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, at[0]);
    glReadPixels(62, 30, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, at[1]);
    int full = 0;
    for (int k = 0; k < 3; ++k) full += at[0][k] > 247 ? 1 : at[0][k] < 8 ? 0 : 9;
    return full == 1 && !memcmp(at[0], at[1], 4);
}

int main(void)
{
    if (!audio_check_muted()) return 1;
    CGLPixelFormatAttribute attributes[] = {kCGLPFAColorSize, 24, 0};
    CGLPixelFormatObj format;
    CGLContextObj gl;
    GLint n = 0;
    GLuint fbo, target;
    CGLChoosePixelFormat(attributes, &format, &n);
    CGLCreateContext(format, NULL, &gl);
    CGLSetCurrentContext(gl);
    glGenTextures(1, &target);
    glBindTexture(GL_TEXTURE_2D, target);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 64, 32, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glGenFramebuffersEXT(1, &fbo);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fbo);
    glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, target, 0);
    glBindTexture(GL_TEXTURE_2D, 0);
    glViewport(0, 0, 64, 32);
    EnterMovies();
    Movie movie = qt_color_movie(64, 32, colors, 3, 30);
    pthread_t thread;
    pthread_create(&thread, NULL, copies, NULL);
    int drawn = 0, wrong = 0;
    for (int film = 0; film < FILMS; ++film) {
        QTVisualContextRef made = NULL;
        QTOpenGLTextureContextCreate(NULL, gl, format, NULL, &made);
        SetMovieVisualContext(movie, made);
        context = made;
        for (int k = 0; k < FRAMES; ++k) {
            SetMovieTimeValue(movie, 30 * (k % 3));
            MoviesTask(movie, 0);
            glClearColor(1, 1, 1, 1);
            glClear(GL_COLOR_BUFFER_BIT);
            pthread_mutex_lock(&lock);
            if (image) {
                GLenum kind = CVOpenGLTextureGetTarget(image);
                glEnable(kind);
                glBindTexture(kind, CVOpenGLTextureGetName(image));
                glBegin(GL_QUADS);
                glTexCoord2f(0, 0), glVertex2f(-1, -1);
                glTexCoord2f(64, 0), glVertex2f(1, -1);
                glTexCoord2f(64, 32), glVertex2f(1, 1);
                glTexCoord2f(0, 32), glVertex2f(-1, 1);
                glEnd();
                glDisable(kind);
                ++drawn;
                wrong += !one_color();
            }
            pthread_mutex_unlock(&lock);
            glFlush();
        }
        context = NULL;
        SetMovieVisualContext(movie, NULL);
        QTVisualContextRelease(made);
    }
    done = 1;
    pthread_join(thread, NULL);
    CVBufferRelease(image);
    printf("copied %d, drawn %d, wrong %d, error %x\n", copied > FILMS, drawn > FILMS, wrong, glGetError());
    DisposeMovie(movie);
    ExitMovies();
    CGLSetCurrentContext(NULL);
    CGLDestroyContext(gl);
    CGLDestroyPixelFormat(format);
    return 0;
}
