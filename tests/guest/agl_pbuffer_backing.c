// sdk: 10.6
// Pixel buffers keep their size when the context has a backing size for its window, as games in full screen set one.
#include <AGL/agl.h>
#include <Carbon/Carbon.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <stdio.h>

static void corner(int x, int y, int w, int h, float r, float g, float b)
{
    glEnable(GL_SCISSOR_TEST);
    glScissor(x, y, w, h);
    glClearColor(r, g, b, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
}

static void look(const char *name, int size)
{
    static const int at[4][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 1}};
    printf("%s", name);
    for (int k = 0; k < 4; ++k) {
        unsigned char p[4] = {0, 0, 0, 0};
        glReadPixels(at[k][0] * (size - 1), at[k][1] * (size - 1), 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
        printf(" %02x%02x%02x", p[0], p[1], p[2]);
    }
    printf(", error %x\n", glGetError());
}

int main(void)
{
    GLint attributes[] = {AGL_RGBA, AGL_RED_SIZE, 8, AGL_GREEN_SIZE, 8, AGL_BLUE_SIZE, 8, AGL_DEPTH_SIZE, 24, AGL_NONE};
    GLint backing[2] = {2560, 1600}, box[4];
    AGLPixelFormat format = aglCreatePixelFormat(attributes);
    AGLContext context = aglCreateContext(format, NULL), other = aglCreateContext(format, NULL);
    AGLPbuffer small = NULL, large = NULL;
    static unsigned char texels[64 * 64 * 4];
    GLuint texture;
    printf("backing %d %d\n", aglSetInteger(context, AGL_SURFACE_BACKING_SIZE, backing), aglEnable(context, AGL_ENABLE_SURFACE_BACKING_SIZE));
    printf("made %d %d\n", aglCreatePBuffer(64, 64, GL_TEXTURE_2D, GL_RGBA, 0, &small), aglCreatePBuffer(512, 512, GL_TEXTURE_2D, GL_RGBA, 0, &large));
    aglSetCurrentContext(context);
    for (int k = 0; k < 20; ++k) {
        printf("set %d\n", aglSetPBuffer(context, k & 1 ? large : small, 0, 0, aglGetVirtualScreen(context)));
        int size = k & 1 ? 512 : 64;
        if (!k) {
            glGetIntegerv(GL_VIEWPORT, box);
            printf("viewport %d %d\n", box[2], box[3]);
        }
        if (k > 1) look("kept", size);
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        corner(0, 0, size / 2, size / 2, 1, 0, 0);
        corner(size / 2, 0, size / 2, size / 2, 0, 1, 0);
        corner(0, size / 2, size / 2, size / 2, 0, 0, 1);
        corner(size / 2, size / 2, size / 2, size / 2, k & 1, 1, 1);
    }
    look("drawn", 512);
    aglSetCurrentContext(other);
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    printf("texture %d\n", aglTexImagePBuffer(other, small, GL_FRONT));
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
    for (int k = 0; k < 4; ++k) {
        const unsigned char *p = texels + 4 * ((k >> 1) * 63 * 64 + (k & 1) * 63);
        printf(" %02x%02x%02x", p[0], p[1], p[2]);
    }
    puts("");
    aglSetCurrentContext(NULL);
    aglDestroyContext(other);
    aglDestroyContext(context);
    aglDestroyPBuffer(small);
    aglDestroyPBuffer(large);
    return 0;
}
