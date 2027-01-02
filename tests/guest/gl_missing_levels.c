// sdk: 10.6
// framework: OpenGL
// Textures with a level or a face that was never defined: OpenGL draws them black.
#include "gl_offscreen.h"

enum { SIZE = 256 };

static GLuint programs[2];

static void make_programs(void)
{
    static const char *const text[2] = {"!!ARBfp1.0\nTEX result.color, fragment.texcoord, texture[0], 2D;\nEND\n",
                                        "!!ARBfp1.0\nTEX result.color, fragment.texcoord, texture[0], CUBE;\nEND\n"};
    glGenProgramsARB(2, programs);
    for (int k = 0; k < 2; ++k) {
        glBindProgramARB(GL_FRAGMENT_PROGRAM_ARB, programs[k]);
        glProgramStringARB(GL_FRAGMENT_PROGRAM_ARB, GL_PROGRAM_FORMAT_ASCII_ARB, (int)strlen(text[k]), text[k]);
    }
}

static void draw_with(const char *what, GLenum target, int program)
{
    unsigned char p[4];
    if (program) glEnable(GL_FRAGMENT_PROGRAM_ARB), glBindProgramARB(GL_FRAGMENT_PROGRAM_ARB, programs[target == GL_TEXTURE_CUBE_MAP]);
    glClearColor(0, 1, 0, 1), glClear(GL_COLOR_BUFFER_BIT);
    glEnable(target);
    glColor4f(1, 1, 1, 1);
    glBegin(GL_QUADS);
    static const float at[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
    for (int k = 0; k < 4; ++k) {
        if (target == GL_TEXTURE_CUBE_MAP) glTexCoord3f(-1, at[k][0], at[k][1]);
        else glTexCoord2f(at[k][0], at[k][1]);
        glVertex2f(at[k][0], at[k][1]);
    }
    glEnd();
    glDisable(target), glDisable(GL_FRAGMENT_PROGRAM_ARB);
    glReadPixels(8, 8, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
    printf("%s%s: %d %d %d %d, error %x\n", what, program ? ", program" : "", p[0], p[1], p[2], p[3], glGetError());
}

static void draw(const char *what, GLenum target)
{
    draw_with(what, target, 0), draw_with(what, target, 1);
}

static GLuint start(GLenum target, GLenum filter)
{
    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(target, t);
    glTexParameteri(target, GL_TEXTURE_MIN_FILTER, filter);
    glTexParameteri(target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    return t;
}

int main(void)
{
    static unsigned char white[SIZE * SIZE * 4];
    memset(white, 255, sizeof(white));
    if (!offscreen_open(64, 64, 0, 0)) return 1;
    GLuint fbo, target;
    glGenFramebuffersEXT(1, &fbo), glGenTextures(1, &target);
    glBindTexture(GL_TEXTURE_2D, target);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fbo);
    glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, target, 0);
    make_programs();
    glGetError();
    start(GL_TEXTURE_2D, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 1, GL_RGBA8, SIZE / 2, SIZE / 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    draw("only level 1", GL_TEXTURE_2D);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 1);
    draw("from level 1 on", GL_TEXTURE_2D);
    start(GL_TEXTURE_2D, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, SIZE, SIZE, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 2);
    draw("base level missing", GL_TEXTURE_2D);
    start(GL_TEXTURE_CUBE_MAP, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X, 0, GL_RGBA8, SIZE, SIZE, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    draw("one face", GL_TEXTURE_CUBE_MAP);
    for (int k = 1; k < 6; ++k) glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + k, 0, GL_RGBA8, SIZE, SIZE, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    draw("all faces", GL_TEXTURE_CUBE_MAP);
    start(GL_TEXTURE_2D, GL_NEAREST);
    draw("nothing defined", GL_TEXTURE_2D);
    offscreen_close();
    return 0;
}
