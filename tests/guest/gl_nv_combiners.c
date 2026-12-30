// sdk: 10.6
// Games of 2000 ask for the limits of NVIDIA's register combiners without looking for the extension. Without it the answer
// is an error, and what the game passed stays as it was.
#include "gl_offscreen.h"

enum { MAX_GENERAL_COMBINERS = 0x854D };

int main(void)
{
    if (!offscreen_open(16, 16, 0, 0)) return 1;
    const char *extensions = (const char *)glGetString(GL_EXTENSIONS);
    printf("offered %d\n", strstr(extensions, "GL_NV_register_combiners") != NULL);
    GLint combiners = 1234;
    GLfloat as_float = 5.5f;
    GLboolean as_boolean = 77;
    glGetIntegerv(MAX_GENERAL_COMBINERS, &combiners);
    printf("limit %d", combiners);
    printf(" error %x", glGetError());
    printf(" then %x\n", glGetError());
    glGetFloatv(MAX_GENERAL_COMBINERS, &as_float);
    printf("limit %.1f", as_float);
    printf(" error %x\n", glGetError());
    glGetBooleanv(MAX_GENERAL_COMBINERS, &as_boolean);
    printf("limit %d", as_boolean);
    printf(" error %x\n", glGetError());
    offscreen_close();
    return 0;
}
