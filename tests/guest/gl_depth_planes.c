// sdk: 10.6
// The same surface drawn in two ways has equal depths, as passes with GL_EQUAL need.
#include "gl_offscreen.h"

enum { SIZE = 256, SCENES = 24, WAYS = 9 };

static unsigned seed = 1;
static float p[8][4];

static float rnd(void)
{
    seed = seed * 1103515245u + 12345u;
    return ((seed >> 8) & 0xffff) / 65535.0f;
}

static void scene(int strip)
{
    static const float ring[8][2] = {{-1, -.4f}, {-.4f, -1}, {.4f, -1}, {1, -.4f}, {1, .4f}, {.4f, 1}, {-.4f, 1}, {-1, .4f}};
    float a = rnd() - 0.5f, b = rnd() - 0.5f, d = 30 + 100 * rnd();
    for (int k = 0; k < 8; ++k) {
        float x = strip ? -1 + 0.66f * (k / 2) : ring[k][0], y = strip ? (k & 1 ? 1 : -1) : ring[k][1];
        x *= d * 1.3f * (0.8f + 0.2f * rnd());
        y *= d * 1.3f * (0.8f + 0.2f * rnd());
        float e = d + 1.3f * (a * x + b * y);
        p[k][0] = x;
        p[k][1] = y;
        p[k][2] = 1.002f * e - 8.008f;
        p[k][3] = e;
    }
}

static int triangles(GLenum mode, int n, GLushort *t)
{
    int c = 0;
#define T(x, y, z) (t[c++] = (x), t[c++] = (y), t[c++] = (z))
    if (mode == GL_TRIANGLES) for (int k = 0; k + 2 < n; k += 3) T(k, k + 1, k + 2);
    if (mode == GL_TRIANGLE_STRIP) for (int k = 0; k + 2 < n; ++k) T(k + (k & 1), k + !(k & 1), k + 2);
    if (mode == GL_TRIANGLE_FAN || mode == GL_POLYGON) for (int k = 1; k + 1 < n; ++k) T(0, k, k + 1);
    if (mode == GL_QUADS) for (int k = 0; k + 3 < n; k += 4) T(k, k + 1, k + 3), T(k + 1, k + 2, k + 3);
    if (mode == GL_QUAD_STRIP) for (int k = 0; k + 3 < n; k += 2) T(k, k + 1, k + 3), T(k + 2, k, k + 3);
#undef T
    return c;
}

static void draw(GLenum mode, int n, int way)
{
    static const GLubyte bytes[8] = {0, 1, 2, 3, 4, 5, 6, 7};
    static const GLushort shorts[8] = {0, 1, 2, 3, 4, 5, 6, 7};
    static const GLuint ints[8] = {0, 1, 2, 3, 4, 5, 6, 7};
    GLuint b[2] = {0, 0};
    GLint first = 0;
    GLsizei count = n;
    if (way == 3) {
        glGenBuffers(2, b);
        glBindBuffer(GL_ARRAY_BUFFER, b[0]);
        glBufferData(GL_ARRAY_BUFFER, sizeof(p), p, GL_STATIC_DRAW);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, b[1]);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(ints), ints, GL_STATIC_DRAW);
    }
    if (way == 7 || way == 8) glNewList(1, GL_COMPILE);
    if (way == 4 || way == 7) {
        glBegin(mode);
        for (int k = 0; k < n; ++k) glVertex4fv(p[k]);
        glEnd();
    } else {
        glVertexPointer(4, GL_FLOAT, 0, way == 3 ? NULL : p);
        glEnableClientState(GL_VERTEX_ARRAY);
        if (way == 1) glDrawElements(mode, n, GL_UNSIGNED_BYTE, bytes);
        else if (way == 2) glDrawElements(mode, n, GL_UNSIGNED_SHORT, shorts);
        else if (way == 3) glDrawElements(mode, n, GL_UNSIGNED_INT, NULL);
        else if (way == 5) glMultiDrawArrays(mode, &first, &count, 1);
        else if (way == 6) {
            glBegin(mode);
            for (int k = 0; k < n; ++k) glArrayElement(k);
            glEnd();
        } else glDrawArrays(mode, 0, n);
        glDisableClientState(GL_VERTEX_ARRAY);
    }
    if (way == 7 || way == 8) {
        glEndList();
        glCallList(1);
    }
    if (way == 3) {
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
        glDeleteBuffers(2, b);
    }
}

static int count(void)
{
    static unsigned char s[SIZE * SIZE];
    int n = 0;
    glReadPixels(0, 0, SIZE, SIZE, GL_RED, GL_UNSIGNED_BYTE, s);
    for (int k = 0; k < SIZE * SIZE; ++k) n += s[k] > 127;
    return n;
}

int main(void)
{
    static const struct { const char *name; GLenum mode; int n; } modes[] = {
        {"triangles", GL_TRIANGLES, 6}, {"strip", GL_TRIANGLE_STRIP, 8}, {"fan", GL_TRIANGLE_FAN, 8},
        {"quads", GL_QUADS, 8}, {"quad strip", GL_QUAD_STRIP, 8}, {"polygon", GL_POLYGON, 8}};
    static const char *ways[WAYS] = {"arrays", "bytes", "shorts", "buffers", "begin", "multi", "array element", "list of begin", "list of arrays"};
    if (!offscreen_open(SIZE, SIZE, 1, 0)) return 1;
    glEnable(GL_DEPTH_TEST);
    for (int m = 0; m < 6; ++m) for (int way = 0; way < WAYS; ++way) {
        int differ[2] = {0, 0}, drawn = 0;
        seed = 5;
        for (int n = 0; n < SCENES; ++n) for (int flat = 0; flat < 2; ++flat) {
            GLushort t[64];
            scene(modes[m].mode == GL_TRIANGLE_STRIP || modes[m].mode == GL_QUAD_STRIP);
            glDepthMask(GL_TRUE);
            glClear(GL_DEPTH_BUFFER_BIT | GL_COLOR_BUFFER_BIT);
            glDepthFunc(GL_LESS);
            glColor3f(0, 0, 0);
            glShadeModel(flat ? GL_FLAT : GL_SMOOTH);
            draw(modes[m].mode, modes[m].n, way);
            glShadeModel(GL_SMOOTH);
            glDepthMask(GL_FALSE);
            glVertexPointer(4, GL_FLOAT, 0, p);
            glEnableClientState(GL_VERTEX_ARRAY);
            int c = triangles(modes[m].mode, modes[m].n, t);
            glColor3f(1, 1, 1);
            glDepthFunc(GL_NOTEQUAL);
            glDrawElements(GL_TRIANGLES, c, GL_UNSIGNED_SHORT, t);
            differ[flat] += count();
            glDepthFunc(GL_EQUAL);
            glDrawElements(GL_TRIANGLES, c, GL_UNSIGNED_SHORT, t);
            drawn += count();
            glDisableClientState(GL_VERTEX_ARRAY);
        }
        printf("%-10s %-14s %s, %d smooth and %d flat pixels differ\n", modes[m].name, ways[way], drawn > SCENES * 2000 ? "drawn" : "too little", differ[0], differ[1]);
    }
    printf("error 0x%04x\n", glGetError());
    return 0;
}
