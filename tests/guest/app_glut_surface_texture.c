// sdk: 10.6
// framework: GLUT
// framework: OpenGL
// glutSurfaceTexture: a texture of the current window shows what another window swaps.
#include <GLUT/glut.h>
#include <OpenGL/glext.h>
#include <stdio.h>

static void nothing(void) {}

int main(int argc, char **argv)
{
    glutInit(&argc, argv);
    glutInitDisplayMode(GLUT_RGBA | GLUT_DOUBLE);
    glutInitWindowSize(64, 64);
    int drawn = glutCreateWindow("drawn");
    glutDisplayFunc(nothing);
    glutHideWindow();
    glutInitWindowSize(120, 90);
    int reader = glutCreateWindow("reader");
    glutDisplayFunc(nothing);

    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_RECTANGLE_EXT, t);
    glTexParameteri(GL_TEXTURE_RECTANGLE_EXT, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_RECTANGLE_EXT, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glutSurfaceTexture(GL_TEXTURE_RECTANGLE_EXT, GL_RGBA, drawn);
    for (int k = 0; k < 3; ++k) {
        GLubyte low[4], high[4];
        glutSetWindow(drawn);
        glClearColor(k == 0, k == 1, k == 2, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        glEnable(GL_SCISSOR_TEST);
        glScissor(0, 32, 64, 32);
        glClearColor(1, 1, k == 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        glDisable(GL_SCISSOR_TEST);
        glutSwapBuffers();
        glutSetWindow(reader);
        glEnable(GL_TEXTURE_RECTANGLE_EXT);
        glBegin(GL_QUADS);
        glTexCoord2f(0, 0), glVertex2f(-1, -1);
        glTexCoord2f(64, 0), glVertex2f(1, -1);
        glTexCoord2f(64, 64), glVertex2f(1, 1);
        glTexCoord2f(0, 64), glVertex2f(-1, 1);
        glEnd();
        glDisable(GL_TEXTURE_RECTANGLE_EXT);
        glReadPixels(10, 10, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, low);
        glReadPixels(10, 80, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, high);
        printf("%d: %d %d %d, above %d %d %d\n", k, low[0], low[1], low[2], high[0], high[1], high[2]);
        glutSwapBuffers();
    }
    glutDestroyWindow(drawn);
    glutDestroyWindow(reader);
    printf("windows %d\n", glutGetWindow());
    return 0;
}
