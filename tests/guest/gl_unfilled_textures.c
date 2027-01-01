/* A level that is defined without data holds zeros until something is stored. */
#include "gl_offscreen.h"

static GLuint frame;
static unsigned char red[256 * 256 * 4];

static void quad(void)
{
    glBegin(GL_QUADS);
    for (int c = 0; c < 4; ++c) {
        float x = c == 1 || c == 2, y = c > 1;
        glTexCoord2f(x, y);
        glVertex2f(2 * x - 1, 2 * y - 1);
    }
    glEnd();
}

static void pixel(const char *what, int x, int y)
{
    unsigned char c[4];
    glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, c);
    printf("%s: %d %d %d %d, error %x\n", what, c[0], c[1], c[2], c[3], glGetError());
}

static void clear(void)
{
    glClearColor(0.2f, 0.4f, 0.6f, 0.8f);
    glClear(GL_COLOR_BUFFER_BIT);
}

static GLuint make(GLenum target)
{
    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(target, t);
    glTexParameteri(target, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    return t;
}

static void image(int level, int size, const void *data) { glTexImage2D(GL_TEXTURE_2D, level, GL_RGBA8, size, size, 0, GL_RGBA, GL_UNSIGNED_BYTE, data); }

static void show(const char *what)
{
    clear();
    glEnable(GL_TEXTURE_2D);
    quad();
    pixel(what, 8, 8);
    glDisable(GL_TEXTURE_2D);
}

static GLuint attach(GLuint texture)
{
    GLuint f;
    glGenFramebuffersEXT(1, &f);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, f);
    if (texture) glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, texture, 0);
    return f;
}

static void formats(void)
{
    static const struct { const char *name; GLenum internal, format, type; } all[] = {
        {"rgba8", GL_RGBA8, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV}, {"rgb8", GL_RGB8, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV}, {"rgb5", GL_RGB5, GL_RGB, GL_UNSIGNED_SHORT_5_6_5},
        {"rgba4", GL_RGBA4, GL_BGRA, GL_UNSIGNED_SHORT_4_4_4_4_REV}, {"rgb5 a1", GL_RGB5_A1, GL_BGRA, GL_UNSIGNED_SHORT_1_5_5_5_REV}, {"rgb10 a2", GL_RGB10_A2, GL_BGRA, GL_UNSIGNED_INT_2_10_10_10_REV},
        {"alpha", GL_ALPHA8, GL_ALPHA, GL_UNSIGNED_BYTE}, {"luminance", GL_LUMINANCE8, GL_LUMINANCE, GL_UNSIGNED_BYTE}, {"luminance alpha", GL_LUMINANCE8_ALPHA8, GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE},
        {"intensity", GL_INTENSITY8, GL_LUMINANCE, GL_UNSIGNED_BYTE}, {"rgba half", GL_RGBA16F_ARB, GL_RGBA, GL_HALF_FLOAT_ARB}, {"rgba float", GL_RGBA32F_ARB, GL_RGBA, GL_FLOAT}, {"rgb half", GL_RGB16F_ARB, GL_RGB, GL_HALF_FLOAT_ARB},
        {"srgb", GL_SRGB8_ALPHA8_EXT, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV}, {"dxt1", GL_COMPRESSED_RGBA_S3TC_DXT1_EXT, GL_RGBA, GL_UNSIGNED_BYTE}, {"dxt5", GL_COMPRESSED_RGBA_S3TC_DXT5_EXT, GL_RGBA, GL_UNSIGNED_BYTE},
    };
    for (unsigned k = 0; k < sizeof(all) / sizeof(all[0]); ++k) {
        GLuint t = make(GL_TEXTURE_2D);
        glTexImage2D(GL_TEXTURE_2D, 0, (GLint)all[k].internal, 200, 120, 0, all[k].format, all[k].type, NULL);
        show(all[k].name);
        glDeleteTextures(1, &t);
    }
}

static void parts(void)
{
    make(GL_TEXTURE_2D);
    image(0, 256, NULL);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 64, 64, GL_RGBA, GL_UNSIGNED_BYTE, red);
    clear();
    glEnable(GL_TEXTURE_2D);
    quad();
    glDisable(GL_TEXTURE_2D);
    pixel("the part with data", 1, 1);
    pixel("the rest", 12, 12);
    make(GL_TEXTURE_2D);
    image(0, 256, NULL);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 256, 256, GL_RGBA, GL_UNSIGNED_BYTE, red);
    show("all of it stored later");
    image(0, 256, NULL);
    show("defined again");
    image(0, 128, NULL);
    show("defined again in another size");
}

static void levels(void)
{
    static const char *const names[] = {"no data at all", "level 0 with data", "level 1 with data", "both with data"};
    for (int k = 0; k < 4; ++k)
        for (int l = 0; l < 2; ++l) {
            char what[60];
            snprintf(what, sizeof(what), "%s, level %d", names[k], l);
            make(GL_TEXTURE_2D);
            image(0, 256, k & 1 ? red : NULL);
            image(1, 128, k & 2 ? red : NULL);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, l);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, l);
            show(what);
        }
    make(GL_TEXTURE_2D);
    image(1, 128, NULL);
    image(0, 256, red);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 1);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
    show("the smaller level first");
    make(GL_TEXTURE_2D);
    image(0, 256, NULL);
    glGenerateMipmapEXT(GL_TEXTURE_2D);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
    show("levels made from nothing");
}

static void others(void)
{
    char what[40];
    make(GL_TEXTURE_CUBE_MAP);
    for (int k = 0; k < 6; ++k) glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + k, 0, GL_RGBA8, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, k & 1 ? NULL : red);
    glEnable(GL_TEXTURE_CUBE_MAP);
    for (int k = 0; k < 6; ++k) {
        float v[3] = {0, 0, 0};
        v[k / 2] = k & 1 ? -1 : 1;
        clear();
        glBegin(GL_QUADS);
        for (int c = 0; c < 4; ++c) {
            glTexCoord3fv(v);
            glVertex2f(c == 1 || c == 2 ? 1 : -1, c > 1 ? 1 : -1);
        }
        glEnd();
        snprintf(what, sizeof(what), "cube face %d", k);
        pixel(what, 8, 8);
    }
    glDisable(GL_TEXTURE_CUBE_MAP);
    make(GL_TEXTURE_3D);
    glTexImage3D(GL_TEXTURE_3D, 0, GL_RGBA8, 64, 64, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glTexSubImage3D(GL_TEXTURE_3D, 0, 0, 0, 3, 64, 64, 1, GL_RGBA, GL_UNSIGNED_BYTE, red);
    glEnable(GL_TEXTURE_3D);
    for (int k = 0; k < 8; ++k) {
        clear();
        glBegin(GL_QUADS);
        for (int c = 0; c < 4; ++c) {
            glTexCoord3f(0.5f, 0.5f, (k + 0.5f) / 8);
            glVertex2f(c == 1 || c == 2 ? 1 : -1, c > 1 ? 1 : -1);
        }
        glEnd();
        snprintf(what, sizeof(what), "slice %d", k);
        pixel(what, 8, 8);
    }
    glDisable(GL_TEXTURE_3D);
}

static void targets(void)
{
    for (int k = 0; k < 2; ++k) {
        GLuint f = attach(0), b;
        glGenRenderbuffersEXT(1, &b);
        glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, b);
        glRenderbufferStorageEXT(GL_RENDERBUFFER_EXT, k ? GL_RGB8 : GL_RGBA8, 200, 200);
        glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_RENDERBUFFER_EXT, b);
        pixel(k ? "renderbuffer of three channels" : "renderbuffer", 100, 100);
        glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, frame);
        glDeleteFramebuffersEXT(1, &f);
    }
    /* a picture that only a part is drawn into, made while another one is being drawn */
    clear();
    quad();
    GLuint t = make(GL_TEXTURE_2D);
    image(0, 64, NULL);
    GLuint f = attach(t);
    glEnable(GL_SCISSOR_TEST);
    glScissor(0, 0, 32, 32);
    clear();
    glDisable(GL_SCISSOR_TEST);
    pixel("the part drawn into", 10, 10);
    pixel("the part not drawn into", 50, 50);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, frame);
    glDeleteFramebuffersEXT(1, &f);
    clear();
    make(GL_TEXTURE_2D);
    glCopyTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 0, 0, 64, 64, 0);
    glEnable(GL_TEXTURE_2D);
    quad();
    glDisable(GL_TEXTURE_2D);
    pixel("copied", 1, 1);
    pixel("copied from beyond the frame", 14, 14);
}

int main(void)
{
    GLuint colours;
    for (int k = 0; k < 256 * 256; ++k) red[k * 4] = red[k * 4 + 3] = 255;
    if (!offscreen_open(16, 16, 0, 0)) return 1;
    frame = attach(0);
    glGenRenderbuffersEXT(1, &colours);
    glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, colours);
    glRenderbufferStorageEXT(GL_RENDERBUFFER_EXT, GL_RGBA8, 16, 16);
    glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_RENDERBUFFER_EXT, colours);
    while (glGetError()) {}
    glViewport(0, 0, 16, 16);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    formats();
    parts();
    levels();
    others();
    targets();
    offscreen_close();
    return 0;
}
