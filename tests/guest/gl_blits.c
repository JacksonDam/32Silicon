// sdk: 10.6
// Colors, depths and stencil values moved between framebuffers of several sorts: parts, scaled, turned round, over the edges and cut by the scissor.
// Expected output is Apple's OpenGL with the same calls.
#include "gl_offscreen.h"

enum { W = 16 };

static const int rects[][8] = {
    {0, 0, 16, 16, 0, 0, 16, 16}, {0, 0, 8, 8, 4, 4, 12, 12}, {4, 4, 12, 12, 0, 0, 8, 8}, {0, 0, 16, 16, 16, 0, 0, 16}, {0, 0, 16, 16, 0, 16, 16, 0},
    {0, 0, 8, 8, 0, 0, 16, 16}, {0, 0, 16, 16, 4, 4, 12, 12}, {-4, -4, 12, 12, 0, 0, 16, 16}, {0, 0, 16, 16, 8, 8, 24, 24}, {16, 16, 0, 0, 0, 0, 16, 16},
    {0, 0, 16, 16, -8, 0, 8, 16}, {3, 1, 3, 9, 0, 0, 8, 8},
};

static void picture(void)
{
    static const float c[4][4] = {{1, 0, 0, 0.4f}, {0, 1, 0, 0.6f}, {0, 0, 1, 0.8f}, {1, 1, 0, 1}};
    glEnable(GL_SCISSOR_TEST);
    for (int k = 0; k < 4; ++k) {
        glScissor(k % 2 * W / 2, k / 2 * W / 2, W / 2, W / 2);
        glClearColor(c[k][0], c[k][1], c[k][2], c[k][3]);
        glClearDepth(0.25 * k);
        glClearStencil(10 + k);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    }
    glScissor(2, 3, 3, 9);
    glClearColor(1, 1, 1, 0.2f);
    glClear(GL_COLOR_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
}

static GLuint make(GLenum color, int samples, int w)
{
    GLuint f, r[2];
    glGenFramebuffersEXT(1, &f);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, f);
    glGenRenderbuffersEXT(2, r);
    for (int k = 0; k < 2; ++k) {
        glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, r[k]);
        if (k || !samples) glRenderbufferStorageMultisampleEXT(GL_RENDERBUFFER_EXT, samples, k ? GL_DEPTH24_STENCIL8_EXT : color, w, w);
        else glRenderbufferStorageMultisampleEXT(GL_RENDERBUFFER_EXT, samples, color, w, w);
        glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, k ? GL_DEPTH_ATTACHMENT_EXT : GL_COLOR_ATTACHMENT0_EXT, GL_RENDERBUFFER_EXT, r[k]);
    }
    glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_STENCIL_ATTACHMENT_EXT, GL_RENDERBUFFER_EXT, r[1]);
    return glCheckFramebufferStatusEXT(GL_FRAMEBUFFER_EXT) == GL_FRAMEBUFFER_COMPLETE_EXT ? f : 0;
}

static unsigned sum(int kind)
{
    static unsigned char pixels[W * W * 4];
    static float depths[W * W];
    unsigned h = 2166136261u;
    memset(pixels, 0, sizeof(pixels));
    if (kind < 2) glReadPixels(0, 0, W, W, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    else if (kind == 3) glReadPixels(0, 0, W, W, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, pixels);
    else {
        glReadPixels(0, 0, W, W, GL_DEPTH_COMPONENT, GL_FLOAT, depths);
        for (int k = 0; k < W * W; ++k) pixels[k] = (unsigned char)(depths[k] * 100 + 0.5f);
    }
    for (int k = 0; k < W * W * 4; ++k) h = (h ^ pixels[k]) * 16777619u;
    return h;
}

int main(void)
{
    static const struct { const char *name; GLenum color; int samples; } from[] = {
        {"rgba8", GL_RGBA8, 0}, {"rgb8", GL_RGB8, 0}, {"rgba16f", GL_RGBA16F_ARB, 0}, {"four samples", GL_RGBA8, 4},
    };
    static const struct { const char *name; GLenum color; int samples, w; } to[] = {{"window", 0, 0, W}, {"rgba8", GL_RGBA8, 0, W}, {"larger", GL_RGBA8, 0, 24}, {"samples", GL_RGBA8, 4, W}};
    static const char *const kinds[] = {"color", "cut by the scissor", "depth", "stencil"};
    static const GLbitfield masks[] = {GL_COLOR_BUFFER_BIT, GL_COLOR_BUFFER_BIT, GL_DEPTH_BUFFER_BIT, GL_STENCIL_BUFFER_BIT};
    if (!offscreen_open(W, W, 1, 0)) return 1;
    GLint window = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING_EXT, &window);
    for (int f = 0; f < 4; ++f)
        for (int t = 0; t < 4; ++t) {
            if (to[t].samples && f != 0 && f != 3) continue;
            GLuint a = make(from[f].color, from[f].samples, W), b = to[t].color ? make(to[t].color, to[t].samples, to[t].w) : (GLuint)window;
            for (int kind = 0; kind < 4; ++kind) {
                printf("%s to %s, %s:", from[f].name, to[t].name, kinds[kind]);
                for (int r = 0; r < 12; ++r) {
                    const int *q = rects[r];
                    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, a);
                    picture();
                    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, b);
                    glClearColor(0, 0, 0, 0), glClearDepth(1), glClearStencil(0);
                    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
                    glBindFramebufferEXT(GL_READ_FRAMEBUFFER_EXT, a);
                    if (kind == 1) glEnable(GL_SCISSOR_TEST), glScissor(3, 3, 9, 6);
                    glBlitFramebufferEXT(q[0], q[1], q[2], q[3], q[4], q[5], q[6], q[7], masks[kind], GL_NEAREST);
                    glDisable(GL_SCISSOR_TEST);
                    GLenum error = glGetError();
                    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, b);
                    if (error || to[t].samples) printf(" %x", error);
                    else printf(" %08x", sum(kind));
                }
                printf("\n");
            }
        }
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, (GLuint)window);
    glBlitFramebufferEXT(0, 0, 8, 8, 0, 0, 8, 8, GL_DEPTH_BUFFER_BIT, GL_LINEAR), printf("depths with a linear filter %x\n", glGetError());
    glBlitFramebufferEXT(0, 0, 8, 8, 0, 0, 8, 8, 1, GL_NEAREST), printf("a mask of nothing known %x\n", glGetError());
    offscreen_close();
    return 0;
}
