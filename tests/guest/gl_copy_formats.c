// sdk: 10.6
// What glCopyTexImage2D and glCopyTexSubImage2D put into textures of the many formats, and copies and reads that reach over the edges.
// Expected output is Apple's OpenGL with the same calls; colors are rounded to 4 bits a channel.
#include "gl_offscreen.h"

static void scene(void)
{
    glClearColor(0, 0.8f, 0.6f, 0.2f), glClearDepth(1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST), glScissor(0, 0, 8, 16);
    glClearColor(1, 0.2f, 0.4f, 0.6f), glClearDepth(0.2);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
}

static void color(const GLubyte *p)
{
    printf(" ");
    for (int k = 0; k < 4; ++k) printf("%x", (p[k] + 8) / 17);
}

static GLuint texture(void)
{
    GLuint t;
    glGenTextures(1, &t), glBindTexture(GL_TEXTURE_2D, t);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    return t;
}

static void show(GLuint t)
{
    GLenum error = glGetError();
    printf(" %x", error);
    if (!error) {
        GLubyte p[2][4];
        glEnable(GL_TEXTURE_2D);
        glClearColor(0, 0, 0, 0), glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE), glColor4f(1, 0, 1, 0.4f);
        glBegin(GL_TRIANGLE_STRIP);
        for (int k = 0; k < 4; ++k) glTexCoord2i(k & 1, k >> 1), glVertex2i((k & 1) * 2 - 1, (k >> 1) * 2 - 1);
        glEnd();
        glDisable(GL_TEXTURE_2D);
        glReadPixels(3, 8, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p[0]);
        glReadPixels(13, 8, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p[1]);
        color(p[0]), color(p[1]);
    }
    glDeleteTextures(1, &t);
}

static void points(const GLubyte *image)
{
    for (int k = 0; k < 9; ++k) color(image + 4 * ((1 + k / 3 * 7) * 16 + 1 + k % 3 * 7));
}

int main(void)
{
    static const GLenum colors[] = {
        1, 4, GL_ALPHA, GL_RGB, GL_RGBA, GL_LUMINANCE, GL_LUMINANCE_ALPHA, GL_INTENSITY, GL_ALPHA8, GL_ALPHA16, GL_LUMINANCE8, GL_LUMINANCE16,
        GL_LUMINANCE8_ALPHA8, GL_LUMINANCE16_ALPHA16, GL_INTENSITY8, GL_INTENSITY16, GL_RGB8, GL_RGB10, GL_RGB16, GL_RGBA4, GL_RGBA8, GL_RGB10_A2, GL_RGBA16,
        GL_COMPRESSED_ALPHA, GL_COMPRESSED_LUMINANCE, GL_COMPRESSED_INTENSITY, GL_COMPRESSED_RGB, GL_COMPRESSED_RGBA, GL_COMPRESSED_RGB_S3TC_DXT1_EXT,
        GL_COMPRESSED_RGBA_S3TC_DXT3_EXT, GL_COMPRESSED_RGBA_S3TC_DXT5_EXT, GL_RGBA32F_ARB, GL_RGB32F_ARB, GL_ALPHA32F_ARB, GL_LUMINANCE32F_ARB,
        GL_LUMINANCE_ALPHA32F_ARB, GL_RGBA16F_ARB, GL_RGB16F_ARB, GL_ALPHA16F_ARB, GL_LUMINANCE16F_ARB, GL_SRGB8_EXT, GL_SRGB8_ALPHA8_EXT,
        GL_SLUMINANCE8_EXT, GL_SLUMINANCE8_ALPHA8_EXT, GL_STENCIL_INDEX,
    };
    static const GLenum depths[] = {GL_DEPTH_COMPONENT, GL_DEPTH_COMPONENT16, GL_DEPTH_COMPONENT24, GL_DEPTH_COMPONENT32, GL_DEPTH24_STENCIL8_EXT};
    static const int regions[][6] = {{0, 0, -4, -4, 16, 16}, {0, 0, 8, 8, 16, 16}, {0, 0, 20, 20, 8, 8}, {4, 4, 0, 0, 16, 16}, {0, 0, 0, 0, 32, 32},
                                     {-1, 0, 0, 0, 4, 4}, {0, 0, 0, 0, 0, 0}, {2, 2, 4, 4, -1, 4}};
    if (!offscreen_open(16, 16, 1, 0)) return 1;
    for (int k = 0; k < (int)(sizeof(colors) / 4 + sizeof(depths) / 4); ++k) {
        int depth = k >= (int)(sizeof(colors) / 4), both = depth && depths[k - sizeof(colors) / 4] == GL_DEPTH24_STENCIL8_EXT;
        GLenum f = depth ? depths[k - sizeof(colors) / 4] : colors[k];
        GLuint t = texture();
        printf("%x", f);
        scene();
        glCopyTexImage2D(GL_TEXTURE_2D, 0, f, 0, 0, 16, 16, 0);
        show(t);
        if (f != GL_STENCIL_INDEX) {
            t = texture();
            glTexImage2D(GL_TEXTURE_2D, 0, (GLint)f, 16, 16, 0, both ? GL_DEPTH_STENCIL_EXT : depth ? GL_DEPTH_COMPONENT : GL_RGBA,
                         both ? GL_UNSIGNED_INT_24_8_EXT : depth ? GL_FLOAT : GL_UNSIGNED_BYTE, NULL);
            scene();
            glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, 16, 16);
            show(t);
        }
        printf("\n");
    }
    for (int k = 0; k < 8; ++k) {
        static GLubyte image[16 * 16 * 4];
        const int *r = regions[k];
        GLuint t = texture();
        memset(image, 0x11, sizeof(image));
        scene();
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, image);
        glCopyTexSubImage2D(GL_TEXTURE_2D, 0, r[0], r[1], r[2], r[3], r[4], r[5]);
        printf("part %d copied %x", k, glGetError());
        glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, image);
        points(image);
        memset(image, 0x22, sizeof(image));
        glReadPixels(r[2], r[3], r[4] > 16 ? 16 : r[4], r[5] > 16 ? 16 : r[5], GL_RGBA, GL_UNSIGNED_BYTE, image);
        printf(" read %x", glGetError());
        points(image);
        printf("\n");
        glDeleteTextures(1, &t);
    }
    offscreen_close();
    return 0;
}
