#define GL_SILENCE_DEPRECATION
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <stdio.h>
#include <string.h>

/* Arrays that stay enabled although their buffer is gone, or that point nowhere: a draw whose vertex stage doesn't read them
   never looks at them. Civilization IV leaves texture coordinates behind that way. */

static void arb(GLenum target, const char *text)
{
    GLuint name;
    glGenProgramsARB(1, &name);
    glBindProgramARB(target, name);
    glProgramStringARB(target, GL_PROGRAM_FORMAT_ASCII_ARB, (GLsizei)strlen(text), text);
    glEnable(target);
}

static const char *shown(void)
{
    unsigned char q[4];
    glReadPixels(4, 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, q);
    glClear(GL_COLOR_BUFFER_BIT);
    return q[0] > 99 && q[1] < 99 ? "red" : q[1] > 99 ? "green" : q[2] > 99 ? "blue" : "nothing";
}

static void draws(const char *name)
{
    static const unsigned short strip[] = {0, 1, 2, 3};
    static const unsigned int apart[] = {0, 1, 2, 2, 1, 900};
    static GLfloat back[256];
    static GLuint hits[16];
    printf("%s:", name);
    glDrawRangeElements(GL_TRIANGLE_STRIP, 0, 3, 4, GL_UNSIGNED_SHORT, strip);
    printf(" elements %s,", shown());
    glDrawArrays(GL_QUAD_STRIP, 0, 4);
    printf(" arrays %s,", shown());
    glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_INT, apart);
    printf(" far apart %s,", shown());
    glPointSize(8);
    glDrawArrays(GL_POINTS, 4, 1);
    printf(" point %s,", shown());
    glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
    glLineWidth(6);
    glDrawArrays(GL_LINES, 5, 2);
    printf(" line %s,", shown());
    glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
    glFeedbackBuffer(256, GL_3D_COLOR, back);
    glRenderMode(GL_FEEDBACK);
    glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, strip);
    GLint values = glRenderMode(GL_RENDER);
    printf(" feedback %d,", values);
    glSelectBuffer(16, hits);
    glRenderMode(GL_SELECT);
    glInitNames();
    glPushName(7);
    glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, strip);
    printf(" select %d, error %x\n", glRenderMode(GL_RENDER), glGetError());
}

static GLuint dead(void)
{
    static float junk[8000];
    GLuint one;
    glGenBuffers(1, &one);
    glBindBuffer(GL_ARRAY_BUFFER, one);
    glBufferData(GL_ARRAY_BUFFER, sizeof(junk), junk, GL_STATIC_DRAW);
    return one;
}

static void run(int engine)
{
    CGLPixelFormatAttribute attributes[] = {kCGLPFAAccelerated, kCGLPFAColorSize, 24, 0};
    CGLPixelFormatObj format;
    CGLContextObj context;
    GLint screens, left[3];
    CGLChoosePixelFormat(attributes, &format, &screens);
    CGLCreateContext(format, NULL, &context);
    CGLSetCurrentContext(context);
    if (engine) CGLEnable(context, kCGLCEMPEngine);
    GLuint framebuffer, color, vertices, name;
    glGenFramebuffersEXT(1, &framebuffer);
    glGenRenderbuffersEXT(1, &color);
    glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, color);
    glRenderbufferStorageEXT(GL_RENDERBUFFER_EXT, GL_RGBA8, 8, 8);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, framebuffer);
    glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_RENDERBUFFER_EXT, color);
    glViewport(0, 0, 8, 8);
    glClear(GL_COLOR_BUFFER_BIT);

    static float corners[901][2] = {{-1, -1}, {1, -1}, {-1, 1}, {1, 1}, {0.1f, 0.1f}, {-1, 0.1f}, {1, 0.1f}};
    corners[900][0] = corners[900][1] = 1;
    glGenBuffers(1, &vertices);
    glBindBuffer(GL_ARRAY_BUFFER, vertices);
    glBufferData(GL_ARRAY_BUFFER, sizeof(corners), corners, GL_STATIC_DRAW);
    glEnableClientState(GL_VERTEX_ARRAY);
    glVertexPointer(2, GL_FLOAT, 0, NULL);
    glColor4f(1, 0, 0, 1);

    printf("engine %d\n", engine);
    name = dead();
    glClientActiveTexture(GL_TEXTURE1);
    glEnableClientState(GL_TEXTURE_COORD_ARRAY);
    glTexCoordPointer(2, GL_FLOAT, 32, (char *)NULL + 0x18);
    glClientActiveTexture(GL_TEXTURE2);
    glEnableClientState(GL_TEXTURE_COORD_ARRAY);
    glTexCoordPointer(2, GL_FLOAT, 32, (char *)NULL + 0x18);
    glDrawArrays(GL_QUAD_STRIP, 0, 4);
    printf("in the buffer: %s\n", shown());
    glDeleteBuffers(1, &name);
    glGetIntegerv(GL_TEXTURE_COORD_ARRAY_BUFFER_BINDING, &left[0]);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &left[1]);
    printf("deleted: bound %d %d, enabled %d\n", left[0], left[1], glIsEnabled(GL_TEXTURE_COORD_ARRAY));
    draws("coordinates, no program");

    glVertexPointer(2, GL_FLOAT, 0, corners);
    draws("vertices in memory");
    glBindBuffer(GL_ARRAY_BUFFER, vertices);
    glVertexPointer(2, GL_FLOAT, 0, NULL);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glTexCoordPointer(4, GL_FLOAT, 0, (char *)NULL + 0x40);
    draws("never in a buffer");

    arb(GL_VERTEX_PROGRAM_ARB, "!!ARBvp1.0\nMOV result.position, vertex.position;\nMOV result.color, {0, 1, 0, 1};\nEND\n");
    arb(GL_FRAGMENT_PROGRAM_ARB, "!!ARBfp1.0\nMOV result.color, fragment.color;\nEND\n");
    name = dead();
    glEnableClientState(GL_COLOR_ARRAY);
    glColorPointer(4, GL_UNSIGNED_BYTE, 32, (char *)NULL + 0x18);
    glEnableClientState(GL_NORMAL_ARRAY);
    glNormalPointer(GL_FLOAT, 32, (char *)NULL + 0x18);
    glEnableVertexAttribArray(6);
    glVertexAttribPointer(6, 4, GL_FLOAT, GL_FALSE, 32, (char *)NULL + 0x18);
    glDeleteBuffers(1, &name);
    draws("a program without colors");

    const char *vertex = "attribute vec4 used, unused;\nvarying vec4 c;\nvoid main() { gl_Position = gl_Vertex; c = used; }\n";
    const char *fragment = "varying vec4 c;\nvoid main() { gl_FragColor = c; }\n";
    GLuint p = glCreateProgram(), v = glCreateShader(GL_VERTEX_SHADER), f = glCreateShader(GL_FRAGMENT_SHADER);
    glShaderSource(v, 1, &vertex, NULL);
    glShaderSource(f, 1, &fragment, NULL);
    glCompileShader(v);
    glCompileShader(f);
    glAttachShader(p, v);
    glAttachShader(p, f);
    glBindAttribLocation(p, 5, "used");
    glLinkProgram(p);
    glUseProgram(p);
    glVertexAttrib4f(5, 0, 0, 1, 1);
    draws("a shader");
    CGLSetCurrentContext(NULL);
    CGLDestroyContext(context);
    CGLDestroyPixelFormat(format);
}

int main(void)
{
    run(0);
    run(1);
    return 0;
}
