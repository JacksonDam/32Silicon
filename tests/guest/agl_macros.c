// sdk: 10.6
// framework: AGL
// framework: OpenGL
// OpenGL through the table inside an AGLContext, as aglMacro.h does it.
#include <AGL/agl.h>
#include <OpenGL/gl.h>
#include <stdio.h>

static void color_through_the_library(float *out) { glGetFloatv(GL_COLOR_CLEAR_VALUE, out); }

#include <AGL/aglMacro.h>

static void clear(AGLContext agl_ctx, float red)
{
    glClearColor(red, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
}

static int red_of(AGLContext agl_ctx)
{
    unsigned char pixel[4] = {0};
    glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
    return pixel[0];
}

int main(void)
{
    static const GLint wanted[] = {AGL_RGBA, AGL_OFFSCREEN, AGL_PIXEL_SIZE, 32, AGL_NONE};
    static unsigned char one_pixels[16 * 16 * 4], two_pixels[16 * 16 * 4];
    AGLPixelFormat format = aglChoosePixelFormat(NULL, 0, wanted);
    AGLContext one = aglCreateContext(format, NULL), two = aglCreateContext(format, NULL);
    aglSetOffScreen(one, 16, 16, 64, one_pixels);
    aglSetOffScreen(two, 16, 16, 64, two_pixels);
    aglSetCurrentContext(one);
    {
        AGL_MACRO_DECLARE_VARIABLES()
        printf("current %d, vendor %d, version %d\n", agl_ctx == one, glGetString(GL_VENDOR) != NULL, glGetString(GL_VERSION) != NULL);
    }
    clear(one, 1);
    clear(two, 0.5f);
    printf("one %d two %d\n", red_of(one), red_of(two) / 8);
    float color[4];
    color_through_the_library(color);
    printf("the current context kept its colour %.1f and is still current %d\n", color[0], aglGetCurrentContext() == one);
    aglSetCurrentContext(NULL);
    printf("destroyed %d", aglDestroyContext(two));
    printf(", again %d", aglDestroyContext(two));
    printf(" error %d\n", aglGetError());
    aglDestroyContext(one);
    aglDestroyPixelFormat(format);
    return 0;
}
