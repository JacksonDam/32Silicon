// sdk: 10.6
// A scissor and blits that reach much further than the picture. Expected output is Apple's OpenGL with the same calls.
#include "gl_offscreen.h"

enum { W = 16 };
static const int large = 0x7fffffff;

static void color(const char *what)
{
    static unsigned char p[W * W * 4];
    int inside = 0, outside = 0;
    memset(p, 0, sizeof(p));
    glReadPixels(0, 0, W, W, GL_RGBA, GL_UNSIGNED_BYTE, p);
    for (int k = 0; k < W * W; ++k) {
        int in = k % W >= 4 && k / W >= 6;
        *(in ? &inside : &outside) += p[4 * k + 2] == 255;
    }
    printf("%s: %d of 120 inside, %d of 136 outside, error %x\n", what, inside, outside, glGetError());
}

static void fill(float r, float g, float b, float depth)
{
    glDisable(GL_SCISSOR_TEST);
    glClearColor(r, g, b, 1), glClearDepth(depth);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
}

static GLuint make(int samples)
{
    GLuint f, r[2];
    glGenFramebuffersEXT(1, &f), glGenRenderbuffersEXT(2, r);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, f);
    for (int k = 0; k < 2; ++k) {
        glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, r[k]);
        glRenderbufferStorageMultisampleEXT(GL_RENDERBUFFER_EXT, samples, k ? GL_DEPTH24_STENCIL8_EXT : GL_RGBA8, W, W);
        glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, k ? GL_DEPTH_ATTACHMENT_EXT : GL_COLOR_ATTACHMENT0_EXT, GL_RENDERBUFFER_EXT, r[k]);
    }
    return f;
}

int main(void)
{
    static const int blits[][8] = {
        {0, 0, W, W, 0, 0, W, W}, {W, 0, 0, W, 0, 0, W, W}, {0, 0, 8, 8, 0, 0, W, W}, {0, 0, 8, 8, 0, 0, 128, 128},
        {0, 0, W, W, -large - 1, -large - 1, large, large}, {0, 0, large, large, 0, 0, W, W},
    };
    offscreen_open(W, W, 1, 0);
    GLint window;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING_EXT, &window);
    glScissor(4, 6, large, large);

    fill(0, 1, 0, 1);
    glClearColor(0, 0, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    color("clear");

    fill(0, 1, 0, 1);
    glColor3f(0, 0, 1);
    glRectf(-1, -1, 1, 1);
    color("rectangle");

    fill(0, 1, 0, 1);
    glWindowPos2i(0, 0);
    static unsigned char blue[W * W * 4];
    for (int k = 0; k < W * W; ++k) blue[4 * k + 2] = blue[4 * k + 3] = 255;
    glDrawPixels(W, W, GL_RGBA, GL_UNSIGNED_BYTE, blue);
    color("pixels");

    for (int samples = 0; samples <= 4; samples += 4) {
        GLuint source = make(samples);
        fill(0, 0, 1, 0.25f);
        for (int k = 0; k < (samples ? 1 : (int)(sizeof(blits) / sizeof(blits[0]))); ++k) {
            const int *b = blits[k];
            char name[40];
            glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, (GLuint)window);
            fill(0, 1, 0, 1);
            glBindFramebufferEXT(GL_READ_FRAMEBUFFER_EXT, source);
            glBlitFramebufferEXT(b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], GL_COLOR_BUFFER_BIT, GL_NEAREST);
            glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, (GLuint)window);
            snprintf(name, sizeof(name), "blit %d with %d samples", k, samples);
            color(name);
        }
    }

    glScissor(-4, -4, large, large);
    fill(0, 1, 0, 1);
    glClearColor(0, 0, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    color("from outside");
    glScissor(-large, 0, large, large);
    fill(0, 1, 0, 1);
    glClearColor(0, 0, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    color("beside it");
    return 0;
}
