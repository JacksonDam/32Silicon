// sdk: 10.6
// What reads a depth texture right after glClear() gets the cleared value, whether the texture is still attached or not.
#include "gl_offscreen.h"

enum { W = 512, H = 256, WAYS = 9 };

static GLuint program(const char *fragment)
{
    const char *text[2] = {"varying vec2 at;\nvoid main() { at = gl_MultiTexCoord0.xy; gl_Position = gl_Vertex; }\n", fragment};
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

static void quad(float z)
{
    glBegin(GL_QUADS);
    for (int k = 0; k < 4; ++k) {
        int right = k == 1 || k == 2, top = k > 1;
        glTexCoord2f(right, top);
        glVertex3f(right ? 1 : -1, top ? 1 : -1, z);
    }
    glEnd();
}

static GLuint texture(int depth)
{
    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    if (depth) glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH24_STENCIL8_EXT, W, H, 0, GL_DEPTH_STENCIL_EXT, GL_UNSIGNED_INT_24_8_EXT, NULL);
    else glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, W, H, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    return t;
}

static void attach(GLenum target, GLuint depth)
{
    glFramebufferTexture2DEXT(target, GL_DEPTH_ATTACHMENT_EXT, GL_TEXTURE_2D, depth, 0);
    glFramebufferTexture2DEXT(target, GL_STENCIL_ATTACHMENT_EXT, GL_TEXTURE_2D, depth, 0);
}

int main(void)
{
    static const char *names[WAYS] = {"sampled while attached", "sampled detached", "copied", "read", "fetched", "blitted", "kept", "sampled before and after", "sampled before, another target between"};
    static unsigned char p[W * H * 4];
    static float z[W * H];
    if (!offscreen_open(64, 64, 1, 0)) return 1;
    GLuint plain = program("void main() { gl_FragColor = vec4(0.5); }\n");
    GLuint show = program("uniform sampler2D map;\nvarying vec2 at;\nvoid main() { gl_FragColor = vec4(texture2D(map, at).x); }\n");
    GLuint color = texture(0), depth = texture(1), other = texture(1), f[2];
    glGenFramebuffersEXT(2, f);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, f[1]);
    glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, texture(0), 0);
    attach(GL_FRAMEBUFFER_EXT, other);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, f[0]);
    glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, color, 0);
    attach(GL_FRAMEBUFFER_EXT, depth);
    glViewport(0, 0, W, H);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    for (int way = 0; way < WAYS; ++way) for (int round = 0; round < 3; ++round) {
        float want = round & 1 ? 0.75f : 0.25f;
        int wrong = 0;
        glClearDepth(1 - want);
        glDepthMask(1);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_ALWAYS);
        glUseProgram(plain);
        quad(0.1f);
        if (way > 6) {
            glDisable(GL_DEPTH_TEST);
            glBindTexture(GL_TEXTURE_2D, depth);
            glUseProgram(show);
            quad(0);
        }
        if (way == 8) glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
        glClearDepth(want);
        glClear(GL_DEPTH_BUFFER_BIT);
        glDisable(GL_DEPTH_TEST);
        if (way == 8) {
            glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, f[1]);
            glUseProgram(plain);
            quad(0);
            glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, f[0]);
        }
        if (way < 3 || way == 5 || way > 6) {
            GLuint from = way < 2 || way > 6 ? depth : other;
            if (way == 1) attach(GL_FRAMEBUFFER_EXT, 0);
            glBindTexture(GL_TEXTURE_2D, from);
            if (way == 2) glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, W, H);
            if (way == 5) {
                glBindFramebufferEXT(GL_DRAW_FRAMEBUFFER_EXT, f[1]);
                glBlitFramebufferEXT(0, 0, W, H, 0, 0, W, H, GL_DEPTH_BUFFER_BIT, GL_NEAREST);
                glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, f[0]);
            }
            glUseProgram(show);
            quad(0);
            if (way == 1) attach(GL_FRAMEBUFFER_EXT, depth);
            glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, p);
            for (int k = 0; k < W * H; ++k) wrong += abs(p[k * 4] - (int)(want * 255)) > 1;
        } else {
            glBindTexture(GL_TEXTURE_2D, depth);
            if (way == 6) quad(0), glFlush();
            if (way == 4) glGetTexImage(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT, GL_FLOAT, z);
            else glReadPixels(0, 0, W, H, GL_DEPTH_COMPONENT, GL_FLOAT, z);
            for (int k = 0; k < W * H; ++k) wrong += z[k] < want - 0.001f || z[k] > want + 0.001f;
        }
        if (round) printf("%s, cleared to %.2f: %d wrong\n", names[way], want, wrong);
    }
    printf("error 0x%04x\n", glGetError());
    return 0;
}
