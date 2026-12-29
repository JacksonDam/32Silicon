#define GL_SILENCE_DEPRECATION
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <stdio.h>
#include <string.h>

static const struct {
    const char *name;
    GLenum array;
    GLuint index;
    const char *arb, *glsl;
} places[] = {
    {"normal", GL_NORMAL_ARRAY, 2, "vertex.normal", "gl_Normal"},
    {"color", GL_COLOR_ARRAY, 3, "vertex.color", "gl_Color.xyz"},
    {"secondary", GL_SECONDARY_COLOR_ARRAY, 4, "vertex.color.secondary", "gl_SecondaryColor.xyz"},
    {"texcoord", GL_TEXTURE_COORD_ARRAY, 8, "vertex.texcoord[0]", "gl_MultiTexCoord0.xyz"},
};
static const char *const kinds[] = {"arb array", "arb attribute", "glsl array", "glsl attribute"};
/* V/v: the array on/off, A/a: the attribute on/off */
static const char *const orders[] = {"VA", "AV", "VAv", "VAa", "AVv", "AVa", "V", "A", "AVvV", "VAaA"};
static float red[12], green[12], blue[12];
static const float corners[] = {-1, -1, 1, -1, -1, 1, 1, 1};
static GLuint buffers[4], programs[4][4];

static void arb(GLenum target, GLuint name, const char *text)
{
    glBindProgramARB(target, name);
    glProgramStringARB(target, GL_PROGRAM_FORMAT_ASCII_ARB, (GLsizei)strlen(text), text);
}

static void make(int place, int kind)
{
    char text[400], attribute[40];
    if (kind < 2) {
        snprintf(attribute, sizeof(attribute), "vertex.attrib[%u]", places[place].index);
        snprintf(text, sizeof(text), "!!ARBvp1.0\nMOV result.position, vertex.position;\nMOV result.texcoord[7], %s;\nEND\n",
                 kind ? attribute : places[place].arb);
        glGenProgramsARB(1, &programs[place][kind]);
        arb(GL_VERTEX_PROGRAM_ARB, programs[place][kind], text);
        return;
    }
    snprintf(text, sizeof(text), "%svarying vec4 c;\nvoid main() { gl_Position = gl_Vertex; c = vec4(%s, 1.0); }\n",
             kind == 3 ? "attribute vec3 thing;\n" : "", kind == 3 ? "thing" : places[place].glsl);
    const char *vs = text, *fs = "varying vec4 c;\nvoid main() { gl_FragColor = c; }\n";
    GLuint p = programs[place][kind] = glCreateProgram(), v = glCreateShader(GL_VERTEX_SHADER), f = glCreateShader(GL_FRAGMENT_SHADER);
    glShaderSource(v, 1, &vs, NULL);
    glShaderSource(f, 1, &fs, NULL);
    glCompileShader(v);
    glCompileShader(f);
    glAttachShader(p, v);
    glAttachShader(p, f);
    if (kind == 3) glBindAttribLocation(p, places[place].index, "thing");
    glLinkProgram(p);
}

static void use(int place, int kind)
{
    (kind < 2 ? glEnable : glDisable)(GL_VERTEX_PROGRAM_ARB);
    (kind < 2 ? glEnable : glDisable)(GL_FRAGMENT_PROGRAM_ARB);
    if (kind < 2) glBindProgramARB(GL_VERTEX_PROGRAM_ARB, programs[place][kind]);
    glUseProgram(kind < 2 ? 0 : programs[place][kind]);
}

static void point(int place, int attribute, const float *data, GLuint buffer)
{
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    const void *from = buffer ? NULL : data;
    if (attribute) glVertexAttribPointer(places[place].index, 3, GL_FLOAT, GL_FALSE, 0, from);
    else if (place == 0) glNormalPointer(GL_FLOAT, 0, from);
    else if (place == 1) glColorPointer(3, GL_FLOAT, 0, from);
    else if (place == 2) glSecondaryColorPointer(3, GL_FLOAT, 0, from);
    else glTexCoordPointer(3, GL_FLOAT, 0, from);
}

static const char *shown(void)
{
    unsigned char q[4];
    glReadPixels(4, 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, q);
    glClear(GL_COLOR_BUFFER_BIT);
    int c = (q[0] > 99) | (q[1] > 99) << 1 | (q[2] > 99) << 2;
    return c == 1 ? "array" : c == 2 ? "attribute" : c == 4 ? "other" : "-";
}

static const char *drawn(void)
{
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    return shown();
}

static void turn(int place, const char *order)
{
    for (const char *o = order; *o; ++o) {
        if (*o == 'V') glEnableClientState(places[place].array);
        if (*o == 'v') glDisableClientState(places[place].array);
        if (*o == 'A') glEnableVertexAttribArray(places[place].index);
        if (*o == 'a') glDisableVertexAttribArray(places[place].index);
    }
}

int main(void)
{
    static const unsigned short strip[] = {0, 1, 2, 3};
    for (int k = 0; k < 12; ++k) red[k] = k % 3 == 0, green[k] = k % 3 == 1, blue[k] = k % 3 == 2;
    CGLPixelFormatAttribute attributes[] = {kCGLPFAAccelerated, kCGLPFAColorSize, 24, kCGLPFAAlphaSize, 8, 0};
    CGLPixelFormatObj format;
    GLint screens;
    CGLContextObj ctx;
    CGLChoosePixelFormat(attributes, &format, &screens);
    CGLCreateContext(format, NULL, &ctx);
    CGLSetCurrentContext(ctx);
    GLuint fbo, color, fragment;
    glGenFramebuffersEXT(1, &fbo);
    glGenRenderbuffersEXT(1, &color);
    glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, color);
    glRenderbufferStorageEXT(GL_RENDERBUFFER_EXT, GL_RGBA8, 8, 8);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fbo);
    glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_RENDERBUFFER_EXT, color);
    glViewport(0, 0, 8, 8);
    glGenProgramsARB(1, &fragment);
    arb(GL_FRAGMENT_PROGRAM_ARB, fragment, "!!ARBfp1.0\nMOV result.color, fragment.texcoord[7];\nEND\n");
    const float *data[] = {red, green, blue, corners};
    glGenBuffers(4, buffers);
    for (int k = 0; k < 4; ++k) {
        glBindBuffer(GL_ARRAY_BUFFER, buffers[k]);
        glBufferData(GL_ARRAY_BUFFER, k == 3 ? sizeof(corners) : sizeof(red), data[k], GL_STATIC_DRAW);
    }
    for (int place = 0; place < 4; ++place)
        for (int kind = 0; kind < 4; ++kind) make(place, kind);
    glClear(GL_COLOR_BUFFER_BIT);
    for (int memory = 0; memory < 2; ++memory) {
        glBindBuffer(GL_ARRAY_BUFFER, memory ? 0 : buffers[3]);
        glVertexPointer(2, GL_FLOAT, 0, memory ? corners : NULL);
        glEnableClientState(GL_VERTEX_ARRAY);
        for (int place = 0; place < 4; ++place) {
            point(place, 0, red, memory ? 0 : buffers[0]);
            point(place, 1, green, memory ? 0 : buffers[1]);
            for (unsigned k = 0; k < sizeof(orders) / sizeof(*orders); ++k) {
                turn(place, orders[k]);
                int array = glIsEnabled(places[place].array);
                GLint attribute;
                glGetVertexAttribiv(places[place].index, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &attribute);
                printf("%s %s %s: %d %d", memory ? "memory" : "buffer", places[place].name, orders[k], array, attribute);
                for (int kind = 0; kind < 4; ++kind) {
                    if (!(kind & 1 ? attribute : array)) continue;
                    use(place, kind);
                    printf(", %s %s", kinds[kind], drawn());
                    glDrawElements(GL_TRIANGLE_STRIP, 4, GL_UNSIGNED_SHORT, strip);
                    printf(" %s", shown());
                }
                printf("\n");
                turn(place, "va");
            }
            turn(place, "VA");
            glPushClientAttrib(GL_CLIENT_VERTEX_ARRAY_BIT);
            point(place, 0, blue, memory ? 0 : buffers[2]);
            turn(place, "a");
            use(place, 0);
            printf("  changed: %s", drawn());
            glPopClientAttrib();
            printf(", restored: %s", drawn());
            use(place, 1);
            printf(" %s", drawn());
            point(place, 1, blue, memory ? 0 : buffers[2]);
            GLuint list = glGenLists(1);
            glNewList(list, GL_COMPILE);
            glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
            glEndList();
            point(place, 1, green, memory ? 0 : buffers[1]);
            glCallList(list);
            printf(", listed: %s", shown());
            glDeleteLists(list, 1);
            turn(place, "va");
            printf(", error %x\n", glGetError());
        }
    }
    GLvoid *normal, *attribute;
    glGetPointerv(GL_NORMAL_ARRAY_POINTER, &normal);
    glGetVertexAttribPointerv(2, GL_VERTEX_ATTRIB_ARRAY_POINTER, &attribute);
    printf("pointers %d %d\n", normal == red, attribute == green);
    return 0;
}
