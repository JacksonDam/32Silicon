/* Direct3D 9 shaders of model 3 as the fix for Garry's Mod writes them in GLSL: branches, loops, predicates, derivatives, sines,
   a chosen level of a texture, inputs by their meaning and constants by an address. The system's OpenGL draws the pictures.

     make -f tests/unit/shader_model_3.mk shader-model-3-check */
#define GL_SILENCE_DEPRECATION
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>

#include "../../src/fixes/garrys_mod_shaders.c"

uint8_t *gmem_base, *gmem_low;

void s32_debug(const char *format, ...) { (void)format; }
uint32_t fixes_code_hash(uint32_t address, uint32_t length) { return address + length; }
int fixes_call(uint32_t from, uint32_t to) { return from == to; }
uint32_t loader_local_symbol(const struct gimage *image, const char *name) { return !image && !name; }
const struct gsection *loader_section(const struct gimage *image, const char *segment, const char *section)
{
    return image && segment == section ? NULL : NULL;
}

enum { TEMP = 0, IN = 1, CONST = 2, ADDRESS = 3, OUT3 = 6, INT = 7, COLOUR = 8, SAMPLER = 10, PREDICATE = 19 };
enum { X = 1, Y = 2, Z = 4, W = 8, XYZW = 15 };
enum { ABS = 11 };
enum { XXXX = 0, YYYY = 0x55, ZZZZ = 0xaa, AS_IT_IS = 0xe4 };
enum { GREATER = 1, AT_LEAST = 3 };
enum { QUARTER = 0x3e800000, HALF = 0x3f000000, SEVEN_TENTHS = 0x3f333333, ONE = 0x3f800000, RIGHT_ANGLE = 0x3fc90fdb };
#define MINUS_HALF 0xbf000000

#define KIND(type) (0x80000000u | ((type) & 7) << 28 | ((type) & 24) << 8)
#define OP(op, length) ((op) | (length) << 24)
#define HOW(op, length, how) ((op) | (length) << 24 | (how) << 16)
#define TO(type, n, mask) (KIND(type) | (n) | (mask) << 16)
#define FROM(type, n, parts) (KIND(type) | (n) | (uint32_t)(parts) << 16)
#define SIZE(x) ((x) | ABS << 24)
#define BY_ADDRESS (1u << 13)
#define USE(use, n) (0x80000000u | (use) | (n) << 16)
#define CONSTANT(n, a, b, c, d) OP(81, 5), TO(CONST, n, XYZW), a, b, c, d
#define END 0xffff

enum { ADD = 2, MUL = 5, MOV = 1, SINCOS = 37, REP = 38, ENDREP = 39, IF = 41, ELSE = 42, ENDIF = 43, BREAK = 45, MOVA = 46,
       DEFI = 48, TEXLD = 66, DSX = 91, DSY = 92, SETP = 94, TEXLDL = 95, DCL = 31 };

static const uint32_t vertex[] = {
    0xfffe0300,
    CONSTANT(0, ONE, 0, 0, 0),
    OP(DCL, 2), USE(0, 0), TO(IN, 0, XYZW),
    OP(DCL, 2), USE(5, 0), TO(IN, 1, XYZW),
    OP(DCL, 2), USE(0, 0), TO(OUT3, 0, XYZW),
    OP(DCL, 2), USE(5, 0), TO(OUT3, 1, X | Y),
    OP(DCL, 2), USE(5, 1), TO(OUT3, 1, Z),
    OP(DCL, 2), USE(10, 0), TO(OUT3, 2, XYZW),
    OP(MOVA, 2), TO(ADDRESS, 0, X), FROM(CONST, 0, XXXX),
    OP(MUL, 4), TO(OUT3, 0, XYZW), FROM(IN, 0, AS_IT_IS), FROM(CONST, 1, AS_IT_IS) | BY_ADDRESS, FROM(ADDRESS, 0, XXXX),
    OP(MOV, 2), TO(OUT3, 1, X | Y), FROM(IN, 1, AS_IT_IS),
    OP(MOV, 2), TO(OUT3, 1, Z), FROM(CONST, 3, ZZZZ),
    OP(MOV, 2), TO(OUT3, 2, XYZW), FROM(CONST, 3, AS_IT_IS),
    END,
};

static const uint32_t steps[] = {
    0xffff0300,
    CONSTANT(0, HALF, QUARTER, SEVEN_TENTHS, ONE),
    CONSTANT(1, ONE, 0, RIGHT_ANGLE, MINUS_HALF),
    OP(DEFI, 5), TO(INT, 0, XYZW), 5, 0, 0, 0,
    OP(DCL, 2), USE(5, 0), TO(IN, 3, X | Y),
    /* left: 0.25 three times, until it's 0.7 or more; right: red */
    HOW(IF, 2, GREATER), FROM(IN, 3, XXXX), FROM(CONST, 2, XXXX),
    OP(MOV, 2), TO(TEMP, 1, XYZW), FROM(CONST, 1, 0x54),
    OP(ELSE, 0),
    OP(MOV, 2), TO(TEMP, 1, XYZW), FROM(CONST, 1, YYYY),
    OP(REP, 1), FROM(INT, 0, AS_IT_IS),
    OP(ADD, 3), TO(TEMP, 1, Y), FROM(TEMP, 1, YYYY), FROM(CONST, 0, YYYY),
    HOW(BREAK, 2, AT_LEAST), FROM(TEMP, 1, YYYY), FROM(CONST, 0, ZZZZ),
    OP(ENDREP, 0),
    OP(ENDIF, 0),
    /* blue is sin(pi/2) * |-0.5| */
    OP(SINCOS, 2), TO(TEMP, 2, X | Y), FROM(CONST, 1, ZZZZ),
    OP(MUL, 3), TO(TEMP, 1, Z), FROM(TEMP, 2, YYYY), SIZE(FROM(CONST, 1, 0xff)),
    /* alpha is the step from one pixel to the next, twice */
    OP(DSX, 2), TO(TEMP, 3, X), FROM(IN, 3, XXXX),
    OP(DSY, 2), TO(TEMP, 3, Y), FROM(IN, 3, YYYY),
    OP(ADD, 3), TO(TEMP, 1, W), SIZE(FROM(TEMP, 3, XXXX)), SIZE(FROM(TEMP, 3, YYYY)),
    /* the half with the larger y gets half a red */
    HOW(SETP, 3, GREATER), TO(PREDICATE, 0, X), FROM(IN, 3, YYYY), FROM(CONST, 0, XXXX),
    OP(MOV, 3) | 1u << 28, TO(TEMP, 1, X), FROM(PREDICATE, 0, XXXX), FROM(CONST, 0, XXXX),
    OP(MOV, 2), TO(COLOUR, 0, XYZW), FROM(TEMP, 1, AS_IT_IS),
    END,
};

static const uint32_t lookup[] = {
    0xffff0300,
    CONSTANT(0, QUARTER, QUARTER, 0, ONE),
    OP(DCL, 2), USE(5, 1), TO(IN, 0, Z),
    OP(DCL, 2), USE(10, 0), TO(IN, 1, XYZW),
    OP(DCL, 2), 0x90000000, TO(SAMPLER, 0, XYZW),
    /* level 1 */
    OP(TEXLDL, 3), TO(TEMP, 0, XYZW), FROM(CONST, 0, AS_IT_IS), FROM(SAMPLER, 0, AS_IT_IS),
    OP(MOV, 2), TO(COLOUR, 0, X | Y), FROM(TEMP, 0, AS_IT_IS),
    OP(MOV, 2), TO(COLOUR, 0, Z), FROM(IN, 0, ZZZZ),
    OP(MOV, 2), TO(COLOUR, 0, W), FROM(IN, 1, YYYY),
    END,
};

static const uint32_t model_2[] = {0xffff0200, OP(MOV, 2), TO(COLOUR, 0, XYZW), FROM(CONST, 0, AS_IT_IS), END};
static const uint32_t model_2_steps[] = {0xffff0201, OP(DSX, 2), TO(TEMP, 0, XYZW), FROM(IN, 0, AS_IT_IS), OP(MOV, 2), TO(COLOUR, 0, XYZW),
                                         FROM(TEMP, 0, AS_IT_IS), END};
static const uint32_t later[] = {0x43425844, 1, 2, 3, END};

static struct text vertex_text;
static int wrong;

static GLuint compile(GLenum kind, const char *source)
{
    GLuint shader = glCreateShader(kind);
    GLint good = 0;
    char log[500] = "";
    glShaderSource(shader, 1, &source, NULL);
    glCompileShader(shader);
    glGetShaderiv(shader, GL_COMPILE_STATUS, &good);
    glGetShaderInfoLog(shader, sizeof(log), NULL, log);
    if (!good) printf("  doesn't compile: %s\n%s\n", log, source);
    return shader;
}

static void draw(const char *name, const uint32_t *code, const int (*expected)[4])
{
    static const float constants[4][4] = {{0.5f, 0, 0, 0}, {0}, {1, 1, 1, 1}, {0.2f, 0.4f, 0.6f, 0.8f}};
    static const float corners[4][4] = {{-1, -1, 0, 0}, {1, -1, 1, 0}, {1, 1, 1, 1}, {-1, 1, 0, 1}};
    struct text text = {0};
    translate(&text, code, 0x11, 0xffffffff, 0);
    GLuint program = glCreateProgram();
    glAttachShader(program, compile(GL_VERTEX_SHADER, vertex_text.p));
    glAttachShader(program, compile(GL_FRAGMENT_SHADER, text.p));
    glBindAttribLocation(program, 0, "v0");
    glBindAttribLocation(program, 1, "v1");
    glLinkProgram(program);
    GLint linked = 0;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    glUseProgram(program);
    glUniform4fv(glGetUniformLocation(program, "vc"), 4, constants[0]);
    glUniform4fv(glGetUniformLocation(program, "pc"), 3, (const float[12]){[8] = 0.5f});
    glClearColor(1, 1, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glBegin(GL_QUADS);
    for (int k = 0; k < 4; ++k) {
        glVertexAttrib4f(1, corners[k][2], corners[k][3], 0, 1);
        glVertexAttrib4f(0, corners[k][0], corners[k][1], 0, 1);
    }
    glEnd();
    unsigned char pixels[4][4][4];
    glReadPixels(0, 0, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    int off = !linked || glGetError();
    for (int k = 0; k < 64; ++k) off += abs(pixels[k / 16][k / 4 % 4][k % 4] - expected[k / 32 * 2 + k / 8 % 2][k % 4]) > 1;
    printf("%s: %s\n", name, off ? "WRONG" : "right");
    for (int y = 3; off && y >= 0; --y) {
        for (int x = 0; x < 4; ++x) printf("  %3d %3d %3d %3d", pixels[y][x][0], pixels[y][x][1], pixels[y][x][2], pixels[y][x][3]);
        printf("\n");
    }
    if (off) printf("%s\n", text.p);
    wrong += off != 0;
    free(text.p);
}

static int open_picture(void)
{
    CGLPixelFormatAttribute attributes[] = {kCGLPFAColorSize, 24, kCGLPFAAllowOfflineRenderers, 0};
    CGLPixelFormatObj format = NULL;
    CGLContextObj context = NULL;
    GLint count = 0;
    GLuint picture, frame;
    if (CGLChoosePixelFormat(attributes, &format, &count) || !format || CGLCreateContext(format, NULL, &context)) return 0;
    CGLSetCurrentContext(context);
    glGenRenderbuffersEXT(1, &picture);
    glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, picture);
    glRenderbufferStorageEXT(GL_RENDERBUFFER_EXT, GL_RGBA8, 4, 4);
    glGenFramebuffersEXT(1, &frame);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, frame);
    glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_RENDERBUFFER_EXT, picture);
    glViewport(0, 0, 4, 4);
    return glCheckFramebufferStatusEXT(GL_FRAMEBUFFER_EXT) == GL_FRAMEBUFFER_COMPLETE_EXT;
}

static void expect(const char *what, int right)
{
    printf("%s: %s\n", what, right ? "right" : "WRONG");
    wrong += !right;
}

int main(void)
{
    /* the quarters of a picture: lower left and right, upper left and right; y grows downwards as in Direct3D */
    static const int flowed[4][4] = {{128, 191, 128, 128}, {128, 0, 128, 128}, {0, 191, 128, 128}, {255, 0, 128, 128}};
    static const int looked[4][4] = {{51, 153, 153, 102}, {51, 153, 153, 102}, {51, 153, 153, 102}, {51, 153, 153, 102}};
    static const int nothing[4][4] = {{255, 255, 255, 255}, {255, 255, 255, 255}, {255, 255, 255, 255}, {255, 255, 255, 255}};
    static const float levels[2][4][4] = {{{1, 1, 1, 1}, {1, 1, 1, 1}, {1, 1, 1, 1}, {1, 1, 1, 1}}, {{0.2f, 0.6f, 0, 1}}};
    if (!open_picture()) {
        printf("no OpenGL here\n");
        return 1;
    }
    for (int l = 0; l < 2; ++l) glTexImage2D(GL_TEXTURE_2D, l, GL_RGBA, 2 >> l, 2 >> l, 0, GL_RGBA, GL_FLOAT, levels[l]);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    expect("model 2 stays with the library", library_can(model_2));
    expect("model 2 with derivatives doesn't", !library_can(model_2_steps));
    expect("model 3 doesn't", !library_can(vertex) && !library_can(steps) && !library_can(lookup));
    translate(&vertex_text, vertex, 0x117, 0xffffffff, 0);
    draw("branches, loops and steps", steps, flowed);
    draw("a level of a texture", lookup, looked);
    draw("a shader of Direct3D 11 draws nothing", later, nothing);
    free(vertex_text.p);
    vertex_text = (struct text){0};
    translate(&vertex_text, later, 0x117, 0xffffffff, 0);
    draw("nor does a vertex shader of Direct3D 11", lookup, nothing);
    return wrong != 0;
}
