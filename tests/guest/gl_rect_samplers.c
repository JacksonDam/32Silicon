// The kind of every sampler that a shader declares, whichever way it declares them.
#include "gl_offscreen.h"

static GLuint target_texture(GLenum target, int level)
{
    unsigned char texels[16];
    GLuint t;
    memset(texels, level, sizeof(texels));
    glGenTextures(1, &t);
    glBindTexture(target, t);
    glTexParameteri(target, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexImage2D(target, 0, GL_LUMINANCE8, 4, 4, 0, GL_LUMINANCE, GL_UNSIGNED_BYTE, texels);
    return t;
}

static const char *kind(GLuint p, const char *wanted)
{
    GLint n;
    glGetProgramiv(p, GL_ACTIVE_UNIFORMS, &n);
    for (int k = 0; k < n; ++k) {
        char name[64];
        GLint size;
        GLenum type;
        glGetActiveUniform(p, (GLuint)k, sizeof(name), NULL, &size, &type, name);
        if (!strncmp(name, wanted, strlen(wanted)) && (!name[strlen(wanted)] || name[strlen(wanted)] == '['))
            return type == GL_SAMPLER_2D_RECT_ARB ? "rectangle" : type == GL_SAMPLER_2D_RECT_SHADOW_ARB ? "rectangle shadow"
                 : type == GL_SAMPLER_2D          ? "2d"
                                                  : "other";
    }
    return "none";
}

static void draw(const char *what, const char *text, const char *const names[3])
{
    const char *source[2] = {"#extension GL_ARB_texture_rectangle : enable\n", text};
    GLuint s = glCreateShader(GL_FRAGMENT_SHADER), p = glCreateProgram();
    GLint linked;
    glShaderSource(s, 2, source, NULL);
    glCompileShader(s);
    glAttachShader(p, s);
    glLinkProgram(p);
    glGetProgramiv(p, GL_LINK_STATUS, &linked);
    glUseProgram(p);
    for (int k = 0; k < 3; ++k) glUniform1i(glGetUniformLocation(p, names[k]), k);
    glClear(GL_COLOR_BUFFER_BIT);
    glRecti(-1, -1, 1, 1);
    unsigned char c[4];
    glReadPixels(8, 8, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, c);
    printf("%s: linked %d, %s, %s, %s: %d %d %d, error %x\n", what, linked, kind(p, names[0]), kind(p, names[1]), kind(p, names[2]), c[0],
           c[1], c[2], glGetError());
    glUseProgram(0);
    glDeleteProgram(p);
    glDeleteShader(s);
}

#define READ(a, b, c) \
    "void main() { vec2 at = vec2(1.5); gl_FragColor = vec4(texture2DRect(" a ", at).r, texture2DRect(" b ", at).r, " c ", 1.0); }"

int main(void)
{
    static const char *const abc[] = {"a", "b", "c"}, *const plain[] = {"a", "b", "flat2d"}, *const taken[] = {"texture", "sample", "smooth"};
    if (!offscreen_open(16, 16, 0, 0)) return 1;
    GLuint frame, colours;
    glGenFramebuffersEXT(1, &frame);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, frame);
    glGenRenderbuffersEXT(1, &colours);
    glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, colours);
    glRenderbufferStorageEXT(GL_RENDERBUFFER_EXT, GL_RGBA8, 16, 16);
    glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_RENDERBUFFER_EXT, colours);
    while (glGetError()) {}
    GLuint rect[3], flat[3];
    for (int k = 0; k < 3; ++k) {
        glActiveTexture(GL_TEXTURE0 + (GLenum)k);
        rect[k] = target_texture(GL_TEXTURE_RECTANGLE_ARB, 50 + 60 * k);
        flat[k] = target_texture(GL_TEXTURE_2D, 240 - 20 * k);
    }
    draw("each alone", "uniform sampler2DRect a; uniform sampler2DRect b; uniform sampler2DRect c;" READ("a", "b", "texture2DRect(c, at).r"), abc);
    draw("one line", "uniform sampler2DRect a, b, c;" READ("a", "b", "texture2DRect(c, at).r"), abc);
    draw("several lines", "uniform sampler2DRect a, // one\n  b /* two */,\n\n  c;\n" READ("a", "b", "texture2DRect(c, at).r"), abc);
    draw("beside a plain one", "uniform sampler2DRect a, b; uniform sampler2D flat2d;" READ("a", "b", "texture2D(flat2d, vec2(0.5)).r"), plain);
    draw("arrays", "uniform sampler2DRect a[2], b; uniform sampler2D flat2d;" READ("a[0]", "b", "texture2D(flat2d, vec2(0.5)).r"), plain);
    draw("handed to a function",
         "uniform sampler2DRect a, b; uniform sampler2D flat2d;\n"
         "float both(sampler2DRect one, sampler2D two, vec2 at) { return texture2DRect(one, at).r * 0.5 + texture2D(two, vec2(0.5)).r * 0.5; }\n"
         "void main() { gl_FragColor = vec4(both(a, flat2d, vec2(1.5)), both(b, flat2d, vec2(1.5)), 0.0, 1.0); }",
         plain);
    draw("names of later versions", "uniform sampler2DRect texture, sample, smooth;" READ("texture", "sample", "texture2DRect(smooth, at).r"), taken);
    glDeleteTextures(3, rect);
    glDeleteTextures(3, flat);
    offscreen_close();
    return 0;
}
