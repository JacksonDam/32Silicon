// sdk: 10.6
/* Frames as some engines make them: a half float scene with a depth texture, a depth pass, lights where the depth is equal, and about
   twenty copies of the scene into 2D textures and fifteen into slices of a 3D one, each used again at once. The order of the steps
   changes from frame to frame. Every colour is a multiple of 1/16, so the picture has to be exact.
   Arguments: width, height, frames, first seed, a file for the last picture, a step to leave out, how the walls are drawn, and whether
   the depth texture is taken out of the framebuffer before it is sampled, as OpenGL wants it. */
#include "gl_offscreen.h"

enum { COPIES = 12, TABLE = 16, WALLS = 24, STEPS = 64, LIGHTS = 3 };

static const char *fragments[] = {
    "uniform vec4 c;\nvoid main() { gl_FragColor = c; }\n",
    "uniform sampler2D map;\nvarying vec2 at;\nvoid main() { gl_FragColor = mod(texture2D(map, at), 4.0); }\n",
    "uniform sampler2D map;\nvarying vec2 at;\nvoid main() { gl_FragColor = texture2D(map, at).x == 1.0 ? vec4(0.25, 0.0, 0.5, 0.0) : vec4(0.0, 0.0625, 0.0, 0.0); }\n",
    "uniform vec4 c;\nvarying vec2 at;\nvoid main() { gl_FragColor = vec4(floor(at * 16.0) / 16.0, c.x, 1.0); }\n",
    "uniform sampler2D map;\nuniform sampler3D table;\nvarying vec2 at;\nvoid main() {\n vec4 v = texture2D(map, at);\n"
    " vec3 k = (floor(mod(v.xyz, 1.0) * 16.0) + 0.5) / 16.0;\n v.xyz += texture3D(table, k).xyz;\n"
    " gl_FragColor = vec4(floor(mod(v.xyz, 4.0) * 16.0 + 0.5) * 4.0 / 255.0, 1.0);\n}\n",
};
enum { PLAIN, COPY, FAR, SLICE, LAST, PROGRAMS };

static int W = 320, H = 200;
static unsigned seed;
static GLuint programs[PROGRAMS], scene, depth, copies[COPIES], table, shadow[2], fbo[2];
static int sizes[COPIES][2];
static struct { float v[4][4]; } walls[WALLS];

static unsigned rnd(unsigned n)
{
    seed = seed * 1103515245u + 12345u;
    return (seed >> 8 & 0xffff) * n >> 16;
}

static GLuint texture(GLenum target, GLint format, int w, int h, GLenum kind, GLenum type)
{
    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(target, t);
    glTexParameteri(target, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(target, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(target, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    if (target == GL_TEXTURE_3D) glTexImage3D(target, 0, format, w, h, w, 0, kind, type, NULL);
    else glTexImage2D(target, 0, format, w, h, 0, kind, type, NULL);
    return t;
}

static void attach(GLuint f, GLuint colour, GLuint depths)
{
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, f);
    glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, colour, 0);
    glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_DEPTH_ATTACHMENT_EXT, GL_TEXTURE_2D, depths, 0);
    glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_STENCIL_ATTACHMENT_EXT, GL_TEXTURE_2D, depths, 0);
}

static void rect(int x, int y, int w, int h, int tw, int th)
{
    float u = tw ? (float)w / tw : 1, v = th ? (float)h / th : 1;
    glBegin(GL_QUADS);
    for (int k = 0; k < 4; ++k) {
        int r = k == 1 || k == 2, t = k > 1;
        glTexCoord2f(r ? u : 0, t ? v : 0);
        glVertex4f((x + (r ? w : 0)) * 2.0f / W - 1, (y + (t ? h : 0)) * 2.0f / H - 1, 0, 1);
    }
    glEnd();
}

static void use(int k, float x, float y, float z)
{
    glUseProgram(programs[k]);
    glUniform4f(glGetUniformLocation(programs[k], "c"), x, y, z, 1);
}

static int careful;
static int way; /* 0 glBegin, 1 arrays, 2 buffers, 3 buffers with an index for each corner, 4 one way for the depths and the next for the lights */
static GLuint buffers[2];

static void wall(int k, int light)
{
    int how = way < 4 ? way : light ? (way + 1) % 4 : way % 4;
    GLushort at = (GLushort)(k * 4), strip[4] = {at, at + 1, at + 2, at + 3}, list[6] = {at, at + 1, at + 2, at + 2, at + 1, at + 3};
    if (!how) {
        glBegin(GL_TRIANGLE_STRIP);
        for (int i = 0; i < 4; ++i) glVertex4fv(walls[k].v[i]);
        glEnd();
        return;
    }
    if (how > 1) glBindBuffer(GL_ARRAY_BUFFER, buffers[0]);
    glVertexPointer(4, GL_FLOAT, 0, how > 1 ? NULL : walls);
    glEnableClientState(GL_VERTEX_ARRAY);
    if (how == 3) glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, list);
    else if (how == 2) glDrawElements(GL_TRIANGLE_STRIP, 4, GL_UNSIGNED_SHORT, strip);
    else glDrawArrays(GL_TRIANGLE_STRIP, k * 4, 4);
    glDisableClientState(GL_VERTEX_ARRAY);
    if (how > 1) glBindBuffer(GL_ARRAY_BUFFER, 0);
}

static void make_walls(void)
{
    for (int k = 0; k < WALLS; ++k) {
        int w = 8 + (int)rnd((unsigned)W * 3 / 4), h = 8 + (int)rnd((unsigned)H * 3 / 4);
        int x = (int)rnd((unsigned)W) - w / 3, y = (int)rnd((unsigned)H) - h / 3;
        for (int i = 0; i < 4; ++i) {
            float e = 10 + 10 * (k + rnd(1000) / 2500.0f), *v = walls[k].v[i];
            v[0] = ((x + (i & 1 ? w : 0)) * 2.0f / W - 1) * e;
            v[1] = ((y + (i >> 1 ? h : 0)) * 2.0f / H - 1) * e;
            v[2] = 1.002f * e - 8.008f;
            v[3] = e;
        }
    }
}

static void plain(void)
{
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glDepthMask(GL_FALSE);
}

static void lights(void)
{
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_EQUAL);
    glDepthMask(GL_FALSE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);
    for (int k = 0; k < WALLS; ++k) use(PLAIN, (k % 5) / 16.0f, (k % 7) / 16.0f, (k % 11) / 16.0f), wall(k, 1);
    plain();
}

static void copy_scene(int k)
{
    int w = sizes[k][0], h = sizes[k][1], x = (int)rnd((unsigned)(W - w + 1)), y = (int)rnd((unsigned)(H - h + 1));
    glBindTexture(GL_TEXTURE_2D, copies[k]);
    if (rnd(4)) {
        glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, x, y, w, h);
        return;
    }
    int cut = (int)rnd((unsigned)h);
    if (cut) glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, x, y, w, cut);
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, cut, x, y + cut, w, h - cut);
}

static void show_copy(int k)
{
    int w = sizes[k][0], h = sizes[k][1], half = (int)rnd(2);
    glBindTexture(GL_TEXTURE_2D, copies[k]);
    if (rnd(3) == 0) glEnable(GL_BLEND), glBlendFunc(GL_ONE, GL_ONE);
    use(COPY, 0, 0, 0);
    if (half) rect((int)rnd((unsigned)(W - w / 2)), (int)rnd((unsigned)(H - h / 2)), w / 2, h / 2, w, h);
    else rect((int)rnd((unsigned)(W - w + 1)), (int)rnd((unsigned)(H - h + 1)), w, h, 0, 0);
    glDisable(GL_BLEND);
}

static void slice(int k)
{
    int x = (int)rnd((unsigned)(W - TABLE)), y = H - TABLE;
    use(SLICE, k / 16.0f, 0, 0);
    rect(x, y, TABLE, TABLE, 0, 0);
    glBindTexture(GL_TEXTURE_3D, table);
    glCopyTexSubImage3D(GL_TEXTURE_3D, 0, 0, 0, k, x, y, TABLE, TABLE);
}

static void shadows(void)
{
    attach(fbo[1], shadow[0], shadow[1]);
    glViewport(0, 0, 256, 256);
    glDepthMask(GL_TRUE);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    for (int k = 0; k < 4; ++k) use(PLAIN, 0.5f, 0, 1), wall((int)rnd(WALLS), 0);
    plain();
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fbo[0]);
    glViewport(0, 0, W, H);
}

static void lay_depths(int walls_too)
{
    glDepthMask(GL_TRUE);
    glClear(GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    if (walls_too) {
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_LESS);
        glColorMask(0, 0, 0, 0);
        use(PLAIN, 0, 0, 0);
        for (int k = 0; k < WALLS; k += 2) wall(k, 0);
        glColorMask(1, 1, 1, 1);
    }
    plain();
}

static double seen;

static void frame(int skip)
{
    int order[STEPS], n = 0;
    for (int k = 0; k < 19; ++k) order[n++] = 100 + k % COPIES;
    for (int k = 0; k < 15; ++k) order[n++] = 200 + k;
    for (int k = 0; k < LIGHTS; ++k) order[n++] = 1;
    for (int k = 0; k < 9; ++k) order[n++] = 2 + k;
    order[n++] = 2;
    for (int k = n - 1; k > 0; --k) {
        int j = (int)rnd((unsigned)k + 1), t = order[k];
        order[k] = order[j];
        order[j] = t;
    }
    make_walls();
    glBindBuffer(GL_ARRAY_BUFFER, buffers[0]);
    glBufferData(GL_ARRAY_BUFFER, sizeof(walls), walls, GL_STREAM_DRAW);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    attach(fbo[0], scene, depth);
    glViewport(0, 0, W, H);
    glDepthMask(GL_TRUE);
    glClearColor(0.0625f, 0.125f, 0.25f, 0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glColorMask(0, 0, 0, 0);
    use(PLAIN, 0, 0, 0);
    for (int k = 0; k < WALLS; ++k) wall((k * 7) % WALLS, 0);
    glColorMask(1, 1, 1, 1);
    lights();
    for (int k = 0; k < n; ++k) {
        int s = order[k];
        if (k == skip) continue;
        if (s >= 200) slice(s - 200);
        else if (s >= 100) copy_scene(s - 100), show_copy(rnd(3) ? s - 100 : (int)rnd(COPIES));
        else if (s == 1) lights();
        else if (s == 2) {
            if (careful) attach(fbo[0], scene, 0);
            glBindTexture(GL_TEXTURE_2D, depth);
            glEnable(GL_BLEND);
            glBlendFunc(GL_ONE, GL_ONE);
            use(FAR, 0, 0, 0);
            rect(0, 0, W, H, 0, 0);
            glDisable(GL_BLEND);
            if (careful) attach(fbo[0], scene, depth);
        } else if (s == 3) shadows();
        else if (s == 5 || s == 6) lay_depths(s == 6);
        else if (s == 7) {
            static GLushort part[32 * 32 * 4];
            for (int i = 0; i < 32 * 32 * 4; ++i) part[i] = (GLushort)(0x3000 + (rnd(4) << 10));
            glBindTexture(GL_TEXTURE_2D, copies[rnd(6)]);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 32, 32, GL_RGBA, GL_HALF_FLOAT_ARB, part);
        } else if (s == 8) {
            float one[4];
            glReadPixels((int)rnd((unsigned)W), (int)rnd((unsigned)H), 1, 1, GL_RGBA, GL_FLOAT, one);
            seen += one[0] + one[1] + one[2];
        } else if (s == 9) {
            int a = (int)rnd(3), b = 3 + (int)rnd(3);
            attach(fbo[1], copies[a], 0);
            glBindTexture(GL_TEXTURE_2D, copies[b]);
            use(COPY, 0, 0, 0);
            rect(0, 0, sizes[b][0], sizes[b][1], 0, 0);
            attach(fbo[0], scene, depth);
        } else if (s == 10) {
            glClearColor(0.5f, 0, 0.0625f, 0);
            glClear(GL_COLOR_BUFFER_BIT);
        } else {
            glEnable(GL_SCISSOR_TEST);
            glScissor((int)rnd((unsigned)W), (int)rnd((unsigned)H), W / 5, H / 5);
            glClear(GL_COLOR_BUFFER_BIT);
            glDisable(GL_SCISSOR_TEST);
        }
    }
    glBindTexture(GL_TEXTURE_2D, copies[0]);
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, sizes[0][0], sizes[0][1]);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_3D, table);
    glActiveTexture(GL_TEXTURE0);
    glUseProgram(programs[LAST]);
    glUniform1i(glGetUniformLocation(programs[LAST], "table"), 1);
    rect(0, 0, W, H, 0, 0);
}

int main(int argc, char **argv)
{
    int frames = argc > 3 ? atoi(argv[3]) : 12, skip = argc > 6 ? atoi(argv[6]) : -1;
    if (argc > 2) W = atoi(argv[1]), H = atoi(argv[2]);
    unsigned first = argc > 4 ? (unsigned)atoi(argv[4]) : 1, all = 2166136261u;
    way = argc > 7 ? atoi(argv[7]) : 0;
    careful = argc > 8;
    if (!offscreen_open(W, H, 1, 0)) return 1;
    glGenBuffers(2, buffers);
    for (int k = 0; k < PROGRAMS; ++k) {
        static const char vertex[] = "invariant gl_Position;\nvarying vec2 at;\nvoid main() { at = gl_MultiTexCoord0.xy; gl_Position = gl_Vertex; }\n";
        const char *text[2] = {"#version 120\n"};
        GLint ok = 0;
        programs[k] = glCreateProgram();
        for (int i = 0; i < 2; ++i) {
            GLuint s = glCreateShader(i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
            text[1] = i ? fragments[k] : vertex;
            glShaderSource(s, 2, text, NULL);
            glCompileShader(s);
            glAttachShader(programs[k], s);
        }
        glLinkProgram(programs[k]);
        glGetProgramiv(programs[k], GL_LINK_STATUS, &ok);
        if (!ok) printf("program %d did not link\n", k);
    }
    scene = texture(GL_TEXTURE_2D, GL_RGBA16F_ARB, W, H, GL_RGBA, GL_HALF_FLOAT_ARB);
    depth = texture(GL_TEXTURE_2D, GL_DEPTH24_STENCIL8_EXT, W, H, GL_DEPTH_STENCIL_EXT, GL_UNSIGNED_INT_24_8_EXT);
    shadow[0] = texture(GL_TEXTURE_2D, GL_RGBA8, 256, 256, GL_RGBA, GL_UNSIGNED_BYTE);
    shadow[1] = texture(GL_TEXTURE_2D, GL_DEPTH24_STENCIL8_EXT, 256, 256, GL_DEPTH_STENCIL_EXT, GL_UNSIGNED_INT_24_8_EXT);
    table = texture(GL_TEXTURE_3D, GL_RGBA16F_ARB, TABLE, TABLE, GL_RGBA, GL_HALF_FLOAT_ARB);
    glGenFramebuffersEXT(2, fbo);
    for (int k = 0; k < COPIES; ++k) {
        int part = k < 3 ? 1 : k < 6 ? 2 : k < 9 ? 4 : 8;
        sizes[k][0] = W / part;
        sizes[k][1] = H / part;
        copies[k] = texture(GL_TEXTURE_2D, GL_RGBA16F_ARB, sizes[k][0], sizes[k][1], GL_RGBA, GL_HALF_FLOAT_ARB);
    }
    attach(fbo[0], table ? scene : 0, depth);
    printf("framebuffer 0x%04x\n", glCheckFramebufferStatusEXT(GL_FRAMEBUFFER_EXT));
    glClear(GL_COLOR_BUFFER_BIT);
    for (int k = 0; k < COPIES; ++k) {
        glBindTexture(GL_TEXTURE_2D, copies[k]);
        glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, sizes[k][0], sizes[k][1]);
    }
    glBindTexture(GL_TEXTURE_3D, table);
    for (int k = 0; k < TABLE; ++k) glCopyTexSubImage3D(GL_TEXTURE_3D, 0, 0, 0, k, 0, 0, TABLE, TABLE);
    unsigned char *p = malloc((size_t)(W * H * 4));
    for (int k = 0; k < frames; ++k) {
        seed = first + (unsigned)k * 7919u;
        frame(skip);
        if (k + 1 < frames && k % 4) {
            glFlush();
            continue;
        }
        unsigned h = 2166136261u, lit = 0;
        glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, p);
        for (int i = 0; i < W * H * 4; ++i) h = (h ^ p[i]) * 16777619u, lit += p[i] > 8;
        printf("frame %d: %08x%s\n", k, h, lit > (unsigned)(W * H) ? "" : ", mostly black");
        all = (all ^ h) * 16777619u;
    }
    printf("all %08x, seen %.4f, error 0x%04x\n", all, seen, glGetError());
    FILE *f = argc > 5 && argv[5][0] != '-' ? fopen(argv[5], "wb") : NULL;
    if (f) {
        fwrite(p, 1, (size_t)(W * H * 4), f);
        fclose(f);
    }
    return 0;
}
