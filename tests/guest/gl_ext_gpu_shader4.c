#define GL_SILENCE_DEPRECATION
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <stdio.h>
#include <string.h>

// The texture functions that EXT_gpu_shader4 adds to GLSL 1.20, and that they are there only when a shader asks for them.
// t is 16 x 16 with five levels, red 10 30 50 70 90 and green x * 16, blue y * 16. r is a rectangle of the same kind, d a depth texture.
static const char *const calls[] = {
    "texture2DGrad(t, c, vec2(0.0625, 0), vec2(0, 0.0625))",
    "texture2DGrad(t, c, vec2(0.125, 0), vec2(0, 0.125))",
    "texture2DGrad(t, c, vec2(0.25, 0), vec2(0, 0.25))",
    "texture2DProjGrad(t, vec3(c * 2.0, 2.0), vec2(0.125, 0), vec2(0, 0.125))",
    "texture2DGradOffset(t, c, vec2(0.0625, 0), vec2(0, 0.0625), ivec2(1, 2))",
    "texture2DLod(t, c, 2.0)",
    "texture2DLodOffset(t, c, 0.0, ivec2(2, 1))",
    "texture2DOffset(t, c, ivec2(3, -1))",
    "texture2DProjOffset(t, vec4(c * 4.0, 0.0, 4.0), ivec2(-2, 1))",
    "texelFetch2D(t, ivec2(3, 9), 0)",
    "texelFetch2D(t, ivec2(1, 1), 3)",
    "texelFetch2DOffset(t, ivec2(3, 9), 0, ivec2(1, -1))",
    "vec4(vec2(textureSize2D(t, 1)) / 255.0, vec2(textureSize2D(t, 3)) / 255.0)",
    "texelFetch2DRect(r, ivec2(5, 6))",
    "texture2DRectOffset(r, vec2(4.5, 4.5), ivec2(1, 2))",
    "texture2DRectGrad(r, vec2(7.5, 2.5), vec2(1, 0), vec2(0, 1))",
    "shadow2DOffset(d, vec3(c, 0.5), ivec2(-4, 0))",
    "shadow2DOffset(d, vec3(c, 0.5), ivec2(4, 0))",
    "shadow2DLodOffset(d, vec3(c, 0.5), 0.0, ivec2(4, 0))",
    "vec4(float(13 % 8) / 255.0, float((9 >> 1) ^ 3) / 255.0, 0, 1)",
};

static GLuint program_for(const char *head, const char *call, int *ok)
{
    char text[1200];
    const char *source = text;
    snprintf(text, sizeof(text), "#version 120\n%s#extension GL_ARB_texture_rectangle : enable\n"
             "uniform sampler2D t;\nuniform sampler2DRect r;\nuniform sampler2DShadow d;\nvarying vec2 c;\n"
             "void main()\n{\n    gl_FragColor = %s;\n}\n", head, call);
    GLuint vertex = glCreateShader(GL_VERTEX_SHADER), fragment = glCreateShader(GL_FRAGMENT_SHADER), program = glCreateProgram();
    const char *v = "varying vec2 c;\nvoid main() { c = gl_MultiTexCoord0.xy; gl_Position = gl_Vertex; }\n";
    glShaderSource(vertex, 1, &v, NULL);
    glCompileShader(vertex);
    glShaderSource(fragment, 1, &source, NULL);
    glCompileShader(fragment);
    glGetShaderiv(fragment, GL_COMPILE_STATUS, ok);
    glAttachShader(program, vertex);
    glAttachShader(program, fragment);
    glLinkProgram(program);
    if (*ok) glGetProgramiv(program, GL_LINK_STATUS, ok);
    return program;
}

int main(void)
{
    CGLPixelFormatAttribute attributes[] = {kCGLPFAAccelerated, kCGLPFAColorSize, 24, kCGLPFAAlphaSize, 8, 0};
    CGLPixelFormatObj format;
    CGLContextObj ctx;
    GLint screens;
    CGLChoosePixelFormat(attributes, &format, &screens);
    CGLCreateContext(format, NULL, &ctx);
    CGLSetCurrentContext(ctx);
    GLuint fbo, color, textures[3];
    glGenFramebuffersEXT(1, &fbo);
    glGenRenderbuffersEXT(1, &color);
    glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, color);
    glRenderbufferStorageEXT(GL_RENDERBUFFER_EXT, GL_RGBA8, 4, 4);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fbo);
    glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_RENDERBUFFER_EXT, color);
    glViewport(0, 0, 4, 4);

    static unsigned char texels[16 * 16 * 4];
    static float depths[16 * 16];
    glGenTextures(3, textures);
    for (int target = 0; target < 2; ++target) {
        GLenum kind = target ? GL_TEXTURE_RECTANGLE_ARB : GL_TEXTURE_2D;
        glActiveTexture(GL_TEXTURE0 + target);
        glBindTexture(kind, textures[target]);
        glTexParameteri(kind, GL_TEXTURE_MIN_FILTER, target ? GL_NEAREST : GL_NEAREST_MIPMAP_NEAREST);
        glTexParameteri(kind, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        for (int level = 0, size = 16; size && !(target && level); ++level, size /= 2) {
            for (int k = 0; k < size * size; ++k) {
                texels[4 * k] = (unsigned char)(0x10 + 0x20 * level + 8 * target);
                texels[4 * k + 1] = (unsigned char)(k % size * 16);
                texels[4 * k + 2] = (unsigned char)(k / size * 16);
                texels[4 * k + 3] = 0xff;
            }
            glTexImage2D(kind, level, GL_RGBA8, size, size, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
        }
    }
    for (int k = 0; k < 256; ++k) depths[k] = k % 16 < 8 ? 0.25f : 0.75f;
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, textures[2]);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_R_TO_TEXTURE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, 16, 16, 0, GL_DEPTH_COMPONENT, GL_FLOAT, depths);

    for (size_t k = 0; k < sizeof(calls) / sizeof(calls[0]); ++k) {
        int ok;
        unsigned char p[4] = {0};
        GLuint program = program_for("#extension GL_EXT_gpu_shader4 : enable\n", calls[k], &ok);
        if (ok) {
            glUseProgram(program);
            glUniform1i(glGetUniformLocation(program, "t"), 0);
            glUniform1i(glGetUniformLocation(program, "r"), 1);
            glUniform1i(glGetUniformLocation(program, "d"), 2);
            glBegin(GL_QUADS);
            for (int i = 0; i < 4; ++i) {
                glMultiTexCoord2f(GL_TEXTURE0, 0.53f, 0.28f);
                glVertex2f(i == 0 || i == 3 ? -1 : 1, i < 2 ? -1 : 1);
            }
            glEnd();
            glReadPixels(1, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
            glUseProgram(0);
        }
        printf("%s: %s %02x %02x %02x %02x\n", calls[k], ok ? "ok" : "refused", p[0], p[1], p[2], p[3]);
    }
    int ok;
    program_for("", calls[0], &ok);
    printf("without the extension: %s\n", ok ? "ok" : "refused");
    program_for("#extension all : warn\n", calls[0], &ok);
    printf("with all extensions: %s\n", ok ? "ok" : "refused");
    program_for("#ifdef GL_EXT_gpu_shader4\n#extension GL_EXT_gpu_shader4 : enable\n#endif\n", calls[0], &ok);
    printf("after asking for its name: %s\n", ok ? "ok" : "refused");
    printf("error %x\n", glGetError());
    return 0;
}
