// Contexts of one group that go in different orders, with pictures of what they drew with still under way, many times over.
#include "gl_offscreen.h"
#include <stdint.h>

enum { SIDE = 1024, SHOWN = 32, ROUNDS = 40 };

struct objects {
    GLuint texture, target, depth, frame, buffer, program, part[2], arb, list, query;
};

static uint32_t *pixels;

static GLuint shader(GLenum type, const char *text)
{
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &text, NULL);
    glCompileShader(s);
    return s;
}

static void make(struct objects *o, int round)
{
    static const char arb[] = "!!ARBfp1.0\nMOV result.color, {0, 1, 0, 1};\nEND";
    static const float corners[8] = {-1, -1, 1, -1, 1, 1, -1, 1};
    for (int k = 0; k < SIDE * SIDE; ++k) pixels[k] = 0xff000000u | (uint32_t)(round * 5 + 3) << 16 | 0x4020;
    glGenTextures(1, &o->texture), glGenTextures(1, &o->target);
    glBindTexture(GL_TEXTURE_2D, o->target);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, SIDE, SIDE, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glBindTexture(GL_TEXTURE_2D, o->texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, SIDE, SIDE, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, pixels);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glGenRenderbuffersEXT(1, &o->depth);
    glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, o->depth);
    glRenderbufferStorageEXT(GL_RENDERBUFFER_EXT, GL_DEPTH_COMPONENT24, SIDE, SIDE);
    glGenFramebuffersEXT(1, &o->frame);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, o->frame);
    glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, o->target, 0);
    glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_DEPTH_ATTACHMENT_EXT, GL_RENDERBUFFER_EXT, o->depth);
    glGenBuffers(1, &o->buffer);
    glBindBuffer(GL_ARRAY_BUFFER, o->buffer);
    glBufferData(GL_ARRAY_BUFFER, sizeof(corners), corners, GL_STATIC_DRAW);
    o->program = glCreateProgram();
    o->part[0] = shader(GL_VERTEX_SHADER, "void main() { gl_Position = gl_Vertex; }");
    o->part[1] = shader(GL_FRAGMENT_SHADER, "uniform sampler2D s; void main() { gl_FragColor = texture2D(s, vec2(0.5)); }");
    glAttachShader(o->program, o->part[0]), glAttachShader(o->program, o->part[1]);
    glLinkProgram(o->program);
    glGenProgramsARB(1, &o->arb);
    glBindProgramARB(GL_FRAGMENT_PROGRAM_ARB, o->arb);
    glProgramStringARB(GL_FRAGMENT_PROGRAM_ARB, GL_PROGRAM_FORMAT_ASCII_ARB, sizeof(arb) - 1, arb);
    o->list = glGenLists(1);
    glNewList(o->list, GL_COMPILE), glRectf(-1, -1, 1, 1), glEndList();
}

/* into the texture and from it to the pbuffer */
static void draw(const struct objects *o)
{
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, o->frame);
    glViewport(0, 0, SIDE, SIDE);
    glUseProgram(o->program);
    glBindTexture(GL_TEXTURE_2D, o->texture);
    glBindBuffer(GL_ARRAY_BUFFER, o->buffer);
    glVertexPointer(2, GL_FLOAT, 0, 0);
    glEnableClientState(GL_VERTEX_ARRAY);
    glDrawArrays(GL_QUADS, 0, 4);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
    glViewport(0, 0, SHOWN, SHOWN);
    glBindTexture(GL_TEXTURE_2D, o->target);
    glCallList(o->list);
}

static int shown(int round)
{
    GLubyte p[4];
    glReadPixels(SHOWN / 2, SHOWN / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
    return p[0] == round * 5 + 3 && p[1] == 0x40 && p[2] == 0x20;
}

int main(void)
{
    int right = 0, kept = 0, green = 0, still = 0;
    if (!offscreen_open(SHOWN, SHOWN, 0, 0)) return 1;
    pixels = malloc(SIDE * SIDE * 4);
    GLuint outside;
    glGenTextures(1, &outside);
    glBindTexture(GL_TEXTURE_2D, outside);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, "\x10\x20\x30\xff");
    for (int round = 0; round < ROUNDS; ++round) {
        CGLContextObj c[3];
        CGLPBufferObj buffers[3];
        struct objects o;
        for (int k = 0; k < 3; ++k) {
            if (CGLCreateContext(offscreen_format, k ? c[0] : NULL, &c[k])) return 1;
            CGLCreatePBuffer(SHOWN, SHOWN, GL_TEXTURE_RECTANGLE_EXT, GL_RGBA, 0, &buffers[k]);
            CGLSetPBuffer(c[k], buffers[k], 0, 0, 0);
        }
        CGLSetCurrentContext(c[round % 3]);
        make(&o, round);
        draw(&o);
        right += shown(round);
        draw(&o);
        glFlush();
        CGLSetCurrentContext(c[(round + 1) % 3]);
        CGLDestroyContext(c[round % 3]);
        glUseProgram(o.program);
        glBindTexture(GL_TEXTURE_2D, o.texture);
        glRectf(-1, -1, 1, 1);
        kept += shown(round);
        glUseProgram(0);
        glEnable(GL_FRAGMENT_PROGRAM_ARB);
        glBindProgramARB(GL_FRAGMENT_PROGRAM_ARB, o.arb);
        glRectf(-1, -1, 1, 1);
        glFlush();
        CGLDestroyContext(c[(round + 1) % 3]);
        CGLSetCurrentContext(c[(round + 2) % 3]);
        GLubyte p[4];
        glEnable(GL_FRAGMENT_PROGRAM_ARB);
        glBindProgramARB(GL_FRAGMENT_PROGRAM_ARB, o.arb);
        glCallList(o.list);
        glReadPixels(1, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
        green += p[0] == 0 && p[1] == 255 && glIsTexture(o.texture) && glIsProgram(o.program) && glIsShader(o.part[1]) && glIsBuffer(o.buffer);
        if (round & 1) CGLSetCurrentContext(NULL);
        CGLDestroyContext(c[(round + 2) % 3]);
        for (int k = 0; k < 3; ++k) CGLDestroyPBuffer(buffers[k]);
        CGLSetCurrentContext(offscreen_context);
        memset(p, 0, 4);
        glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, p);
        still += p[0] == 0x10 && p[1] == 0x20 && p[2] == 0x30;
    }
    printf("%d rounds: drawn %d, kept by the second %d, by the third %d, another group %d, error %x\n", ROUNDS, right, kept, green, still, glGetError());
    offscreen_close();
    return 0;
}
