// sdk: 10.6
// A clip plane cuts a triangle at the same places whether fixed function, a shader or a position invariant program draws it, so the
// depths of the pieces are equal.
#include "gl_offscreen.h"

enum { SIZE = 256, SCENES = 40, WAYS = 3 };

static unsigned seed = 1;
static GLuint glsl, arb;

static float rnd(void)
{
    seed = seed * 1103515245u + 12345u;
    return ((seed >> 8) & 0xffff) / 65535.0f;
}

static void programs(void)
{
    static const char *text[2] = {"void main() { gl_Position = ftransform(); gl_ClipVertex = gl_ModelViewMatrix * gl_Vertex; gl_FrontColor = gl_Color; }\n",
                                  "void main() { gl_FragColor = gl_Color; }\n"};
    static const char vertex[] = "!!ARBvp1.0\nOPTION ARB_position_invariant;\nMOV result.color, vertex.color;\nEND\n";
    glsl = glCreateProgram();
    for (int k = 0; k < 2; ++k) {
        GLuint s = glCreateShader(k ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
        glShaderSource(s, 1, &text[k], NULL);
        glCompileShader(s);
        glAttachShader(glsl, s);
    }
    glLinkProgram(glsl);
    glGenProgramsARB(1, &arb);
    glBindProgramARB(GL_VERTEX_PROGRAM_ARB, arb);
    glProgramStringARB(GL_VERTEX_PROGRAM_ARB, GL_PROGRAM_FORMAT_ASCII_ARB, sizeof(vertex) - 1, vertex);
}

static int draw(int way, GLenum func)
{
    static unsigned char seen[SIZE * SIZE];
    int n = 0;
    glUseProgram(way == 1 ? glsl : 0);
    if (way == 2) glEnable(GL_VERTEX_PROGRAM_ARB);
    glDepthFunc(func);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    if (way == 2) glDisable(GL_VERTEX_PROGRAM_ARB);
    glReadPixels(0, 0, SIZE, SIZE, GL_RED, GL_UNSIGNED_BYTE, seen);
    for (int k = 0; k < SIZE * SIZE; ++k) n += seen[k] > 127;
    return n;
}

int main(void)
{
    static const char *names[WAYS] = {"fixed", "shader", "invariant"};
    if (!offscreen_open(SIZE, SIZE, 1, 0)) return 1;
    programs();
    glEnable(GL_DEPTH_TEST);
    glEnableClientState(GL_VERTEX_ARRAY);
    glMatrixMode(GL_PROJECTION);
    glFrustum(-4, 4, -4, 4, 4, 4096);
    glMatrixMode(GL_MODELVIEW);
    for (int planes = 1; planes < 3; ++planes) for (int first = 0; first < WAYS; ++first) for (int second = 0; second < WAYS; ++second) {
        int differ = 0, equal = 0;
        seed = 7;
        for (int n = 0; n < SCENES; ++n) {
            float d = 30 + 200 * rnd(), a = rnd() - 0.5f, b = rnd() - 0.5f, v[3][3];
            static const float cx[3] = {-1.5f, 1.5f, 0}, cy[3] = {-1.2f, -0.9f, 1.6f};
            for (int k = 0; k < 3; ++k) {
                v[k][0] = cx[k] * d * (0.7f + 0.3f * rnd());
                v[k][1] = cy[k] * d * (0.7f + 0.3f * rnd());
                v[k][2] = -d - a * v[k][0] - b * v[k][1];
            }
            glLoadIdentity();
            glRotatef(20 * rnd(), rnd(), rnd(), 1);
            GLdouble plane[2][4] = {{rnd() - 0.5, rnd() - 0.5, 0, d * 0.1}, {rnd() - 0.5, rnd() - 0.5, 0, d * 0.1}};
            for (int k = 0; k < planes; ++k) glClipPlane(GL_CLIP_PLANE0 + k, plane[k]), glEnable(GL_CLIP_PLANE0 + k);
            glVertexPointer(3, GL_FLOAT, 0, v);
            glDepthMask(GL_TRUE);
            glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
            glColor3f(0, 0, 0);
            draw(first, GL_LESS);
            glDepthMask(GL_FALSE);
            glColor3f(1, 1, 1);
            differ += draw(second, GL_NOTEQUAL);
            equal += draw(second, GL_EQUAL);
        }
        glDisable(GL_CLIP_PLANE1);
        printf("%d planes, %s then %s: %d pixels differ, %s\n", planes, names[first], names[second], differ, equal > SCENES * 2000 ? "drawn" : "too little");
    }
    printf("error 0x%04x\n", glGetError());
    return 0;
}
