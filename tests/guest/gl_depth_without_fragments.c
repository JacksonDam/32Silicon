#define GL_SILENCE_DEPRECATION
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl3.h>
#include <stdio.h>
#include <string.h>
#include <sys/time.h>
#include <unistd.h>

/* A program with only a vertex shader writes depths: how shadows and depth passes are drawn. Every shader is new to every cache. */

enum { SIZE = 16 };

static unsigned run, number;

static GLuint program(float depth, float right, int green)
{
    char text[2][400];
    const char *source;
    GLuint p = glCreateProgram();
    snprintf(text[0], sizeof(text[0]), "#version 150\nin vec2 pos;\nvoid main() { gl_Position = vec4(pos.x < 0.0 ? -1.0 : %.1f, pos.y, %.2f + 0.0000%06u%03u, 1.0); }\n",
             right, depth, run % 1000000, ++number % 1000);
    snprintf(text[1], sizeof(text[1]), "#version 150\nout vec4 color;\nvoid main() { color = vec4(%.3f, %d.0, 0.0000%06u%03u, 1.0); }\n",
             green ? 0.0 : 1.0, green, run % 1000000, number % 1000);
    for (int k = 0; k < (green < 0 ? 1 : 2); ++k) {
        GLuint s = glCreateShader(k ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
        source = text[k];
        glShaderSource(s, 1, &source, NULL);
        glCompileShader(s);
        glAttachShader(p, s);
        glDeleteShader(s);
    }
    glLinkProgram(p);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) printf("not linked\n");
    glUseProgram(p);
    return p;
}

static void draw(float depth, float right, int green)
{
    GLuint p = program(depth, right, green);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glDeleteProgram(p);
}

static int is(int x, int red, int green)
{
    unsigned char p[4] = {0};
    glReadPixels(x, SIZE / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
    return p[0] == red && p[1] == green;
}

static int deep(int x, float wanted)
{
    float depth = -1;
    glReadPixels(x, SIZE / 2, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &depth);
    return depth > wanted - 0.01f && depth < wanted + 0.01f;
}

static GLuint texture(GLenum internal, GLenum format, GLenum type, GLenum place)
{
    GLuint name;
    glGenTextures(1, &name);
    glBindTexture(GL_TEXTURE_2D, name);
    glTexImage2D(GL_TEXTURE_2D, 0, (GLint)internal, SIZE, SIZE, 0, format, type, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glFramebufferTexture2D(GL_FRAMEBUFFER, place, GL_TEXTURE_2D, name, 0);
    return name;
}

int main(void)
{
    struct timeval now;
    gettimeofday(&now, NULL);
    run = (unsigned)now.tv_sec * 7919u + (unsigned)now.tv_usec * 31u + (unsigned)getpid();
    CGLPixelFormatAttribute attributes[] = {kCGLPFAOpenGLProfile, (CGLPixelFormatAttribute)kCGLOGLPVersion_3_2_Core, kCGLPFAAccelerated,
                                            kCGLPFAColorSize, 24, kCGLPFAAlphaSize, 8, 0};
    CGLPixelFormatObj format = NULL;
    CGLContextObj context = NULL;
    GLint screens = 0;
    CGLChoosePixelFormat(attributes, &format, &screens);
    CGLCreateContext(format, NULL, &context);
    CGLSetCurrentContext(context);

    static const float corners[8] = {-1, -1, 1, -1, -1, 1, 1, 1};
    GLuint array, buffer, scene, shadow;
    glGenVertexArrays(1, &array);
    glBindVertexArray(array);
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    glBufferData(GL_ARRAY_BUFFER, sizeof(corners), corners, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, 0);
    glGenFramebuffers(1, &scene);
    glBindFramebuffer(GL_FRAMEBUFFER, scene);
    texture(GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, GL_COLOR_ATTACHMENT0);
    texture(GL_DEPTH_COMPONENT24, GL_DEPTH_COMPONENT, GL_FLOAT, GL_DEPTH_ATTACHMENT);
    glGenFramebuffers(1, &shadow);
    glBindFramebuffer(GL_FRAMEBUFFER, shadow);
    texture(GL_DEPTH_COMPONENT24, GL_DEPTH_COMPONENT, GL_FLOAT, GL_DEPTH_ATTACHMENT);
    glDrawBuffer(GL_NONE);
    glReadBuffer(GL_NONE);
    glViewport(0, 0, SIZE, SIZE);
    glEnable(GL_DEPTH_TEST);

    int first = 0, scenes = 0, shadows = 0;
    for (int frame = 0; frame < 6; ++frame) {
        if (frame == 3) CGLEnable(context, kCGLCEMPEngine); /* after the first draws */
        glBindFramebuffer(GL_FRAMEBUFFER, scene);
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        draw(0.9f, 1, 0);
        first += is(3, 255, 0) && is(SIZE - 3, 255, 0);
        glColorMask(0, 0, 0, 0);
        draw(-0.5f, 0, -1);
        glColorMask(1, 1, 1, 1);
        draw(0, 1, 1);
        scenes += is(3, 255, 0) && is(SIZE - 3, 0, 255);
        glBindFramebuffer(GL_FRAMEBUFFER, shadow);
        glClear(GL_DEPTH_BUFFER_BIT);
        draw(0.5f, 1, -1);
        draw(-0.5f, 0, -1);
        shadows += deep(3, 0.25f) && deep(SIZE - 3, 0.75f);
        CGLFlushDrawable(context);
    }
    printf("first draws: %d of 6\nbehind the depths: %d of 6\nshadows: %d of 6\nerror %d\n", first, scenes, shadows, glGetError());
    return 0;
}
