// sdk: 10.6
// Shaders as the eON games write them for the core profile. Expected output is the program built natively for arm64.
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define GET(name) *(void **)&name = dlsym(RTLD_DEFAULT, "gl" #name)
static void (*GenVertexArrays)(GLsizei, GLuint *), (*BindVertexArray)(GLuint), (*UniformBlockBinding)(GLuint, GLuint, GLuint);
static void (*BindBufferBase)(GLenum, GLuint, GLuint), (*DrawBuffers)(GLsizei, const GLenum *);
static GLuint (*GetUniformBlockIndex)(GLuint, const GLchar *);
#define ZERO "vec4(0.0),vec4(0.0),vec4(0.0),vec4(0.0),vec4(0.0),vec4(0.0),vec4(0.0),vec4(0.0),vec4(0.0),vec4(0.0)"

static const char vertex_blocks[] =
    "#version 150\n"
    "in vec4 eON_AttrPosition0;\nin vec4 eON_AttrColor0;\nin vec4 eON_AttrTexCoord0;\n"
    "out vec4 eON_Varyings[10] = vec4[10](" ZERO ");\n"
    "out float eON_VaryingFog = 0.0;\n"
    "layout(std140) uniform AsmVertexFloat {\nvec4 VConstFloat[8];\n};\n"
    "layout(std140) uniform AsmVertexInt {\nivec4 VConstInt[2];\n};\n"
    "layout(std140) uniform AsmVertexBool {\nbool VConstBool[2];\n};\n"
    "uniform vec4 PositionFix;\nuniform vec4 ClipPlanes[1];\n";
static const char vertex_main[] =
    "out float gl_ClipDistance[1];\n"
    "ivec4 Address0;\nvec4 OUT[3];\nvec4 Temporary0;\nvec4 Temporary1;\nint Loop0;\nint LoopTemp0;\nvec4 InstrHelpTemp;\n"
    "const vec4 LocalConst7 = vec4(0.500000000, 2.000000000, -1.000000000, 0.000000000);\n"
    "void LabelFunction0();\n"
    "void main()\n{\n"
    "Address0.x = int(floor(eON_AttrTexCoord0.z + 0.5));\n"
    "Temporary0 = eON_AttrPosition0 * LocalConst7.yyxx + LocalConst7.zzww;\n"
    "Temporary0.w = 1.0;\n"
    "Temporary1 = VConstFloat[ Address0.x + 1 ];\n"
    "for( Loop0 = 0, LoopTemp0 = VConstInt[0].y; Loop0 < VConstInt[0].x; ++Loop0, LoopTemp0 += VConstInt[0].z ) {\n"
    "Temporary1.rgb = Temporary1.rgb + VConstFloat[ LoopTemp0 + 4 ].rgb;\nif( Temporary1.r > 10.0 ) break;\n}\n"
    "if( VConstBool[1] ) {\nLabelFunction0();\n}\n"
    "if( !VConstBool[0] ) {\nTemporary1.a = (1.0-Temporary1.a);\n}\n"
    "OUT[0] = Temporary0;\nOUT[1] = Temporary1;\nOUT[2].rg = eON_AttrTexCoord0.rg;\n"
    "gl_Position = OUT[0];\neON_Varyings[0].rg = OUT[2].rg;\neON_Varyings[8] = clamp( OUT[1], 0.0, 1.0 );\n"
    "eON_VaryingFog = clamp( ( VConstFloat[0].y - gl_Position.z ) * VConstFloat[0].z, 0.0, 1.0 );\n"
    "gl_ClipDistance[0] = dot( ClipPlanes[0], gl_Position );\n"
    "gl_Position.y = -gl_Position.y;\ngl_Position.xy += gl_Position.ww * PositionFix.zw;\n"
    "gl_Position.z = gl_Position.z * 2.0 - gl_Position.w;\n}\n"
    "void LabelFunction0()\n{\nTemporary1.gb = Temporary1.bg;\n}\n";
static const char fragment[] =
    "#version 150\n"
    "#extension GL_ARB_shader_texture_lod : enable\n"
    "in vec4 eON_Varyings[10];\nin float eON_VaryingFog;\n"
    "uniform float AlphaRef;\nvec4 VPos;\n"
    "layout(std140) uniform AsmPixelFloat {\nvec4 PConstFloat[4];\n};\n"
    "layout(std140) uniform AsmPixelOnly {\nvec4 BumpEnvMatrix;\nfloat LuminanceScale;\nfloat LuminanceOffset;\n};\n"
    "struct FogParameters {\nvec4 color;\nfloat density;\nfloat start;\nfloat end;\nfloat scale;\n};\n"
    "layout(std140) uniform Fog {\nFogParameters GlFog;\n};\n"
    "uniform sampler2D PSampler0;\nuniform samplerCube PSampler1;\nuniform sampler2DShadow PSampler2;\nuniform sampler3D PSampler3;\n"
    "out vec4 FragData[gl_MaxDrawBuffers];\n"
    "vec4 Texture0 = eON_Varyings[0];\nvec4 IN[13];\nvec4 Temporary0;\nvec4 Temporary1;\nvec4 Temporary2;\nvec4 InstrHelpTemp;\n"
    "const vec4 LocalConst3 = vec4(0.250000000, 1.000000000, 0.000000000, 2.000000000);\n"
    "void main()\n{\n"
    "VPos.rg = floor( gl_FragCoord.rg );\n"
    "IN[0] = eON_Varyings[0];\nIN[1] = eON_Varyings[8];\nIN[2] = vec4(eON_VaryingFog, 0.0, 0.0, 0.0);\n"
    "Temporary0 = vec4( texture( PSampler0, IN[0].rg ) );\n"
    "Temporary1 = vec4( texture( PSampler1, vec3(IN[0].rg - 0.5, 1.0) ).rgb, 1.0 );\n"
    "Temporary2 = vec4( textureLod( PSampler0, IN[0].rg, 0.0 ) );\n"
    "Temporary2.r = vec4( textureProj( PSampler2, vec4(IN[0].rg, 0.5, 1.0) ) ).r;\n"
    "Temporary2.g = texture( PSampler3, vec3(IN[0].rg, 0.5) ).g;\n"
    "InstrHelpTemp = vec4( dot( Temporary0.rgb, PConstFloat[1].rgb ) );\n"
    "Temporary1.a = InstrHelpTemp.a;\n"
    "Temporary0.rgb = (2.0*(Temporary0.rgb-0.5)) * LuminanceScale + LuminanceOffset + BumpEnvMatrix.rgb;\n"
    "Temporary0 = mix( Temporary0, IN[1], LocalConst3.x );\n"
    "Temporary0.a = (vec4(gl_FrontFacing?-1.0:1.0)).a < 0.0 ? 0.8 : 0.4;\n"
    "if( VPos.x == 0.0 ) discard;\n"
    "FragData[0] = Temporary0;\nFragData[1] = vec4( Temporary1.rgb, 1.0 );\nFragData[2] = vec4( Temporary2.rg, Temporary1.a, 1.0 );\n"
    "if( FragData[0].a <= AlphaRef ) discard;\n"
    "float fogFactor = clamp( ( GlFog.end - IN[2].x ) * GlFog.scale, 0.0, 1.0 );\n"
    "FragData[0].rgb = mix( GlFog.color.rgb, FragData[0].rgb, clamp( fogFactor, 0.0, 1.0 ) );\n}\n";
static const char fixed_vertex[] =
    "#version 150\n// Fixed function vertex shader for eON\n"
    "in vec4 eON_AttrPosition0;\nin vec4 eON_AttrColor0;\nin vec4 eON_AttrTexCoord0;\n"
    "layout(std140) uniform FixedPipelineVertex {\nmat4 ModelViewProjectionMatrix;\nmat4 TextureMatrix[2];\n};\n"
    "uniform vec4 PositionFix;\n"
    "out vec4 eON_Varyings[10] = vec4[10](" ZERO ");\nout float eON_VaryingFog = 0.0;\n"
    "void main( void )\n{\ngl_Position = ModelViewProjectionMatrix * eON_AttrPosition0;\n"
    "gl_Position.y = -gl_Position.y;\ngl_Position.xy += gl_Position.ww * PositionFix.zw;\n"
    "gl_Position.z = gl_Position.z * 2.0 - gl_Position.w;\n"
    "eON_Varyings[8] = eON_AttrColor0.bgra;\neON_Varyings[9] = vec4( 0.0 );\n"
    "eON_Varyings[1] = TextureMatrix[1] * vec4( eON_AttrTexCoord0.xy, 1.0, 1.0 );\n}\n";
static const char fixed_fragment[] =
    "#version 150\n// Fixed function fragment shader for eON\n"
    "in vec4 eON_Varyings[10];\nin float eON_VaryingFog;\nuniform sampler2D PSampler0;\n"
    "layout(std140) uniform FixedPipelinePixelOnly {\nvec4 TextureStageConstant[2];\nvec4 TextureFactor;\n};\n"
    "uniform float AlphaRef;\nout vec4 FragColor;\n"
    "void main( void )\n{\n// Required texture samples\nvec4 texSample0 = texture( PSampler0, ( eON_Varyings[1].rg / eON_Varyings[1].a ) );\n"
    "vec4 StageArg1;\nvec4 StageArg2;\nvec4 currentRegister = eON_Varyings[8];\n"
    "// Texture stage 0\nStageArg1.rgb = texSample0.rgb;\nStageArg2.rgb = currentRegister.rgb;\n"
    "currentRegister.rgb = 2.0 * StageArg1.rgb * StageArg2.rgb;\nStageArg1.a = TextureFactor.a;\nStageArg2.a = TextureStageConstant[1].a;\n"
    "currentRegister.a = StageArg1.a * StageArg2.a;\n"
    "currentRegister.rgb += eON_Varyings[9].rgb;\nif( currentRegister.a < AlphaRef ) discard;\nFragColor = currentRegister;\n}\n";

static GLuint program(const char *label, const char *first, const char *second, const char *fs)
{
    const char *vs[] = {first, second};
    GLuint p = glCreateProgram(), v = glCreateShader(GL_VERTEX_SHADER), f = glCreateShader(GL_FRAGMENT_SHADER);
    GLint a = 0, b = 0, l = 0;
    char log[300];
    glShaderSource(v, second ? 2 : 1, vs, NULL);
    glCompileShader(v);
    glGetShaderiv(v, GL_COMPILE_STATUS, &a);
    glShaderSource(f, 1, &fs, NULL);
    glCompileShader(f);
    glGetShaderiv(f, GL_COMPILE_STATUS, &b);
    glAttachShader(p, v);
    glAttachShader(p, f);
    glBindAttribLocation(p, 0, "eON_AttrPosition0");
    glBindAttribLocation(p, 1, "eON_AttrColor0");
    glBindAttribLocation(p, 2, "eON_AttrTexCoord0");
    glLinkProgram(p);
    glGetProgramiv(p, GL_LINK_STATUS, &l);
    printf("%s: compiled %d %d linked %d\n", label, a, b, l);
    if (!a) glGetShaderInfoLog(v, sizeof(log), NULL, log), puts(log);
    if (!b) glGetShaderInfoLog(f, sizeof(log), NULL, log), puts(log);
    if (a && b && !l) glGetProgramInfoLog(p, sizeof(log), NULL, log), puts(log);
    glUseProgram(p);
    return p;
}

static void block(GLuint p, const char *name, int point, const void *data, int size)
{
    GLuint b, index = GetUniformBlockIndex(p, name);
    glGenBuffers(1, &b);
    BindBufferBase(0x8A11, point, b);
    glBufferData(0x8A11, size, data, GL_STATIC_DRAW);
    UniformBlockBinding(p, index, point);
    printf("  %s %s\n", name, index == 0xffffffffu ? "missing" : "found");
}

static void pixels(int targets)
{
    static const int places[][2] = {{0, 4}, {4, 4}, {13, 2}, {7, 14}};
    for (int t = 0; t < targets; ++t) {
        glReadBuffer(GL_COLOR_ATTACHMENT0_EXT + t);
        printf("  target %d:", t);
        for (int k = 0; k < 4; ++k) {
            unsigned char q[4];
            glReadPixels(places[k][0], places[k][1], 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, q);
            for (int c = 0; c < 4; ++c) printf(" %d", (q[c] + 2) / 5);
            printf(k < 3 ? "," : "\n");
        }
    }
    printf("  error %x\n", glGetError());
}

static void texture(int unit, GLenum target, GLenum filter)
{
    GLuint t;
    unsigned char data[4 * 4 * 4 * 4];
    for (int k = 0; k < (int)sizeof(data); ++k) data[k] = (unsigned char)(k * 37 + 20 * unit);
    glGenTextures(1, &t);
    glActiveTexture(GL_TEXTURE0 + unit);
    glBindTexture(target, t);
    glTexParameteri(target, GL_TEXTURE_MIN_FILTER, filter);
    glTexParameteri(target, GL_TEXTURE_MAG_FILTER, filter);
    glTexParameteri(target, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(target, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    if (target == GL_TEXTURE_CUBE_MAP)
        for (int f = 0; f < 6; ++f) glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + f, 0, GL_RGBA8, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, data);
    else if (target == GL_TEXTURE_3D) glTexImage3D(target, 0, GL_RGBA8, 4, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, data);
    else if (unit == 2) {
        float depth[16];
        for (int k = 0; k < 16; ++k) depth[k] = k % 3 ? 0.9f : 0.1f;
        glTexImage2D(target, 0, GL_DEPTH_COMPONENT24, 4, 4, 0, GL_DEPTH_COMPONENT, GL_FLOAT, depth);
        glTexParameteri(target, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_R_TO_TEXTURE);
        glTexParameteri(target, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
    } else glTexImage2D(target, 0, GL_RGBA8, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, data);
}

int main(void)
{
    CGLPixelFormatAttribute wanted[] = {99, 0x3200, kCGLPFAAccelerated, 0};
    static const GLenum targets[] = {GL_COLOR_ATTACHMENT0_EXT, GL_COLOR_ATTACHMENT1_EXT, GL_COLOR_ATTACHMENT2_EXT};
    static const float corners[] = {0, 0, 0.4f, 1,  0, 0, 1, 1,  0, 0, 1, 0,     1, 0, 0.4f, 1,  0, 1, 0, 1,  1, 0, 1, 0,
                                    0, 1, 0.4f, 1,  1, 0, 0, 1,  0, 1, 1, 0,     1, 1, 0.4f, 1,  1, 1, 0, 1,  1, 1, 1, 0};
    static const float vf[32] = {0, 1, 1.5f, 0,  0, 0, 0, 0,  0.1f, 0.3f, 0.2f, 0.25f,  0, 0, 0, 0,  0.2f, 0.1f, 0, 0,  0.1f, 0.2f, 0.3f, 0};
    static const int vi[8] = {2, 0, 1, 0}, vb[8] = {0, 0, 0, 0, 1};
    static const float pf[16] = {0, 0, 0, 0, 0.3f, 0.5f, 0.2f}, only[8] = {0.1f, 0.05f, 0.2f, 0, 0.5f, 0.25f};
    static const float fog[8] = {0.9f, 0.1f, 0.2f, 1, 0, 0, 1, 1.25f};
    static const float fixed[48] = {2, 0, 0, 0,  0, 2, 0, 0,  0, 0, 0.5f, 0,  -1, -1, 0, 1,  1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, 0, 0, 1,
                                    0.5f, 0, 0, 0,  0, 0.5f, 0, 0,  0, 0, 0, 0,  0.25f, 0, 0, 1};
    static const float stage[12] = {0, 0, 0, 0, 0, 0, 0, 0.9f, 0, 0, 0, 0.8f};
    CGLPixelFormatObj format = NULL;
    CGLContextObj made = NULL;
    GLint n = 0;
    GLuint t[3], target, array, buffer, p;
    GET(GenVertexArrays); GET(BindVertexArray); GET(UniformBlockBinding); GET(BindBufferBase); GET(DrawBuffers); GET(GetUniformBlockIndex);
    if (CGLChoosePixelFormat(wanted, &format, &n) || !format || CGLCreateContext(format, NULL, &made)) return 1;
    CGLSetCurrentContext(made);
    GenVertexArrays(1, &array);
    BindVertexArray(array);
    glGenFramebuffersEXT(1, &target);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, target);
    glGenTextures(3, t);
    for (int k = 0; k < 3; ++k) {
        glBindTexture(GL_TEXTURE_2D, t[k]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, targets[k], GL_TEXTURE_2D, t[k], 0);
    }
    DrawBuffers(3, targets);
    glViewport(0, 0, 16, 16);
    glClearColor(0.2f, 0.2f, 0.2f, 0.2f);
    glClear(GL_COLOR_BUFFER_BIT);
    texture(0, GL_TEXTURE_2D, GL_NEAREST);
    texture(1, GL_TEXTURE_CUBE_MAP, GL_NEAREST);
    texture(2, GL_TEXTURE_2D, GL_NEAREST);
    texture(3, GL_TEXTURE_3D, GL_NEAREST);
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    glBufferData(GL_ARRAY_BUFFER, sizeof(corners), corners, GL_STATIC_DRAW);
    for (int k = 0; k < 3; ++k) {
        glEnableVertexAttribArray(k);
        glVertexAttribPointer(k, 4, GL_FLOAT, 0, 48, (char *)NULL + 16 * k);
    }

    p = program("translated", vertex_blocks, vertex_main, fragment);
    block(p, "AsmVertexFloat", 0, vf, sizeof(vf));
    block(p, "AsmVertexInt", 1, vi, sizeof(vi));
    block(p, "AsmVertexBool", 2, vb, sizeof(vb));
    block(p, "AsmPixelFloat", 3, pf, sizeof(pf));
    block(p, "AsmPixelOnly", 4, only, sizeof(only));
    block(p, "Fog", 5, fog, sizeof(fog));
    for (int k = 0; k < 4; ++k) {
        char name[] = "PSampler0";
        name[8] = (char)('0' + k);
        glUniform1i(glGetUniformLocation(p, name), k);
    }
    glUniform4f(glGetUniformLocation(p, "PositionFix"), 0, 0, 0.01f, -0.01f);
    glUniform4f(glGetUniformLocation(p, "ClipPlanes[0]"), -1, 0, 0, 0.5f);
    glUniform1f(glGetUniformLocation(p, "AlphaRef"), 0.2f);
    glEnable(0x3000);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    pixels(3);
    glDisable(0x3000);

    p = program("fixed function", fixed_vertex, NULL, fixed_fragment);
    block(p, "FixedPipelineVertex", 0, fixed, sizeof(fixed));
    block(p, "FixedPipelinePixelOnly", 1, stage, sizeof(stage));
    glUniform1i(glGetUniformLocation(p, "PSampler0"), 0);
    glUniform1f(glGetUniformLocation(p, "AlphaRef"), 0.5f);
    glUniform4f(glGetUniformLocation(p, "PositionFix"), 0, 0, 0, 0);
    DrawBuffers(1, targets);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    pixels(1);
    return 0;
}
