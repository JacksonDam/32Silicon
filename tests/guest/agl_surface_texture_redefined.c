// sdk: 10.6
// framework: AGL
// framework: Carbon
// framework: OpenGL
// A tied texture that the program gives a compressed picture or a part of its window, and ties again later.
#include <AGL/agl.h>
#include <Carbon/Carbon.h>
#include <OpenGL/glext.h>
#include <stdio.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

static AGLContext reader, drawn;

static void swap_color(float red, float green, float blue)
{
    aglSetCurrentContext(drawn);
    glClearColor(red, green, blue, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    aglSwapBuffers(drawn);
    aglSetCurrentContext(reader);
}

static void show(const char *what, GLenum target, float size)
{
    GLubyte p[4], q[4];
    GLint width = 0;
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(target);
    glBegin(GL_QUADS);
    glTexCoord2f(0, 0), glVertex2f(-1, -1);
    glTexCoord2f(size, 0), glVertex2f(1, -1);
    glTexCoord2f(size, size), glVertex2f(1, 1);
    glTexCoord2f(0, size), glVertex2f(-1, 1);
    glEnd();
    glDisable(target);
    glReadPixels(5, 5, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
    glReadPixels(60, 60, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, q);
    glGetTexLevelParameteriv(target, 0, GL_TEXTURE_WIDTH, &width);
    printf("%s: %02x%02x%02x and %02x%02x%02x, width %d\n", what, p[0], p[1], p[2], q[0], q[1], q[2], width);
}

int main(void)
{
    GLint attributes[] = {AGL_RGBA, AGL_DOUBLEBUFFER, AGL_NONE};
    AGLPixelFormat format = aglChoosePixelFormat(NULL, 0, attributes);
    Rect r = {0, 0, 64, 64};
    WindowRef windows[2];
    for (int k = 0; k < 2; ++k) CreateNewWindow(kPlainWindowClass, 0, &r, &windows[k]);
    reader = aglCreateContext(format, NULL), drawn = aglCreateContext(format, NULL);
    aglSetDrawable(reader, GetWindowPort(windows[0])), aglSetDrawable(drawn, GetWindowPort(windows[1]));
    for (int k = 0; k < 2; ++k) {
        GLenum target = k ? GL_TEXTURE_RECTANGLE_ARB : GL_TEXTURE_2D;
        float all = k ? 64 : 1;
        GLuint t;
        swap_color(0, 1, 0);
        glGenTextures(1, &t);
        glBindTexture(target, t);
        glTexParameteri(target, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        aglSurfaceTexture(reader, target, GL_RGBA8, drawn);
        show("tied", target, all);
        if (k) {
            glClearColor(0, 1, 1, 1);
            glClear(GL_COLOR_BUFFER_BIT);
            glCopyTexImage2D(target, 0, GL_RGBA8, 0, 0, 8, 8, 0);
        } else {
            static const GLubyte red[8] = {0x00, 0xf8, 0x00, 0xf8};
            glCompressedTexImage2D(target, 0, GL_COMPRESSED_RGB_S3TC_DXT1_EXT, 4, 4, 0, sizeof(red), red);
        }
        swap_color(1, 1, 0);
        show(k ? "copied" : "compressed", target, k ? 8 : 1);
        aglSurfaceTexture(reader, target, GL_RGBA8, drawn);
        show("tied again", target, all);
        swap_color(1, 0, 1);
        show("swapped", target, all);
    }
    printf("errors %d %d\n", (int)aglGetError(), (int)glGetError());
    return 0;
}
