#define GL_DO_NOT_WARN_IF_MULTI_GL_VERSION_HEADERS_INCLUDED
#define GL_SILENCE_DEPRECATION
#include "mgl.h"

#import <Foundation/Foundation.h>
#include <CoreVideo/CoreVideo.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <pthread.h>
#include <stdlib.h>

#include "../bridge/cvtextures.h"
#include "api.h"

struct mgl_ctx *s32_cgl_mgl_for_host(CGLContextObj host);
int s32_mgl_presync(void);
void s32_mgl_postsync(int invalidate);

/* The host makes the textures of a CoreVideo texture cache in its own GL. Each of them carries one of these, which
   names a texture of src/mgl with the same pixels. Names nobody uses any more are given to later images. */

static CFStringRef const attachment = CFSTR("S32MetalTexture");
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

@interface S32CVNames : NSObject {
@public
    GLuint *spare;
    int count, capacity;
}
@end

@implementation S32CVNames
- (void)dealloc
{
    free(spare);
    [super dealloc];
}
@end

@interface S32CVTexture : NSObject {
@public
    GLuint name;
    S32CVNames *names;
    CVPixelBufferRef image;
    CGLContextObj host;
}
@end

@implementation S32CVTexture
- (void)dealloc
{
    pthread_mutex_lock(&lock);
    if (name && names->count == names->capacity) {
        names->capacity = names->capacity * 2 + 8;
        names->spare = realloc(names->spare, sizeof(GLuint) * (size_t)names->capacity);
    }
    if (name) names->spare[names->count++] = name;
    pthread_mutex_unlock(&lock);
    [names release];
    CVPixelBufferRelease(image);
    [super dealloc];
}
@end

static uint8_t clamped(int v) { return v < 0 ? 0 : v > 255 ? 255 : (uint8_t)v; }

static void from_422(uint8_t *out, const uint8_t *in, size_t width, int luma_first)
{
    for (size_t x = 0; x < width; ++x) {
        const uint8_t *pair = in + x / 2 * 4;
        int y = pair[(x & 1) * 2 + (luma_first ? 0 : 1)], u = pair[luma_first ? 1 : 0] - 128, v = pair[luma_first ? 3 : 2] - 128;
        int c = (y - 16) * 298;
        out[x * 4] = clamped((c + 409 * v + 128) >> 8);
        out[x * 4 + 1] = clamped((c - 100 * u - 208 * v + 128) >> 8);
        out[x * 4 + 2] = clamped((c + 516 * u + 128) >> 8);
        out[x * 4 + 3] = 255;
    }
}

static void upload(CVPixelBufferRef image)
{
    size_t width = CVPixelBufferGetWidth(image), height = CVPixelBufferGetHeight(image), stride = CVPixelBufferGetBytesPerRow(image);
    OSType type = CVPixelBufferGetPixelFormatType(image);
    const uint8_t *base = CVPixelBufferGetBaseAddress(image);
    GLenum format = GL_BGRA, kind = type == kCVPixelFormatType_32ARGB ? GL_UNSIGNED_INT_8_8_8_8 : GL_UNSIGNED_INT_8_8_8_8_REV;
    uint8_t *converted = NULL;
    if (type == '2vuy' || type == 'yuvs') {
        converted = malloc(width * height * 4);
        for (size_t y = 0; y < height; ++y) from_422(converted + y * width * 4, base + y * stride, width, type == 'yuvs');
        base = converted;
        stride = width * 4;
        format = GL_RGBA;
        kind = GL_UNSIGNED_BYTE;
    } else if (type == kCVPixelFormatType_24RGB) {
        converted = malloc(width * height * 4);
        for (size_t y = 0; y < height; ++y)
            for (size_t x = 0; x < width; ++x) {
                uint8_t *out = converted + (y * width + x) * 4;
                memcpy(out, base + y * stride + x * 3, 3);
                out[3] = 255;
            }
        base = converted;
        stride = width * 4;
        format = GL_RGBA;
        kind = GL_UNSIGNED_BYTE;
    } else if (type != kCVPixelFormatType_32ARGB && type != kCVPixelFormatType_32BGRA) {
        mgl_log("a CoreVideo image of format 0x%08x cannot become a texture yet", (unsigned)type);
        return;
    }
    mgl_glPushClientAttrib(GL_CLIENT_PIXEL_STORE_BIT);
    mgl_glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    mgl_glPixelStorei(GL_UNPACK_ROW_LENGTH, (GLint)(stride / 4));
    mgl_glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
    mgl_glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
    mgl_glPixelStorei(GL_UNPACK_SWAP_BYTES, GL_FALSE);
    mgl_glTexImage2D(GL_TEXTURE_RECTANGLE_ARB, 0, GL_RGBA8, (GLsizei)width, (GLsizei)height, 0, format, kind, base);
    mgl_glPopClientAttrib();
    free(converted);
}

CFTypeRef s32_cv_names_create(void) { return [[S32CVNames alloc] init]; }

/* A film's pictures often come on another thread than the one that draws in the context. The texture is made when a thread
   asks for its name, which is the one about to draw with it. */
static void make(S32CVTexture *texture)
{
    struct mgl_ctx *ctx = s32_cgl_mgl_for_host(texture->host), *current = mgl_current;
    if (!ctx || CVPixelBufferLockBaseAddress(texture->image, kCVPixelBufferLock_ReadOnly)) return;
    if (current && current->share == ctx->share) ctx = current;
    mgl_current = ctx;
    int synced = s32_mgl_presync();
    mgl_imm_sync();
    S32CVNames *from = texture->names;
    pthread_mutex_lock(&lock);
    if (from->count) texture->name = from->spare[--from->count];
    pthread_mutex_unlock(&lock);
    if (!texture->name) mgl_glGenTextures(1, &texture->name);
    int slot = mgl_target_slot(GL_TEXTURE_RECTANGLE_ARB);
    struct mgl_texture *before = ctx->units[ctx->active_unit][slot];
    struct mgl_buffer *unpack = ctx->unpack_buffer;
    ctx->unpack_buffer = NULL;
    mgl_glBindTexture(GL_TEXTURE_RECTANGLE_ARB, texture->name);
    mgl_glTexParameteri(GL_TEXTURE_RECTANGLE_ARB, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    upload(texture->image);
    ctx->unpack_buffer = unpack;
    ctx->units[ctx->active_unit][slot] = before;
    ctx->dirty |= MGL_DIRTY_TEXTURES;
    if (synced) s32_mgl_postsync(0);
    mgl_current = current;
    CVPixelBufferUnlockBaseAddress(texture->image, kCVPixelBufferLock_ReadOnly);
}

void s32_cv_texture_attach(CFTypeRef names, CGLContextObj host, CVPixelBufferRef image, CVOpenGLTextureRef texture)
{
    if (!s32_cgl_mgl_for_host(host)) return;
    S32CVTexture *made = [[S32CVTexture alloc] init];
    made->names = [(S32CVNames *)names retain];
    made->image = CVPixelBufferRetain(image);
    made->host = host;
    CVBufferSetAttachment(texture, attachment, made, kCVAttachmentMode_ShouldNotPropagate);
    [made release];
}

GLuint s32_cv_texture_name(CVOpenGLTextureRef texture)
{
    static pthread_mutex_t making = PTHREAD_MUTEX_INITIALIZER;
    S32CVTexture *made = texture ? (id)CVBufferGetAttachment(texture, attachment, NULL) : nil;
    if (!made) return 0;
    pthread_mutex_lock(&making);
    if (made->image) {
        make(made);
        CVPixelBufferRelease(made->image);
        made->image = NULL;
    }
    pthread_mutex_unlock(&making);
    return made->name;
}
