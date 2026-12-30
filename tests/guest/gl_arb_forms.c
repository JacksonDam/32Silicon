#define GL_SILENCE_DEPRECATION
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <stdio.h>
#include <string.h>

#define VP "!!ARBvp1.0\n"
#define FP "!!ARBfp1.0\n"
#define PLACE "MOV result.position, vertex.position;\n"
#define NV2 "OPTION NV_fragment_program2;\n"
#define COMPARE FP "OPTION ARB_fragment_program_shadow;\n" NV2 "PARAM c = {0.25, 0.375, 0.125, 0};\nTEMP r;\n"
#define PLACED "MAD r, c.xyyy, c.yxxx, c.xyyy;\n"
#define LOOK "TXL result.color, r, texture[1], SHADOW2D;\nEND"

static const struct {
    const char *label, *text;
} cases[] = {
    {"mask in any order", FP "TEMP r;\nMOV r, 9;\nMOV r.zx, {1, 2, 3, 4};\nMOV result.color, r;\nEND"},
    {"mask twice the same", FP "TEMP r;\nMOV r.xx, 1;\nMOV result.color, r;\nEND"},
    {"carriage returns", "!!ARBfp1.0\r# note\rTEMP r;\r# note\rMOV r, {1, 2, 3, 4};\rMOV result.color, r.wzyx;\rEND\r"},
    {"names", FP "TEMP $a, b__c, d$, main;\nMOV $a, 1;\nMOV b__c, 2;\nMOV d$, 3;\nMOV main, 4;\nMOV r.x, $a;\nEND"},
    {"more names", FP "TEMP $a, b__c, d$, main, r;\nMOV $a, 1;\nMOV b__c, 2;\nMOV d$, 3;\nMOV main, 4;\nMOV r.x, $a;\n"
                   "MOV r.y, b__c;\nMOV r.z, d$;\nMOV r.w, main;\nMOV result.color, r;\nEND"},
    {"coordinate past the last", VP PLACE "MOV result.texcoord[8], 7;\nMOV result.texcoord[0], {1, 2, 3, 4};\nEND"},
    {"texture matrix 8", VP PLACE "MOV result.texcoord[0], state.matrix.texture[8].row[1];\nEND"},
    {"half vector", VP PLACE "MOV result.texcoord[0], state.light[0].half;\nEND"},
    {"light product", VP PLACE "MOV result.texcoord[0], state.lightprod[0].specular;\nEND"},
    {"eye plane", VP PLACE "MOV result.texcoord[0], state.texgen[1].eye.t;\nEND"},
    {"object plane", VP PLACE "MOV result.texcoord[0], state.texgen[1].object.q;\nEND"},
    {"point attenuation", VP PLACE "MOV result.texcoord[0], state.point.attenuation;\nEND"},
    {"small level", FP NV2 "TXL result.color, {0.5, 0, 0, 1}, texture[0], 1D;\nEND"},
    {"comparing in 1D", FP "OPTION ARB_fragment_program_shadow;\nTEX result.color, {0.5, 0, 0.25, 1}, texture[1], SHADOW1D;\nEND"},
    {"comparing in 2D", COMPARE "MOV r, c;\n" LOOK},
    {"no depth to compare with", COMPARE "MOV r, c;\nTXL result.color, r.xyyy, texture[1], SHADOW2D;\nEND"},
    {"one component of four", COMPARE "TEMP d;\nMOV r, c;\nTXL d.y, r.xyyy, texture[1], SHADOW2D;\nMOV result.color, d.y;\nEND"},
    {"none after a sum", COMPARE PLACED LOOK},
    {"a depth put in", COMPARE PLACED "MOV r.z, c;\n" LOOK},
    {"a depth put in by a branch", COMPARE PLACED "MOVC r.w, c.z;\nIF GT.w;\nMOV r.z, c;\nENDIF;\n" LOOK},
    {"array of temporaries", FP "TEMP t[3];\nMOV t[0], 1;\nMOV t[2].xy, 5;\nMOV t[2].zw, 6;\nADD result.color, t[2], t[0];\nEND"},
    {"reflection", FP NV2 "TEMP r;\nRFL r.xyz, {0, 2, 0, 0}, {1, 1, 0, 0};\nMOV r.w, 1;\nMOV result.color, r;\nEND"},
    {"plane transform", FP NV2 "X2D result.color, {1, 2, 0, 0}, {3, 4, 0, 0}, {1, 10, 100, 1000};\nEND"},
    {"divide", FP NV2 "DIV result.color, {1, 2, 3, 4}, {2}.x;\nEND"},
    {"address sum", VP "OPTION NV_vertex_program2;\nPARAM p[7] = { {0}, {1}, {2}, {3}, {4}, {5}, {6} };\nADDRESS A;\nTEMP r;\n"
                    "ARL A, {1, 2, 3, 4};\nARA A, A;\nMOV r, 0;\nMOV r.x, p[A.x].x;\nMOV r.y, p[A.y].x;\n" PLACE
                    "MOV result.texcoord[0], r;\nEND"},
    {"unknown option", FP "OPTION ARB_fog_cubic;\nMOV result.color, 1;\nEND"},
    {"two fogs", FP "OPTION ARB_fog_linear;\nOPTION ARB_fog_exp;\nMOV result.color, 1;\nEND"},
    {"shadow without its option", FP "TEX result.color, 0, texture[0], SHADOW2D;\nEND"},
    {"buffers without their option", FP "MOV result.color[1], 1;\nEND"},
    {"branch without its option", FP "MOVC result.color, 1;\nEND"},
    {"sine in a vertex program", VP PLACE "SIN result.color, 1;\nEND"},
    {"no semicolon", FP "MOV result.color, 1\nEND"},
    {"no end", "!!ARBfp1.0\r# note\rMOV result.color, 1;\r"},
    {"name of nothing", FP "MOV result.color, light;\nEND"},
    {"attribute out of range", VP PLACE "MOV result.color, vertex.attrib[16];\nEND"},
};

int main(void)
{
    CGLPixelFormatAttribute attributes[] = {kCGLPFAAccelerated, kCGLPFAColorSize, 24, kCGLPFAAlphaSize, 8, 0};
    CGLPixelFormatObj format;
    GLint screens;
    CGLChoosePixelFormat(attributes, &format, &screens);
    CGLContextObj ctx;
    CGLCreateContext(format, NULL, &ctx);
    CGLSetCurrentContext(ctx);
    GLuint fbo, color, textures[3], programs[4];
    glGenFramebuffersEXT(1, &fbo);
    glGenRenderbuffersEXT(1, &color);
    glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, color);
    glRenderbufferStorageEXT(GL_RENDERBUFFER_EXT, GL_RGBA32F_ARB, 4, 4);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fbo);
    glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_RENDERBUFFER_EXT, color);
    glClampColorARB(GL_CLAMP_VERTEX_COLOR_ARB, GL_FALSE);
    glClampColorARB(GL_CLAMP_FRAGMENT_COLOR_ARB, GL_FALSE);
    glViewport(0, 0, 4, 4);

    static const float specular[] = {0.5f, 0.25f, 1, 0.75f}, towards[] = {0, 0, 1, 0}, attenuation[] = {1.5f, 0.25f, 0.5f};
    glLightfv(GL_LIGHT0, GL_SPECULAR, specular);
    glLightfv(GL_LIGHT0, GL_POSITION, towards);
    glMaterialfv(GL_FRONT_AND_BACK, GL_SPECULAR, specular);
    glPointParameterfv(GL_POINT_DISTANCE_ATTENUATION, attenuation);
    glActiveTexture(GL_TEXTURE1);
    static const float eye[] = {1, 2, 3, 4}, object[] = {5, 6, 7, 8};
    glTexGenfv(GL_T, GL_EYE_PLANE, eye);
    glTexGenfv(GL_Q, GL_OBJECT_PLANE, object);
    glGenTextures(3, textures);
    static const float depths[] = {0.5f, 0.5f};
    glBindTexture(GL_TEXTURE_1D, textures[1]);
    glTexParameteri(GL_TEXTURE_1D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_1D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_1D, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_R_TO_TEXTURE);
    glTexImage1D(GL_TEXTURE_1D, 0, GL_DEPTH_COMPONENT24, 2, 0, GL_DEPTH_COMPONENT, GL_FLOAT, depths);
    glBindTexture(GL_TEXTURE_2D, textures[2]);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_R_TO_TEXTURE);
    static const float neighbours[] = {0.5f, 0.625f, 0.75f, 0.875f};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, 2, 2, 0, GL_DEPTH_COMPONENT, GL_FLOAT, neighbours);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_1D, textures[0]);
    glTexParameteri(GL_TEXTURE_1D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
    static const unsigned char large[] = {255, 0, 0, 255, 255, 0, 0, 255}, small[] = {0, 255, 0, 255};
    glTexImage1D(GL_TEXTURE_1D, 0, GL_RGBA8, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, large);
    glTexImage1D(GL_TEXTURE_1D, 1, GL_RGBA8, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, small);

    glGenProgramsARB(4, programs);
    static const char plain_vertex[] = VP PLACE "END", plain_fragment[] = FP "MOV result.color, fragment.texcoord[0];\nEND";
    glBindProgramARB(GL_VERTEX_PROGRAM_ARB, programs[0]);
    glProgramStringARB(GL_VERTEX_PROGRAM_ARB, GL_PROGRAM_FORMAT_ASCII_ARB, sizeof(plain_vertex) - 1, plain_vertex);
    glBindProgramARB(GL_FRAGMENT_PROGRAM_ARB, programs[1]);
    glProgramStringARB(GL_FRAGMENT_PROGRAM_ARB, GL_PROGRAM_FORMAT_ASCII_ARB, sizeof(plain_fragment) - 1, plain_fragment);
    glEnable(GL_VERTEX_PROGRAM_ARB);
    glEnable(GL_FRAGMENT_PROGRAM_ARB);
    for (unsigned k = 0; k < sizeof(cases) / sizeof(cases[0]); ++k) {
        int vertex = !strncmp(cases[k].text, VP, 10);
        glBindProgramARB(GL_VERTEX_PROGRAM_ARB, programs[vertex ? 2 : 0]);
        glBindProgramARB(GL_FRAGMENT_PROGRAM_ARB, programs[vertex ? 1 : 3]);
        glProgramStringARB(vertex ? GL_VERTEX_PROGRAM_ARB : GL_FRAGMENT_PROGRAM_ARB, GL_PROGRAM_FORMAT_ASCII_ARB,
                           (GLsizei)strlen(cases[k].text), cases[k].text);
        if (glGetError()) {
            printf("%s: %s\n", cases[k].label, glGetString(GL_PROGRAM_ERROR_STRING_ARB));
            continue;
        }
        glBegin(GL_TRIANGLE_STRIP);
        glVertex2f(-1, -1);
        glVertex2f(1, -1);
        glVertex2f(-1, 1);
        glVertex2f(1, 1);
        glEnd();
        float p[4] = {0};
        glReadPixels(2, 2, 1, 1, GL_RGBA, GL_FLOAT, p);
        printf("%s: %.3f %.3f %.3f %.3f\n", cases[k].label, p[0], p[1], p[2], p[3]);
    }
    printf("error %x\n", glGetError());
    return 0;
}
