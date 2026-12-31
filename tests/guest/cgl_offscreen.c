#define GL_SILENCE_DEPRECATION
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { W = 64, H = 32, ROW = W * 4 + 16 };

static unsigned char buffer[ROW * H];

static uint32_t at(int x, int y)
{
    uint32_t v;
    memcpy(&v, buffer + y * ROW + x * 4, 4);
    return v;
}

static int padding_intact(void)
{
    for (int y = 0; y < H; ++y) {
        for (int k = W * 4; k < ROW; ++k) {
            if (buffer[y * ROW + k] != 0xab) return 0;
        }
    }
    return 1;
}

static GLint integer(GLenum pname)
{
    GLint v = -1;
    glGetIntegerv(pname, &v);
    return v;
}

static void quad(float x0, float y0, float x1, float y1)
{
    glBegin(GL_QUADS);
    glVertex2f(x0, y0);
    glVertex2f(x1, y0);
    glVertex2f(x1, y1);
    glVertex2f(x0, y1);
    glEnd();
}

static void macro_clear(CGLContextObj target);

int main(void)
{
    CGLPixelFormatAttribute attributes[] = {kCGLPFAOffScreen, kCGLPFAColorSize, 32, kCGLPFADepthSize, 16, 0};
    CGLPixelFormatObj format = NULL;
    GLint screens = 0;
    printf("choose %d format %d\n", CGLChoosePixelFormat(attributes, &format, &screens), format != NULL);
    GLint value = -1;
    CGLDescribePixelFormat(format, 0, kCGLPFAOffScreen, &value);
    printf("describe offscreen %d\n", value);
    CGLContextObj ctx = NULL, other = NULL;
    printf("create %d\n", CGLCreateContext(format, NULL, &ctx));
    printf("pixel format %d\n", CGLGetPixelFormat(ctx) == format);
    memset(buffer, 0xab, sizeof(buffer));
    printf("set offscreen %d\n", CGLSetOffScreen(ctx, W, H, ROW, buffer));
    printf("bad offscreen %d\n", CGLSetOffScreen(ctx, W, H, 4, buffer) == kCGLBadOffScreen);
    CGLSetCurrentContext(ctx);
    GLint viewport[4];
    glGetIntegerv(GL_VIEWPORT, viewport);
    printf("viewport %d %d %d %d\n", viewport[0], viewport[1], viewport[2], viewport[3]);
    printf("framebuffer %d draw buffer front %d status complete %d\n", integer(GL_FRAMEBUFFER_BINDING_EXT),
           integer(GL_DRAW_BUFFER) == GL_FRONT,
           glCheckFramebufferStatusEXT(GL_FRAMEBUFFER_EXT) == GL_FRAMEBUFFER_COMPLETE_EXT);
    GLboolean doubled = 1;
    glGetBooleanv(GL_DOUBLEBUFFER, &doubled);
    printf("double buffered %d\n", doubled);

    glMatrixMode(GL_PROJECTION);
    glOrtho(0, W, 0, H, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glClearColor(1, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glColor3f(0, 1, 0);
    quad(W / 2, 0, W, H);
    glFinish();
    printf("left %08x right %08x top-right %08x padding %d\n", at(4, 2), at(60, 2), at(60, H - 1), padding_intact());

    GLuint fbo, rb;
    glGenFramebuffersEXT(1, &fbo);
    glGenRenderbuffersEXT(1, &rb);
    glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, rb);
    glRenderbufferStorageEXT(GL_RENDERBUFFER_EXT, GL_RGBA8, 8, 8);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fbo);
    glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_RENDERBUFFER_EXT, rb);
    printf("user framebuffer bound %d draw buffer %x\n", (GLuint)integer(GL_FRAMEBUFFER_BINDING_EXT) == fbo,
           integer(GL_DRAW_BUFFER));
    glClearColor(1, 1, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
    printf("back to default %d\n", integer(GL_FRAMEBUFFER_BINDING_EXT));
    glClearColor(0, 0, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glFlush();
    printf("after flush %08x\n", at(10, 10));
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fbo);
    glDeleteFramebuffersEXT(1, &fbo);
    printf("deleted bound framebuffer, binding %d\n", integer(GL_FRAMEBUFFER_BINDING_EXT));
    glDrawBuffer(GL_FRONT);
    glReadBuffer(GL_FRONT);
    printf("draw %d read %d\n", integer(GL_DRAW_BUFFER) == GL_FRONT, integer(GL_READ_BUFFER) == GL_FRONT);
    glColor3f(1, 1, 0);
    quad(0, 0, 8, 8);
    unsigned char rgba[4] = {0};
    glReadPixels(2, 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    printf("read back %02x%02x%02x%02x\n", rgba[0], rgba[1], rgba[2], rgba[3]);
    printf("flush drawable %d %08x\n", CGLFlushDrawable(ctx), at(2, H - 3));
    printf("error %x\n", glGetError());

    GLsizei w = 0, h = 0;
    GLint rowbytes = 0;
    void *base = NULL;
    CGLGetOffScreen(ctx, &w, &h, &rowbytes, &base);
    printf("get offscreen %d %d %d %d\n", w, h, rowbytes, base == buffer);

    printf("create other %d\n", CGLCreateContext(format, NULL, &other));
    CGLSetCurrentContext(other);
    macro_clear(ctx);
    printf("still current %d, through dispatch %08x\n", CGLGetCurrentContext() == other, at(30, 20));

    printf("retain %d", CGLRetainContext(ctx) == ctx);
    printf(" count %d", CGLGetContextRetainCount(ctx));
    CGLReleaseContext(ctx);
    printf(" after release %d\n", CGLGetContextRetainCount(ctx));

    CGLRendererInfoObj info = NULL;
    GLint renderers = 0;
    printf("query renderers %d", CGLQueryRendererInfo(0xffffffff, &info, &renderers));
    GLint accelerated = 0, memory = 0;
    CGLDescribeRenderer(info, 0, kCGLRPAccelerated, &accelerated);
    CGLDescribeRenderer(info, 0, kCGLRPVideoMemory, &memory);
    printf(" count>0 %d accelerated %d video memory %d\n", renderers > 0, accelerated, memory);
    GLint depths = 0;
    CGLDescribeRenderer(info, 0, kCGLRPDepthModes, &depths);
    printf("depth 16 %d 24 %d\n", (depths & kCGL16Bit) != 0, (depths & kCGL24Bit) != 0);
    CGLDestroyRendererInfo(info);
    GLint major = 0, minor = 0;
    CGLGetVersion(&major, &minor);
    printf("version >= 1 %d\n", major >= 1);
    printf("error string \"%s\"\n", CGLErrorString(kCGLBadAttribute));
    CGLPixelFormatAttribute bogus[] = {(CGLPixelFormatAttribute)12345, 0};
    CGLPixelFormatObj none = NULL;
    printf("bogus attribute %d %d\n", CGLChoosePixelFormat(bogus, &none, &screens) == kCGLBadAttribute, none == NULL);

    CGLSetCurrentContext(ctx);
    printf("clear drawable %d", CGLClearDrawable(ctx));
    CGLGetOffScreen(ctx, &w, &h, &rowbytes, &base);
    printf(" offscreen now %d %d %d %d\n", w, h, rowbytes, base == NULL);
    CGLSetCurrentContext(NULL);
    CGLDestroyContext(other);
    CGLDestroyContext(ctx);
    CGLDestroyPixelFormat(format);
    printf("done\n");
    return 0;
}

#include <OpenGL/CGLMacro.h>

static void macro_clear(CGLContextObj cgl_ctx)
{
    glClearColor(0, 1, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glFinish();
}
