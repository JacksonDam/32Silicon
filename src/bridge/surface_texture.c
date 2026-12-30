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
   IOSurface, and a helper in the reader's share group copies it on into the texture. A context that is current on another
   thread stays alone: two threads at once crash Apple's OpenGL. */

struct surface {
    CGLContextObj host;
    IOSurfaceRef image;
    GLuint texture, fbo;
    int width, height, ties, attached;
    CFAbsoluteTime left; /* by its last texture; the next one may come soon */
    struct surface *next;
};

struct user {
    CGLContextObj now, next; /* current on this thread, and about to be */
    int taken;
    struct user *after;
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
static struct user *users;
static __thread struct user *me;
static pthread_key_t leaving;
static pthread_mutex_t lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;

static void thread_ends(void *user)
{
    pthread_mutex_lock(&lock);
    *(struct user *)user = (struct user){.after = ((struct user *)user)->after};
    pthread_mutex_unlock(&lock);
    me = NULL;
}

static void new_key(void) { pthread_key_create(&leaving, thread_ends); }

void s32_surface_texture_entering(CGLContextObj host)
{
    pthread_mutex_lock(&lock);
    if (!me) {
        static pthread_once_t once = PTHREAD_ONCE_INIT;
        pthread_once(&once, new_key);
        for (me = users; me && me->taken; me = me->after) {}
        if (!me) {
            me = calloc(1, sizeof(*me));
            me->after = users;
            users = me;
        }
        me->taken = 1;
        me->now = CGLGetCurrentContext();
        pthread_setspecific(leaving, me);
    }
    me->next = host;
    pthread_mutex_unlock(&lock);
}

void s32_surface_texture_entered(void)
{
    pthread_mutex_lock(&lock);
    me->now = CGLGetCurrentContext();
    me->next = NULL;
    pthread_mutex_unlock(&lock);
}

static int used_elsewhere(CGLContextObj host)
{
    for (struct user *u = users; u; u = u->after)
        if (u != me && (u->now == host || u->next == host)) return 1;
    return 0;
}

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

/* an empty picture in the surface's size */
static int fit_image(struct surface *s, const struct s32_surface_source *source)
{
    if (source->width <= 0 || source->height <= 0) return 0;
    if (s->image && s->width == source->width && s->height == source->height) return 1;
    if (s->image) CFRelease(s->image);
    s->image = new_image(source->width, source->height);
    s->width = source->width;
    s->height = source->height;
    s->attached = 0;
    return s->image != NULL;
}

/* with the surface's context current */
static void copy_picture(struct surface *s, const struct s32_surface_source *source)
{
    GLint read = 0, draw = 0, bound = 0, buffer = 0;
    if (!fit_image(s, source)) return;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
    if (!s->attached) {
        s->attached = 1;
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

static void surface_free(struct surface *s)
{
    for (struct surface **link = &surfaces; *link; link = &(*link)->next)
        if (*link == s) {
            *link = s->next;
            break;
        }
    if (!used_elsewhere(s->host)) {
        CGLContextObj before = CGLGetCurrentContext();
        CGLSetCurrentContext(s->host);
        if (s->texture) glDeleteTextures(1, &s->texture);
        if (s->fbo) glDeleteFramebuffers(1, &s->fbo);
        CGLSetCurrentContext(before);
    }
    if (s->image) CFRelease(s->image);
    free(s);
    __atomic_sub_fetch(&s32_surface_textures, 1, __ATOMIC_RELAXED);
}

static void untie(struct tie **link)
{
    struct tie *t = *link;
    *link = t->next;
    if (t->image) {
        CGLContextObj before = CGLGetCurrentContext();
        CGLSetCurrentContext(t->helper);
        glDeleteTextures(1, &t->image);
        glDeleteFramebuffers(1, &t->read_fbo);
        glDeleteFramebuffers(1, &t->draw_fbo);
        CGLSetCurrentContext(before);
    }
    CGLReleaseContext(t->helper);
    if (t->shown) CFRelease(t->shown);
    t->from->left = CFAbsoluteTimeGetCurrent();
    if (!--t->from->ties && !used_elsewhere(t->from->host)) surface_free(t->from); /* else a later swap does it */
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

CGLError s32_surface_texture_tie(CGLContextObj reader, GLenum target, GLenum internal, struct cgl_ctx *surface)
{
    CGLContextObj before = CGLGetCurrentContext(), host = s32_cgl_host(surface), helper = NULL;
    CGLShareGroupObj group = CGLGetShareGroup(reader);
    GLint name = 0;
    CGLSetCurrentContext(reader);
    glGetIntegerv(target == GL_TEXTURE_2D ? GL_TEXTURE_BINDING_2D : GL_TEXTURE_BINDING_RECTANGLE_ARB, &name);
    glFlush();
    CGLSetCurrentContext(before);
    if (!name) return kCGLBadValue;
    pthread_mutex_lock(&lock);
    struct tie *t = ties;
    while (t && !(t->group == group && t->texture == (GLuint)name && t->from->host == host && t->target == target && t->internal == internal)) t = t->next;
    if (t) {
        t->reader = reader;
        bring(t);
    }
    pthread_mutex_unlock(&lock);
    if (!t) {
        CGLError error = CGLCreateContext(CGLGetPixelFormat(reader), reader, &helper);
        if (error) return error;
        pthread_mutex_lock(&lock);
        struct surface *s = surfaces;
        while (s && s->host != host) s = s->next;
        if (!s) {
            s = calloc(1, sizeof(*s));
            s->host = host;
            s->next = surfaces;
            surfaces = s;
            __atomic_add_fetch(&s32_surface_textures, 1, __ATOMIC_RELAXED);
        }
        ++s->ties;
        untie_texture(group, (GLuint)name);
        t = calloc(1, sizeof(*t));
        t->from = s;
        t->reader = reader;
        t->helper = helper;
        t->group = group;
        t->texture = (GLuint)name;
        t->target = target;
        t->internal = internal;
        t->next = ties;
        ties = t;
        __atomic_add_fetch(&s32_surface_textures, 1, __ATOMIC_RELAXED);
        if (!s->image) {
            int elsewhere = used_elsewhere(host);
            struct s32_surface_source source = s32_cgl_surface_source(surface, !elsewhere);
            if (elsewhere) {
                fit_image(s, &source);
            } else {
                if (!source.fbo) source.buffer = GL_FRONT; /* after a swap the other one has an older picture */
                CGLSetCurrentContext(host);
                copy_picture(s, &source);
                CGLSetCurrentContext(before);
            }
        }
        bring(t);
        pthread_mutex_unlock(&lock);
    }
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
    if (s && !s->ties && CFAbsoluteTimeGetCurrent() - s->left > 1) {
        surface_free(s);
    } else if (s) {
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
    for (struct surface *s = surfaces, *next; s; s = next) {
        next = s->next;
        if (s->host == context) surface_free(s);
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
