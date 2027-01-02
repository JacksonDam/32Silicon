/* The log says once which textures a pink picture is drawn with. */
#include "gl_offscreen.h"
#include <fcntl.h>
#include <unistd.h>

static void quad(float left)
{
    glBegin(GL_TRIANGLE_STRIP);
    for (int k = 0; k < 4; ++k) {
        glTexCoord2f((float)(k & 1), (float)(k >> 1));
        glVertex2f(k & 1 ? 1 : left, k >> 1 ? 1 : -1);
    }
    glEnd();
}

static void report(const char *what, FILE *log)
{
    char line[1024];
    printf("%s\n", what);
    clearerr(log);
    while (fgets(line, sizeof(line), log)) {
        char *from = strstr(line, "mgl: a part of picture ");
        if (!from) continue;
        for (char *p = from; *p; ++p) {
            int digits = (int)strspn(p, "0123456789");
            if (digits && (!strncmp(p + digits, " is pink", 8) || !strncmp(p + digits, " pictures ago", 13))) {
                *p = 'N';
                memmove(p + 1, p + digits, strlen(p + digits) + 1);
            }
        }
        printf("  %s", from + 5);
    }
}

int main(void)
{
    char path[1024];
    snprintf(path, sizeof(path), "%s/pink%d.log", getenv("TMPDIR"), getpid());
    int fd = open(path, O_CREAT | O_TRUNC | O_RDWR | O_APPEND, 0600);
    dup2(fd, 2);
    FILE *log = fopen(path, "r");
    if (!log || !offscreen_open(64, 64, 0, 0)) return 1;
    unsigned pixels[64 * 64];
    GLuint names[3], fbo;
    glGenTextures(3, names);
    for (int k = 0; k < 3; ++k) {
        for (int n = 0; n < 64 * 64; ++n) pixels[n] = k ? 0xff208040 : 0xffff00ff;
        glBindTexture(GL_TEXTURE_2D, names[k]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, k == 1 ? NULL : pixels);
    }
    glGenFramebuffersEXT(1, &fbo);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fbo);
    glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, names[1], 0);
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, names[0]);
    quad(-1);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
#ifdef COLOURS
    const unsigned char block[8] = {0xe0, 7, 0xe0, 7, 0, 0, 0, 0};
    glBindTexture(GL_TEXTURE_2D, names[0]);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glCompressedTexImage2D(GL_TEXTURE_2D, 0, GL_COMPRESSED_RGB_S3TC_DXT1_EXT, 4, 4, 0, sizeof(block), block);
    for (int frame = 0; frame < 60; ++frame) {
        glBindTexture(GL_TEXTURE_2D, names[2]);
        quad(-1);
        glBindTexture(GL_TEXTURE_2D, names[0]);
        quad(.9f);
        glDisable(GL_TEXTURE_2D);
        glColor3f(1, 0, 1);
        quad(0);
        glColor3f(1, 1, 1);
        glEnable(GL_TEXTURE_2D);
        CGLFlushDrawable(offscreen_context);
        glFinish();
        usleep(10000);
    }
    report("pink by its colour", log);
    offscreen_close();
    unlink(path);
    return 0;
#endif
    static const char *const stages[] = {"no pink", "a pink corner", "single pink pictures", "half of it pink", "still pink"};
    for (int stage = 0; stage < 5; ++stage) {
        for (int frame = 0; frame < 60; ++frame) {
            glBindTexture(GL_TEXTURE_2D, names[2]);
            quad(-1);
            glBindTexture(GL_TEXTURE_2D, names[1]);
            if (stage && (stage != 2 || frame % 4 == 0)) quad(stage == 1 ? .9f : 0);
            CGLFlushDrawable(offscreen_context);
            glFinish();
            usleep(10000);
        }
        report(stages[stage], log);
    }
    offscreen_close();
    unlink(path);
    return 0;
}
