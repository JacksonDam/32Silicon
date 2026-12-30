// sdk: 10.6
// framework: OpenGL
// Every image of a film arrives through a CoreVideo texture cache although the last one stays bound, and so do textures made later.
#include <CoreVideo/CoreVideo.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <stdio.h>
#include <string.h>

enum { FRAMES = 6, W = 64, H = 32 };

static CVPixelBufferRef images[FRAMES];
static unsigned char pixels[W * H * 4];

static int bound(GLuint name)
{
    GLint now = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_RECTANGLE_EXT, &now);
    return (GLuint)now == name;
}

static int blue(void)
{
    memset(pixels, 1, sizeof(pixels));
    glGetTexImage(GL_TEXTURE_RECTANGLE_EXT, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    return pixels[2] == pixels[W * H * 4 - 2] ? pixels[2] : -1;
}

static CVPixelBufferRef new_image(int height, int value)
{
    CVPixelBufferRef image = NULL;
    CVPixelBufferCreate(NULL, W, height, kCVPixelFormatType_32BGRA, NULL, &image);
    CVPixelBufferLockBaseAddress(image, 0);
    memset(CVPixelBufferGetBaseAddress(image), value, CVPixelBufferGetBytesPerRow(image) * height);
    CVPixelBufferUnlockBaseAddress(image, 0);
    return image;
}

static CVOpenGLTextureRef show(CVOpenGLTextureCacheRef cache, int k)
{
    CVOpenGLTextureRef texture = NULL;
    CVOpenGLTextureCacheCreateTextureFromImage(NULL, cache, images[k], NULL, &texture);
    glBindTexture(GL_TEXTURE_RECTANGLE_EXT, CVOpenGLTextureGetName(texture));
    printf(" %d", blue());
    return texture;
}

static void later_textures(const char *when)
{
    static unsigned char fill[W * H * 4];
    GLuint names[4];
    printf("textures made %s:", when);
    for (int k = 0; k < 4; ++k) {
        glGenTextures(1, &names[k]);
        glBindTexture(GL_TEXTURE_RECTANGLE_EXT, names[k]);
        memset(fill, 50 + k, sizeof(fill));
        glTexImage2D(GL_TEXTURE_RECTANGLE_EXT, 0, GL_RGBA8, W, H, 0, GL_RGBA, GL_UNSIGNED_BYTE, fill);
        printf(" %d", bound(names[k]));
    }
    for (int k = 0; k < 4; ++k) {
        glBindTexture(GL_TEXTURE_RECTANGLE_EXT, names[k]);
        printf(" %d", blue());
    }
    glDeleteTextures(4, names);
    printf("\n");
}

int main(void)
{
    CGLPixelFormatAttribute attributes[] = {kCGLPFAColorSize, 24, 0};
    CGLPixelFormatObj format = NULL;
    CGLContextObj ctx = NULL;
    GLint n = 0;
    CGLChoosePixelFormat(attributes, &format, &n);
    CGLCreateContext(format, NULL, &ctx);
    printf("context %d\n", CGLSetCurrentContext(ctx) == kCGLNoError);
    for (int k = 0; k < FRAMES; ++k) images[k] = new_image(H, 40 * k + 10);

    CVOpenGLTextureCacheRef cache = NULL;
    CVOpenGLTextureCacheCreate(NULL, NULL, ctx, format, NULL, &cache);
    printf("flushed after each:");
    for (int k = 0; k < FRAMES; ++k) {
        CVOpenGLTextureRelease(show(cache, k));
        CVOpenGLTextureCacheFlush(cache, 0);
    }
    printf("\n");
    later_textures("after the film");

    printf("flushed before each:");
    CVOpenGLTextureRef last = NULL;
    for (int k = 0; k < FRAMES; ++k) {
        CVOpenGLTextureRelease(last);
        CVOpenGLTextureCacheFlush(cache, 0);
        last = show(cache, k);
    }
    CVOpenGLTextureRelease(last);
    CVOpenGLTextureCacheRelease(cache);
    printf("\n");
    later_textures("after the cache");

    printf("a cache for each:");
    for (int k = 0; k < FRAMES; ++k) {
        CVOpenGLTextureCacheCreate(NULL, NULL, ctx, format, NULL, &cache);
        CVOpenGLTextureRelease(show(cache, k));
        CVOpenGLTextureCacheRelease(cache);
    }
    printf("\n");

    printf("images that go away:");
    CVOpenGLTextureCacheCreate(NULL, NULL, ctx, format, NULL, &cache);
    for (int k = 0; k < FRAMES; ++k) {
        CVPixelBufferRef image = new_image(H + 8 * k, 0);
        CVOpenGLTextureRef texture = NULL;
        GLint height = 0;
        CVOpenGLTextureCacheCreateTextureFromImage(NULL, cache, image, NULL, &texture);
        CVPixelBufferRelease(image);
        glBindTexture(GL_TEXTURE_RECTANGLE_EXT, CVOpenGLTextureGetName(texture));
        glGetTexLevelParameteriv(GL_TEXTURE_RECTANGLE_EXT, 0, GL_TEXTURE_HEIGHT, &height);
        printf(" %d", (int)height);
        CVOpenGLTextureRelease(texture);
        CVOpenGLTextureCacheFlush(cache, 0);
    }
    printf("\n");
    later_textures("after them");
    CVOpenGLTextureCacheRelease(cache);
    printf("error %x\n", glGetError());
    for (int k = 0; k < FRAMES; ++k) CVPixelBufferRelease(images[k]);
    CGLSetCurrentContext(NULL);
    CGLDestroyContext(ctx);
    CGLDestroyPixelFormat(format);
    return 0;
}
