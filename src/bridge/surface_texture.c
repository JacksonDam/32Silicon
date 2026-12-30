#define GL_SILENCE_DEPRECATION
#include <OpenGL/CGLIOSurface.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <CoreFoundation/CoreFoundation.h>
#include <IOSurface/IOSurface.h>

#include <pthread.h>
#include <stdlib.h>

#include "surface_texture.h"

/* aglSurfaceTexture and its relatives on Apple's OpenGL. Each swap of the surface's context copies its picture into an
   IOSurface, and a helper in the reader's share group copies it on into the texture. */

struct surface {
    CGLContextObj host;
    IOSurfaceRef image;
    GLuint texture, fbo;
    int width, height, ties;
    struct surface *next;
};

struct tie {
    struct surface *from;
    CGLContextObj reader, helper;
    CGLShareGroupObj group;
    GLuint texture, image, read_fbo, draw_fbo;
    GLenum target, internal;
    IOSurfaceRef shown;
    struct tie *next;
};

int s32_surface_textures;
static struct surface *surfaces;
static struct tie *ties;
static pthread_mutex_t lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;

static GLuint new_name(void)
{
    GLint profile = kCGLOGLPVersion_Legacy;
    CGLDescribePixelFormat(CGLGetPixelFormat(CGLGetCurrentContext()), 0, kCGLPFAOpenGLProfile, &profile);
    GLuint name = 0;
    if (profile != kCGLOGLPVersion_Legacy) {
        glGenTextures(1, &name);
        return name;
    }
    /* programs of the time also use names they never asked for, so not one of the next */
    static unsigned given;
    return 0x7fe00000u + __atomic_add_fetch(&given, 1, __ATOMIC_RELAXED);
}

static IOSurfaceRef new_image(int width, int height)
{
    int bytes = 4, format = 'BGRA';
    CFNumberRef numbers[4] = {CFNumberCreate(NULL, kCFNumberIntType, &width), CFNumberCreate(NULL, kCFNumberIntType, &height),
                              CFNumberCreate(NULL, kCFNumberIntType, &bytes), CFNumberCreate(NULL, kCFNumberIntType, &format)};
    const void *keys[4] = {kIOSurfaceWidth, kIOSurfaceHeight, kIOSurfaceBytesPerElement, kIOSurfacePixelFormat};
    CFDictionaryRef wanted = CFDictionaryCreate(NULL, keys, (const void **)numbers, 4, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    IOSurfaceRef image = IOSurfaceCreate(wanted);
    CFRelease(wanted);
    for (int k = 0; k < 4; ++k) CFRelease(numbers[k]);
    return image;
}

static void share_image(IOSurfaceRef image)
{
    CGLTexImageIOSurface2D(CGLGetCurrentContext(), GL_TEXTURE_RECTANGLE_ARB, GL_RGBA, (GLsizei)IOSurfaceGetWidth(image),
                           (GLsizei)IOSurfaceGetHeight(image), GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, image, 0);
}

static void attach(GLuint *fbo, GLenum point, GLenum target, GLuint texture)
{
    if (!*fbo) glGenFramebuffers(1, fbo);
    glBindFramebuffer(point, *fbo);
    glFramebufferTexture2D(point, GL_COLOR_ATTACHMENT0, target, texture, 0);
}

/* with the surface's context current */
static void copy_picture(struct surface *s, const struct s32_surface_source *source)
{
    GLint read = 0, draw = 0, bound = 0, buffer = 0;
    if (source->width <= 0 || source->height <= 0) return;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
    if (!s->image || s->width != source->width || s->height != source->height) {
        if (s->image) CFRelease(s->image);
        s->image = new_image(source->width, source->height);
        s->width = source->width;
        s->height = source->height;
        if (!s->image) return;
        if (!s->texture) s->texture = new_name();
        glGetIntegerv(GL_TEXTURE_BINDING_RECTANGLE_ARB, &bound);
        glBindTexture(GL_TEXTURE_RECTANGLE_ARB, s->texture);
        share_image(s->image);
        glBindTexture(GL_TEXTURE_RECTANGLE_ARB, (GLuint)bound);
        attach(&s->fbo, GL_DRAW_FRAMEBUFFER, GL_TEXTURE_RECTANGLE_ARB, s->texture);
    }
    GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST), srgb = glIsEnabled(GL_FRAMEBUFFER_SRGB);
    if (scissor) glDisable(GL_SCISSOR_TEST);
    if (srgb) glDisable(GL_FRAMEBUFFER_SRGB);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, s->fbo);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, source->fbo);
    glGetIntegerv(GL_READ_BUFFER, &buffer);
    glReadBuffer(source->buffer);
    glBlitFramebuffer(0, 0, s->width, s->height, 0, 0, s->width, s->height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glReadBuffer((GLenum)buffer);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)read);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)draw);
    if (scissor) glEnable(GL_SCISSOR_TEST);
    if (srgb) glEnable(GL_FRAMEBUFFER_SRGB);
    glFlush();
}

/* the reader's texture gets what the surface shows now */
static void bring(struct tie *t)
{
    struct surface *s = t->from;
    if (!s->image) return;
    CGLContextObj before = CGLGetCurrentContext();
    CGLSetCurrentContext(t->helper);
    if (t->shown != s->image) {
        if (!t->image) t->image = new_name();
        glBindTexture(GL_TEXTURE_RECTANGLE_ARB, t->image);
        share_image(s->image);
        glBindTexture(t->target, t->texture);
        while (glGetError()) {}
        glTexImage2D(t->target, 0, (GLint)t->internal, s->width, s->height, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, NULL);
        if (glGetError()) glTexImage2D(t->target, 0, GL_RGBA8, s->width, s->height, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, NULL);
        attach(&t->read_fbo, GL_READ_FRAMEBUFFER, GL_TEXTURE_RECTANGLE_ARB, t->image);
        attach(&t->draw_fbo, GL_DRAW_FRAMEBUFFER, t->target, t->texture);
        if (t->shown) CFRelease(t->shown);
        t->shown = (IOSurfaceRef)CFRetain(s->image);
    }
    glBlitFramebuffer(0, 0, s->width, s->height, 0, 0, s->width, s->height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glFlush();
    CGLSetCurrentContext(before);
}

static void surface_free(struct surface *s, int alive)
{
    for (struct surface **link = &surfaces; *link; link = &(*link)->next)
        if (*link == s) {
            *link = s->next;
            break;
        }
    if (alive && s->host) {
        CGLContextObj before = CGLGetCurrentContext();
        CGLSetCurrentContext(s->host);
        if (s->texture) glDeleteTextures(1, &s->texture);
        if (s->fbo) glDeleteFramebuffers(1, &s->fbo);
        CGLSetCurrentContext(before);
    }
    if (s->image) CFRelease(s->image);
    free(s);
}

static void untie(struct tie **link)
{
    struct tie *t = *link;
    *link = t->next;
    if (t->image) {
        CGLContextObj before = CGLGetCurrentContext();
        CGLSetCurrentContext(t->helper);
        glDeleteTextures(1, &t->image);
        CGLSetCurrentContext(before);
    }
    CGLReleaseContext(t->helper);
    if (t->shown) CFRelease(t->shown);
    if (!--t->from->ties) surface_free(t->from, 1);
    free(t);
    __atomic_sub_fetch(&s32_surface_textures, 1, __ATOMIC_RELAXED);
}

static void untie_texture(CGLShareGroupObj group, GLuint name)
{
    for (struct tie **link = &ties; *link;) {
        if ((*link)->group == group && (*link)->texture == name) untie(link);
        else link = &(*link)->next;
    }
}

CGLError s32_surface_texture_tie(CGLContextObj reader, GLenum target, GLenum internal, CGLContextObj host, const struct s32_surface_source *source)
{
    CGLContextObj before = CGLGetCurrentContext(), helper = NULL;
    GLint name = 0;
    CGLSetCurrentContext(reader);
    glGetIntegerv(target == GL_TEXTURE_2D ? GL_TEXTURE_BINDING_2D : GL_TEXTURE_BINDING_RECTANGLE_ARB, &name);
    glFlush();
    CGLSetCurrentContext(before);
    if (!name) return kCGLBadValue;
    CGLError error = CGLCreateContext(CGLGetPixelFormat(reader), reader, &helper);
    if (error) return error;
    pthread_mutex_lock(&lock);
    untie_texture(CGLGetShareGroup(reader), (GLuint)name);
    struct surface *s = surfaces;
    while (s && s->host != host) s = s->next;
    if (!s) {
        s = calloc(1, sizeof(*s));
        s->host = host;
        s->next = surfaces;
        surfaces = s;
    }
    struct tie *t = calloc(1, sizeof(*t));
    t->from = s;
    ++s->ties;
    t->reader = reader;
    t->helper = helper;
    t->group = CGLGetShareGroup(reader);
    t->texture = (GLuint)name;
    t->target = target;
    t->internal = internal;
    t->next = ties;
    ties = t;
    __atomic_add_fetch(&s32_surface_textures, 1, __ATOMIC_RELAXED);
    if (!s->image) {
        CGLSetCurrentContext(host);
        copy_picture(s, source);
        CGLSetCurrentContext(before);
    }
    bring(t);
    pthread_mutex_unlock(&lock);
    CGLSetCurrentContext(reader);
    glBindTexture(target, (GLuint)name);
    CGLSetCurrentContext(before);
    return kCGLNoError;
}

/* the surface's context shows its picture; another one may be current */
void s32_surface_texture_show(CGLContextObj host, const struct s32_surface_source *source)
{
    if (!__atomic_load_n(&s32_surface_textures, __ATOMIC_RELAXED)) return;
    pthread_mutex_lock(&lock);
    struct surface *s = surfaces;
    while (s && s->host != host) s = s->next;
    if (s) {
        CGLContextObj before = CGLGetCurrentContext();
        if (before && before != host) glFlush();
        CGLSetCurrentContext(host);
        copy_picture(s, source);
        CGLSetCurrentContext(before);
        for (struct tie *t = ties; t; t = t->next)
            if (t->from == s) bring(t);
    }
    pthread_mutex_unlock(&lock);
}

void s32_surface_texture_gone(CGLContextObj context)
{
    if (!__atomic_load_n(&s32_surface_textures, __ATOMIC_RELAXED)) return;
    pthread_mutex_lock(&lock);
    for (struct tie **link = &ties; *link;) {
        if ((*link)->reader == context || (*link)->from->host == context) untie(link);
        else link = &(*link)->next;
    }
    pthread_mutex_unlock(&lock);
}

/* the program gives the bound texture another picture */
void s32_surface_texture_defined(GLenum target)
{
    if (!__atomic_load_n(&s32_surface_textures, __ATOMIC_RELAXED) || (target != GL_TEXTURE_2D && target != GL_TEXTURE_RECTANGLE_ARB)) return;
    GLint name = 0;
    glGetIntegerv(target == GL_TEXTURE_2D ? GL_TEXTURE_BINDING_2D : GL_TEXTURE_BINDING_RECTANGLE_ARB, &name);
    if (name) s32_surface_texture_deleted(1, (const GLuint *)&name);
}

void s32_surface_texture_deleted(GLsizei count, const GLuint *names)
{
    if (!__atomic_load_n(&s32_surface_textures, __ATOMIC_RELAXED)) return;
    CGLShareGroupObj group = CGLGetShareGroup(CGLGetCurrentContext());
    pthread_mutex_lock(&lock);
    for (GLsizei k = 0; k < count; ++k) untie_texture(group, names[k]);
    pthread_mutex_unlock(&lock);
}
