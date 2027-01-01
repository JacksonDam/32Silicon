// sdk: 10.6
// Shader outputs that have a value where they are declared, as in the eON games. Expected output is the program built natively for arm64.
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>

#define FUNCTION(result, name, ...) static result (*name)(__VA_ARGS__)
FUNCTION(void, GenVertexArrays, GLsizei, GLuint *);
FUNCTION(void, BindVertexArray, GLuint);
#define CORNER "vec4 corner() { return vec4(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0, 0.0, 1.0); }\n"
#define ZERO "vec4(0.0),vec4(0.0),vec4(0.0),vec4(0.0),vec4(0.0),vec4(0.0),vec4(0.0),vec4(0.0),vec4(0.0),vec4(0.0)"

static GLuint shader(GLenum kind, const char *text, GLint *compiled)
{
    GLuint s = glCreateShader(kind);
    glShaderSource(s, 1, &text, NULL);
    glCompileShader(s);
    glGetShaderiv(s, GL_COMPILE_STATUS, compiled);
    return s;
}

static void draw(const char *label, const char *vertex, const char *fragment)
{
    GLint vs = 0, fs = 0, linked = 0;
    unsigned char q[4] = {0};
    GLuint p = glCreateProgram();
    glAttachShader(p, shader(GL_VERTEX_SHADER, vertex, &vs));
    glAttachShader(p, shader(GL_FRAGMENT_SHADER, fragment, &fs));
    glLinkProgram(p);
    glGetProgramiv(p, GL_LINK_STATUS, &linked);
    glClear(GL_COLOR_BUFFER_BIT);
    glUseProgram(linked ? p : 0);
    if (linked) glDrawArrays(GL_TRIANGLES, 0, 3);
    glReadPixels(4, 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, q);
    printf("%-22s compiled %d %d linked %d  %d %d %d %d  error %x\n", label, vs, fs, linked, q[0], q[1], q[2], q[3], glGetError());
}

static int context(int profile)
{
    CGLPixelFormatAttribute wanted[] = {99, profile, kCGLPFAAccelerated, 0};
    CGLPixelFormatObj format = NULL;
    CGLContextObj made = NULL;
    GLint n = 0;
    GLuint texture, target, array;
    if (CGLChoosePixelFormat(wanted, &format, &n) || !format || CGLCreateContext(format, NULL, &made)) return 0;
    CGLSetCurrentContext(made);
    if (profile != 0x1000) {
        GenVertexArrays(1, &array);
        BindVertexArray(array);
    }
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glGenFramebuffersEXT(1, &target);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, target);
    glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, texture, 0);
    glViewport(0, 0, 8, 8);
    glClearColor(0.2f, 0.2f, 0.2f, 0.2f);
    return 1;
}

int main(void)
{
    *(void **)&GenVertexArrays = dlsym(RTLD_DEFAULT, "glGenVertexArrays");
    *(void **)&BindVertexArray = dlsym(RTLD_DEFAULT, "glBindVertexArray");
    if (!context(0x3200)) return 1;
    draw("an array",
         "#version 150\nout vec4 V[10] = vec4[10](" ZERO ");\n" CORNER
         "void main() { V[3] = vec4(1.0, 0.6, 0.0, 1.0); gl_Position = corner(); }\n",
         "#version 150\nin vec4 V[10];\nout vec4 c;\nvoid main() { c = V[3] + V[4] + V[9]; }\n");
    draw("never written",
         "#version 150\nout vec4 v = vec4(0.4, 0.2, 1.0, 1.0);\n" CORNER "void main(void)\n{\n  gl_Position = corner();\n}\n",
         "#version 150\nin vec4 v;\nout vec4 c;\nvoid main() { c = v; }\n");
    draw("changed in a function",
         "#version 150\nout vec4 v = vec4(0.4, 0.2, 0.0, 1.0);\n" CORNER
         "void more() { v.z += v.x; }\nvoid main() { more(); more(); gl_Position = corner(); }\n",
         "#version 150\nin vec4 v;\nout vec4 c;\nvoid main() { c = v; }\n");
    draw("several in a line",
         "#version 150\nflat out vec2 a = vec2(1.0, 0.2), b, d = vec2(0.6, max(0.8, 0.4));\n" CORNER
         "void main() { b = vec2(0.0); gl_Position = corner(); }\n",
         "#version 150\nflat in vec2 a, b, d;\nout vec4 c;\nvoid main() { c = vec4(a + b, d); }\n");
    draw("macros and conditions",
         "#version 150\n#define OUT out\n#define START = vec4(0.0, 1.0, 0.4, 1.0)\n#if __VERSION__ > 400\nOUT vec3 v;\n#else\n"
         "OUT vec4 v START; /* out vec4 w = vec4(1.0); */\n#endif\n" CORNER "void main() { gl_Position = corner(); }\n",
         "#version 150\nin vec4 v;\nout vec4 c;\nvoid main() { c = v; }\n");
    draw("size at the type",
         "#version 330\nlayout(location = 0) in vec4 p;\nout vec4[2] v = vec4[2](vec4(0.2), vec4(0.8));\n" CORNER
         "void main() { v[0].x = 1.0; gl_Position = corner(); }\n",
         "#version 330\nin vec4[2] v;\nout vec4 c;\nvoid main() { c = vec4(v[0].x, v[0].y, v[1].z, v[1].w); }\n");
    draw("fragment output",
         "#version 150\n" CORNER "void main() { gl_Position = corner(); }\n",
         "#version 150\nout vec4 c = vec4(0.0, 0.4, 0.8, 1.0);\nvoid main() { if (gl_FragCoord.x > 100.0) c = vec4(1.0); }\n");
    draw("gl_MaxDrawBuffers",
         "#version 150\n" CORNER "void main() { gl_Position = corner(); }\n",
         "#version 150\nout vec4 FragData[gl_MaxDrawBuffers];\n"
         "void main() { for (int k = 0; k < gl_MaxDrawBuffers; ++k) FragData[k] = vec4(1.0, 0.2 * float(k), 0.6, 1.0); }\n");
    draw("more than can be used",
         "#version 150\n" CORNER "void main() { gl_Position = corner(); }\n",
         "#version 150\nout vec4 FragData[20];\nvoid main() { FragData[0] = vec4(0.6, 0.2, 1.0, 1.0); }\n");
    draw("limits",
         "#version 150\nflat out vec4 v;\n" CORNER
         "void main() { v = vec4(gl_MaxDrawBuffers, gl_MaxVertexAttribs, gl_MaxTextureImageUnits, gl_MaxVertexTextureImageUnits); "
         "gl_Position = corner(); }\n",
         "#version 150\nflat in vec4 v;\nout vec4 c;\nvoid main() { c = v / 255.0; }\n");
    draw("more limits",
         "#version 150\n" CORNER "void main() { gl_Position = corner(); }\n",
         "#version 150\nout vec4 c;\nvoid main() { c = vec4(gl_MaxClipDistances, gl_MaxCombinedTextureImageUnits, gl_MaxVaryingComponents, "
         "gl_MaxFragmentUniformComponents / 32) / 255.0; }\n");
    draw("an input",
         "#version 150\nin vec4 p = vec4(0.5);\nvoid main() { gl_Position = p; }\n",
         "#version 150\nout vec4 c;\nvoid main() { c = vec4(1.0); }\n");
    if (!context(0x1000)) return 1;
    static const float corners[] = {-1, -1, 3, -1, -1, 3};
    glEnableClientState(GL_VERTEX_ARRAY);
    glVertexPointer(2, GL_FLOAT, 0, corners);
    draw("varying",
         "#version 120\nvarying vec4 v = vec4(1.0, 0.0, 0.6, 1.0);\nvoid main() { gl_Position = gl_Vertex; }\n",
         "#version 120\nvarying vec4 v;\nvoid main() { gl_FragColor = v; }\n");
    draw("limits of 1.20",
         "#version 120\nvarying vec4 v;\nvoid main() { v = vec4(gl_MaxDrawBuffers, gl_MaxTextureCoords, gl_MaxLights, gl_MaxVertexAttribs); "
         "gl_Position = gl_Vertex; }\n",
         "#version 120\nvarying vec4 v;\nvoid main() { gl_FragColor = v / 255.0; }\n");
    draw("more limits of 1.20",
         "#version 120\nvoid main() { gl_Position = gl_Vertex; }\n",
         "#version 120\nvoid main() { gl_FragColor = vec4(gl_MaxTextureImageUnits, gl_MaxCombinedTextureImageUnits, gl_MaxVaryingFloats, "
         "gl_MaxTextureUnits) / 255.0; }\n");
    return 0;
}
