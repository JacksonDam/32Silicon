// sdk: 10.6
// OpenGL's product of two matrices has the bits of the program's, so passes that get their matrix either way have equal depths.
#include <math.h>
#include "gl_offscreen.h"

enum { SIZE = 256, SCENES = 100 };

static unsigned seed = 1;

static float rnd(void)
{
    seed = seed * 1103515245u + 12345u;
    return ((seed >> 8) & 0xffff) / 65535.0f;
}

static void product(float *out, const float *a, const float *b)
{
    for (int c = 0; c < 4; ++c)
        for (int row = 0; row < 4; ++row) {
            volatile float sum = a[row] * b[c * 4];
            for (int k = 1; k < 4; ++k) {
                volatile float part = a[k * 4 + row] * b[c * 4 + k];
                sum = sum + part;
            }
            out[c * 4 + row] = sum;
        }
}

static GLuint program(void)
{
    static const char *text[2] = {"uniform mat4 m;\nvoid main() { gl_Position = m * gl_Vertex; }\n", "void main() { gl_FragColor = vec4(1.0); }\n"};
    GLuint p = glCreateProgram();
    for (int k = 0; k < 2; ++k) {
        GLuint s = glCreateShader(k ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
        glShaderSource(s, 1, &text[k], NULL);
        glCompileShader(s);
        glAttachShader(p, s);
    }
    glLinkProgram(p);
    return p;
}

int main(void)
{
    static unsigned char seen[SIZE * SIZE];
    int products = 0, scenes = 0, drawn = 0;
    if (!offscreen_open(SIZE, SIZE, 1, 0)) return 1;
    /* No sum here has more than two parts, so the order in which they are added doesn't matter. */
    for (int n = 0; n < 1000; ++n) {
        float a[16] = {0}, b[16], own[16], gl[16];
        for (int row = 0; row < 4; ++row) a[row] = 2 * rnd() - 1, a[4 * (1 + row % 3) + row] = 3 * rnd() - 1;
        for (int k = 0; k < 16; ++k) b[k] = 100 * rnd() - 50;
        product(own, a, b);
        glMatrixMode(GL_MODELVIEW);
        glLoadMatrixf(a);
        glMultMatrixf(b);
        glGetFloatv(GL_MODELVIEW_MATRIX, gl);
        for (int k = 0; k < 16; ++k) products += own[k] != gl[k];
    }
    printf("%d numbers of 16000 differ\n", products);

    GLuint p = program();
    GLint where = glGetUniformLocation(p, "m");
    glEnable(GL_DEPTH_TEST);
    glEnableClientState(GL_VERTEX_ARRAY);
    for (int n = 0; n < SCENES; ++n) {
        float a = rnd() * 6.28f, x = rnd() * 3000, y = rnd() * 3000, z = rnd() * 500, d = 40 + 300 * rnd(), own[16], v[4][4];
        float view[16] = {cosf(a), 0, sinf(a), 0, 0, 1, 0, 0, -sinf(a), 0, cosf(a), 0, -x, -y, -z, 1};
        float projection[16] = {1.1f, 0, 0, 0, 0, 1.7f, 0, 0, rnd() - 0.5f, rnd() - 0.5f, -1.0019f, -1, 0, 0, -8.0078f, 0};
        float sx = rnd() - 0.5f, sy = rnd() - 0.5f;
        for (int k = 0; k < 4; ++k) {
            float ex = (k & 1 ? d : -d) + x, ey = (k >> 1 ? d : -d) + y, ez = z - d - sx * (ex - x) - sy * (ey - y);
            v[k][0] = view[0] * ex + view[2] * ez;
            v[k][1] = ey;
            v[k][2] = view[8] * ex + view[10] * ez;
            v[k][3] = 1;
        }
        product(own, projection, view);
        glMatrixMode(GL_PROJECTION);
        glLoadMatrixf(projection);
        glMatrixMode(GL_MODELVIEW);
        glLoadMatrixf(view);
        glVertexPointer(4, GL_FLOAT, 0, v);
        glDepthMask(GL_TRUE);
        glDepthFunc(GL_LESS);
        glClear(GL_DEPTH_BUFFER_BIT | GL_COLOR_BUFFER_BIT);
        glUseProgram(0);
        glColor3f(0, 0, 0);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        glDepthMask(GL_FALSE);
        glUseProgram(p);
        glUniformMatrix4fv(where, 1, GL_FALSE, own);
        for (int pass = 0; pass < 2; ++pass) {
            int count = 0;
            glDepthFunc(pass ? GL_EQUAL : GL_NOTEQUAL);
            glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
            glReadPixels(0, 0, SIZE, SIZE, GL_RED, GL_UNSIGNED_BYTE, seen);
            for (int k = 0; k < SIZE * SIZE; ++k) count += seen[k] > 127;
            if (pass) drawn += count > 2000;
            else scenes += count > 0;
        }
    }
    printf("%d scenes of %d differ, %s\n", scenes, SCENES, drawn > SCENES * 9 / 10 ? "drawn" : "too little");
    printf("error 0x%04x\n", glGetError());
    return 0;
}
