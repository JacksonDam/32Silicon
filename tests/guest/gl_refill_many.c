// sdk: 10.6
// A buffer of 1.3 MB that gets new contents for every draw, more often than memory would allow without reuse.
// Expected output is the program built natively for arm64.
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>

enum { SIZE = 1316480, DRAWS = 6000 };
static void *(*MapBufferRange)(GLenum, GLintptr, GLsizeiptr, GLbitfield);
static void (*FlushMappedBufferRange)(GLenum, GLintptr, GLsizeiptr);
static void (*GenVertexArrays)(GLsizei, GLuint *), (*BindVertexArray)(GLuint);
static GLint color;
static GLuint program;

static int draws(int way)
{
    int refused = 0;
    for (int k = 0; k < DRAWS; ++k) {
        float x = (float)(k % 64) / 32 - 1, y = (float)(k / 64 % 64) / 32 - 1, s = 1.0f / 32;
        float corners[] = {x, y, x + s, y, x, y + s, x + s, y + s};
        char *at = NULL;
        glUniform4f(color, (float)(k & 255) / 255, (float)(k >> 5 & 255) / 255, (float)way / 3, 1);
        glBufferData(GL_ARRAY_BUFFER, SIZE, NULL, GL_STREAM_DRAW);
        if (way == 0) at = MapBufferRange(GL_ARRAY_BUFFER, 0, SIZE, 0x32);
        if (way == 1) at = glMapBuffer(GL_ARRAY_BUFFER, GL_WRITE_ONLY);
        if (way == 2) glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(corners), corners);
        if (at) memcpy(at, corners, sizeof(corners));
        if (at && way == 0) FlushMappedBufferRange(GL_ARRAY_BUFFER, 0, sizeof(corners));
        if (at) glUnmapBuffer(GL_ARRAY_BUFFER);
        refused += way != 2 && !at;
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    }
    return refused;
}

static void target_for(GLuint buffer)
{
    GLuint texture, target, array;
    GenVertexArrays(1, &array);
    BindVertexArray(array);
    glUseProgram(program);
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glGenFramebuffersEXT(1, &target);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, target);
    glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, texture, 0);
    glViewport(0, 0, 64, 64);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, 0, 0, NULL);
}

static void ways(void)
{
    for (int way = 0; way < 3; ++way) {
        static unsigned char seen[64 * 64 * 4];
        unsigned sum = 0;
        glClearColor(1, 1, 1, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        int refused = draws(way);
        glReadPixels(0, 0, 64, 64, GL_RGBA, GL_UNSIGNED_BYTE, seen);
        for (int k = 0; k < (int)sizeof(seen); ++k) sum = sum * 31 + seen[k];
        printf("way %d: %d refused, pictures %08x, error %x\n", way, refused, sum, glGetError());
    }
}

int main(void)
{
    CGLPixelFormatAttribute wanted[] = {99, 0x3200, kCGLPFAAccelerated, 0};
    CGLPixelFormatObj format = NULL;
    CGLContextObj made = NULL, other = NULL;
    GLint n = 0;
    GLuint buffer, array, shader;
    const char *vertex = "#version 150\nin vec2 p;\nvoid main() { gl_Position = vec4(p, 0.0, 1.0); }\n";
    const char *fragment = "#version 150\nuniform vec4 c;\nout vec4 o;\nvoid main() { o = c; }\n";
    *(void **)&GenVertexArrays = dlsym(RTLD_DEFAULT, "glGenVertexArrays");
    *(void **)&BindVertexArray = dlsym(RTLD_DEFAULT, "glBindVertexArray");
    *(void **)&MapBufferRange = dlsym(RTLD_DEFAULT, "glMapBufferRange");
    *(void **)&FlushMappedBufferRange = dlsym(RTLD_DEFAULT, "glFlushMappedBufferRange");
    if (CGLChoosePixelFormat(wanted, &format, &n) || !format || CGLCreateContext(format, NULL, &made) || CGLCreateContext(format, made, &other)) return 1;
    CGLSetCurrentContext(made);
    GenVertexArrays(1, &array);
    BindVertexArray(array);
    program = glCreateProgram();
    for (int k = 0; k < 2; ++k) {
        shader = glCreateShader(k ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
        glShaderSource(shader, 1, k ? &fragment : &vertex, NULL);
        glCompileShader(shader);
        glAttachShader(program, shader);
    }
    glBindAttribLocation(program, 0, "p");
    glLinkProgram(program);
    glUseProgram(program);
    color = glGetUniformLocation(program, "c");
    glGenBuffers(1, &buffer);
    target_for(buffer);
    ways();
    puts("with a buffer another context uses");
    CGLSetCurrentContext(other);
    target_for(buffer);
    for (int k = 0; k < 20000; ++k) {
        if (k % 4 == 0) glFlush();
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    }
    glFlush();
    CGLSetCurrentContext(made);
    ways();
    puts("with a worker");
    CGLEnable(made, kCGLCEMPEngine);
    ways();
    glDeleteBuffers(1, &buffer);
    return 0;
}
