// Draws from the program's memory so large that their vertices and their indices part ways, each with the end of a query just before it.
#include "gl_offscreen.h"
#include <stdint.h>

enum { VERTICES = 160000, INDICES = 499998, SIDE = 16, ROUNDS = 400 };

struct vertex {
    float x, y;
    GLubyte color[4];
    uint32_t unused;
};

static struct vertex left[VERTICES], right[VERTICES];
static uint32_t indices[INDICES];

static void fill(struct vertex *v, float from, float to, GLubyte red, GLubyte green)
{
    const float corners[4][2] = {{from, -1}, {to, -1}, {to, 1}, {from, 1}};
    for (int k = 0; k < VERTICES; ++k) v[k] = (struct vertex){corners[k & 3][0], corners[k & 3][1], {red, green, 0, 255}, 0};
}

static void draw(const struct vertex *v)
{
    glVertexPointer(2, GL_FLOAT, sizeof(*v), &v->x);
    glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(*v), v->color);
    glDrawElements(GL_TRIANGLES, INDICES, GL_UNSIGNED_INT, indices);
}

static GLuint target(void)
{
    GLuint texture, frame;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, SIDE, SIDE, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glBindTexture(GL_TEXTURE_2D, 0);
    glGenFramebuffersEXT(1, &frame);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, frame);
    glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, texture, 0);
    return frame;
}

int main(void)
{
    static const uint32_t quad[6] = {0, 1, 2, 0, 2, 3};
    int wrong = 0;
    if (!offscreen_open(SIDE, SIDE, 0, 0)) return 1;
    memcpy(indices, quad, sizeof(quad));
    indices[INDICES - 1] = VERTICES - 1;
    fill(left, -1, 0, 0, 255);
    fill(right, 0, 1, 255, 0);
    GLuint counted = target(), shown = target(), query;
    glGenQueries(1, &query);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
    glClearColor(0, 0, 1, 1);
    for (int round = 0; round < ROUNDS; ++round) {
        GLubyte p[SIDE * SIDE][4];
        glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, counted);
        glBeginQuery(GL_SAMPLES_PASSED, query);
        glRectf(-1, -1, 1, 1);
        glEndQuery(GL_SAMPLES_PASSED);
        glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, shown);
        draw(left);
        draw(right);
        draw(right);
        glReadPixels(0, 0, SIDE, SIDE, GL_RGBA, GL_UNSIGNED_BYTE, p);
        const GLubyte *a = p[SIDE * SIDE / 2 + 3], *b = p[SIDE * SIDE / 2 + 12];
        wrong += a[0] != 0 || a[1] != 255 || b[0] != 255 || b[1] != 0;
        glClear(GL_COLOR_BUFFER_BIT);
    }
    printf("%d wrong, error %x\n", wrong, glGetError());
    offscreen_close();
    return 0;
}
