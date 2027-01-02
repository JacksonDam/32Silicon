#include "gl_offscreen.h"

/* Names that mean something in Metal's language, a C++ with a library of functions, and nothing in GLSL. */

static const char *const names[] = {
    "rsqrt", "powr", "log10", "exp10", "fabs", "fmod", "atan2", "rint", "saturate", "sincos", "select", "median3", "divide", "fast", "isfinite",
    "dfdx", "dfdy", "as_type", "signbit", "discard_fragment", "length_squared", "level", "bias",
    "float2", "float3", "float4", "float4x4", "half3", "int2", "uint4", "uchar", "ushort", "size_t", "texture2d", "address", "coord", "array",
    "kernel", "vertex", "fragment", "constant", "device", "thread", "metal", "simd",
    "and", "or", "not", "new", "delete", "private", "operator", "auto", "char", "signed", "register", "virtual", "explicit", "try",
};
enum { NAMES = sizeof(names) / sizeof(*names) };

static const char plain[] = "#version 120\nvoid main() { gl_Position = gl_Vertex; }\n";

static const struct {
    const char *what, *vertex, *fragment;
} uses[] = {
    {"function", plain, "#version 120\nuniform vec4 u;\nfloat @(float a) { return inversesqrt(a); }\nvec3 @(vec3 a, float b) { return a * b; }\n"
                        "void main() { gl_FragColor = vec4(@(u.x), @(u.yzw, 2.0).yz, 1.0); }\n"},
    {"variable", plain, "#version 120\nuniform vec4 u;\nvec4 twice(vec4 @) { @ += @; return @; }\n"
                        "void main() { vec4 @ = inversesqrt(u) * vec4(ivec4(1)); @.w = pow(@.x, 2.0) + dFdx(@.x) + atan(@.x - @.x, 1.0);\n"
                        "if (@.xy == u.xy) discard; gl_FragColor = twice(@) * 0.1; }\n"},
    {"uniform", plain, "#version 120\nuniform vec4 u;\nuniform vec4 @;\nvoid main() { gl_FragColor = u * 0.25 + @; }\n"},
    {"sampler", plain, "#version 120\nuniform vec4 u;\nuniform sampler2D @;\nvoid main() { gl_FragColor = texture2D(@, u.xy) + u * 0.01; }\n"},
    {"structure", plain, "#version 120\nuniform vec4 u;\nstruct @ { vec4 a; float b; };\n"
                         "void main() { @ s = @(u, 0.125); gl_FragColor = s.a * s.b; }\n"},
    {"member", plain, "#version 120\nuniform vec4 u;\nstruct S { float b; vec4 @; };\nuniform S s;\n"
                      "void main() { S t = S(0.5, u); gl_FragColor = (t.@ + s.@) * 0.1; }\n"},
    {"varying", "#version 120\nattribute vec4 at;\nvarying vec4 @;\nvoid main() { @ = gl_Vertex * 0.0 + vec4(0.5); gl_Position = gl_Vertex; }\n",
     "#version 120\nuniform vec4 u;\nvarying vec4 @;\nvoid main() { gl_FragColor = @ * u * 0.2; }\n"},
    {"attribute", "#version 120\nattribute vec4 @;\nvarying vec4 v;\nvoid main() { v = @; gl_Position = gl_Vertex; }\n",
     "#version 120\nuniform vec4 u;\nvarying vec4 v;\nvoid main() { gl_FragColor = v * u * 0.2; }\n"},
};
enum { USES = sizeof(uses) / sizeof(*uses) };

static GLuint program(const char *const text[2], const char *name)
{
    GLuint p = glCreateProgram();
    GLint ok = 0;
    for (int k = 0; k < 2; ++k) {
        char source[2048];
        const char *list = source, *from = text[k];
        size_t n = 0;
        for (; *from; ++from)
            if (*from == '@') n += (size_t)snprintf(source + n, sizeof(source) - n, "%s", name);
            else source[n++] = *from;
        source[n] = 0;
        GLuint s = glCreateShader(k ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
        glShaderSource(s, 1, &list, NULL);
        glCompileShader(s);
        glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
        if (!ok) return 0;
        glAttachShader(p, s);
    }
    glBindAttribLocation(p, 6, name);
    glLinkProgram(p);
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    return ok ? p : 0;
}

static void draw(GLuint p, const char *name, unsigned char out[4])
{
    char member[64];
    snprintf(member, sizeof(member), "s.%s", name);
    glUseProgram(p);
    glUniform4f(glGetUniformLocation(p, "u"), 4, 1, 0.25f, 0.125f);
    GLint place = glGetUniformLocation(p, name);
    GLenum type = 0;
    GLint size;
    char listed[64];
    for (GLuint k = 0; place >= 0 && k < 2; ++k) {
        glGetActiveUniform(p, k, sizeof(listed), NULL, &size, &type, listed);
        if (!strcmp(listed, name)) break;
    }
    if (type == GL_SAMPLER_2D) glUniform1i(place, 0);
    else if (place >= 0) glUniform4f(place, 0, 0.5f, 0.25f, 0);
    glUniform4f(glGetUniformLocation(p, member), 1, 2, 3, 0);
    glVertexAttrib4f(6, 0.25f, 0.5f, 1, 1);
    glClearColor(1, 0, 1, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    glRecti(-1, -1, 1, 1);
    glReadPixels(4, 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, out);
}

int main(void)
{
    unsigned char first[4], pixel[4], texels[4 * 4 * 4];
    GLuint texture;
    if (!offscreen_open(8, 8, 0, 0)) return 1;
    memset(texels, 0x66, sizeof(texels));
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
    for (int k = 0; k < USES; ++k) {
        const char *text[2] = {uses[k].vertex, uses[k].fragment};
        int wrong = 0;
        GLuint p = program(text, "mine");
        if (!p) return 1;
        draw(p, "mine", first);
        printf("%s: %d %d %d", uses[k].what, first[0], first[1], first[2]);
        for (int i = 0; i < NAMES; ++i) {
            GLuint q = program(text, names[i]);
            if (q) draw(q, names[i], pixel);
            if (q && !memcmp(pixel, first, 4)) continue;
            printf("%s %s%s", wrong++ ? "," : "; not", names[i], q ? "" : " (refused)");
        }
        printf("%s\n", wrong ? "" : "; the same with every name");
    }

    const char *const lengths[2] = {plain, "#version 120\nstruct edge { float length; vec2 way; };\nuniform edge e;\n"
                                           "void main() { edge f = edge(0.5, vec2(0.3, 0.4)); float a[3]; f.length += e.length;\n"
                                           "gl_FragColor = vec4(f.length, length(f.way), a.length() == 3 ? 0.2 : 0.0, 1.0); }\n"};
    GLuint p = program(lengths, "");
    printf("length: %s", p ? "" : "refused\n");
    if (p) {
        glUseProgram(p);
        glUniform1f(glGetUniformLocation(p, "e.length"), 0.25f);
        glRecti(-1, -1, 1, 1);
        glReadPixels(4, 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
        printf("%d %d %d\n", pixel[0], pixel[1], pixel[2]);
    }
    p = program((const char *const[2]){plain, uses[4].fragment}, "length");
    if (p) draw(p, "length", pixel);
    printf("a structure called length: %s\n", !p ? "refused" : memcmp(pixel, (const unsigned char[3]){128, 32, 8}, 3) ? "wrong" : "right");
    printf("error 0x%04x\n", (unsigned)glGetError());
    offscreen_close();
    return 0;
}
