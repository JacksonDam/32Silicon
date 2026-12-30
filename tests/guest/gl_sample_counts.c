// sdk: 10.6
// Sample counts the GPU does not have go up to the next one it has. Expected output is the program built natively for arm64.
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <dlfcn.h>
#include <stdio.h>

#define TEXTURE_2D_MULTISAMPLE 0x9100
#define TEXTURE_SAMPLES 0x9106

int main(void)
{
    CGLPixelFormatAttribute wanted[] = {99, 0x3200, kCGLPFAAccelerated, 0};
    CGLPixelFormatObj format = NULL;
    CGLContextObj context = NULL;
    GLint n = 0, most = 0;
    CGLChoosePixelFormat(wanted, &format, &n);
    CGLCreateContext(format, NULL, &context);
    CGLSetCurrentContext(context);
    void (*image)(GLenum, GLsizei, GLint, GLsizei, GLsizei, GLboolean) = dlsym(RTLD_DEFAULT, "glTexImage2DMultisample");
    void (*storage)(GLenum, GLsizei, GLenum, GLsizei, GLsizei) = dlsym(RTLD_DEFAULT, "glRenderbufferStorageMultisample");
    void (*bind)(GLenum, GLuint) = dlsym(RTLD_DEFAULT, "glBindRenderbuffer");
    void (*names)(GLsizei, GLuint *) = dlsym(RTLD_DEFAULT, "glGenRenderbuffers");
    void (*parameter)(GLenum, GLenum, GLint *) = dlsym(RTLD_DEFAULT, "glGetRenderbufferParameteriv");
    glGetIntegerv(GL_MAX_SAMPLES_EXT, &most);
    printf("max %d\n", most);
    for (GLsizei asked = 1; asked <= 6; ++asked) {
        GLuint texture, buffer;
        GLint in_texture = 0, in_buffer = 0;
        glGenTextures(1, &texture);
        glBindTexture(TEXTURE_2D_MULTISAMPLE, texture);
        image(TEXTURE_2D_MULTISAMPLE, asked, GL_RGBA8, 64, 64, GL_TRUE);
        GLenum error = glGetError();
        glGetTexLevelParameteriv(TEXTURE_2D_MULTISAMPLE, 0, TEXTURE_SAMPLES, &in_texture);
        glGetError();
        printf("%d: texture %x %d", asked, error, error ? 0 : in_texture);
        names(1, &buffer);
        bind(GL_RENDERBUFFER_EXT, buffer);
        storage(GL_RENDERBUFFER_EXT, asked, GL_RGBA8, 64, 64);
        error = glGetError();
        parameter(GL_RENDERBUFFER_EXT, GL_RENDERBUFFER_SAMPLES_EXT, &in_buffer);
        printf(", renderbuffer %x %d\n", error, error ? 0 : in_buffer);
    }
    return 0;
}
