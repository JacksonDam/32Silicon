#define GL_SILENCE_DEPRECATION
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <stdio.h>
#include <string.h>
#include <sys/time.h>
#include <unistd.h>

/* Draws whose shaders are new, many in one frame: they may be compiled side by side, but the picture is that of one after the other.
   Every fragment program has a number of this run in it, so that no cache knows it. */

enum { SIZE = 32 };

static CGLContextObj contexts[2];
static unsigned run, number;

static GLuint fragment(const char *result)
{
    char text[512];
    GLuint name;
    snprintf(text, sizeof(text), "!!ARBfp1.0\nTEMP c, t;\nMUL c, fragment.position, {0.0000001, 0, 0, 0};\nMAD c, c, {0.000%06u, 0, 0, 0}, {0.000000%03u, 0, 0, 0};\n%s\nEND\n",
             run % 1000000, ++number % 1000, result);
    glGenProgramsARB(1, &name);
    glBindProgramARB(GL_FRAGMENT_PROGRAM_ARB, name);
    glProgramStringARB(GL_FRAGMENT_PROGRAM_ARB, GL_PROGRAM_FORMAT_ASCII_ARB, (GLsizei)strlen(text), text);
    return name;
}

static GLuint colour(int red, int green)
{
    char text[128];
    snprintf(text, sizeof(text), "ADD result.color, c.x, {%.8f, %.8f, 0, 1};", red / 255.0, green / 255.0);
    return fragment(text);
}

/* what the texture has, and 10 more red */
static GLuint copy(void) { return fragment("TEX t, fragment.texcoord[0], texture[0], 2D;\nADD t, t, {0.03921569, 0, 0, 0};\nADD result.color, t, c.x;"); }

static GLuint target(GLuint *texture)
{
    GLuint framebuffer;
    glGenTextures(1, texture);
    glBindTexture(GL_TEXTURE_2D, *texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, SIZE, SIZE, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glGenFramebuffersEXT(1, &framebuffer);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, framebuffer);
    glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, *texture, 0);
    return framebuffer;
}

/* from column x to the right edge */
static void from(int x)
{
    float left = 2.0f * x / SIZE - 1;
    glBegin(GL_TRIANGLE_STRIP);
    glTexCoord2f((float)x / SIZE, 0), glVertex2f(left, -1);
    glTexCoord2f(1, 0), glVertex2f(1, -1);
    glTexCoord2f((float)x / SIZE, 1), glVertex2f(left, 1);
    glTexCoord2f(1, 1), glVertex2f(1, 1);
    glEnd();
}

static int is(int x, int red, int green)
{
    unsigned char p[4] = {0};
    glReadPixels(x, SIZE / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
    int r = p[0] - red, g = p[1] - green;
    return r >= -1 && r <= 1 && g >= -1 && g <= 1 && !p[2];
}

static void use(int k)
{
    CGLSetCurrentContext(contexts[k]);
    glClearColor(0, 0, 1, 1);
    glEnable(GL_FRAGMENT_PROGRAM_ARB);
    glViewport(0, 0, SIZE, SIZE);
}

int main(void)
{
    struct timeval now;
    gettimeofday(&now, NULL);
    run = (unsigned)now.tv_sec * 7919u + (unsigned)now.tv_usec * 31u + (unsigned)getpid();
    CGLPixelFormatAttribute attributes[] = {kCGLPFAAccelerated, kCGLPFADoubleBuffer, kCGLPFAColorSize, 24, kCGLPFAAlphaSize, 8, 0};
    CGLPixelFormatObj format;
    GLint screens;
    GLuint first, second, name;
    CGLChoosePixelFormat(attributes, &format, &screens);
    CGLCreateContext(format, NULL, &contexts[0]);
    use(0);

    /* each covers what the ones before have drawn to the right of it */
    int right = 0;
    GLuint one = target(&first);
    for (int frame = 0; frame < 3; ++frame) {
        glClear(GL_COLOR_BUFFER_BIT);
        for (int k = 0; k < SIZE; ++k) {
            colour(6 * k + 20 * frame, 255 - 6 * k);
            from(k);
        }
        for (int k = 0; k < SIZE; ++k) right += is(k, 6 * k + 20 * frame, 255 - 6 * k);
        CGLFlushDrawable(contexts[0]);
    }
    printf("over each other: %d of %d\n", right, 3 * SIZE);

    /* back and forth between two targets, each draw reads what the one before has drawn */
    GLuint two = target(&second);
    right = 0;
    for (int frame = 0; frame < 3; ++frame) {
        glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, one);
        colour(5, 100 + frame);
        from(0);
        for (int k = 0; k < 20; ++k) {
            glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, k & 1 ? one : two);
            glBindTexture(GL_TEXTURE_2D, k & 1 ? second : first);
            copy();
            from(0);
        }
        right += is(3, 205, 100 + frame);
        CGLFlushDrawable(contexts[0]);
    }
    printf("read by the next: %d of 3\n", right);

    right = 0;
    for (int k = 0; k < 5; ++k) {
        GLuint query, samples = 0;
        glGenQueries(1, &query);
        colour(40 * k + 3, 9);
        glBeginQuery(GL_SAMPLES_PASSED, query);
        from(k);
        glEndQuery(GL_SAMPLES_PASSED);
        glGetQueryObjectuiv(query, GL_QUERY_RESULT, &samples);
        right += samples == SIZE * (SIZE - k);
    }
    printf("counted: %d of 5\n", right);

    /* what a draw used changes or goes away right after it */
    static const float half[8] = {-1, -1, 0, -1, -1, 1, 0, 1}, other[8] = {0, -1, 1, -1, 0, 1, 1, 1};
    GLuint buffer;
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    glBufferData(GL_ARRAY_BUFFER, sizeof(half), half, GL_DYNAMIC_DRAW);
    glVertexPointer(2, GL_FLOAT, 0, NULL);
    glEnableClientState(GL_VERTEX_ARRAY);
    right = 0;
    for (int k = 0; k < 5; ++k) {
        glClear(GL_COLOR_BUFFER_BIT);
        glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(half), half);
        name = colour(10 + k, 50);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        glDeleteProgramsARB(1, &name);
        glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(other), other);
        name = colour(90 + k, 60);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        glDeleteProgramsARB(1, &name);
        right += is(2, 10 + k, 50) && is(SIZE - 2, 90 + k, 60);
        CGLFlushDrawable(contexts[0]);
    }
    glDisableClientState(GL_VERTEX_ARRAY);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    printf("changed after the draw: %d of 5\n", right);

    /* two contexts that share textures: a flush, and the other one may use what was drawn */
    CGLCreateContext(format, contexts[0], &contexts[1]);
    GLuint framebuffers[2], textures[2];
    for (int k = 0; k < 2; ++k) {
        use(k);
        framebuffers[k] = target(&textures[k]);
    }
    /* the one that reads has its shader already, the one that draws waits for new ones */
    use(1);
    glBindTexture(GL_TEXTURE_2D, textures[0]);
    copy();
    from(0);
    glFinish();
    right = 0;
    for (int k = 0; k < 10; ++k) {
        use(0);
        for (int n = 0; n < 6; ++n) {
            colour(n < 5 ? 200 : 5 + 10 * k, 70 + k);
            from(0);
        }
        glFlush();
        use(1);
        from(0);
        right += is(3, 15 + 10 * k, 70 + k);
    }
    printf("read by another context: %d of 10\n", right);

    /* a context goes away while its shaders are being compiled; what it has flushed is there */
    use(1);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, framebuffers[1]);
    for (int k = 0; k < 20; ++k) {
        colour(8 * k, 30);
        from(0);
    }
    glFlush();
    CGLSetCurrentContext(NULL);
    CGLDestroyContext(contexts[1]);
    use(0);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, framebuffers[0]);
    glBindTexture(GL_TEXTURE_2D, textures[1]);
    copy();
    from(0);
    printf("left by a context that is gone: %d\n", is(3, 162, 30));
    printf("error %d\n", glGetError());
    return 0;
}
