#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <OpenGL/OpenGL.h>
#include <stdio.h>
#include <string.h>

/* Names that became words of the language later, or are words of Vulkan's, are names like any other in an old shader,
   and the program finds them under the name it gave them. */

static const char *const names[] = {
    "sampler", "samplerShadow", "sample", "texture", "texelFetch", "textureSize", "texture2DMS", "textureBuffer", "itexture2D",
    "subpassInput", "image2D", "imageBuffer", "shared", "common", "partition", "active", "filter", "superp", "case", "dmat3",
    "samplerCubeArray", "flat", "smooth", "round", "layout", "patch", "attachmentEXT",
};
enum { NAMES = sizeof(names) / sizeof(*names) };

static const char *const later[] = {"sampler", "samplerShadow", "texture2D", "texture2DMS", "itexture2D", "subpassInput", "shared",
                                    "superp", "attachmentEXT"};

static GLuint shader(GLenum stage, const char *text)
{
    GLuint name = glCreateShader(stage);
    GLint ok = 0;
    glShaderSource(name, 1, &text, NULL);
    glCompileShader(name);
    glGetShaderiv(name, GL_COMPILE_STATUS, &ok);
    return ok ? name : 0;
}

static GLuint program(const char *vertex, const char *fragment, const char *attribute)
{
    GLuint v = shader(GL_VERTEX_SHADER, vertex), f = shader(GL_FRAGMENT_SHADER, fragment), name = glCreateProgram();
    GLint ok = 0;
    if (!v || !f) return 0;
    glAttachShader(name, v);
    glAttachShader(name, f);
    if (attribute) glBindAttribLocation(name, 5, attribute);
    glLinkProgram(name);
    glGetProgramiv(name, GL_LINK_STATUS, &ok);
    return ok ? name : 0;
}

static void draw(GLuint name)
{
    unsigned char p[4] = {0};
    glUseProgram(name);
    glClear(GL_COLOR_BUFFER_BIT);
    glRecti(-1, -1, 1, 1);
    glReadPixels(4, 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
    printf("%d %d %d", p[0], p[1], p[2]);
}

int main(void)
{
    const CGLPixelFormatAttribute attributes[] = {kCGLPFAAccelerated, kCGLPFAColorSize, 24, 0};
    CGLPixelFormatObj format;
    CGLContextObj context;
    GLint n;
    GLuint texture, buffer;
    char text[1024], name[64];
    if (CGLChoosePixelFormat(attributes, &format, &n) || CGLCreateContext(format, NULL, &context) || CGLSetCurrentContext(context)) return 1;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glGenFramebuffersEXT(1, &buffer);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, buffer);
    glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, texture, 0);
    glViewport(0, 0, 8, 8);

    const char *plain = "#version 120\nvoid main() { gl_Position = gl_Vertex; }\n";
    for (int k = 0; k < NAMES; ++k) {
        snprintf(text, sizeof(text), "#version 120\nuniform float %s;\nfloat twice(float a) { return a * 2.0; }\n"
                                     "void main() { gl_FragColor = vec4(twice(%s), %s, 0.0, 1.0); }\n", names[k], names[k], names[k]);
        GLuint p = program(plain, text, NULL);
        printf("%s: ", names[k]);
        if (!p) {
            printf("refused\n");
            continue;
        }
        GLint place = glGetUniformLocation(p, names[k]), size;
        GLenum type;
        glGetActiveUniform(p, 0, sizeof(name), NULL, &size, &type, name);
        glUseProgram(p);
        glUniform1f(place, 0.4f);
        printf("%s, %s, ", place >= 0 ? "found" : "not found", strcmp(name, names[k]) ? name : "listed");
        draw(p);
        printf("\n");
    }

    GLuint p = program("#version 120\nattribute vec2 sample;\nvarying vec2 smooth;\nvoid main() { smooth = sample; gl_Position = gl_Vertex; }\n",
                       "#version 120\n#define sampler2 shared\nstruct filter { float round; float other[2]; };\nuniform filter active;\n"
                       "varying vec2 smooth;\nvec4 texelFetch(sampler2D sampler, ivec2 at, float sample) { return vec4(vec2(at), sample, 1.0); }\n"
                       "uniform sampler2D texture;\nuniform float shared;\n"
                       "void main() { gl_FragColor = texelFetch(texture, ivec2(1, 0), sampler2) * active.round + vec4(0.0, active.other[1], 0.0, 0.0)"
                       " + vec4(smooth, 0.0, 0.0) * 0.0; }\n", "sample");
    printf("program %d, attribute %d\n", p != 0, p ? (int)glGetAttribLocation(p, "sample") : -2);
    if (p) {
        glUseProgram(p);
        glUniform1f(glGetUniformLocation(p, "shared"), 0.5f);
        glUniform1f(glGetUniformLocation(p, "active.round"), 0.8f);
        glUniform1f(glGetUniformLocation(p, "active.other[1]"), 0.6f);
        draw(p);
        printf("\n");
    }
    CGLSetCurrentContext(NULL);
    CGLDestroyContext(context);

    const CGLPixelFormatAttribute core[] = {kCGLPFAOpenGLProfile, (CGLPixelFormatAttribute)0x3200, kCGLPFAAccelerated, 0};
    if (CGLChoosePixelFormat(core, &format, &n) || !format || CGLCreateContext(format, NULL, &context) || CGLSetCurrentContext(context)) return 1;
    for (int k = 0; k < (int)(sizeof(later) / sizeof(*later)); ++k) {
        snprintf(text, sizeof(text), "#version 150\nlayout(std140) uniform Block { vec4 a; };\nuniform float %s;\nout vec4 color;\n"
                                     "/* %s */\nvoid main() { color = a * %s; }\n", later[k], later[k], later[k]);
        p = program("#version 150\nin vec4 at;\nvoid main() { gl_Position = at; }\n", text, NULL);
        printf("150 %s: %s\n", later[k], !p ? "refused" : glGetUniformLocation(p, later[k]) >= 0 ? "found" : "not found");
    }
    printf("error %d\n", (int)glGetError());
    return 0;
}
