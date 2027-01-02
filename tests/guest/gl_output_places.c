// sdk: 10.6
// Which picture each output of a fragment shader goes to, and which it leaves alone. Expected output is the program built natively for arm64.
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>

#define FUNCTION(result, name, ...) static result (*name)(__VA_ARGS__)
FUNCTION(void, GenVertexArrays, GLsizei, GLuint *);
FUNCTION(void, BindVertexArray, GLuint);
#define CORNER "vec4 corner() { return vec4(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0, 0.0, 1.0); }\n"

static GLuint shader(GLenum kind, const char *text, GLint *compiled)
{
    GLuint s = glCreateShader(kind);
    glShaderSource(s, 1, &text, NULL);
    glCompileShader(s);
    glGetShaderiv(s, GL_COMPILE_STATUS, compiled);
    return s;
}


FUNCTION(void, BindFragDataLocation, GLuint, GLuint, const char *);
FUNCTION(GLint, GetFragDataLocation, GLuint, const char *);
static GLenum all[8];
static const char *vertex = "#version 150\n" CORNER "void main() { gl_Position = corner(); }\n";

static void draw(const char *label, const char *bound, int place, const char *names, const char *fragment)
{
    GLint vs = 0, fs = 0, linked = 0;
    GLuint p = glCreateProgram();
    char name[32];
    int n;
    glAttachShader(p, shader(GL_VERTEX_SHADER, vertex, &vs));
    glAttachShader(p, shader(GL_FRAGMENT_SHADER, fragment, &fs));
    if (bound) BindFragDataLocation(p, place, bound);
    glLinkProgram(p);
    glGetProgramiv(p, GL_LINK_STATUS, &linked);
    printf("%-22s compiled %d %d linked %d ", label, vs, fs, linked);
    while (linked && sscanf(names, "%31s%n", name, &n) == 1) {
        printf(" %s %d", name, GetFragDataLocation(p, name));
        names += n;
    }
    glClear(GL_COLOR_BUFFER_BIT);
    glUseProgram(linked ? p : 0);
    if (linked) glDrawArrays(GL_TRIANGLES, 0, 3);
    printf(" |");
    for (int k = 0; k < 8; ++k) {
        unsigned char q[4] = {0};
        glReadBuffer(all[k]);
        glReadPixels(4, 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, q);
        printf(" %d", q[0]);
    }
    printf("  error %x\n", glGetError());
}

static int context(int profile)
{
    CGLPixelFormatAttribute wanted[] = {99, profile, kCGLPFAAccelerated, 0};
    CGLPixelFormatObj format = NULL;
    CGLContextObj made = NULL;
    GLint n = 0;
    GLuint texture[8], target, array;
    if (CGLChoosePixelFormat(wanted, &format, &n) || !format || CGLCreateContext(format, NULL, &made)) return 0;
    CGLSetCurrentContext(made);
    if (profile != 0x1000) {
        GenVertexArrays(1, &array);
        BindVertexArray(array);
    }
    glGenFramebuffersEXT(1, &target);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, target);
    glGenTextures(8, texture);
    for (int k = 0; k < 8; ++k) {
        glBindTexture(GL_TEXTURE_2D, texture[k]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT + k, GL_TEXTURE_2D, texture[k], 0);
        all[k] = GL_COLOR_ATTACHMENT0_EXT + k;
    }
    glDrawBuffers(8, all);
    glViewport(0, 0, 8, 8);
    glClearColor(0.2f, 0.2f, 0.2f, 0.2f);
    return 1;
}

int main(void)
{
    static const float corners[] = {-1, -1, 3, -1, -1, 3};
    *(void **)&GenVertexArrays = dlsym(RTLD_DEFAULT, "glGenVertexArrays");
    *(void **)&BindVertexArray = dlsym(RTLD_DEFAULT, "glBindVertexArray");
    *(void **)&BindFragDataLocation = dlsym(RTLD_DEFAULT, "glBindFragDataLocation");
    *(void **)&GetFragDataLocation = dlsym(RTLD_DEFAULT, "glGetFragDataLocation");
    if (!context(0x3200)) return 1;
    draw("array then one", NULL, 0, "a a[0] a[1] a[2] b",
         "#version 150\nout vec4 a[2];\nout vec4 b;\nvoid main() { a[0] = vec4(0.1); a[1] = vec4(0.3); b = vec4(0.5); }\n");
    draw("second one bound", "b", 0, "a b",
         "#version 150\nout vec4 a;\nout vec4 b;\nvoid main() { a = vec4(0.1); b = vec4(0.5); }\n");
    draw("middle one bound", "b", 0, "a b c",
         "#version 150\nout vec4 a;\nout vec4 b;\nout vec4 c;\nvoid main() { a = vec4(0.1); b = vec4(0.5); c = vec4(0.9); }\n");
    draw("first one bound", "a", 2, "a b",
         "#version 150\nout vec4 a;\nout vec4 b;\nvoid main() { a = vec4(0.1); b = vec4(0.5); }\n");
    draw("array bound", "a", 2, "a a[0] a[1] b",
         "#version 150\nout vec4 a[2];\nout vec4 b;\nvoid main() { a[0] = vec4(0.1); a[1] = vec4(0.3); b = vec4(0.5); }\n");
    draw("array bound at [0]", "a[0]", 2, "a a[1] b",
         "#version 150\nout vec4 a[2];\nout vec4 b;\nvoid main() { a[0] = vec4(0.1); a[1] = vec4(0.3); b = vec4(0.5); }\n");
    draw("array bound, one first", "b", 0, "a b",
         "#version 150\nout vec4 a[3];\nout vec4 b;\n"
         "void main() { a[0] = vec4(0.1); a[1] = vec4(0.3); a[2] = vec4(0.7); b = vec4(0.5); }\n");
    draw("one in between", "b", 1, "a b",
         "#version 150\nout vec4 a[2];\nout vec4 b;\nvoid main() { a[0] = vec4(0.1); a[1] = vec4(0.3); b = vec4(0.5); }\n");
    draw("one not written", NULL, 0, "z a m",
         "#version 150\nout vec4 z;\nout vec4 a;\nout vec4 m;\nvoid main() { m = vec4(0.9); z = vec4(0.5); }\n");
    draw("first not written", NULL, 0, "z a",
         "#version 150\nout vec4 z;\nout vec4 a;\nvoid main() { a = vec4(0.9); }\n");
    draw("ten, early return", NULL, 0, "a",
         "#version 150\nout vec4 a[10];\nvoid main() { a[0] = vec4(0.5); if (gl_FragCoord.x < 100.0) return; a[0] = vec4(0.1); }\n");
    draw("ten, return, two", NULL, 0, "a",
         "#version 150\nout vec4 a[10];\n"
         "void main() { a[0] = vec4(0.5); a[1] = vec4(0.7); if (gl_FragCoord.x < 100.0) { a[1].x *= 0.5; return; } a[0] = vec4(0.1); }\n");
    draw("ten, discard", NULL, 0, "a",
         "#version 150\nout vec4 a[10];\nvoid main() { a[0] = vec4(0.5); if (gl_FragCoord.x > 100.0) discard; a[0].x += 0.1; }\n");
    draw("ten, return, depth", NULL, 0, "a",
         "#version 150\nout vec4 a[10];\n"
         "void main() { a[0] = vec4(0.5); gl_FragDepth = 0.5; if (gl_FragCoord.x < 100.0) return; a[0] = vec4(0.1); }\n");
    draw("ten and one", NULL, 0, "a b",
         "#version 150\nout vec4 a[10];\nout vec4 b;\nvoid main() { a[0] = vec4(0.5); b = vec4(0.7); }\n");
    draw("eight and a ninth", NULL, 0, "a b",
         "#version 150\nout vec4 a[8];\nout vec4 b;\nvoid main() { a[0] = vec4(0.5); b = vec4(0.7); b.x += b.y; }\n");
    draw("bound outside", "a", 7, "a",
         "#version 150\nout vec4 a[3];\nvoid main() { a[0] = vec4(0.5); }\n");
    draw("layout", NULL, 0, "a b",
         "#version 150\n#extension GL_ARB_explicit_attrib_location : enable\nlayout(location = 1) out vec4 a[2];\nout vec4 b;\n"
         "void main() { a[0] = vec4(0.5); a[1] = vec4(0.1); b = vec4(0.9); }\n");
    draw("as an argument", NULL, 0, "a",
         "#version 150\nout vec4 a[10];\nvoid put(out vec4 to, inout vec4 more) { to = vec4(0.5); more += to; }\n"
         "void main() { a[2] = vec4(0.1); put(a[0], a[2]); if (gl_FragCoord.x < 100.0) return; a[0] = vec4(1.0); }\n");
    draw("a changing index", NULL, 0, "a b",
         "#version 150\nuniform int k;\nout vec4 a[3];\nout vec4 b;\n"
         "void main() { a[0] = a[1] = a[2] = vec4(0.3); a[k] = vec4(0.5); b = vec4(0.7); }\n");
    if (!context(0x1000)) return 1;
    vertex = "#version 120\nvoid main() { gl_Position = gl_Vertex; }\n";
    glEnableClientState(GL_VERTEX_ARRAY);
    glVertexPointer(2, GL_FLOAT, 0, corners);
    draw("gl_FragData", NULL, 0, "",
         "#version 120\n"
         "void main() { gl_FragData[0] = vec4(0.5); gl_FragData[2] = vec4(0.1); if (gl_FragCoord.x < 100.0) return; gl_FragData[0] = vec4(1.0); }\n");
    draw("gl_FragColor", NULL, 0, "", "#version 120\nvoid main() { gl_FragColor = vec4(0.5); if (gl_FragCoord.x > 100.0) discard; }\n");
    return 0;
}
