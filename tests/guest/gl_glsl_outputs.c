#define GL_SILENCE_DEPRECATION
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <stdio.h>
#include <string.h>
/* A shader may name gl_FragColor and gl_FragData when what runs writes only one of them. */

static const GLenum buffers[] = {GL_COLOR_ATTACHMENT0_EXT, GL_COLOR_ATTACHMENT1_EXT, GL_COLOR_ATTACHMENT2_EXT};

static GLuint shader(GLenum type, const char *text, GLint *ok)
{
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &text, NULL);
    glCompileShader(s);
    glGetShaderiv(s, GL_COMPILE_STATUS, ok);
    return s;
}

static void draw(const char *label, const char *fs)
{
    GLint compiled = 0, linked = 0;
    char log[600] = "";
    GLuint p = glCreateProgram();
    glAttachShader(p, shader(GL_VERTEX_SHADER, "void main() { gl_Position = gl_Vertex; }", &compiled));
    glAttachShader(p, shader(GL_FRAGMENT_SHADER, fs, &compiled));
    glLinkProgram(p);
    glGetProgramiv(p, GL_LINK_STATUS, &linked);
    glUseProgram(linked ? p : 0);
    glClear(GL_COLOR_BUFFER_BIT);
    if (linked) glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    printf("%-24s compiled %d linked %d", label, compiled, linked);
    for (int k = 0; k < 3; ++k) {
        unsigned char q[4];
        glReadBuffer(buffers[k]);
        glReadPixels(4, 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, q);
        printf("  %d %d %d %d", q[0], q[1], q[2], q[3]);
    }
    printf("  error %x\n", glGetError());
    if (!linked) {
        glGetProgramInfoLog(p, sizeof(log), NULL, log);
        log[strcspn(log, "\n")] = 0;
        puts(log);
    }
}

int main(void)
{
    CGLPixelFormatAttribute attributes[] = {kCGLPFAAccelerated, kCGLPFAColorSize, 24, kCGLPFAAlphaSize, 8, 0};
    static const float quad[] = {-1, -1, 1, -1, -1, 1, 1, 1};
    CGLPixelFormatObj format;
    CGLContextObj context;
    GLint n;
    GLuint t[3], fb;
    if (CGLChoosePixelFormat(attributes, &format, &n) || !format || CGLCreateContext(format, NULL, &context)) return 1;
    CGLSetCurrentContext(context);
    glGenTextures(3, t);
    glGenFramebuffersEXT(1, &fb);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fb);
    for (int k = 0; k < 3; ++k) {
        glBindTexture(GL_TEXTURE_2D, t[k]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, buffers[k], GL_TEXTURE_2D, t[k], 0);
    }
    glDrawBuffersARB(3, buffers);
    glViewport(0, 0, 8, 8);
    glClearColor(0.2f, 0.2f, 0.2f, 0.2f);
    glEnableClientState(GL_VERTEX_ARRAY);
    glVertexPointer(2, GL_FLOAT, 0, quad);

    draw("colour", "void main() { gl_FragColor = vec4(1.0, 0.4, 0.0, 1.0); }");
    draw("data 0", "void main() { gl_FragData[0] = vec4(1.0, 0.4, 0.0, 1.0); }");
    draw("both, data last",
         "void main() { gl_FragColor = vec4(0.0, 0.0, 1.0, 1.0); gl_FragData[0] = vec4(1.0, 0.4, 0.0, 1.0); }");
    draw("both, colour last",
         "void main() { gl_FragData[0] = vec4(0.0, 0.0, 1.0, 1.0); gl_FragColor = vec4(1.0, 0.4, 0.0, 1.0); }");
    draw("colour and data 1",
         "void main() { gl_FragData[1] = vec4(0.0, 0.0, 1.0, 1.0); gl_FragColor = vec4(1.0, 0.4, 0.0, 1.0); }");
    draw("colour not called",
         "void f() { gl_FragColor = vec4(0.0, 0.0, 1.0, 1.0); }\n"
         "void main() { gl_FragData[0] = vec4(1.0, 0.4, 0.0, 1.0); }");
    draw("data not called",
         "void f() { gl_FragData[0] = vec4(0.0, 0.0, 1.0, 1.0); }\n"
         "void main() { gl_FragColor = vec4(1.0, 0.4, 0.0, 1.0); }");
    draw("colour in a dead branch",
         "void main() { gl_FragData[0] = vec4(1.0, 0.4, 0.0, 1.0); if (false) gl_FragColor = vec4(0.0, 0.0, 1.0, 1.0); }");
    draw("either",
         "uniform float u;\n"
         "void main() { if (u > 0.5) gl_FragColor = vec4(0.0, 0.0, 1.0, 1.0); else gl_FragData[0] = vec4(1.0, 0.4, 0.0, 1.0); }");
    draw("data 1 only", "void main() { gl_FragData[1] = vec4(1.0, 0.4, 0.0, 1.0); }");
    draw("constant branch",
         "const int MANY = 1;\n"
         "void main() { if (MANY == 1) gl_FragData[0] = vec4(1.0, 0.4, 0.0, 1.0); else gl_FragColor = vec4(0.0, 0.0, 1.0, 1.0); }");
    draw("as an out argument",
         "void f(out vec4 c) { c = vec4(1.0, 0.4, 0.0, 1.0); }\n"
         "void main() { f(gl_FragData[0]); }\n"
         "void g() { f(gl_FragColor); }");
    draw("one part of it",
         "void main() { gl_FragData[0].rgb = vec3(1.0, 0.4, 0.0); gl_FragData[0].a = 1.0; }\n"
         "void g() { gl_FragColor.r = 1.0; }");
    draw("any index",
         "uniform int n;\n"
         "void main() { for (int i = 0; i < 3; ++i) gl_FragData[i + n] = vec4(1.0, 0.4, 0.0, 1.0); }\n"
         "void g() { gl_FragColor = vec4(1.0); }");
    draw("any index not called",
         "uniform int n;\n"
         "void main() { gl_FragColor = vec4(1.0, 0.4, 0.0, 1.0); }\n"
         "void g() { gl_FragData[n] = vec4(1.0); }");
    draw("behind a call and an if",
         "uniform float u;\n"
         "void f() { if (u < 0.5) { if (u > 0.2) discard; gl_FragColor = vec4(1.0, 0.4, 0.0, 1.0); } }\n"
         "void main() { f(); }\n"
         "void g() { gl_FragData[2] = vec4(1.0); }");
    draw("named in a comment", "/* gl_FragColor */ void main() { gl_FragData[0] = vec4(1.0, 0.4, 0.0, 1.0); }");
    draw("ifdef, data chosen",
         "#define MANY\n"
         "#ifdef MANY\n"
         "#define OUT gl_FragData[0]\n"
         "#else\n"
         "#define OUT gl_FragColor\n"
         "#endif\n"
         "void main() { OUT = vec4(1.0, 0.4, 0.0, 1.0); }");
    draw("ifdef, colour chosen",
         "#ifdef MANY\n"
         "#define OUT gl_FragData[0]\n"
         "#else\n"
         "#define OUT gl_FragColor\n"
         "#endif\n"
         "void main() { OUT = vec4(1.0, 0.4, 0.0, 1.0); }");
    draw("ifdef in main, data",
         "#define MANY\n"
         "void main() {\n"
         "#ifdef MANY\n"
         " gl_FragData[0] = vec4(1.0, 0.4, 0.0, 1.0);\n"
         " gl_FragData[1] = vec4(0.0, 0.0, 1.0, 1.0);\n"
         "#else\n"
         " gl_FragColor = vec4(1.0, 0.4, 0.0, 1.0);\n"
         "#endif\n"
         "}");
    glEnable(GL_ALPHA_TEST);
    glAlphaFunc(GL_GREATER, 0.5f);
    draw("alpha test, passes",
         "void main() { gl_FragData[0] = vec4(1.0, 0.4, 0.0, 0.8); }\n"
         "void g() { gl_FragColor = vec4(0.0); }");
    draw("alpha test, fails",
         "void main() { gl_FragData[0] = vec4(1.0, 0.4, 0.0, 0.2); }\n"
         "void g() { gl_FragColor = vec4(1.0); }");
    glDisable(GL_ALPHA_TEST);
    draw("ifdef in main, colour",
         "void main() {\n"
         "#ifdef MANY\n"
         " gl_FragData[0] = vec4(1.0, 0.4, 0.0, 1.0);\n"
         " gl_FragData[1] = vec4(0.0, 0.0, 1.0, 1.0);\n"
         "#else\n"
         " gl_FragColor = vec4(1.0, 0.4, 0.0, 1.0);\n"
         "#endif\n"
         "}");
    return 0;
}
