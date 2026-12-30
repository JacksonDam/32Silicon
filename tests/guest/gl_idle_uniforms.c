#define GL_SILENCE_DEPRECATION
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Variables that a shader declares and never reads are not active: DiRT Showdown takes the names of the active ones apart. */

static GLuint program(const char *vertex, const char *fragment)
{
    GLuint p = glCreateProgram(), v = glCreateShader(GL_VERTEX_SHADER), f = glCreateShader(GL_FRAGMENT_SHADER);
    GLint good;
    char log[512];
    glShaderSource(v, 1, &vertex, NULL);
    glShaderSource(f, 1, &fragment, NULL);
    glCompileShader(v);
    glCompileShader(f);
    glAttachShader(p, v);
    glAttachShader(p, f);
    glBindAttribLocation(p, 0, "at");
    glLinkProgram(p);
    glGetProgramiv(p, GL_LINK_STATUS, &good);
    if (!good) {
        glGetProgramInfoLog(p, sizeof(log), NULL, log);
        printf("not linked: %s\n", log);
    }
    glUseProgram(p);
    return p;
}

static int by_text(const void *a, const void *b) { return strcmp(a, b); }

static void list(int core, GLuint p, const char *const *names)
{
    void (*name_of)(GLuint, GLuint, GLsizei, GLsizei *, GLchar *) = core ? dlsym(RTLD_DEFAULT, "glGetActiveUniformName") : NULL;
    static char lines[32][160];
    GLint count, longest, size;
    GLenum type;
    char name[64], short_name[64] = "none";
    glGetProgramiv(p, GL_ACTIVE_UNIFORMS, &count);
    glGetProgramiv(p, GL_ACTIVE_UNIFORM_MAX_LENGTH, &longest);
    printf("%d active, longest %d\n", count, longest);
    for (int k = 0; k < count && k < 32; ++k) {
        glGetActiveUniform(p, (GLuint)k, sizeof(name), NULL, &size, &type, name);
        if (name_of) name_of(p, (GLuint)k, sizeof(short_name), NULL, short_name);
        snprintf(lines[k], sizeof(lines[k]), "  %s, size %d, type %x, short %s", name, size, type, short_name);
    }
    qsort(lines, (size_t)count, sizeof(lines[0]), by_text);
    for (int k = 0; k < count && k < 32; ++k) puts(lines[k]);
    printf("  places:");
    for (; *names; ++names) printf(" %s %s", *names, glGetUniformLocation(p, *names) >= 0 ? "yes" : "no");
    printf(", error %x\n", glGetError());
}

static void texture(GLenum unit, unsigned color)
{
    GLuint name;
    glGenTextures(1, &name);
    glActiveTexture(unit);
    glBindTexture(GL_TEXTURE_2D, name);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, &color);
}

static void draw(const char *title)
{
    unsigned char q[4];
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glReadPixels(4, 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, q);
    printf("  %s: %d %d %d, error %x\n", title, q[0], q[1], q[2], glGetError());
}

static void run(int core)
{
    CGLPixelFormatAttribute attributes[] = {kCGLPFAAccelerated, kCGLPFAColorSize, 24, 0, 0, 0};
    CGLPixelFormatObj format;
    CGLContextObj context;
    GLint screens;
    if (core) attributes[3] = 99, attributes[4] = 0x3200;
    CGLChoosePixelFormat(attributes, &format, &screens);
    CGLCreateContext(format, NULL, &context);
    CGLSetCurrentContext(context);
    GLuint framebuffer, color, vertices, array;
    glGenFramebuffers(1, &framebuffer);
    glGenRenderbuffers(1, &color);
    glBindRenderbuffer(GL_RENDERBUFFER, color);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, 8, 8);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    glViewport(0, 0, 8, 8);
    if (core) {
        void (*arrays)(GLsizei, GLuint *) = dlsym(RTLD_DEFAULT, "glGenVertexArrays");
        void (*bind)(GLuint) = dlsym(RTLD_DEFAULT, "glBindVertexArray");
        arrays(1, &array);
        bind(array);
    }
    static const float corners[] = {-1, -1, 3, -1, -1, 3};
    glGenBuffers(1, &vertices);
    glBindBuffer(GL_ARRAY_BUFFER, vertices);
    glBufferData(GL_ARRAY_BUFFER, sizeof(corners), corners, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, NULL);
    texture(GL_TEXTURE0, 0xff0000ff);
    texture(GL_TEXTURE1, 0xff00ff00);
    texture(GL_TEXTURE2, 0xffff0000);

    printf(core ? "core\n" : "legacy\n");
    const char *vertex = core ? "#version 150\nin vec4 at;\nuniform vec4 idle_in_both;\nuniform float only_vertex, idle_vertex;\n"
                                "void main() { gl_Position = at * only_vertex; }\n"
                              : "#version 120\nattribute vec4 at;\nuniform vec4 idle_in_both;\nuniform float only_vertex, idle_vertex;\n"
                                "void main() { gl_Position = at * only_vertex; }\n";
    char fragment[2048];
    snprintf(fragment, sizeof(fragment),
             "%s"
             "uniform sampler2D idle_first, tex_used, idle_last, in_dead_function;\n"
             "uniform sampler2DShadow idle_shadow;\n"
             "uniform sampler2D idle_samplers[2];\n"
             "uniform vec4 idle_in_both, idle_vector, idle_vectors[3], used_vectors[3], scale;\n"
             "uniform mat4 idle_matrix;\n"
             "struct light { vec4 color; float power; };\n"
             "uniform light idle_light, lamp;\n"
             "vec4 never() { return %s(in_dead_function, vec2(0.5)); }\n"
             "void main() { %s = (%s(tex_used, vec2(0.5)) + used_vectors[2]) * scale + lamp.color; }\n",
             core ? "#version 150\nout vec4 color;\n" : "#version 120\n", core ? "texture" : "texture2D",
             core ? "color" : "gl_FragColor", core ? "texture" : "texture2D");
    static const char *const names[] = {"idle_first", "tex_used", "idle_last", "in_dead_function", "idle_shadow", "idle_samplers",
                                        "idle_in_both", "idle_vector", "idle_vectors", "used_vectors", "used_vectors[2]", "scale",
                                        "idle_matrix", "idle_light.color", "lamp.color", "lamp.power", "only_vertex", "idle_vertex", NULL};
    GLuint p = program(vertex, fragment);
    list(core, p, names);
    glUniform1f(glGetUniformLocation(p, "only_vertex"), 1);
    glUniform4f(glGetUniformLocation(p, "scale"), 1, 1, 1, 1);
    glUniform1i(glGetUniformLocation(p, "idle_first"), 2);
    glUniform1i(glGetUniformLocation(p, "idle_samplers"), 2);
    draw("unit 0");
    glUniform1i(glGetUniformLocation(p, "tex_used"), 1);
    draw("unit 1");
    glUniform4f(glGetUniformLocation(p, "lamp.color"), 0, 0, 1, 0);
    draw("with the lamp");
    glUniform4f(glGetUniformLocation(p, "used_vectors[2]"), 1, 0, 0, 0);
    draw("with a vector");
    CGLSetCurrentContext(NULL);
    CGLDestroyContext(context);
    CGLDestroyPixelFormat(format);
}

int main(void)
{
    run(0);
    run(1);
    return 0;
}
