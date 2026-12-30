// sdk: 10.6
// Feedback of arrays: it needs those that make its colors and coordinates, whether a texture is there or not, and no others.
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <stdio.h>

static const GLfloat corners[] = {-1, -1, 1, -1, 0, 1}, normals[] = {0, 0, 1, 0.6f, 0, 0.8f, 0, 0.8f, 0.6f};
static const GLfloat colors[] = {1, 0, 0, 0, 1, 0, 0, 0, 1}, coords[] = {0.25f, 0.5f, 0.75f, 0.5f, 0.5f, 0.25f};

static void feed(const char *label, GLenum type)
{
    GLfloat back[64];
    int n, at = type == GL_4D_COLOR_TEXTURE ? 4 : 3, each = type == GL_3D_COLOR ? 7 : at + 8;
    glFeedbackBuffer(64, type, back);
    glRenderMode(GL_FEEDBACK);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    n = glRenderMode(GL_RENDER);
    printf("%s, %d:", label, n);
    for (const GLfloat *p = back + 2; p + each <= back + n; p += each) {
        printf(" (%.2f %.2f %.2f", p[at] + 0.001, p[at + 1] + 0.001, p[at + 2] + 0.001);
        if (type != GL_3D_COLOR) printf(" | %.2f %.2f %.2f", p[at + 4] + 0.001, p[at + 5] + 0.001, p[at + 6] + 0.001);
        printf(")");
    }
    printf(" error %x\n", glGetError());
}

static void generate(GLenum mode, int count)
{
    for (int k = 0; k < 4; ++k) {
        if (k < count) glTexGeni(GL_S + k, GL_TEXTURE_GEN_MODE, mode);
        (k < count ? glEnable : glDisable)(GL_TEXTURE_GEN_S + k);
    }
}

int main(void)
{
    const void *nowhere = (const char *)NULL + 0x18;
    static const GLfloat green[] = {0, 1, 0, 1}, up[] = {0, 1, 0, 0}, black[] = {0, 0, 0, 1};
    CGLPixelFormatAttribute attributes[] = {kCGLPFAAccelerated, kCGLPFAColorSize, 24, 0};
    CGLPixelFormatObj format;
    CGLContextObj context;
    GLint screens;
    GLuint framebuffer, color;
    CGLChoosePixelFormat(attributes, &format, &screens);
    CGLCreateContext(format, NULL, &context);
    CGLSetCurrentContext(context);
    glGenFramebuffersEXT(1, &framebuffer);
    glGenRenderbuffersEXT(1, &color);
    glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, color);
    glRenderbufferStorageEXT(GL_RENDERBUFFER_EXT, GL_RGBA8, 16, 16);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, framebuffer);
    glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_RENDERBUFFER_EXT, color);
    glViewport(0, 0, 16, 16);
    glEnableClientState(GL_VERTEX_ARRAY);
    glVertexPointer(2, GL_FLOAT, 0, corners);
    glEnableClientState(GL_COLOR_ARRAY);
    glColorPointer(3, GL_FLOAT, 0, colors);
    glEnableClientState(GL_TEXTURE_COORD_ARRAY);
    glTexCoordPointer(2, GL_FLOAT, 0, coords);
    glEnableClientState(GL_NORMAL_ARRAY);
    glNormalPointer(GL_FLOAT, 0, normals);
    glNormal3f(1, 0, 0);
    feed("colors", GL_3D_COLOR);
    feed("coordinates", GL_3D_COLOR_TEXTURE);
    generate(GL_NORMAL_MAP, 3);
    feed("normal map", GL_4D_COLOR_TEXTURE);
    generate(GL_REFLECTION_MAP, 3);
    feed("reflection map", GL_4D_COLOR_TEXTURE);
    generate(GL_SPHERE_MAP, 2);
    feed("sphere map", GL_3D_COLOR_TEXTURE);

    glNormalPointer(GL_FLOAT, 0, nowhere);
    generate(GL_OBJECT_LINEAR, 2);
    feed("places, no normals", GL_3D_COLOR_TEXTURE);
    glTexCoordPointer(2, GL_FLOAT, 0, nowhere);
    generate(GL_EYE_LINEAR, 4);
    feed("places, no coordinates either", GL_3D_COLOR_TEXTURE);

    glNormalPointer(GL_FLOAT, 0, normals);
    glColorPointer(3, GL_FLOAT, 0, nowhere);
    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    glLightModelfv(GL_LIGHT_MODEL_AMBIENT, black);
    glLightfv(GL_LIGHT0, GL_POSITION, up);
    glMaterialfv(GL_FRONT_AND_BACK, GL_DIFFUSE, green);
    feed("lit, no colors", GL_3D_COLOR_TEXTURE);
    glColorPointer(3, GL_FLOAT, 0, colors);
    glColorMaterial(GL_FRONT_AND_BACK, GL_EMISSION);
    glEnable(GL_COLOR_MATERIAL);
    feed("colors as emission", GL_3D_COLOR_TEXTURE);
    CGLSetCurrentContext(NULL);
    CGLDestroyContext(context);
    CGLDestroyPixelFormat(format);
    return 0;
}
