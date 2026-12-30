#define GL_SILENCE_DEPRECATION
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <stdio.h>
#include <string.h>

static const char fragment[] = "!!ARBfp1.0\nMOV result.color, {1, 1, 1, 1};\nEND\n";
static const char *const vertex[] = {"!!ARBvp1.0\nMOV result.position, vertex.position;\nEND\n",
                                     "!!ARBvp1.0\nMOV result.position, vertex.attrib[0];\nEND\n"};
static const char *const kinds[] = {"position", "attribute 0"};
static const float left[] = {-1, -1, 0, -1, -1, 1, 0, 1}, low[] = {-1, -1, 1, -1, -1, 0, 1, 0};

/* V/v: GL_VERTEX_ARRAY on/off, A/a: attribute 0 on/off, P: glVertexPointer (left half), G: glVertexAttribPointer 0 (lower half),
   D: draw, 1/2/0: that vertex array object */
static const char *const orders[] = {"AVPDvGDGDaD", "VPDAGDvDaD", "AvGDGDVPDvGDPVD", "1AvGD2VPaD1D2D0D", "VP1AGD0D1vD0DaD",
                                     "1VPaG0AvG1D0D1A0D1vD0D", "VPavAGDaAvVDaD", "AGDvPDVDaDvAD"};

static void place(char which, int memory, const GLuint *buffers)
{
    glBindBuffer(GL_ARRAY_BUFFER, memory ? 0 : buffers[which == 'G']);
    if (which == 'P') glVertexPointer(2, GL_FLOAT, 0, memory ? left : NULL);
    else glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, memory ? low : NULL);
}

int main(void)
{
    CGLPixelFormatAttribute attributes[] = {kCGLPFAAccelerated, kCGLPFAColorSize, 24, kCGLPFAAlphaSize, 8, 0};
    CGLPixelFormatObj format;
    GLint screens;
    CGLChoosePixelFormat(attributes, &format, &screens);
    for (int run = 0; run < 8; ++run) {
        int engine = run & 1, memory = run >> 1 & 1, kind = run >> 2;
        printf("%s, %s, vertex.%s\n", engine ? "engine" : "no engine", memory ? "memory" : "buffers", kinds[kind]);
        for (unsigned k = 0; k < sizeof(orders) / sizeof(*orders); ++k) {
            CGLContextObj ctx;
            CGLCreateContext(format, NULL, &ctx);
            CGLSetCurrentContext(ctx);
            if (engine) CGLEnable(ctx, kCGLCEMPEngine);
            GLuint fbo, color, buffers[2], programs[2], arrays[3] = {0};
            glGenFramebuffersEXT(1, &fbo);
            glGenRenderbuffersEXT(1, &color);
            glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, color);
            glRenderbufferStorageEXT(GL_RENDERBUFFER_EXT, GL_RGBA8, 8, 8);
            glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fbo);
            glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_RENDERBUFFER_EXT, color);
            glViewport(0, 0, 8, 8);
            glGenVertexArraysAPPLE(2, arrays + 1);
            glGenBuffers(2, buffers);
            glBindBuffer(GL_ARRAY_BUFFER, buffers[0]);
            glBufferData(GL_ARRAY_BUFFER, sizeof(left), left, GL_STATIC_DRAW);
            glBindBuffer(GL_ARRAY_BUFFER, buffers[1]);
            glBufferData(GL_ARRAY_BUFFER, sizeof(low), low, GL_STATIC_DRAW);
            glGenProgramsARB(2, programs);
            glEnable(GL_FRAGMENT_PROGRAM_ARB);
            glBindProgramARB(GL_FRAGMENT_PROGRAM_ARB, programs[0]);
            glProgramStringARB(GL_FRAGMENT_PROGRAM_ARB, GL_PROGRAM_FORMAT_ASCII_ARB, sizeof(fragment) - 1, fragment);
            glEnable(GL_VERTEX_PROGRAM_ARB);
            glBindProgramARB(GL_VERTEX_PROGRAM_ARB, programs[1]);
            glProgramStringARB(GL_VERTEX_PROGRAM_ARB, GL_PROGRAM_FORMAT_ASCII_ARB, (GLsizei)strlen(vertex[kind]), vertex[kind]);
            for (int object = 0; object < 3; ++object) {
                glBindVertexArrayAPPLE(arrays[object]);
                place('P', memory, buffers);
                place('G', memory, buffers);
            }
            glBindVertexArrayAPPLE(0);
            printf("%-26s", orders[k]);
            for (const char *o = orders[k]; *o; ++o) {
                if (*o == 'V') glEnableClientState(GL_VERTEX_ARRAY);
                if (*o == 'v') glDisableClientState(GL_VERTEX_ARRAY);
                if (*o == 'A') glEnableVertexAttribArray(0);
                if (*o == 'a') glDisableVertexAttribArray(0);
                if (*o >= '0' && *o <= '2') glBindVertexArrayAPPLE(arrays[*o - '0']);
                if (*o == 'P' || *o == 'G') place(*o, memory, buffers);
                if (*o != 'D') continue;
                unsigned char p[8][8][4];
                glClear(GL_COLOR_BUFFER_BIT);
                glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
                glReadPixels(0, 0, 8, 8, GL_RGBA, GL_UNSIGNED_BYTE, p);
                int c = !!p[1][1][0] | !!p[1][6][0] << 1 | !!p[6][1][0] << 2 | !!p[6][6][0] << 3;
                printf(" %s", c == 0 ? "nothing" : c == 5 ? "vertex" : c == 3 ? "attribute" : "other");
            }
            printf(", error %x\n", glGetError());
            CGLSetCurrentContext(NULL);
            CGLDestroyContext(ctx);
        }
    }
    return 0;
}
