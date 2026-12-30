#define GL_SILENCE_DEPRECATION
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <stdio.h>
#include <string.h>

/* what a name can stand for, and comments that end like lines of the old Mac OS */

static void draw(const char *label, const char *vertex, const char *fragment)
{
    static const GLfloat corners[] = {-1, -1, 1, -1, -1, 1, 1, 1};
    const char *text[] = {vertex, fragment};
    const GLenum target[] = {GL_VERTEX_PROGRAM_ARB, GL_FRAGMENT_PROGRAM_ARB};
    GLuint name[2];
    int right = 1;
    glGenProgramsARB(2, name);
    for (int k = 0; k < 2; ++k) {
        glBindProgramARB(target[k], name[k]);
        glProgramStringARB(target[k], GL_PROGRAM_FORMAT_ASCII_ARB, (GLsizei)strlen(text[k]), text[k]);
        right &= !glGetError();
        glEnable(target[k]);
        for (int n = 0; n < 4; ++n) glProgramEnvParameter4fARB(target[k], n, 0.2f * n, 0.4f, 1 - 0.2f * n, 1);
    }
    glEnableVertexAttribArrayARB(0);
    glVertexAttribPointerARB(0, 2, GL_FLOAT, GL_FALSE, 0, corners);
    glVertexAttrib4fARB(3, 0.6f, 0.2f, 0.8f, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    unsigned char p[4] = {0};
    glReadPixels(4, 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
    printf("%-10s loaded %d, colour %d %d %d\n", label, right, p[0], p[1], p[2]);
    glDeleteProgramsARB(2, name);
}

int main(void)
{
    CGLPixelFormatAttribute attributes[] = {kCGLPFAAccelerated, kCGLPFAColorSize, 24, kCGLPFAAlphaSize, 8, 0};
    CGLPixelFormatObj format;
    CGLContextObj context;
    GLint count;
    GLuint texture, frame;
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

    const char *pass = "!!ARBfp1.0\nMOV result.color, fragment.color;\nEND\n";
    const char *place = "!!ARBvp1.0\nMOV result.position, vertex.attrib[0];\nEND\n";
    draw("bindings", "!!ARBvp1.0\nALIAS out = result.position;\nALIAS tint = vertex.attrib[3];\nALIAS shade = result.color;\n"
                     "MOV out, vertex.attrib[0];\nMOV shade, tint;\nEND\n", pass);
    draw("later", "!!ARBvp1.0\nALIAS a = r0;\nTEMP r0;\nMOV r0, vertex.attrib[3];\nMOV result.position, vertex.attrib[0];\n"
                  "MOV result.color, a.yxzw;\nEND\n", pass);
    draw("array", "!!ARBvp1.0\nPARAM c[4] = { program.env[0..3] };\nALIAS a = c[2];\nMOV result.position, vertex.attrib[0];\n"
                  "MOV result.color, a;\nEND\n", pass);
    draw("fragment", place, "!!ARBfp1.0\nALIAS o = result.color;\nALIAS k = program.env[1];\nTEMP t;\nALIAS s = t;\nMOV s, k;\nMOV o, s;\nEND\n");
    draw("old lines", "!!ARBvp1.0\r# a comment; END\rMOV result.position, vertex.attrib[0]; # another\rMOV result.color, vertex.attrib[3];\rEND\r",
         "!!ARBfp1.0\r\n# a comment\r\nMOV result.color, fragment.color;\r\nEND\r\n");
    CGLSetCurrentContext(NULL);
    CGLDestroyContext(context);
    return 0;
}
