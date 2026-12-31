#define GL_SILENCE_DEPRECATION
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <stdio.h>
#include <string.h>

/* programs that divide, laid out in the ways a program may be, and one that uses every parameter there is */

#define FP "!!ARBfp1.0\n"
#define VP "!!ARBvp1.0\n"

static char full[400];

static const struct {
    const char *label, *text;
} cases[] = {
    {"plain", FP "TEMP r;\nMOV r, 1;\nRCP r.x, program.local[0].x;\nMOV result.color, r;\nEND"},
    {"comment before option", FP "# ps_3_0\n\n# a name\nOPTION ARB_precision_hint_nicest;\nTEMP r;\nMOV r, 1;\n"
                              "RCP r.x, program.local[0].x;\nMOV result.color, r;\nEND"},
    {"comment after option", FP "OPTION ARB_precision_hint_nicest; # the best\nOPTION ARB_draw_buffers;\nTEMP r;\nMOV r, 1;\n"
                             "RCP r.x, program.local[0].x;\nMOV result.color, r;\nEND"},
    {"options on a line", FP "OPTION ARB_precision_hint_nicest; OPTION ARB_draw_buffers;\nTEMP r;\nMOV r, 1;\n"
                          "RCP r.x, program.local[0].x;\nMOV result.color[0], r;\nEND"},
    {"two on a line", FP "TEMP r;\nMOV r, 1;\nRCP r.x, program.local[0].x; MOV r.y, 0.4;\nMOV result.color, r;\nEND"},
    {"second on a line", FP "TEMP r;\nMOV r, 1; RSQ r.x, program.local[0].z; MOV r.y, 0.4; MOV result.color, r;\nEND"},
    {"all on a line", FP "TEMP r; MOV r, 1; RCP r.x, program.local[0].x; RSQ r.y, program.local[0].z; MOV result.color, r; END"},
    {"over two lines", FP "TEMP r;\nMOV r, 1;\nRCP r.x,\n    program.local[0].x;\nRSQ\n    r.y, program.local[0].z;\nMOV result.color, r;\nEND"},
    {"a comment inside", FP "TEMP r;\nMOV r, 1;\nRCP r.x, # RCP r.y, r.z;\n  program.local[0].x; # RCP r.x, r.y;\nMOV result.color, r;\nEND"},
    {"old line ends", "!!ARBfp1.0\r# note\rOPTION ARB_draw_buffers;\rTEMP r;\rMOV r, 1;\rRCP r.x, program.local[0].x;\r"
                      "MOV result.color, r;\rEND\r"},
    {"every parameter", full},
    {"after a label", VP "OPTION NV_vertex_program2;\nTEMP r;\nMOV r, 1;\nBRA there;\nthere: RCP r.x, program.local[0].x;\nMOV result.color, r;\n"
                      "MOV result.position, vertex.position;\nEND"},
};

int main(void)
{
    CGLPixelFormatAttribute attributes[] = {kCGLPFAAccelerated, kCGLPFAColorSize, 24, kCGLPFAAlphaSize, 8, 0};
    CGLPixelFormatObj format;
    CGLContextObj context;
    GLint count, most;
    GLuint texture, frame, name[2];
    static const GLfloat corners[] = {-1, -1, 1, -1, -1, 1, 1, 1};
    if (CGLChoosePixelFormat(attributes, &format, &count) || !format || CGLCreateContext(format, NULL, &context)) return 1;
    CGLSetCurrentContext(context);
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glGenFramebuffersEXT(1, &frame);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, frame);
    glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, texture, 0);
    glViewport(0, 0, 8, 8);
    glEnableClientState(GL_VERTEX_ARRAY);
    glVertexPointer(2, GL_FLOAT, 0, corners);
    glGenProgramsARB(2, name);
    glBindProgramARB(GL_VERTEX_PROGRAM_ARB, name[0]);
    glGetProgramivARB(GL_VERTEX_PROGRAM_ARB, GL_MAX_PROGRAM_PARAMETERS_ARB, &most);
    snprintf(full, sizeof(full), VP "PARAM c[%d] = { program.local[0..%d] };\nADDRESS a;\nTEMP r;\nMOV r, c[0].y;\n"
             "ARL a.x, c[0].y;\nRCP r.x, c[a.x].x;\nMOV result.color, r;\nMOV result.position, vertex.position;\nEND", most, most - 1);
    for (unsigned k = 0; k < sizeof(cases) / sizeof(*cases); ++k) {
        GLenum target = !strncmp(cases[k].text, VP, 10) ? GL_VERTEX_PROGRAM_ARB : GL_FRAGMENT_PROGRAM_ARB;
        GLint position = 0;
        glBindProgramARB(target, name[target == GL_FRAGMENT_PROGRAM_ARB]);
        glProgramStringARB(target, GL_PROGRAM_FORMAT_ASCII_ARB, (GLsizei)strlen(cases[k].text), cases[k].text);
        glGetIntegerv(GL_PROGRAM_ERROR_POSITION_ARB, &position);
        printf("%-22s position %d, error %x,", cases[k].label, position, glGetError());
        glProgramLocalParameter4fARB(target, 0, 2.5f, 0, 6.25f, 0);
        glEnable(target);
        glClear(GL_COLOR_BUFFER_BIT);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        glDisable(target);
        unsigned char p[4] = {0};
        glReadPixels(4, 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
        printf(" colour %d %d %d\n", p[0], p[1], p[2]);
    }
    CGLSetCurrentContext(NULL);
    CGLDestroyContext(context);
    return 0;
}
