// sdk: 10.6
// A multisampled picture that one blit resolves and brings to another size, as Unity shows its full screen pictures, and blits of a part.
#include <stdlib.h>
#include "gl_offscreen.h"

enum { WIDTH = 64, HEIGHT = 48, NICEST = 0x90BB };

static void paint(int width, int height)
{
    static const float colours[4][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {1, 1, 0}};
    glEnable(GL_SCISSOR_TEST);
    for (int k = 0; k < 4; ++k) {
        glScissor(k & 1 ? width / 2 : 0, k & 2 ? height / 2 : 0, width / 2, height / 2);
        glClearColor(colours[k][0], colours[k][1], colours[k][2], 1);
        glClear(GL_COLOR_BUFFER_BIT);
    }
    glDisable(GL_SCISSOR_TEST);
}

static void clear(void)
{
    glClearColor(1, 1, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
}

static void look(const char *name, const int (*at)[2], int count)
{
    printf("%s:", name);
    for (int k = 0; k < count; ++k) {
        unsigned char p[4] = {0};
        glReadPixels(at[k][0], at[k][1], 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
        printf(" %02x%02x%02x", p[0], p[1], p[2]);
    }
    printf(", error %x\n", glGetError());
}

int main(void)
{
    static const int corners[4][2] = {{10, 10}, {4 * WIDTH - 10, 10}, {10, 3 * HEIGHT - 10}, {4 * WIDTH - 10, 3 * HEIGHT - 10}};
    static const int part[5][2] = {{39, 40}, {41, 41}, {70, 41}, {41, 62}, {73, 41}};
    static const int half[4][2] = {{4, 3}, {28, 3}, {4, 20}, {28, 20}};
    GLuint framebuffers[2], buffer, texture;
    printf("context %d\n", offscreen_open(4 * WIDTH, 3 * HEIGHT, 0, 0));
    printf("said to be there %d\n", strstr((const char *)glGetString(GL_EXTENSIONS), "GL_EXT_framebuffer_multisample_blit_scaled") != NULL);
    glGenFramebuffersEXT(2, framebuffers);
    glGenRenderbuffersEXT(1, &buffer);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, framebuffers[0]);
    glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, buffer);
    glRenderbufferStorageMultisampleEXT(GL_RENDERBUFFER_EXT, 4, GL_RGBA8, WIDTH, HEIGHT);
    glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_RENDERBUFFER_EXT, buffer);
    printf("framebuffer %x\n", glCheckFramebufferStatusEXT(GL_FRAMEBUFFER_EXT));
    paint(WIDTH, HEIGHT);

    glBindFramebufferEXT(GL_DRAW_FRAMEBUFFER_EXT, 0);
    clear();
    glBlitFramebufferEXT(0, 0, WIDTH, HEIGHT, 0, 0, 4 * WIDTH, 3 * HEIGHT, GL_COLOR_BUFFER_BIT, NICEST);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
    look("larger", corners, 4);

    clear();
    glBindFramebufferEXT(GL_READ_FRAMEBUFFER_EXT, framebuffers[0]);
    glBlitFramebufferEXT(WIDTH / 2 - 16, 8, WIDTH / 2 + 16, 32, 40, 40, 72, 64, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
    look("a part", part, 5);

    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, WIDTH / 2, HEIGHT / 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, framebuffers[1]);
    glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, texture, 0);
    clear();
    glBindFramebufferEXT(GL_READ_FRAMEBUFFER_EXT, framebuffers[0]);
    glBlitFramebufferEXT(0, 0, WIDTH, HEIGHT, 0, 0, WIDTH / 2, HEIGHT / 2, GL_COLOR_BUFFER_BIT, NICEST);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, framebuffers[1]);
    look("smaller", half, 4);
    return 0;
}
