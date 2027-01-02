// sdk: 10.6
// Programs that go, or get another text, right after a draw that is not done yet: every draw has the colour it was given.
#include "gl_offscreen.h"

enum { SIDE = 20, CELLS = SIDE * SIDE };

static GLuint program(int k, int vertex)
{
    static const char *const plain = "void main() { gl_Position = gl_Vertex; gl_FrontColor = gl_Color; }";
    char text[160];
    const char *texts[2] = {plain, text};
    snprintf(text, sizeof(text), "void main() { gl_FragColor = vec4(%d.0 / 255.0, %d.0 / 255.0, 1.0, 1.0); }", k % 251, 1 + k / 251);
    GLuint p = glCreateProgram();
    for (int s = vertex ? 0 : 1; s < 2; ++s) {
        GLuint shader = glCreateShader(s ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
        glShaderSource(shader, 1, &texts[s], NULL);
        glCompileShader(shader);
        glAttachShader(p, shader);
        glDeleteShader(shader);
    }
    glLinkProgram(p);
    return p;
}

static void retext(GLuint p, int k)
{
    GLuint shaders[2];
    GLsizei n = 0;
    char text[160];
    const char *t = text;
    snprintf(text, sizeof(text), "void main() { gl_FragColor = vec4(%d.0 / 255.0, %d.0 / 255.0, 1.0, 1.0); }", k % 251, 1 + k / 251);
    glGetAttachedShaders(p, 2, &n, shaders);
    glShaderSource(shaders[n - 1], 1, &t, NULL);
    glCompileShader(shaders[n - 1]);
    glLinkProgram(p);
}

static void arb(GLuint name, int k)
{
    char text[128];
    snprintf(text, sizeof(text), "!!ARBfp1.0\nMOV result.color, {%.8f, %.8f, 1, 1};\nEND\n", k % 251 / 255.0, (1 + k / 251) / 255.0);
    glBindProgramARB(GL_FRAGMENT_PROGRAM_ARB, name);
    glProgramStringARB(GL_FRAGMENT_PROGRAM_ARB, GL_PROGRAM_FORMAT_ASCII_ARB, (GLsizei)strlen(text), text);
}

static void cell(int k)
{
    float x = 2.0f * (k % SIDE) / SIDE - 1, y = 2.0f * (k / SIDE) / SIDE - 1;
    glRectf(x, y, x + 2.0f / SIDE, y + 2.0f / SIDE);
}

static int right(int from, int to, int first)
{
    static GLubyte p[CELLS][4];
    int n = 0;
    glReadPixels(0, 0, SIDE, SIDE, GL_RGBA, GL_UNSIGNED_BYTE, p);
    for (int k = from; k < to; ++k) n += abs(p[k][0] - (first + k) % 251) <= 1 && abs(p[k][1] - 1 - (first + k) / 251) <= 1 && p[k][2] == 255;
    glClear(GL_COLOR_BUFFER_BIT);
    return n;
}

static void feedback(void)
{
    GLfloat out[64];
    int same = 0;
    for (int k = 0; k < 150; ++k) {
        GLuint p = program(k, 1);
        glUseProgram(p);
        glFeedbackBuffer(64, GL_3D_COLOR, out);
        glRenderMode(GL_FEEDBACK);
        glBegin(GL_TRIANGLES);
        glColor3f(k / 150.0f, 0, 1), glVertex2f(-1, -1), glVertex2f(1, -1), glVertex2f(1, 1);
        glEnd();
        same += glRenderMode(GL_RENDER) == 23 && out[0] == GL_POLYGON_TOKEN && out[2] + out[9] + out[16] == 2 * SIDE && out[5] == k / 150.0f;
        glUseProgram(0);
        glDeleteProgram(p);
    }
    printf("vertices read back: %d of 150\n", same);
}

int main(void)
{
    if (!offscreen_open(SIDE, SIDE, 0, 0)) return 1;
    for (int vertex = 1; vertex >= 0; --vertex) {
        for (int k = 0; k < CELLS; ++k) {
            GLuint p = program(k, vertex);
            glUseProgram(p);
            glDeleteProgram(p);
            cell(k);
        }
        glUseProgram(0);
        printf("deleted after the draw, %s: %d of %d\n", vertex ? "both stages" : "fragments alone", right(0, CELLS, 0), CELLS);
    }

    GLuint again = program(0, 1);
    for (int k = 0; k < CELLS; ++k) {
        retext(again, k + 7);
        glUseProgram(again);
        cell(k);
    }
    printf("linked again after the draw: %d of %d\n", right(0, CELLS, 7), CELLS);

    GLuint name;
    glGenProgramsARB(1, &name);
    glUseProgram(0);
    glEnable(GL_FRAGMENT_PROGRAM_ARB);
    for (int k = 0; k < CELLS; ++k) {
        arb(name, k + 3);
        cell(k);
    }
    printf("another text after the draw: %d of %d\n", right(0, CELLS, 3), CELLS);
    glDisable(GL_FRAGMENT_PROGRAM_ARB);

    /* one context draws with a program that stays while the other one makes and deletes its programs */
    CGLContextObj other;
    CGLPBufferObj buffer;
    if (CGLCreateContext(offscreen_format, offscreen_context, &other)) return 1;
    CGLCreatePBuffer(SIDE, SIDE, GL_TEXTURE_RECTANGLE_EXT, GL_RGBA, 0, &buffer);
    CGLSetPBuffer(other, buffer, 0, 0, 0);
    int good = 0;
    for (int round = 0; round < 4; ++round) {
        retext(again, round);
        glFlush();
        CGLSetCurrentContext(other);
        glViewport(0, 0, SIDE, SIDE);
        glUseProgram(0);
        glUseProgram(again);
        glRecti(-1, -1, 1, 1);
        glFlush();
        CGLSetCurrentContext(offscreen_context);
        for (int k = 0; k < 100; ++k) {
            GLuint p = program(k, 1);
            glUseProgram(p);
            cell(k);
            glUseProgram(again);
            glDeleteProgram(p);
        }
        for (int k = 100; k < 102; ++k) cell(k);
        good += right(0, 100, 0);
        CGLSetCurrentContext(other);
        glRecti(-1, -1, 1, 1);
        GLubyte p[4];
        glReadPixels(3, 3, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
        good += abs(p[0] - round) <= 1 && p[2] == 255;
        CGLSetCurrentContext(offscreen_context);
    }
    printf("two contexts: %d of 404\n", good);
    glUseProgram(0);
    feedback();
    printf("error %x\n", glGetError());
    CGLDestroyContext(other);
    CGLDestroyPBuffer(buffer);
    offscreen_close();
    return 0;
}
