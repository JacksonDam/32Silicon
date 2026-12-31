#define GL_SILENCE_DEPRECATION
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <stdio.h>
#include <string.h>
/* Each stage of a program may consist of several shaders, which share what they declare. */

static const char plain[] = "void main() { gl_Position = gl_Vertex; }";

static GLuint shader(GLenum type, const char *text)
{
    GLuint s = glCreateShader(type);
    GLint ok = 0;
    glShaderSource(s, 1, &text, NULL);
    glCompileShader(s);
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) printf("did not compile: ");
    return s;
}

static void draw(const char *label, const char *const *vertex, const char *const *fragment)
{
    GLint linked = 0, attached = 0, uniforms = 0;
    GLuint p = glCreateProgram();
    for (; *vertex; ++vertex) glAttachShader(p, shader(GL_VERTEX_SHADER, *vertex));
    for (; *fragment; ++fragment) glAttachShader(p, shader(GL_FRAGMENT_SHADER, *fragment));
    glLinkProgram(p);
    glGetProgramiv(p, GL_LINK_STATUS, &linked);
    glGetProgramiv(p, GL_ATTACHED_SHADERS, &attached);
    if (linked) glGetProgramiv(p, GL_ACTIVE_UNIFORMS, &uniforms);
    glUseProgram(linked ? p : 0);
    if (linked) glUniform4f(glGetUniformLocation(p, "tint"), 1, 0.4f, 0.2f, 1);
    while (glGetError()) {}
    glClear(GL_COLOR_BUFFER_BIT);
    if (linked) glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    unsigned char q[4];
    glReadPixels(4, 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, q);
    printf("%-26s shaders %d, linked %d, uniforms %d, colour %d %d %d, error %x\n", label, attached, linked, uniforms, q[0], q[1], q[2],
           glGetError());
}

#define PARTS(...) (const char *const[]){__VA_ARGS__, NULL}

int main(void)
{
    CGLPixelFormatAttribute attributes[] = {kCGLPFAAccelerated, kCGLPFAColorSize, 24, kCGLPFAAlphaSize, 8, 0};
    static const float quad[] = {-1, -1, 1, -1, -1, 1, 1, 1};
    CGLPixelFormatObj format;
    CGLContextObj context;
    GLint n;
    GLuint t, fb;
    if (CGLChoosePixelFormat(attributes, &format, &n) || !format || CGLCreateContext(format, NULL, &context)) return 1;
    CGLSetCurrentContext(context);
    glGenTextures(1, &t);
    glGenFramebuffersEXT(1, &fb);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fb);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, t, 0);
    glViewport(0, 0, 8, 8);
    glClearColor(0.2f, 0.2f, 0.2f, 0.2f);
    glEnableClientState(GL_VERTEX_ARRAY);
    glVertexPointer(2, GL_FLOAT, 0, quad);

    draw("one of each", PARTS(plain), PARTS("void main() { gl_FragColor = vec4(1.0, 0.4, 0.0, 1.0); }"));
    draw("a function", PARTS(plain), PARTS("vec4 f(float x);\nvoid main() { gl_FragColor = f(0.4); }", "vec4 f(float x) { return vec4(1.0, x, 0.0, 1.0); }"));
    draw("the function first", PARTS(plain), PARTS("vec4 f(float x) { return vec4(1.0, x, 0.0, 1.0); }", "vec4 f(float x);\nvoid main() { gl_FragColor = f(0.4); }"));
    draw("a uniform in both", PARTS(plain),
         PARTS("uniform vec4 tint;\nvec4 f();\nvoid main() { gl_FragColor = f() * tint.r; }", "uniform vec4 tint; vec4 f() { return tint; }"));
    draw("uniforms in a row", PARTS(plain),
         PARTS("uniform vec4 other, tint;\nvec4 f();\nvoid main() { gl_FragColor = f() + other; }", "uniform vec4 tint, other;\nvec4 f() { return tint; }"));
    draw("a varying in both", PARTS("varying vec2 at; varying vec4 mine[2];\nvoid main() { gl_Position = gl_Vertex; at = vec2(0.4); mine[0] = mine[1] = vec4(1.0); }"),
         PARTS("varying vec2 at;\nvarying vec4 mine[2];\nvec4 f();\nvoid main() { gl_FragColor = f() * mine[1]; }",
               "varying vec4 mine [ 2 ];\nvarying vec2 at; /* the same */\nvec4 f() { return vec4(1.0, at, 1.0); }"));
    draw("macros of each", PARTS(plain),
         PARTS("#define VALUE 0.4\n#define DOUBLE(x) (x * 2.0)\nfloat f(void);\nvoid main() { gl_FragColor = vec4(VALUE, f(), DOUBLE(0.1), 1.0); }",
               "#define VALUE 1.0\n#ifndef DOUBLE\nfloat f(void) { return VALUE; } // here\n#else\nfloat f(void) { return 0.0; }\n#endif\n"));
    draw("built-in varyings", PARTS("void set();\nvoid main() { gl_Position = ftransform(); set(); gl_TexCoord[0] = vec4(0.4); }",
                                    "void set() { gl_TexCoord[1] = vec4(1.0); gl_FrontColor = vec4(0.2); }"),
         PARTS("vec4 f();\nvoid main() { gl_FragColor = vec4(f().x, gl_TexCoord[0].x, gl_Color.x, 1.0); }", "vec4 f() { return gl_TexCoord[1]; }"));
    draw("structures and constants", PARTS(plain),
         PARTS("struct light { vec3 color; float power; };\nconst float half_of = 0.5;\nlight f(float a);\nvoid main() { light l = f(half_of); gl_FragColor = vec4(l.color, l.power); }",
               "struct light { vec3 color; float power; };\nconst float half_of = 0.5;\nlight f(float a) { light l; l.color = vec3(a * 2.0, half_of * 0.8, 0.0); l.power = 1.0; return l; }"));
    draw("versions and extensions", PARTS("#version 120\nvoid main() { gl_Position = gl_Vertex; }"),
         PARTS("#version 120\n#extension GL_ARB_texture_rectangle : enable\nuniform sampler2DRect image;\nvec4 f();\nvoid main() { gl_FragColor = f() + 0.0 * texture2DRect(image, vec2(0)); }",
               "#version 120\nvec4 f() { return vec4(1, 0.4, 0, 1); }"));
    draw("overloaded", PARTS(plain),
         PARTS("float f(float a); float f(vec2 a);\nvoid main() { gl_FragColor = vec4(f(1.0), f(vec2(0.2)), 0.0, 1.0); }", "float f(float a) { return a; }",
               "float f(vec2 a) { return a.x + a.y; }"));
    draw("six", PARTS("void a();\nvoid main() { a(); }", "void a() { gl_Position = gl_Vertex; }"),
         PARTS("float r(); float g(); float b();\nvoid main() { gl_FragColor = vec4(r(), g(), b(), 1.0); }", "float r() { return 1.0; }", "float g() { return 0.4; }",
               "float b() { return 0.2; }"));
    draw("twice the same function", PARTS(plain), PARTS("float f() { return 1.0; }\nvoid main() { gl_FragColor = vec4(f()); }", "float f() { return 0.4; }"));
    draw("two types of one name", PARTS(plain), PARTS("uniform float tint;\nfloat f();\nvoid main() { gl_FragColor = vec4(f() + tint); }", "uniform vec4 tint;\nfloat f() { return tint.x; }"));
    draw("no main", PARTS(plain), PARTS("float f() { return 1.0; }", "float g() { return 1.0; }"));
    CGLSetCurrentContext(NULL);
    CGLDestroyContext(context);
    return 0;
}
