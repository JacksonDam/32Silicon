// sdk: 10.6
// framework: OpenGL
#include "gl_offscreen.h"

/* Every color of a texture comes from the right channel of the program's pixels, whatever the two formats are,
   and the level's parameters tell what the format keeps. */

static const struct {
    const char *name;
    GLint internal;
    GLenum format, type;
} cases[] = {
    {"rgb10 from rgba bytes", GL_RGB10, GL_RGBA, GL_UNSIGNED_BYTE},
    {"rgb10_a2 from rgba bytes", GL_RGB10_A2, GL_RGBA, GL_UNSIGNED_BYTE},
    {"rgb10_a2 from bgra 2_10_10_10", GL_RGB10_A2, GL_BGRA, GL_UNSIGNED_INT_2_10_10_10_REV},
    {"rgba16 from bgra shorts", GL_RGBA16, GL_BGRA, GL_UNSIGNED_SHORT},
    {"rgba16 from abgr shorts", GL_RGBA16, GL_ABGR_EXT, GL_UNSIGNED_SHORT},
    {"rg8 from rgba bytes", 0x822B, GL_RGBA, GL_UNSIGNED_BYTE},
    {"rg8 from luminance bytes", 0x822B, GL_LUMINANCE, GL_UNSIGNED_BYTE},
    {"rg8 from luminance alpha bytes", 0x822B, GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE},
    {"rg16 from rgba bytes", 0x822C, GL_RGBA, GL_UNSIGNED_BYTE},
    {"r8 from green bytes", 0x8229, GL_GREEN, GL_UNSIGNED_BYTE},
    {"r32f from rgba bytes", 0x822E, GL_RGBA, GL_UNSIGNED_BYTE},
    {"rg16f from rgba bytes", 0x822F, GL_RGBA, GL_UNSIGNED_BYTE},
    {"rg16f from bgra floats", 0x822F, GL_BGRA, GL_FLOAT},
    {"r11f_g11f_b10f from rgba bytes", GL_R11F_G11F_B10F_EXT, GL_RGBA, GL_UNSIGNED_BYTE},
    {"rgb9_e5 from rgba bytes", GL_RGB9_E5_EXT, GL_RGBA, GL_UNSIGNED_BYTE},
    {"rgba16f from luminance bytes", GL_RGBA16F_ARB, GL_LUMINANCE, GL_UNSIGNED_BYTE},
    {"rgba16f from luminance alpha bytes", GL_RGBA16F_ARB, GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE},
    {"rgba16f from alpha bytes", GL_RGBA16F_ARB, GL_ALPHA, GL_UNSIGNED_BYTE},
    {"rgb32f from luminance floats", GL_RGB32F_ARB, GL_LUMINANCE, GL_FLOAT},
    {"compressed red from rgba bytes", 0x8225, GL_RGBA, GL_UNSIGNED_BYTE},
    {"compressed rg from rgba bytes", 0x8226, GL_RGBA, GL_UNSIGNED_BYTE},
    {"3dc from luminance alpha bytes", 0x8837, GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE},
    {"rgba from rgba bytes", GL_RGBA, GL_RGBA, GL_UNSIGNED_BYTE},
    {"rgb from bgra bytes", GL_RGB, GL_BGRA, GL_UNSIGNED_BYTE},
    {"alpha from alpha bytes", GL_ALPHA, GL_ALPHA, GL_UNSIGNED_BYTE},
    {"alpha16 from alpha shorts", GL_ALPHA16, GL_ALPHA, GL_UNSIGNED_SHORT},
    {"luminance from luminance bytes", GL_LUMINANCE, GL_LUMINANCE, GL_UNSIGNED_BYTE},
    {"luminance16 from luminance shorts", GL_LUMINANCE16, GL_LUMINANCE, GL_UNSIGNED_SHORT},
    {"luminance alpha from bytes", GL_LUMINANCE_ALPHA, GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE},
    {"luminance16_alpha16 from shorts", GL_LUMINANCE16_ALPHA16, GL_LUMINANCE_ALPHA, GL_UNSIGNED_SHORT},
    {"intensity from luminance bytes", GL_INTENSITY, GL_LUMINANCE, GL_UNSIGNED_BYTE},
    {"intensity16 from rgba shorts", GL_INTENSITY16, GL_RGBA, GL_UNSIGNED_SHORT},
    {"dxt1 from rgb bytes", GL_COMPRESSED_RGB_S3TC_DXT1_EXT, GL_RGB, GL_UNSIGNED_BYTE},
    {"dxt5 from rgba bytes", GL_COMPRESSED_RGBA_S3TC_DXT5_EXT, GL_RGBA, GL_UNSIGNED_BYTE},
    {"depth16 from depth floats", GL_DEPTH_COMPONENT16, GL_DEPTH_COMPONENT, GL_FLOAT},
    {"depth24 stencil8 from 24_8", GL_DEPTH24_STENCIL8_EXT, GL_DEPTH_STENCIL_EXT, GL_UNSIGNED_INT_24_8_EXT},
    {"depth24 stencil8 from depth floats", GL_DEPTH24_STENCIL8_EXT, GL_DEPTH_COMPONENT, GL_FLOAT},
};

static int channels(GLenum f)
{
    switch (f) {
    case GL_RGB: return 3;
    case GL_LUMINANCE_ALPHA: return 2;
    case GL_LUMINANCE: case GL_ALPHA: case GL_GREEN: case GL_DEPTH_COMPONENT: return 1;
    default: return 4;
    }
}

static void fill(void *out, GLenum format, GLenum type)
{
    static const unsigned char value[4] = {0x28, 0x68, 0xa8, 0xe8};
    int n = channels(format);
    for (int p = 0; p < 16; ++p)
        for (int k = 0; k < n; ++k) {
            if (type == GL_UNSIGNED_BYTE) ((GLubyte *)out)[p * n + k] = value[k];
            else if (type == GL_UNSIGNED_SHORT) ((GLushort *)out)[p * n + k] = (GLushort)(value[k] * 257);
            else if (type == GL_FLOAT) ((GLfloat *)out)[p * n + k] = value[k] / 255.0f;
            else if (type == GL_UNSIGNED_INT_24_8_EXT) ((GLuint *)out)[p] = 0x68686805;
            else ((GLuint *)out)[p] = 0xffu << 24 | 0x28u << 22 | 0x68u << 12 | 0xa8u << 2;
        }
}

int main(void)
{
    static GLfloat pixels[64];
    if (!offscreen_open(16, 16, 0, 0)) return 1;
    glEnable(GL_TEXTURE_2D);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    for (unsigned k = 0; k < sizeof(cases) / sizeof(cases[0]); ++k) {
        static const GLenum asked[] = {GL_TEXTURE_RED_SIZE, GL_TEXTURE_GREEN_SIZE, GL_TEXTURE_BLUE_SIZE, GL_TEXTURE_ALPHA_SIZE,
                                       GL_TEXTURE_LUMINANCE_SIZE, GL_TEXTURE_INTENSITY_SIZE, GL_TEXTURE_DEPTH_SIZE, GL_TEXTURE_STENCIL_SIZE_EXT};
        static const char *const letters = "rgbalids";
        GLuint name;
        GLubyte c[4];
        GLint v = 0;
        glGenTextures(1, &name);
        glBindTexture(GL_TEXTURE_2D, name);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        fill(pixels, cases[k].format, cases[k].type);
        glTexImage2D(GL_TEXTURE_2D, 0, cases[k].internal, 4, 4, 0, cases[k].format, cases[k].type, pixels);
        printf("%s: error 0x%x", cases[k].name, glGetError());
        glColor4f(1, 0, 1, 0.5f);
        glBegin(GL_TRIANGLE_STRIP);
        glTexCoord2f(0, 0); glVertex2f(-1, -1);
        glTexCoord2f(1, 0); glVertex2f(1, -1);
        glTexCoord2f(0, 1); glVertex2f(-1, 1);
        glTexCoord2f(1, 1); glVertex2f(1, 1);
        glEnd();
        glReadPixels(8, 8, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, c);
        printf(", drawn %x %x %x %x", c[0] >> 4, c[1] >> 4, c[2] >> 4, c[3] >> 4);
        glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT, &v);
        printf(", format 0x%x,", v);
        for (int q = 0; q < 8; ++q) {
            v = -1;
            glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, asked[q], &v);
            if (v) printf(" %c%d", letters[q], v);
        }
        printf("\n");
        glDeleteTextures(1, &name);
    }

    GLushort heights[256], got[256];
    int kept = 0;
    GLuint name;
    glGenTextures(1, &name);
    glBindTexture(GL_TEXTURE_2D, name);
    for (int k = 0; k < 256; ++k) heights[k] = (GLushort)(k * 251 + 7);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE16, 16, 16, 0, GL_LUMINANCE, GL_UNSIGNED_SHORT, heights);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_LUMINANCE, GL_UNSIGNED_SHORT, got);
    for (int k = 0; k < 256; ++k) kept += got[k] == heights[k];
    printf("sixteen bits kept: %d of 256\n", kept);
    offscreen_close();
    return 0;
}
