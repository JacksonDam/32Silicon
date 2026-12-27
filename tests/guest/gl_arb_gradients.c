#define GL_SILENCE_DEPRECATION
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <stdio.h>
#include <string.h>

/* TXD, a texture lookup with its own derivatives: they pick the mipmap level, each of which has its own colour. */

#define SIZE 64

static const unsigned char levels[7][4] = {
    {255, 0, 0, 255}, {0, 255, 0, 255}, {0, 0, 255, 255}, {255, 255, 0, 255}, {0, 255, 255, 255}, {255, 0, 255, 255}, {255, 255, 255, 255},
};

static void program(GLuint name, const char *lookup)
{
    char source[512];
    snprintf(source, sizeof(source),
             "!!ARBfp1.0\nOPTION NV_fragment_program2;\nTEMP r;\n"
             "PARAM at = {0.5, 0.5, 0.25, 1};\nPARAM d = program.env[0];\n%s\nMOVR result.color, r;\nEND\n", lookup);
    glBindProgramARB(GL_FRAGMENT_PROGRAM_ARB, name);
    glProgramStringARB(GL_FRAGMENT_PROGRAM_ARB, GL_PROGRAM_FORMAT_ASCII_ARB, (GLsizei)strlen(source), source);
    GLint position;
    glGetIntegerv(GL_PROGRAM_ERROR_POSITION_ARB, &position);
    if (position != -1) printf("error at %d: %s\n", (int)position, glGetString(GL_PROGRAM_ERROR_STRING_ARB));
    glGetError();
}

/* the level whose texels are `texels` of level 0 wide */
static void draw(const char *label, float texels)
{
    unsigned char p[4];
    glProgramEnvParameter4fARB(GL_FRAGMENT_PROGRAM_ARB, 0, texels / SIZE, 0, texels, 0);
    glClearColor(0.2f, 0.2f, 0.2f, 0.2f);
    glClear(GL_COLOR_BUFFER_BIT);
    glRectf(-1, -1, 1, 1);
    glReadPixels(4, 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
    printf("%s %g: %02x%02x%02x%02x\n", label, texels, p[0], p[1], p[2], p[3]);
}

int main(void)
{
    CGLPixelFormatAttribute attributes[] = {kCGLPFAAccelerated, kCGLPFAColorSize, 24, kCGLPFAAlphaSize, 8, 0};
    CGLPixelFormatObj format;
    GLint screens;
    CGLChoosePixelFormat(attributes, &format, &screens);
    CGLContextObj ctx;
    CGLCreateContext(format, NULL, &ctx);
    CGLSetCurrentContext(ctx);
    GLuint fbo, color, programs[4], textures[4];
    glGenFramebuffersEXT(1, &fbo);
    glGenRenderbuffersEXT(1, &color);
    glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, color);
    glRenderbufferStorageEXT(GL_RENDERBUFFER_EXT, GL_RGBA8, 8, 8);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fbo);
    glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_RENDERBUFFER_EXT, color);
    glViewport(0, 0, 8, 8);
    static unsigned char pixels[SIZE * SIZE * 4];
    static float depth[SIZE * SIZE];
    glGenTextures(4, textures);
    static const GLenum targets[] = {GL_TEXTURE_2D, GL_TEXTURE_CUBE_MAP, GL_TEXTURE_2D, GL_TEXTURE_RECTANGLE_ARB};
    for (int t = 0; t < 4; ++t) {
        glActiveTexture(GL_TEXTURE0 + (GLenum)t);
        glBindTexture(targets[t], textures[t]);
        glTexParameteri(targets[t], GL_TEXTURE_MIN_FILTER, t == 3 ? GL_NEAREST : GL_NEAREST_MIPMAP_NEAREST);
        glTexParameteri(targets[t], GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        for (int level = 0; level < (t == 3 ? 1 : 7); ++level) {
            int n = SIZE >> level;
            for (int k = 0; k < n * n; ++k) {
                memcpy(pixels + 4 * k, levels[level], 4);
                depth[k] = level < 3 ? 0.9f : 0.1f;
            }
            if (t == 2) glTexImage2D(GL_TEXTURE_2D, level, GL_DEPTH_COMPONENT24, n, n, 0, GL_DEPTH_COMPONENT, GL_FLOAT, depth);
            else for (GLenum face = 0; face < (t == 1 ? 6 : 1); ++face)
                glTexImage2D(t == 1 ? GL_TEXTURE_CUBE_MAP_POSITIVE_X + face : targets[t], level, GL_RGBA8, n, n, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        }
    }
    glActiveTexture(GL_TEXTURE2);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_R_TO_TEXTURE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
    glGenProgramsARB(4, programs);
    glEnable(GL_FRAGMENT_PROGRAM_ARB);
    program(programs[0], "TXD r, at, d.xyyy, d.yxyy, texture[0], 2D;");
    draw("2D", 1), draw("2D", 4), draw("2D", 32);
    program(programs[1], "TXD r, at.zzww, d.xyyy, d.yxyy, texture[1], CUBE;");
    draw("cube", 1), draw("cube", 16);
    program(programs[2], "TXD r, at, d.xyyy, d.yxyy, texture[2], SHADOW2D;");
    draw("shadow", 1), draw("shadow", 32);
    program(programs[3], "MULR r, at, 32;\nTXD r, r, d.zyyy, d.yzyy, texture[3], RECT;");
    draw("rectangle", 1);
    printf("error %x\n", glGetError());
    return 0;
}
