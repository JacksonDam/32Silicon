// framework: OpenGL
// A depth texture where a colour belongs makes a framebuffer incomplete; drawing into it must not end the program.
#include "gl_offscreen.h"

static void quad(float r, float g, float b)
{
    glColor3f(r, g, b);
    glRectf(-1, -1, 1, 1);
}

int main(void)
{
    static const struct { GLenum format, type; const char *name; } kinds[] = {
        {GL_DEPTH_COMPONENT16, GL_UNSIGNED_SHORT, "16 bits"}, {GL_DEPTH_COMPONENT24, GL_UNSIGNED_INT, "24 bits"}};
    GLuint fb, depth[2], colour;
    if (!offscreen_open(16, 16, 0, 0)) return 1;
    glGenTextures(2, depth);
    glGenTextures(1, &colour);
    for (int k = 0; k < 2; ++k) {
        glBindTexture(GL_TEXTURE_2D, depth[k]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, kinds[k].format, 16, 16, 0, GL_DEPTH_COMPONENT, kinds[k].type, NULL);
    }
    glBindTexture(GL_TEXTURE_2D, colour);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glBindTexture(GL_TEXTURE_2D, 0);
    glGenFramebuffersEXT(1, &fb);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fb);
    for (int k = 0; k < 2; ++k) {
        glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, depth[k], 0);
        int complete = glCheckFramebufferStatusEXT(GL_FRAMEBUFFER_EXT) == GL_FRAMEBUFFER_COMPLETE_EXT;
        glClear(GL_COLOR_BUFFER_BIT);
        quad(1, 0, 0);
        glFinish();
        printf("%s as a colour: %s, still here\n", kinds[k].name, complete ? "complete" : "incomplete");
    }
    while (glGetError()) {}
    glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, colour, 0);
    quad(0, 1, 0);
    unsigned char p[4] = {0};
    glReadPixels(8, 8, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
    printf("a colour afterwards: %d %d %d, error %x\n", p[0], p[1], p[2], glGetError());
    return 0;
}
