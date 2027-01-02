/* What a surface of a game is lit with: compressed colours, two channel normals, cubes and a table of colours in a volume, sixteen
   units at once, local parameters, and levels that come late from another context. A surface whose textures went missing is one flat
   colour. */
#include "gl_offscreen.h"

enum { SIZE = 64 };
static unsigned char picture[SIZE * SIZE * 4];
static const GLenum kinds[] = {GL_COMPRESSED_RGB_S3TC_DXT1_EXT, GL_COMPRESSED_RGBA_S3TC_DXT3_EXT, GL_COMPRESSED_RGBA_S3TC_DXT5_EXT};
static const char *const names[] = {"dxt1", "dxt3", "dxt5"};

static unsigned char value(unsigned k) { return (unsigned char)((k * 2654435761u) >> 23); }

static void show(const char *name)
{
    int seen[256] = {0}, colours = 0;
    unsigned long sum[4] = {0};
    glReadPixels(0, 0, SIZE, SIZE, GL_RGBA, GL_UNSIGNED_BYTE, picture);
    for (int k = 0; k < SIZE * SIZE; ++k) {
        for (int c = 0; c < 4; ++c) sum[c] += picture[4 * k + c];
        seen[(picture[4 * k] * 7 + picture[4 * k + 1] * 3 + picture[4 * k + 2]) & 255] = 1;
    }
    for (int k = 0; k < 256; ++k) colours += seen[k];
    printf("%s: %.0f %.0f %.0f %.0f, %s\n", name, sum[0] / 4096. / 4, sum[1] / 4096. / 4, sum[2] / 4096. / 4, sum[3] / 4096. / 4,
           colours < 2 ? "flat" : "varied");
    glClear(GL_COLOR_BUFFER_BIT);
}

static void quad(float most)
{
    glBegin(GL_QUADS);
    for (int k = 0; k < 4; ++k) {
        float x = k == 1 || k == 2, y = k > 1;
        glMultiTexCoord2f(GL_TEXTURE0, x * most, y * most);
        glMultiTexCoord3f(GL_TEXTURE1, 2 * x - 1, 2 * y - 1, 1);
        glVertex2f(2 * x - 1, 2 * y - 1);
    }
    glEnd();
}

static void program(const char *body)
{
    char text[4096];
    int n = snprintf(text, sizeof(text), "!!ARBfp1.0\nTEMP a, b, c;\n%sEND\n", body);
    glProgramStringARB(GL_FRAGMENT_PROGRAM_ARB, GL_PROGRAM_FORMAT_ASCII_ARB, n, text);
    GLint at;
    glGetIntegerv(GL_PROGRAM_ERROR_POSITION_ARB, &at);
    if (at != -1) printf("program stops at %d: %s\n", at, body + (at > 32 ? at - 32 : 0));
}

static void compressed(GLenum target, GLenum kind, int size, int level, unsigned seed)
{
    unsigned char data[32 * 32];
    int blocks = (size + 3) / 4, bytes = blocks * blocks * (kind == kinds[0] ? 8 : 16);
    for (int k = 0; k < bytes; ++k) data[k] = value(seed + (unsigned)k);
    glCompressedTexImage2DARB(target, level, kind, size, size, 0, bytes, data);
}

static GLuint texture(GLenum target, GLenum least)
{
    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(target, t);
    glTexParameteri(target, GL_TEXTURE_MIN_FILTER, (GLint)least);
    glTexParameteri(target, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    return t;
}

int main(void)
{
    if (!offscreen_open(SIZE, SIZE, 0, 0)) return 1;
    const char *all = (const char *)glGetString(GL_EXTENSIONS);
    GLint units = 0;
    glGetIntegerv(GL_MAX_TEXTURE_IMAGE_UNITS_ARB, &units);
    printf("depth bounds %s, %s units\n", strstr(all, "GL_EXT_depth_bounds_test") ? "offered" : "not offered", units >= 16 ? "enough" : "too few");
    glEnable(GL_FRAGMENT_PROGRAM_ARB);
    char name[80];

    program("TEX result.color, fragment.texcoord[0], texture[0], 2D;\n");
    for (int k = 0; k < 3; ++k) {
        for (int missing = 0; missing < 2; ++missing) {
            texture(GL_TEXTURE_2D, GL_LINEAR_MIPMAP_LINEAR);
            for (int level = 0, size = 32; size; ++level, size /= 2)
                if (!missing || size > 2) compressed(GL_TEXTURE_2D, kinds[k], size, level, (unsigned)(level * 977 + k));
            if (missing) glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 3);
            snprintf(name, sizeof(name), "%s%s", names[k], missing ? " without its last levels" : "");
            quad(5);
            show(name);
        }
    }

    unsigned char data[32 * 32 * 8];
    for (unsigned k = 0; k < sizeof(data); ++k) data[k] = value(k);
    GLuint normals = texture(GL_TEXTURE_2D, GL_LINEAR_MIPMAP_NEAREST);
    for (int level = 0, size = 32; size; ++level, size /= 2)
        glTexImage2D(GL_TEXTURE_2D, level, GL_LUMINANCE_ALPHA, size, size, 0, GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE, data);
    /* Metal filters across the edges of a cube and takes smaller levels there, Apple's OpenGL doesn't */
    GLuint cube = texture(GL_TEXTURE_CUBE_MAP, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    for (int face = 0; face < 6; ++face)
        for (int level = 0, size = 16; size; ++level, size /= 2) compressed(GL_TEXTURE_CUBE_MAP_POSITIVE_X + (GLenum)face, kinds[0], size, level, (unsigned)(face * 91 + level));
    program("TEX a, fragment.texcoord[0], texture[0], 2D;\nMOV result.color, a.xwyw;\n");
    glBindTexture(GL_TEXTURE_2D, normals);
    quad(2);
    show("two channels");
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_CUBE_MAP, cube);
    glActiveTexture(GL_TEXTURE0);
    program("TEX a, fragment.texcoord[0], texture[0], 2D;\nMAD a.xy, a.wyzw, 2, -1;\nDP3 a.z, a, a;\nMAD a.z, -a.z, .5, 1;\n"
            "TEX b, a, texture[1], CUBE;\nMUL result.color, b, program.local[3];\n");
    glProgramLocalParameter4fARB(GL_FRAGMENT_PROGRAM_ARB, 3, 1, .5f, .25f, 1);
    quad(2);
    show("a normal into a cube");
    glProgramLocalParameter4fARB(GL_FRAGMENT_PROGRAM_ARB, 3, .25f, .5f, 1, 1);
    quad(2);
    show("another local parameter");

    char many[2048] = "MOV a, 0;\n";
    for (int k = 0; k < 16; ++k) {
        char line[128];
        snprintf(line, sizeof(line), "TEX b, fragment.texcoord[0], texture[%d], 2D;\nMAD a, b, program.local[%d], a;\n", k, k);
        strcat(many, line);
        glActiveTexture((GLenum)(GL_TEXTURE0 + k));
        texture(GL_TEXTURE_2D, GL_NEAREST);
        unsigned char colour[16];
        for (int i = 0; i < 16; ++i) colour[i] = (unsigned char)((k * 13 + i * 5) * 2);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, colour);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    }
    strcat(many, "MOV result.color, a;\n");
    program(many);
    for (int only = 0; only < 16; only += 5) {
        for (int k = 0; k < 16; ++k) glProgramLocalParameter4fARB(GL_FRAGMENT_PROGRAM_ARB, (GLuint)k, k == only, k == only, k == only, k == only);
        snprintf(name, sizeof(name), "unit %d of sixteen", only);
        quad(1);
        show(name);
    }

    GLuint table, scene, buffer;
    glActiveTexture(GL_TEXTURE0);
    scene = texture(GL_TEXTURE_2D, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F_ARB, SIZE, SIZE, 0, GL_RGBA, GL_FLOAT, NULL);
    table = texture(GL_TEXTURE_3D, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
    glTexImage3D(GL_TEXTURE_3D, 0, GL_RGBA16F_ARB, 16, 16, 16, 0, GL_RGBA, GL_FLOAT, NULL);
    glGenFramebuffersEXT(1, &buffer);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, buffer);
    glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, scene, 0);
    for (int k = 0; k < 16; ++k) {
        program("MUL a, fragment.position, .0625;\nFRC a, a;\nMOV a.z, program.local[0].x;\nMUL result.color, a.yzxw, program.local[1];\n");
        glProgramLocalParameter4fARB(GL_FRAGMENT_PROGRAM_ARB, 0, (k + .5f) / 16, 0, 0, 0);
        glProgramLocalParameter4fARB(GL_FRAGMENT_PROGRAM_ARB, 1, 1, .75f, .5f, 1);
        glRecti(-1, -1, 1, 1);
        glBindTexture(GL_TEXTURE_3D, table);
        glCopyTexSubImage3D(GL_TEXTURE_3D, 0, 0, 0, k, 16 * (k & 3), 16 * (k >> 2), 16, 16);
    }
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
    program("TEX a, fragment.texcoord[0], texture[0], 2D;\nTEX result.color, a.xwyy, texture[1], 3D;\n");
    glBindTexture(GL_TEXTURE_2D, normals);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_3D, table);
    glActiveTexture(GL_TEXTURE0);
    quad(1);
    show("a table of colours");

    CGLContextObj other;
    CGLCreateContext(offscreen_format, offscreen_context, &other);
    GLuint late = texture(GL_TEXTURE_2D, GL_LINEAR_MIPMAP_LINEAR);
    glBindTexture(GL_TEXTURE_2D, late);
    program("TEX result.color, fragment.texcoord[0], texture[0], 2D;\n");
    quad(5);
    show("nothing yet");
    for (int first = 3; first >= 0; --first) {
        glFlush();
        CGLSetCurrentContext(other);
        glBindTexture(GL_TEXTURE_2D, late);
        for (int level = first; level < (first == 3 ? 6 : first + 1); ++level) compressed(GL_TEXTURE_2D, kinds[2], 32 >> level, level, (unsigned)(level * 31));
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, first);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 5);
        glFlush();
        CGLSetCurrentContext(offscreen_context);
        glBindTexture(GL_TEXTURE_2D, 0);
        glBindTexture(GL_TEXTURE_2D, late);
        snprintf(name, sizeof(name), "level %d from another context", first);
        quad(2);
        show(name);
    }
    printf("error 0x%04x\n", glGetError());
    CGLDestroyContext(other);
    offscreen_close();
    return 0;
}
