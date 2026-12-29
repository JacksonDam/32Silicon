#define GL_SILENCE_DEPRECATION
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <stdio.h>
#include <string.h>

static const char fragment[] = "!!ARBfp1.0\nMOV result.color, {1, 1, 1, 1};\nEND\n";
static const char *const kinds[] = {"fixed", "arb position", "arb attrib 0", "glsl gl_Vertex", "glsl attribute 0"};
static const char *const sources[] = {
    NULL, "!!ARBvp1.0\nMOV result.position, vertex.position;\nEND\n", "!!ARBvp1.0\nMOV result.position, vertex.attrib[0];\nEND\n",
    "void main() { gl_Position = gl_Vertex; }\n", "attribute vec4 place;\nvoid main() { gl_Position = place; }\n"};

/* V/v: GL_VERTEX_ARRAY on/off, A/a: attribute 0 on/off, P: glVertexPointer (left half), G: glVertexAttribPointer 0 (lower half) */
static const char *const orders[] = {"VP", "AG", "G", "P", "VG", "AP", "VAG", "AVG", "AGv", "VAGv", "VPa", "VAPa", "VAPG", "VAGP", "VPG", "VGP",
                                     "AGP", "APG", "VPAGa", "VPAGv", "AGVPa", "AGVPv", "GA", "PV", "PGA", "PGV", "GPA", "GPV"};

static void program(int kind)
{
    GLuint names[2];
    glGenProgramsARB(2, names);
    if (kind < 3) {
        glEnable(GL_FRAGMENT_PROGRAM_ARB);
        glBindProgramARB(GL_FRAGMENT_PROGRAM_ARB, names[0]);
        glProgramStringARB(GL_FRAGMENT_PROGRAM_ARB, GL_PROGRAM_FORMAT_ASCII_ARB, sizeof(fragment) - 1, fragment);
        if (!kind) return;
        glEnable(GL_VERTEX_PROGRAM_ARB);
        glBindProgramARB(GL_VERTEX_PROGRAM_ARB, names[1]);
        glProgramStringARB(GL_VERTEX_PROGRAM_ARB, GL_PROGRAM_FORMAT_ASCII_ARB, (GLsizei)strlen(sources[kind]), sources[kind]);
        return;
    }
    static const char *const white = "void main() { gl_FragColor = vec4(1.0); }\n";
    GLuint p = glCreateProgram(), v = glCreateShader(GL_VERTEX_SHADER), f = glCreateShader(GL_FRAGMENT_SHADER);
    glShaderSource(v, 1, &sources[kind], NULL);
    glShaderSource(f, 1, &white, NULL);
    glCompileShader(v);
    glCompileShader(f);
    glAttachShader(p, v);
    glAttachShader(p, f);
    if (kind == 4) glBindAttribLocation(p, 0, "place");
    glLinkProgram(p);
    glUseProgram(p);
}

static const char *covered(void)
{
    unsigned char p[8][8][4];
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glReadPixels(0, 0, 8, 8, GL_RGBA, GL_UNSIGNED_BYTE, p);
    int c = !!p[1][1][0] | !!p[1][6][0] << 1 | !!p[6][1][0] << 2 | !!p[6][6][0] << 3;
    return c == 0 ? "nothing" : c == 5 ? "vertex" : c == 3 ? "attribute" : c == 8 ? "old vertex" : c == 2 ? "old attribute" : "other";
}

int main(void)
{
    static const float left[] = {-1, -1, 0, -1, -1, 1, 0, 1}, low[] = {-1, -1, 1, -1, -1, 0, 1, 0};
    static const float corner[] = {0, 0, 1, 0, 0, 1, 1, 1, 0, -1, 1, -1, 0, 0, 1, 0};
    CGLPixelFormatAttribute attributes[] = {kCGLPFAAccelerated, kCGLPFAColorSize, 24, kCGLPFAAlphaSize, 8, 0};
    CGLPixelFormatObj format;
    GLint screens;
    CGLChoosePixelFormat(attributes, &format, &screens);
    for (int kind = 0; kind < 5; ++kind) {
        for (unsigned k = 0; k < sizeof(orders) / sizeof(*orders); ++k) {
            CGLContextObj ctx;
            CGLCreateContext(format, NULL, &ctx);
            CGLSetCurrentContext(ctx);
            GLuint fbo, color, buffers[3];
            glGenFramebuffersEXT(1, &fbo);
            glGenRenderbuffersEXT(1, &color);
            glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, color);
            glRenderbufferStorageEXT(GL_RENDERBUFFER_EXT, GL_RGBA8, 8, 8);
            glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fbo);
            glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_RENDERBUFFER_EXT, color);
            glViewport(0, 0, 8, 8);
            glGenBuffers(3, buffers);
            glBindBuffer(GL_ARRAY_BUFFER, buffers[2]);
            glBufferData(GL_ARRAY_BUFFER, sizeof(corner), corner, GL_STATIC_DRAW);
            glVertexPointer(2, GL_FLOAT, 0, NULL);
            glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, (void *)32);
            glBindBuffer(GL_ARRAY_BUFFER, buffers[0]);
            glBufferData(GL_ARRAY_BUFFER, sizeof(left), left, GL_STATIC_DRAW);
            glBindBuffer(GL_ARRAY_BUFFER, buffers[1]);
            glBufferData(GL_ARRAY_BUFFER, sizeof(low), low, GL_STATIC_DRAW);
            program(kind);
            for (const char *o = orders[k]; *o; ++o) {
                if (*o == 'V') glEnableClientState(GL_VERTEX_ARRAY);
                if (*o == 'v') glDisableClientState(GL_VERTEX_ARRAY);
                if (*o == 'A') glEnableVertexAttribArray(0);
                if (*o == 'a') glDisableVertexAttribArray(0);
                if (*o == 'P' || *o == 'G') glBindBuffer(GL_ARRAY_BUFFER, buffers[*o == 'G']);
                if (*o == 'P') glVertexPointer(2, GL_FLOAT, 0, NULL);
                if (*o == 'G') glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, NULL);
            }
            GLint attribute = -1;
            glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &attribute);
            const char *drawn = covered();
            printf("%-16s %-6s %-13s array %d attribute %d error %x\n", kinds[kind], orders[k], drawn, glIsEnabled(GL_VERTEX_ARRAY), attribute,
                   glGetError());
            CGLSetCurrentContext(NULL);
            CGLDestroyContext(ctx);
        }
    }
    return 0;
}
