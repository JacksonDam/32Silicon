// GLSL as wrappers make it from Direct3D 9 shaders: whole register files as uniforms, inputs and outputs copied through arrays,
// a program linked a second time after its attributes were bound, lod, shadow and integer functions, loops, constants.
#include "gl_offscreen.h"

static const char vertex[] =
    "uniform vec4 VConstFloat[240];\n"
    "uniform ivec4 VConstInt[32];\n"
    "uniform bool VConstBool[32];\n"
    "uniform vec4 PositionFix;\n"
    "vec4 OUT[12];\n"
    "ivec4 Address0;\n"
    "vec4 Temporary0;\n"
    "vec4 Temporary1;\n"
    "attribute vec4 AttrPosition0;\n"
    "attribute vec4 AttrTexCoord0;\n"
    "attribute vec4 AttrBlendIndices0;\n"
    "vec4 InPosition0 = AttrPosition0;\n"
    "vec4 InTexCoord0 = AttrTexCoord0;\n"
    "vec4 InBlendIndices0 = AttrBlendIndices0;\n"
    "const vec4 LocalConst0 = vec4(1.00000000, 0.50000000, 0.00392156886, 765.005859);\n"
    "void main()\n"
    "{\n"
    "    Temporary0 = (InBlendIndices0.xyzw * LocalConst0.wwww);\n"
    "    Address0.xy = ivec2(floor(((Temporary0.xy / 255.0) + 0.5)));\n"
    "    Temporary1.x = dot( InPosition0.xyzw, VConstFloat[Address0.x + 4].xyzw );\n"
    "    Temporary1.y = dot( InPosition0.xyzw, VConstFloat[Address0.x + 5].xyzw );\n"
    "    Temporary1.zw = LocalConst0.yx;\n"
    "    if (VConstBool[3]) { Temporary1.xy = -Temporary1.xy; }\n"
    "    OUT[0] = Temporary1;\n"
    "    OUT[1] = InTexCoord0;\n"
    "    OUT[2].xyzw = ((InTexCoord0.xxxx * VConstFloat[239].xyzw) + (LocalConst0.xxxx * float(VConstInt[31].y) * 0.125));\n"
    "    OUT[10] = clamp( InTexCoord0.xyxy, 0.0, 1.0 );\n"
    "    gl_Position = OUT[0];\n"
    "    gl_TexCoord[0] = OUT[1];\n"
    "    gl_TexCoord[5].xyzw = OUT[2].xyzw;\n"
    "    gl_FrontColor = OUT[10];\n"
    "    gl_Position.y *= PositionFix.y;\n"
    "    gl_Position.xy += gl_Position.ww * PositionFix.zw;\n"
    "    gl_Position.z = ((gl_Position.z * 2.0) - gl_Position.w);\n"
    "}\n";

static const char plain[] =
    "uniform vec4 PConstFloat[224];\n"
    "uniform ivec4 PConstInt[16];\n"
    "uniform bool PConstBool[16];\n"
    "uniform sampler2D PSampler0;\n"
    "vec4 IN[32];\n"
    "vec4 Temporary0;\n"
    "vec4 Temporary1;\n"
    "int LoopTemp0;\n"
    "const vec4 LocalConst0 = vec4(0.250000000, -1.00000000, 2.00000000, 9.99999975e-006);\n"
    "void main()\n"
    "{\n"
    "    IN[0] = gl_TexCoord[0];\n"
    "    IN[5] = gl_TexCoord[5];\n"
    "    IN[10] = gl_Color;\n"
    "    Temporary0 = (texture2D( PSampler0, IN[0].rg ).rgba );\n"
    "    Temporary1 = vec4(0.0);\n"
    "    for (LoopTemp0 = 0; LoopTemp0 < PConstInt[2].r; LoopTemp0++)\n"
    "    {\n"
    "        Temporary1.rgb = (Temporary1.rgb + (PConstFloat[LoopTemp0 + 10].rgb * LocalConst0.rrr));\n"
    "    }\n"
    "    Temporary1.a = inversesqrt( max( abs( PConstFloat[223].a ), LocalConst0.a ) );\n"
    "    Temporary0.rgb = ((Temporary0.rgb * Temporary1.aaa) + Temporary1.rgb);\n"
    "    Temporary0.g = (((-IN[5].g + LocalConst0.r) >= 0.0) ? IN[5].g : Temporary0.g);\n"
    "    if (PConstBool[7]) { Temporary0.b = IN[10].r; }\n"
    "    gl_FragData[0].rgb = Temporary0.rgb;\n"
    "    gl_FragData[0].a = ( 1.0 / PConstFloat[222].b );\n"
    "}\n";

static const char lookups[] =
    "#extension GL_ARB_shader_texture_lod : enable\n"
    "#extension GL_EXT_gpu_shader4 : enable\n"
    "uniform vec4 PConstFloat[224];\n"
    "uniform sampler2D PSampler0;\n"
    "uniform sampler2DShadow PSampler1;\n"
    "vec4 IN[32];\n"
    "vec4 Temporary0;\n"
    "void main()\n"
    "{\n"
    "    IN[0] = gl_TexCoord[0];\n"
    "    Temporary0.r = texture2DLod( PSampler0, IN[0].rg, PConstFloat[1].r ).r;\n"
    "    Temporary0.g = shadow2D( PSampler1, vec3( IN[0].rg, 0.25 ) ).r;\n"
    "    Temporary0.b = shadow2D( PSampler1, vec3( IN[0].rg, 0.75 ) ).r;\n"
    "    Temporary0.a = float((int( IN[0].r * 4.0 ) << 5) & 96) / 255.0;\n"
    "    gl_FragData[0] = Temporary0;\n"
    "}\n";

static GLuint shader(GLenum type, const char *text)
{
    char log[2000] = "";
    GLint ok = 0;
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &text, NULL);
    glCompileShader(s);
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) glGetShaderInfoLog(s, sizeof(log), NULL, log), printf("not compiled: %s\n", log);
    return s;
}

static int link(GLuint p)
{
    GLint ok = 0;
    glLinkProgram(p);
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    return ok;
}

static GLint place(GLuint p, const char *file, int number)
{
    char name[64];
    sprintf(name, "%s[%d]", file, number);
    return glGetUniformLocation(p, name);
}

static GLuint program(const char *title, const char *fragment)
{
    static const char *const names[] = {"AttrPosition0", "AttrTexCoord0", "AttrBlendIndices0"};
    static const GLuint places[] = {0, 8, 7};
    GLuint p = glCreateProgram();
    GLint count = 0, found = 0;
    glAttachShader(p, shader(GL_VERTEX_SHADER, vertex));
    glAttachShader(p, shader(GL_FRAGMENT_SHADER, fragment));
    int first = link(p);
    glGetProgramiv(p, GL_ACTIVE_ATTRIBUTES, &count);
    for (int k = 0; k < 3; ++k) found += glGetAttribLocation(p, names[k]) >= 0;
    for (int k = 0; k < 3; ++k) glBindAttribLocation(p, places[k], names[k]);
    int second = link(p);
    printf("%s: linked %d and %d, %d attributes, %d found, now at %d %d %d\n", title, first, second, count, found, glGetAttribLocation(p, names[0]),
           glGetAttribLocation(p, names[1]), glGetAttribLocation(p, names[2]));
    glUseProgram(p);
    glUniform4f(place(p, "VConstFloat", 6), 1, 0, 0, 0);
    glUniform4f(place(p, "VConstFloat", 7), 0, 1, 0, 0);
    glUniform4f(place(p, "VConstFloat", 239), 0, 0.5f, 0, 0);
    glUniform4i(place(p, "VConstInt", 31), 0, 1, 0, 0);
    glUniform4f(glGetUniformLocation(p, "PositionFix"), 0, -1, 0, 0);
    glUniform1i(glGetUniformLocation(p, "PSampler0"), 0);
    glUniform1i(glGetUniformLocation(p, "PSampler1"), 1);
    return p;
}

static void draw(const char *title)
{
    static const GLfloat corners[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
    GLubyte out[4 * 4 * 4];
    glClear(GL_COLOR_BUFFER_BIT);
    glBegin(GL_QUADS);
    for (int k = 0; k < 4; ++k) {
        glVertexAttrib4f(7, 2 / 3.0f, 0, 0, 0);
        glVertexAttrib4f(8, (corners[k][0] + 1) / 2, (corners[k][1] + 1) / 2, 0, 1);
        glVertexAttrib4f(0, corners[k][0], corners[k][1], 0.5f, 1);
    }
    glEnd();
    glReadPixels(0, 0, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE, out);
    for (int y = 0; y < 4; ++y) {
        printf("%s %d:", title, y);
        for (int x = 0; x < 4; ++x) printf(" %d,%d,%d,%d", out[y * 16 + x * 4], out[y * 16 + x * 4 + 1], out[y * 16 + x * 4 + 2], out[y * 16 + x * 4 + 3]);
        printf("\n");
    }
}

static void textures(void)
{
    GLuint t[2];
    GLubyte colors[4 * 4 * 4], small[2 * 2 * 4], one[4] = {250, 250, 250, 250};
    GLfloat depths[4] = {0.5f, 0.5f, 1, 0};
    for (int k = 0; k < 64; ++k) colors[k] = (GLubyte)(k * 3);
    for (int k = 0; k < 16; ++k) small[k] = 100;
    glGenTextures(2, t);
    glBindTexture(GL_TEXTURE_2D, t[0]);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, colors);
    glTexImage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, small);
    glTexImage2D(GL_TEXTURE_2D, 2, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, one);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, t[1]);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, 2, 2, 0, GL_DEPTH_COMPONENT, GL_FLOAT, depths);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_R_TO_TEXTURE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
    glActiveTexture(GL_TEXTURE0);
}

int main(void)
{
    if (!offscreen_open(4, 4, 0, 0)) return 1;
    textures();
    GLuint p = program("registers", plain);
    glUniform4i(place(p, "PConstInt", 2), 3, 0, 1, 0);
    for (int k = 0; k < 4; ++k) glUniform4f(place(p, "PConstFloat", 10 + k), 0.1f * k, 0.2f, 0.05f * k, 9);
    glUniform4f(place(p, "PConstFloat", 222), 0, 0, 4, 0);
    glUniform4f(place(p, "PConstFloat", 223), 0, 0, 0, -4);
    draw("registers");
    glUniform1i(place(p, "PConstBool", 7), 1);
    glUniform1i(place(p, "VConstBool", 3), 1);
    draw("switched");
    p = program("lookups", lookups);
    draw("level 0");
    glUniform4f(place(p, "PConstFloat", 1), 1, 0, 0, 0);
    draw("level 1");
    glUniform4f(place(p, "PConstFloat", 1), 2, 0, 0, 0);
    draw("level 2");
    printf("error %x\n", glGetError());
    offscreen_close();
    return 0;
}
