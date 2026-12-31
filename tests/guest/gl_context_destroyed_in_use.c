// sdk: 10.6
// framework: AGL
// framework: Carbon
// framework: OpenGL
// A context destroyed while other threads have it current works on for them until they let go of it, and is gone for the rest.
#include <AGL/agl.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <pthread.h>
#include <stdio.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

enum { THREADS = 2, ROUNDS = 20 };

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
static int ready, destroyed;
static AGLContext agl;
static CGLContextObj cgl;

struct result {
    int number, current, agl_current, bound, texel, deleted, error, left;
};

static int reach(int *value, int add, int until)
{
    pthread_mutex_lock(&lock);
    *value += add;
    pthread_cond_broadcast(&changed);
    while (*value < until) pthread_cond_wait(&changed, &lock);
    pthread_mutex_unlock(&lock);
    return 0;
}

static void *draws(void *argument)
{
    struct result *r = argument;
    GLuint name, texels[4] = {0xff102030, 0xff102030, 0xff102030, 0xff102030}, read[4] = {0};
    GLint bound = 0;
    if (agl) aglSetCurrentContext(agl);
    else CGLSetCurrentContext(cgl);
    pthread_mutex_lock(&lock);
    glGenTextures(1, &name);
    glBindTexture(GL_TEXTURE_2D, name);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 2, 2, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, texels);
    glFinish();
    pthread_mutex_unlock(&lock);
    reach(&ready, 1, THREADS);
    reach(&destroyed, 0, 1);
    pthread_mutex_lock(&lock);
    r->current = CGLGetCurrentContext() == cgl;
    r->agl_current = aglGetCurrentContext() != NULL;
    glBindTexture(GL_TEXTURE_2D, name);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
    r->bound = bound == (GLint)name;
    glGetTexImage(GL_TEXTURE_2D, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, read);
    r->texel = read[3] == texels[3];
    glDeleteTextures(1, &name);
    r->deleted = !glIsTexture(name);
    r->error = (int)glGetError();
    pthread_mutex_unlock(&lock);
    if (r->number) return NULL; /* this one ends with the context */
    if (agl) aglSetCurrentContext(NULL);
    else CGLSetCurrentContext(NULL);
    r->left = CGLGetCurrentContext() == NULL;
    return NULL;
}

static void round_of(const char *what, int say)
{
    pthread_t threads[THREADS];
    struct result r[THREADS] = {{0}};
    ready = destroyed = 0;
    for (int k = 0; k < THREADS; ++k) {
        r[k].number = k;
        pthread_create(&threads[k], NULL, draws, &r[k]);
    }
    reach(&ready, 0, THREADS);
    int done = agl ? aglDestroyContext(agl) : CGLDestroyContext(cgl) == kCGLNoError;
    if (say) printf("%s destroyed %d, current here %d\n", what, done, CGLGetCurrentContext() != NULL);
    reach(&destroyed, 1, 1);
    for (int k = 0; k < THREADS; ++k) {
        pthread_join(threads[k], NULL);
        if (say || !r[k].current || !r[k].texel || r[k].error)
            printf("%s thread %d: current %d, for AGL %d, bound %d, texel %d, deleted %d, error %x, let go %d\n", what, k, r[k].current,
                   r[k].agl_current, r[k].bound, r[k].texel, r[k].deleted, r[k].error, r[k].left);
    }
}

int main(void)
{
    GLint attributes[] = {AGL_RGBA, AGL_NONE}, screens;
    CGLPixelFormatAttribute plain[] = {kCGLPFAColorSize, 24, 0};
    AGLPixelFormat format = aglChoosePixelFormat(NULL, 0, attributes);
    CGLPixelFormatObj cgl_format;
    CGLChoosePixelFormat(plain, &cgl_format, &screens);
    for (int k = 0; k < ROUNDS; ++k) {
        agl = aglCreateContext(format, NULL);
        aglGetCGLContext(agl, (void **)&cgl);
        round_of("aglDestroyContext", !k);
        agl = NULL;
        CGLCreateContext(cgl_format, NULL, &cgl);
        round_of("CGLDestroyContext", !k);
    }
    AGLContext here = aglCreateContext(format, NULL);
    aglSetCurrentContext(here);
    printf("current here %d", aglGetCurrentContext() == here);
    printf(" destroyed %d", aglDestroyContext(here));
    printf(" current %d %d\n", CGLGetCurrentContext() != NULL, aglGetCurrentContext() != NULL);
    puts("done");
    return 0;
}
