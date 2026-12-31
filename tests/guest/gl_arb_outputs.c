#define GL_SILENCE_DEPRECATION
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <stdio.h>
#include <string.h>

/* with ARB_draw_buffers, result.color and result.color[0] are one register, and it belongs to the first buffer */

#define FP "!!ARBfp1.0\n"
#define MANY FP "OPTION ARB_draw_buffers;\n"

static const struct {
    const char *label, *text;
} cases[] = {
    {"no option", FP "MOV result.color, {1, 0.4, 0, 1};\nEND"},
    {"plain name", MANY "MOV result.color, {1, 0.4, 0, 1};\nEND"},
    {"number 0", MANY "MOV result.color[0], {1, 0.4, 0, 1};\nEND"},
    {"both, plain used", MANY "OUTPUT a = result.color;\nOUTPUT b = result.color[0];\nMOV a, {1, 0.4, 0, 1};\nEND"},
    {"both, number used", MANY "OUTPUT a = result.color;\nOUTPUT b = result.color[0];\nMOV b, {1, 0.4, 0, 1};\nEND"},
    {"plain last", MANY "MOV result.color[0], {1, 0, 0, 1};\nMOV result.color, {0, 0.4, 0, 1};\nEND"},
    {"number last", MANY "MOV result.color, {1, 0, 0, 1};\nMOV result.color[0], {0, 0.4, 0, 1};\nEND"},
    {"halves", MANY "MOV result.color.xy, {1, 0.4, 0, 1};\nMOV result.color[0].zw, {0, 0, 0.8, 0.6};\nEND"},
    {"three buffers", MANY "OUTPUT oC0 = result.color;\nOUTPUT oC1 = result.color[1];\nOUTPUT oC2 = result.color[2];\n"
                      "MOV oC0, {1, 0, 0, 1};\nMOV oC1, {0, 1, 0, 1};\nMOV oC2, {0, 0, 1, 1};\nMOV result.color[0].y, 0.4;\nEND"},
};

int main(void)
{
    CGLPixelFormatAttribute attributes[] = {kCGLPFAAccelerated, kCGLPFAColorSize, 24, kCGLPFAAlphaSize, 8, 0};
    CGLPixelFormatObj format;
    CGLContextObj context;
    GLint count;
    GLuint texture[3], frame, name;
    static const GLenum buffers[] = {GL_COLOR_ATTACHMENT0_EXT, GL_COLOR_ATTACHMENT1_EXT, GL_COLOR_ATTACHMENT2_EXT};
    static const GLfloat corners[] = {-1, -1, 1, -1, -1, 1, 1, 1};
    if (CGLChoosePixelFormat(attributes, &format, &count) || !format || CGLCreateContext(format, NULL, &context)) return 1;
    CGLSetCurrentContext(context);
    glGenTextures(3, texture);
    glGenFramebuffersEXT(1, &frame);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, frame);
    for (int k = 0; k < 3; ++k) {
        glBindTexture(GL_TEXTURE_2D, texture[k]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, buffers[k], GL_TEXTURE_2D, texture[k], 0);
    }
    glDrawBuffersARB(3, buffers);
    glViewport(0, 0, 8, 8);
    glClearColor(0.2f, 0.2f, 0.2f, 0.2f);
    glEnable(GL_FRAGMENT_PROGRAM_ARB);
    glEnableClientState(GL_VERTEX_ARRAY);
    glVertexPointer(2, GL_FLOAT, 0, corners);
    glGenProgramsARB(1, &name);
    glBindProgramARB(GL_FRAGMENT_PROGRAM_ARB, name);
    for (unsigned k = 0; k < sizeof(cases) / sizeof(*cases); ++k) {
        glProgramStringARB(GL_FRAGMENT_PROGRAM_ARB, GL_PROGRAM_FORMAT_ASCII_ARB, (GLsizei)strlen(cases[k].text), cases[k].text);
        printf("%-18s error %x,", cases[k].label, glGetError());
        glClear(GL_COLOR_BUFFER_BIT);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        for (int b = 0; b < 3; ++b) {
            unsigned char p[4] = {0};
            glReadBuffer(buffers[b]);
            glReadPixels(4, 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
            printf("  %d %d %d %d", p[0], p[1], p[2], p[3]);
        }
        printf("\n");
    }
    CGLSetCurrentContext(NULL);
    CGLDestroyContext(context);
    return 0;
}
