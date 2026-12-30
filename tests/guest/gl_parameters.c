// sdk: 10.6
// Which texture parameters are refused and what they leave behind, levels past the last one, and names that glGet and glIsEnabled know.
// Expected output is Apple's OpenGL with the same calls.
#include "gl_offscreen.h"

static const GLint values[] = {0, 1, 2, -1, GL_NEAREST, GL_LINEAR, GL_NEAREST_MIPMAP_NEAREST, GL_LINEAR_MIPMAP_LINEAR, GL_CLAMP, GL_REPEAT, GL_CLAMP_TO_EDGE,
                               GL_CLAMP_TO_BORDER, GL_MIRRORED_REPEAT, GL_MIRROR_CLAMP_EXT, GL_COMPARE_R_TO_TEXTURE, GL_LEQUAL, GL_ALWAYS, GL_LUMINANCE, GL_ALPHA,
                               GL_INTENSITY, 0x8A49, 0x8A4A};

static void parameters(const char *what, GLenum target)
{
    static const GLenum names[] = {GL_TEXTURE_MIN_FILTER, GL_TEXTURE_MAG_FILTER, GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_R, GL_TEXTURE_MIN_LOD, GL_TEXTURE_BASE_LEVEL,
                                   GL_TEXTURE_MAX_LEVEL, GL_TEXTURE_MAX_ANISOTROPY_EXT, GL_TEXTURE_COMPARE_MODE, GL_TEXTURE_COMPARE_FUNC, GL_DEPTH_TEXTURE_MODE,
                                   GL_TEXTURE_STORAGE_HINT_APPLE, 0x8A48, GL_TEXTURE_WIDTH, 0x1234};
    GLuint t;
    glGenTextures(1, &t);
    if (target != GL_PROXY_TEXTURE_2D && target != GL_TEXTURE_CUBE_MAP_POSITIVE_X) glBindTexture(target, t);
    printf("%s\n", what);
    for (int n = 0; n < (int)(sizeof(names) / 4); ++n) {
        GLint first = -7;
        glGetTexParameteriv(target, names[n], &first);
        printf("  %x starts %d, takes", names[n], first);
        GLenum error = glGetError();
        for (int v = 0; v < (int)(sizeof(values) / 4); ++v) {
            GLint before = -7, after = -7;
            glGetTexParameteriv(target, names[n], &before);
            glGetError();
            glTexParameteri(target, names[n], values[v]);
            GLenum refused = glGetError();
            glGetTexParameteriv(target, names[n], &after);
            glGetError();
            if (!refused) printf(" %x", values[v]);
            if (refused && after != before) printf(" (%x changes it)", values[v]);
            if (!refused && after != values[v]) printf(" (as %x)", after);
        }
        printf(", error %x\n", error);
    }
    glDeleteTextures(1, &t);
}

static void levels(int w, int h, int count)
{
    GLuint t;
    GLubyte p[4];
    static GLubyte image[64 * 64 * 4];
    glGenTextures(1, &t), glBindTexture(GL_TEXTURE_2D, t);
    for (int l = 0; l < count; ++l) {
        for (int k = 0; k < (int)sizeof(image); ++k) image[k] = (GLubyte)(k % 4 == 3 ? 255 : 17 * l);
        glTexImage2D(GL_TEXTURE_2D, l, GL_RGBA, w >> l ? w >> l : 1, h >> l ? h >> l : 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, image);
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
    glEnable(GL_TEXTURE_2D), glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    printf("%d by %d with %d levels:", w, h, count);
    for (int s = 4; s <= 128; s *= 2) {
        glBegin(GL_TRIANGLE_STRIP);
        for (int k = 0; k < 4; ++k) glTexCoord2f((k & 1) * s * 0.25f, (k >> 1) * s * 0.25f), glVertex2i((k & 1) * 2 - 1, (k >> 1) * 2 - 1);
        glEnd();
        glReadPixels(5, 5, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
        printf(" %d", p[0] / 17);
    }
    printf(" error %x\n", glGetError());
    glDisable(GL_TEXTURE_2D), glDeleteTextures(1, &t);
}

int main(void)
{
    static const GLenum names[] = {GL_CLIP_VOLUME_CLIPPING_HINT_EXT, GL_ARRAY_ELEMENT_LOCK_FIRST_EXT, GL_MULTISAMPLE_FILTER_HINT_NV, GL_FOG_DISTANCE_MODE_NV,
                                   GL_LIGHT_MODEL_SPECULAR_VECTOR_APPLE, GL_RGBA_FLOAT_MODE_ARB, GL_DRAW_BUFFER15_ARB, GL_POINT_SPRITE_R_MODE_NV,
                                   GL_ELEMENT_ARRAY_TYPE_APPLE, GL_COLOR_FLOAT_APPLE, GL_AUX_DEPTH_STENCIL_APPLE, GL_TEXTURE_BINDING_1D_ARRAY_EXT,
                                   GL_FRAMEBUFFER_SRGB_CAPABLE_EXT, GL_CLAMP_VERTEX_COLOR_ARB, GL_CLAMP_FRAGMENT_COLOR_ARB, GL_CLAMP_READ_COLOR_ARB};
    if (!offscreen_open(16, 16, 0, 0)) return 1;
    parameters("2D", GL_TEXTURE_2D);
    parameters("rectangle", GL_TEXTURE_RECTANGLE_EXT);
    parameters("cube", GL_TEXTURE_CUBE_MAP);
    parameters("one face of it", GL_TEXTURE_CUBE_MAP_POSITIVE_X);
    parameters("proxy", GL_PROXY_TEXTURE_2D);
    levels(64, 64, 7), levels(64, 64, 9), levels(48, 48, 7), levels(32, 8, 8), levels(1, 1, 3);
    for (int k = 0; k < (int)(sizeof(names) / 4); ++k) {
        GLint v = -7;
        glGetIntegerv(names[k], &v);
        printf("%x %d error %x\n", names[k], v, glGetError());
    }
    glClampColorARB(GL_CLAMP_READ_COLOR_ARB, GL_FALSE), glClampColorARB(GL_CLAMP_FRAGMENT_COLOR_ARB, 7);
    printf("clamping error %x", glGetError());
    GLint v[2];
    glGetIntegerv(GL_CLAMP_READ_COLOR_ARB, v), glGetIntegerv(GL_CLAMP_FRAGMENT_COLOR_ARB, v + 1);
    printf(" %x %x\n", v[0], v[1]);
    printf("enabled: lighting %d", glIsEnabled(GL_LIGHTING)), printf(" %x", glGetError());
    printf(", line width %d", glIsEnabled(GL_LINE_WIDTH)), printf(" %x", glGetError());
    printf(", nothing known %d", glIsEnabled(0x1234)), printf(" %x\n", glGetError());
    offscreen_close();
    return 0;
}
