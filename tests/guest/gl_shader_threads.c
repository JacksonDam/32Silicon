// Shaders compiled by several threads, each with a context of one group, now and then with a pause.
#include "gl_offscreen.h"
#include <pthread.h>
#include <unistd.h>

enum { THREADS = 4, EACH = 24 };

static CGLContextObj contexts[THREADS];
static GLuint programs[THREADS][EACH];

static GLuint shader(GLenum type, const char *text)
{
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &text, NULL);
    glCompileShader(s);
    return s;
}

static void *compile(void *of)
{
    int t = (int)(size_t)of;
    CGLSetCurrentContext(contexts[t]);
    for (int k = 0; k < EACH; ++k) {
        char text[256];
        sprintf(text, "varying vec4 c; void main() { gl_Position = ftransform(); c = vec4(%d.0, %d.0, %d.0, 255.0) / 255.0; }", t * 40, k * 10, (t * k) % 7 * 30);
        GLuint p = glCreateProgram(), v = shader(GL_VERTEX_SHADER, text);
        GLuint f = shader(GL_FRAGMENT_SHADER, "varying vec4 c; void main() { gl_FragColor = c; }");
        glAttachShader(p, v), glAttachShader(p, f);
        glLinkProgram(p);
        glDeleteShader(v), glDeleteShader(f);
        programs[t][k] = p;
        usleep((useconds_t)((t * 7 + k * 5) % 11) * 1000);
    }
    glFinish();
    CGLSetCurrentContext(NULL);
    return NULL;
}

int main(void)
{
    pthread_t threads[THREADS];
    int wrong = 0, unlinked = 0;
    if (!offscreen_open(16, 16, 0, 0)) return 1;
    for (int t = 0; t < THREADS; ++t)
        if (CGLCreateContext(offscreen_format, offscreen_context, &contexts[t])) return 1;
    for (int t = 0; t < THREADS; ++t) pthread_create(&threads[t], NULL, compile, (void *)(size_t)t);
    for (int t = 0; t < THREADS; ++t) pthread_join(threads[t], NULL);
    for (int t = 0; t < THREADS; ++t) CGLDestroyContext(contexts[t]);
    for (int t = 0; t < THREADS; ++t)
        for (int k = 0; k < EACH; ++k) {
            GLint ok = 0;
            GLubyte p[4];
            glGetProgramiv(programs[t][k], GL_LINK_STATUS, &ok);
            unlinked += !ok;
            glUseProgram(programs[t][k]);
            glRectf(-1, -1, 1, 1);
            glReadPixels(8, 8, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
            wrong += p[0] != t * 40 || p[1] != k * 10 || p[2] != (t * k) % 7 * 30;
        }
    printf("%d programs, %d not linked, %d wrong, error %x\n", THREADS * EACH, unlinked, wrong, glGetError());
    offscreen_close();
    return 0;
}
