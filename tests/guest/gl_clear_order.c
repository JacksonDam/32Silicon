// framework: OpenGL
// A glClear that nothing was drawn after still comes before everything that reads or writes its target later: small levels,
// uploads, readings, copies. The expected lines are those of a Mac program with Apple's OpenGL.
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <stdio.h>
#include <string.h>

static unsigned char texels[64 * 64 * 4];
static float depths[64 * 64];

static void fill(int r, int g, int b)
{
    for (int k = 0; k < 64 * 64; ++k) texels[4 * k] = r, texels[4 * k + 1] = g, texels[4 * k + 2] = b, texels[4 * k + 3] = 255;
}

static void show(const char *what, int x, int y)
{
    unsigned char p[4] = {9, 9, 9, 9};
    glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
    printf("%s: %d %d %d, error %x\n", what, p[0], p[1], p[2], glGetError());
}

static void clear(float r, float g, float b)
{
    glClearColor(r, g, b, 1);
    glClear(GL_COLOR_BUFFER_BIT);
}

static GLuint texture(int size)
{
    GLuint t;
    fill(128, 128, 128);
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, size, size, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
    return t;
}

static void draw(GLuint t)
{
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, t);
    glColor3f(1, 1, 1);
    glBegin(GL_QUADS);
    glTexCoord2f(0, 0), glVertex2f(-1, -1), glTexCoord2f(1, 0), glVertex2f(1, -1);
    glTexCoord2f(1, 1), glVertex2f(1, 1), glTexCoord2f(0, 1), glVertex2f(-1, 1);
    glEnd();
    glDisable(GL_TEXTURE_2D);
}

static void into(GLuint frame, GLuint t)
{
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, frame);
    if (t) glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, t, 0);
}

int main(void)
{
    static const CGLPixelFormatAttribute list[] = {kCGLPFAAccelerated, kCGLPFAColorSize, (CGLPixelFormatAttribute)24, (CGLPixelFormatAttribute)0};
    CGLPixelFormatObj format;
    CGLContextObj context;
    GLint n;
    GLuint frames[3], depth;
    CGLChoosePixelFormat(list, &format, &n);
    CGLCreateContext(format, NULL, &context);
    CGLSetCurrentContext(context);
    GLuint big = texture(64), small = texture(16);
    glGenFramebuffersEXT(3, frames);

    into(frames[0], big);
    glBindTexture(GL_TEXTURE_2D, big);
    glGenerateMipmapEXT(GL_TEXTURE_2D);
    clear(1, 0, 0);
    glGenerateMipmapEXT(GL_TEXTURE_2D);
    into(frames[1], small);
    glViewport(0, 0, 16, 16);
    draw(big);
    show("small levels made after a clear", 8, 8);

    into(frames[0], 0);
    clear(1, 0, 0);
    fill(0, 0, 255);
    glBindTexture(GL_TEXTURE_2D, big);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 32, 64, GL_RGBA, GL_UNSIGNED_BYTE, texels);
    show("upload into a part after a clear", 5, 5);
    show("  the rest", 40, 5);
    clear(1, 0, 0);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
    show("new image after a clear", 5, 5);
    clear(1, 0, 0);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 32, 48, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
    show("new image of another size after a clear", 5, 5);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
    clear(0, 1, 0);
    memset(texels, 0, sizeof(texels));
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
    printf("image read after a clear: %d %d %d\n", texels[0], texels[1], texels[2]);

    /* the source of a copy gets new pixels after it */
    fill(0, 0, 255);
    glFlush();
    glBindTexture(GL_TEXTURE_2D, small);
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, 16, 16);
    glBindTexture(GL_TEXTURE_2D, big);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 64, 64, GL_RGBA, GL_UNSIGNED_BYTE, texels);
    into(frames[1], 0);
    show("copy made before its source was filled", 8, 8);
    into(frames[0], 0);
    show("  the source", 8, 8);

    for (int k = 0; k < 64 * 64; ++k) depths[k] = k % 64 < 32 ? 0.2f : 0.8f;
    glGenTextures(1, &depth);
    glBindTexture(GL_TEXTURE_2D, depth);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, 64, 64, 0, GL_DEPTH_COMPONENT, GL_FLOAT, NULL);
    glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_DEPTH_ATTACHMENT_EXT, GL_TEXTURE_2D, depth, 0);
    glViewport(0, 0, 64, 64);
    for (int k = 0; k < 2; ++k) {
        float z = 7;
        glDisable(GL_DEPTH_TEST);
        clear(0, 0, 0);
        if (k) glColor3f(1, 1, 0), glRectf(-1, -1, 1, 1);
        glClearDepth(1);
        glClear(GL_DEPTH_BUFFER_BIT);
        glBindTexture(GL_TEXTURE_2D, depth);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 64, 64, GL_DEPTH_COMPONENT, GL_FLOAT, depths);
        glEnable(GL_DEPTH_TEST);
        glColor3f(0, 1, 1);
        glRectf(-1, -1, 1, 1);
        show(k ? "depths after a drawing and a clear, near" : "depths after a clear, near", 5, 5);
        show("  far", 60, 5);
        glClearDepth(0.25);
        glClear(GL_DEPTH_BUFFER_BIT);
        glReadPixels(3, 3, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &z);
        printf("depth read after a clear: %.2f\n", z);
        glRectf(-1, -1, 1, 1);
        glClearDepth(0.75);
        glClear(GL_DEPTH_BUFFER_BIT);
        float all[64 * 64];
        glGetTexImage(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT, GL_FLOAT, all);
        printf("depth image read after a clear: %.2f\n", all[100]);
    }
    return 0;
}
