// sdk: 10.6
// Which buffers glDrawBuffer, glReadBuffer and glDrawBuffers take, for contexts and framebuffer objects. Expected output is the program built natively for arm64.
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <stdio.h>

enum { C0 = GL_COLOR_ATTACHMENT0_EXT };

static void one(const char *what, void (*set)(GLenum), GLenum name)
{
    static const GLenum buffers[] = {GL_NONE, GL_FRONT_LEFT, GL_FRONT_RIGHT, GL_BACK_LEFT, GL_BACK_RIGHT, GL_FRONT, GL_BACK, GL_LEFT, GL_RIGHT, GL_FRONT_AND_BACK,
                                     GL_AUX0, GL_AUX1, GL_AUX2, GL_AUX3, C0, C0 + 1, C0 + 8, 0x1234};
    printf("  %s", what);
    for (int k = 0; k < (int)(sizeof(buffers) / sizeof(buffers[0])); ++k) {
        GLint now = -1;
        set(buffers[k]);
        printf(" %x:%x", buffers[k], glGetError());
        glGetIntegerv(name, &now);
        printf(">%x", now);
    }
    printf("\n");
}

static void list(const char *what, GLsizei n, const GLenum *buffers)
{
    glDrawBuffers(n, buffers);
    printf(" %s %x", what, glGetError());
}

static void all(const char *what)
{
    printf("%s\n", what);
    one("draw", glDrawBuffer, GL_DRAW_BUFFER);
    one("read", glReadBuffer, GL_READ_BUFFER);
    printf("  lists");
    list("two", 2, (GLenum[]){C0, C0 + 1});
    list("the same twice", 2, (GLenum[]){C0, C0});
    list("front and back", 2, (GLenum[]){GL_FRONT, GL_BACK});
    list("back", 1, (GLenum[]){GL_BACK});
    list("both", 1, (GLenum[]){GL_FRONT_AND_BACK});
    list("nine", 9, (GLenum[]){C0, C0, C0, C0, C0, C0, C0, C0, C0});
    printf("\n");
}

static void context(const char *what, const CGLPixelFormatAttribute *wanted)
{
    CGLPixelFormatObj format = NULL;
    CGLContextObj made = NULL;
    GLint n = 0;
    GLuint buffer, texture;
    CGLChoosePixelFormat(wanted, &format, &n);
    if (!format || CGLCreateContext(format, NULL, &made)) return;
    CGLSetCurrentContext(made);
    all(what);
    glGenFramebuffersEXT(1, &buffer), glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, buffer);
    glGenTextures(1, &texture), glBindTexture(GL_TEXTURE_2D, texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, C0, GL_TEXTURE_2D, texture, 0);
    all("a framebuffer object there");
    CGLSetCurrentContext(NULL);
    CGLDestroyContext(made), CGLDestroyPixelFormat(format);
}

int main(void)
{
    context("two buffers", (CGLPixelFormatAttribute[]){kCGLPFADoubleBuffer, 0});
    context("one buffer", (CGLPixelFormatAttribute[]){kCGLPFAColorSize, 24, 0});
    context("two buffers and two auxiliary ones", (CGLPixelFormatAttribute[]){kCGLPFADoubleBuffer, kCGLPFAAuxBuffers, 2, 0});
    return 0;
}
