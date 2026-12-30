#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <stdio.h>
#include <string.h>

static void draw(const char *what, const char *text)
{
    GLint at = 0;
    unsigned char p[4];
    glProgramStringARB(GL_VERTEX_PROGRAM_ARB, GL_PROGRAM_FORMAT_ASCII_ARB, (GLsizei)strlen(text), text);
    glGetIntegerv(GL_PROGRAM_ERROR_POSITION_ARB, &at);
    glGetError();
    glClear(GL_COLOR_BUFFER_BIT);
    glRectf(-1, -1, 1, 1);
    glReadPixels(4, 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
    printf("%s: loaded %d colour %d %d %d\n", what, at == -1, p[0], p[1], p[2]);
}

int main(void)
{
    CGLPixelFormatAttribute attributes[] = {kCGLPFAColorSize, 24, 0};
    CGLPixelFormatObj format;
    CGLContextObj context;
    GLint count;
    GLuint program, texture, target;
    if (CGLChoosePixelFormat(attributes, &format, &count) || !format || CGLCreateContext(format, NULL, &context)) {
        printf("no context\n");
        return 1;
    }
    CGLSetCurrentContext(context);
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glGenFramebuffersEXT(1, &target);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, target);
    glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, texture, 0);
    glViewport(0, 0, 8, 8);
    glGenProgramsARB(1, &program);
    glBindProgramARB(GL_VERTEX_PROGRAM_ARB, program);
    glEnable(GL_VERTEX_PROGRAM_ARB);
    glProgramEnvParameter4fARB(GL_VERTEX_PROGRAM_ARB, 0, 1, -1, 0, 0.2f);
#define HEAD "!!ARBvp1.0\nOPTION NV_vertex_program2;\nTEMP r;\n"
#define TAIL "MOV result.position, vertex.position;\nEND\n"
    draw("reciprocal of 1", HEAD "RCC r.x, program.env[0].x;\nMUL result.color, r.x, program.env[0].w;\n" TAIL);
    draw("reciprocal of -1", HEAD "RCC r, program.env[0].y;\nMUL result.color, -r, program.env[0].w;\n" TAIL);
    draw("signs", HEAD "SSG r, program.env[0];\nMAD result.color, r, program.env[0].w, {0.4, 0.4, 0.4, 0.4};\n" TAIL);
    CGLSetCurrentContext(NULL);
    CGLDestroyContext(context);
    return 0;
}
