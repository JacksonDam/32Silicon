// sdk: 10.6
// framework: OpenGL
#include "gl_offscreen.h"

/* A game that keeps its back buffer in a texture or in the window copies a finished scene into a third texture with a quad from
   its memory, and pushes that picture away over the next scene. */

static const char copy_vertex[] = "!!ARBvp1.0\nPARAM m[4] = {state.matrix.mvp};\nTEMP p;\nDP4 p.x, vertex.position, m[0];\n"
                                  "DP4 p.y, vertex.position, m[1];\nDP4 p.z, vertex.position, m[2];\nDP4 p.w, vertex.position, m[3];\n"
                                  "MOV result.position, p;\nMOV result.texcoord, vertex.texcoord;\nEND\n";
static const char copy_fragment[] = "!!ARBfp1.0\nTEMP t;\nTEX t, fragment.texcoord, texture[0], 2D;\nMOV result.color, t;\nEND\n";
static const char game_vertex[] = "!!ARBvp1.0\nPARAM flip = program.local[10];\nMUL result.position, vertex.attrib[0], flip;\n"
                                  "MOV result.color, vertex.attrib[1].zyxw;\nMOV result.texcoord, vertex.attrib[2];\nEND\n";
static const char game_fragment[] = "!!ARBfp1.0\nTEMP t;\nTEX t, fragment.texcoord, texture[0], 2D;\nMUL t, t, fragment.color;\n"
                                    "MUL result.color, t, {2, 2, 2, 2};\nEND\n";

struct target {
    GLuint texture, fbo, depth;
    int w, h;
};

static const GLushort quad[4] = {0, 1, 2, 3};
static GLuint programs[4], white, buffer;

static GLuint program(GLenum kind, const char *text)
{
    GLuint name;
    glGenProgramsARB(1, &name);
    glBindProgramARB(kind, name);
    glProgramStringARB(kind, GL_PROGRAM_FORMAT_ASCII_ARB, (GLsizei)strlen(text), text);
    return name;
}

static void parameters(GLint filter)
{
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

static struct target target(int w, int h, int zeros, int depth)
{
    struct target t = {0, 0, 0, w, h};
    void *memory = zeros ? calloc((size_t)w * (size_t)h, 4) : NULL;
    glGenTextures(1, &t.texture);
    glBindTexture(GL_TEXTURE_2D, t.texture);
    parameters(GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, memory);
    free(memory);
    glGenFramebuffersEXT(1, &t.fbo);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, t.fbo);
    glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, t.texture, 0);
    if (depth) {
        glGenTextures(1, &t.depth);
        glBindTexture(GL_TEXTURE_2D, t.depth);
        parameters(GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH24_STENCIL8_EXT, w, h, 0, GL_DEPTH_STENCIL_EXT, GL_UNSIGNED_INT_24_8_EXT, NULL);
        glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_DEPTH_ATTACHMENT_EXT, GL_TEXTURE_2D, t.depth, 0);
        glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_STENCIL_ATTACHMENT_EXT, GL_TEXTURE_2D, t.depth, 0);
    }
    if (glCheckFramebufferStatusEXT(GL_FRAMEBUFFER_EXT) != GL_FRAMEBUFFER_COMPLETE_EXT) printf("incomplete\n");
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT | (depth ? GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT : 0));
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
    return t;
}

/* The game's draws: clip positions from a buffer, turned over when they go to a texture. */
static void draw(float x0, float x1, const unsigned char *bgra, GLuint texture, int blend, int flip)
{
    struct {
        float p[4];
        unsigned char c[4];
        float t[2];
    } v[4];
    for (int k = 0; k < 4; ++k) {
        int right = k & 1, low = k >> 1;
        v[k].p[0] = right ? x1 : x0;
        v[k].p[1] = low ? -1 : 1;
        v[k].p[2] = .5f;
        v[k].p[3] = 1;
        memcpy(v[k].c, bgra, 4);
        v[k].t[0] = (v[k].p[0] + 1) / 2;
        v[k].t[1] = (float)low;
    }
    glEnable(GL_VERTEX_PROGRAM_ARB);
    glEnable(GL_FRAGMENT_PROGRAM_ARB);
    glBindProgramARB(GL_VERTEX_PROGRAM_ARB, programs[2]);
    glBindProgramARB(GL_FRAGMENT_PROGRAM_ARB, programs[3]);
    glProgramLocalParameter4dARB(GL_VERTEX_PROGRAM_ARB, 10, 1, flip ? -1 : 1, 1, 1);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    (blend ? glEnable : glDisable)(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    glBufferData(GL_ARRAY_BUFFER, sizeof(v), v, GL_STREAM_DRAW);
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof(*v), (char *)0);
    glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(*v), (char *)16);
    glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, sizeof(*v), (char *)20);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

static void copy_quad(GLuint texture, int w, int h, int flip)
{
    float v[4][5] = {{0, 0, 0, 0, 0}, {(float)w, 0, 0, 1, 0}, {(float)w, (float)h, 0, 1, 1}, {0, (float)h, 0, 0, 1}};
    if (!programs[0]) {
        programs[0] = program(GL_VERTEX_PROGRAM_ARB, copy_vertex);
        programs[1] = program(GL_FRAGMENT_PROGRAM_ARB, copy_fragment);
    }
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    glEnable(GL_VERTEX_PROGRAM_ARB);
    glEnable(GL_FRAGMENT_PROGRAM_ARB);
    glBindProgramARB(GL_VERTEX_PROGRAM_ARB, programs[0]);
    glBindProgramARB(GL_FRAGMENT_PROGRAM_ARB, programs[1]);
    glDisable(GL_ALPHA_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_CULL_FACE);
    glColor4f(1, 1, 1, 1);
    glMatrixMode(GL_PROJECTION);
    glPushMatrix();
    glLoadIdentity();
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glLoadIdentity();
    glScalef(2.f / (float)w, (flip ? -2.f : 2.f) / (float)h, 1);
    glTranslatef((float)-w / 2, (float)-h / 2, 0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_TEXTURE_COORD_ARRAY);
    glVertexPointer(3, GL_FLOAT, sizeof(*v), v[0]);
    glTexCoordPointer(2, GL_FLOAT, sizeof(*v), v[0] + 3);
    glDrawElements(GL_QUADS, 4, GL_UNSIGNED_SHORT, quad);
    glDisableClientState(GL_VERTEX_ARRAY);
    glDisableClientState(GL_TEXTURE_COORD_ARRAY);
    glPopMatrix();
    glMatrixMode(GL_PROJECTION);
    glPopMatrix();
    glMatrixMode(GL_MODELVIEW);
}

static void show(const char *what, int w, int h)
{
    printf("  %-10s", what);
    for (int k = 0; k < 6; ++k) {
        unsigned char p[4];
        int x = w * (k % 3 * 2 + 1) / 6, y = k < 3 ? h / 4 : h * 3 / 4;
        glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
        printf(" %02x%02x%02x%02x", p[0], p[1], p[2], p[3]);
    }
    GLenum e = glGetError();
    printf("%s%.0x\n", e ? " error " : "", e);
}

static void run(int engine, int textured, int w, int h)
{
    static const unsigned char old[2][4] = {{0x10, 0x60, 0x20, 0x80}, {0x60, 0x08, 0x40, 0x80}}, next[4] = {0x30, 0x30, 0x10, 0x80},
                               full[4] = {0x80, 0x80, 0x80, 0x80};
    if (!offscreen_open(w, h, 1, 0)) return;
    printf("%s, back buffer in a %s%s\n", engine ? "engine" : "no engine", textured ? "texture" : "window", w > 1000 ? ", large" : "");
    if (engine) CGLEnable(offscreen_context, kCGLCEMPEngine);
    memset(programs, 0, sizeof(programs));
    programs[2] = program(GL_VERTEX_PROGRAM_ARB, game_vertex);
    programs[3] = program(GL_FRAGMENT_PROGRAM_ARB, game_fragment);
    glGenBuffers(1, &buffer);
    glGenTextures(1, &white);
    glBindTexture(GL_TEXTURE_2D, white);
    parameters(GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_BGRA, GL_UNSIGNED_BYTE, "\xff\xff\xff\xff");
    struct target back = {0, 0, 0, w, h}, kept;
    if (textured) back = target(w, h, 0, 1);
    GLuint window_copy = 0;
    for (int frame = 0; frame < 5; ++frame) {
        glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, back.fbo);
        glViewport(0, 0, w, h);
        glClearColor(.5f, .5f, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        if (frame < 2) {
            draw(-1, 0, old[0], white, 0, textured);
            draw(0, 1, old[1], white, 0, textured);
        } else {
            draw(-1, 1, next, white, 0, textured);
        }
        if (frame == 1) {
            kept = target(w, h, 1, 0);
            glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, back.fbo);
            GLuint source = back.texture;
            if (!textured) {
                glGenTextures(1, &window_copy);
                glBindTexture(GL_TEXTURE_2D, window_copy);
                parameters(GL_NEAREST);
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, NULL);
                glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, w, h);
                source = window_copy;
            }
            glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, kept.fbo);
            copy_quad(source, w, h, !textured);
            glFlush();
            show("kept", w, h);
            glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, back.fbo);
        }
        if (frame >= 2) draw(-1, (float)(3 - frame) * 2 / 3, full, kept.texture, 1, textured);
        if (textured) {
            glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
            glViewport(0, 0, w, h);
            copy_quad(back.texture, w, h, 1);
        }
        if (frame) show(frame == 1 ? "scene" : "wipe", w, h);
        CGLFlushDrawable(offscreen_context);
    }
    offscreen_close();
}

int main(void)
{
    for (int k = 0; k < 8; ++k) run(k & 1, k >> 1 & 1, k >> 2 ? 3024 : 96, k >> 2 ? 1964 : 64);
    return 0;
}
