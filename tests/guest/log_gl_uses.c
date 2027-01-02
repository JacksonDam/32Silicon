/* The log ends with what a program drew with: the formats of its textures, what it copied from the picture, its
   errors, how many draws had no program that could be used, and how its passes wrote and compared depths. */
#include "gl_offscreen.h"
#include <sys/wait.h>
#include <unistd.h>

static void quad(GLenum mode)
{
    static const float at[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
    static const unsigned short order[6] = {0, 1, 2, 0, 2, 3};
    glVertexPointer(2, GL_FLOAT, 0, at);
    glEnableClientState(GL_VERTEX_ARRAY);
    if (mode == GL_TRIANGLES) glDrawElements(mode, 6, GL_UNSIGNED_SHORT, order);
    else glDrawArrays(mode, 0, 4);
    glDisableClientState(GL_VERTEX_ARRAY);
}

static void passes(void)
{
    static const char invariant[] = "!!ARBvp1.0\nOPTION ARB_position_invariant;\nMOV result.color, vertex.color;\nEND\n";
    GLuint depth, buffer, program;
    glGenTextures(1, &depth);
    glBindTexture(GL_TEXTURE_2D, depth);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, 16, 16, 0, GL_DEPTH_COMPONENT, GL_FLOAT, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    for (int k = 0; k < 40; ++k) quad(GL_TRIANGLE_STRIP);
    glDepthFunc(GL_EQUAL);
    glDepthMask(0);
    glGenProgramsARB(1, &program);
    glBindProgramARB(GL_VERTEX_PROGRAM_ARB, program);
    glProgramStringARB(GL_VERTEX_PROGRAM_ARB, GL_PROGRAM_FORMAT_ASCII_ARB, sizeof(invariant) - 1, invariant);
    glEnable(GL_VERTEX_PROGRAM_ARB);
    for (int k = 0; k < 30; ++k) quad(GL_TRIANGLES);
    glDisable(GL_VERTEX_PROGRAM_ARB);
    glBindProgramARB(GL_VERTEX_PROGRAM_ARB, 0);
    glEnable(GL_CLIP_PLANE0);
    glShadeModel(GL_FLAT);
    for (int k = 0; k < 20; ++k) quad(GL_QUADS);
    glShadeModel(GL_SMOOTH);
    glDisable(GL_CLIP_PLANE0);
    glGenFramebuffersEXT(1, &buffer);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, buffer);
    glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_DEPTH_ATTACHMENT_EXT, GL_TEXTURE_2D, depth, 0);
    glDrawBuffer(GL_NONE);
    glReadBuffer(GL_NONE);
    glEnable(GL_TEXTURE_2D);
    for (int k = 0; k < 10; ++k) quad(GL_TRIANGLE_STRIP);
    glDisable(GL_TEXTURE_2D);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
    glDepthMask(1);
    glDisable(GL_DEPTH_TEST);
}

static int act(void)
{
    GLuint names[3], buffer;
    if (!offscreen_open(16, 16, 0, 0)) return 1;
    glGenTextures(3, names);
    for (int k = 0; k < 2; ++k) {
        glBindTexture(GL_TEXTURE_2D, names[k]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    }
    glBindTexture(GL_TEXTURE_3D, names[2]);
    glTexImage3D(GL_TEXTURE_3D, 0, GL_RGB8, 4, 4, 4, 0, GL_RGB, GL_UNSIGNED_BYTE, NULL);
    for (int k = 0; k < 5; ++k) glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, 16, 16);
    for (int k = 0; k < 3; ++k) glCopyTexSubImage3D(GL_TEXTURE_3D, 0, 0, 0, k, 0, 0, 5, 5);
    glCopyTexSubImage3D(GL_TEXTURE_3D, 0, 0, 0, 1, 0, 0, 4, 4);
    glGenFramebuffersEXT(1, &buffer);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, buffer);
    glCheckFramebufferStatusEXT(GL_FRAMEBUFFER_EXT);
    glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, names[0], 0);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
    passes();
    static const char absent[] = "!!ARBvp1.0\nMOV result.position, absent;\nEND\n";
    glProgramStringARB(GL_VERTEX_PROGRAM_ARB, GL_PROGRAM_FORMAT_ASCII_ARB, sizeof(absent) - 1, absent);
    glEnable(GL_VERTEX_PROGRAM_ARB);
    for (int k = 0; k < 7; ++k) glRecti(-1, -1, 1, 1);
    glFinish();
    offscreen_close();
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 2) return act();
    char runtime[1024] = "", command[4096], line[4096];
    FILE *f = popen("ps -o comm= -p $PPID", "r");
    if (!f || !fgets(runtime, sizeof(runtime), f)) return 1;
    pclose(f);
    runtime[strcspn(runtime, "\n")] = 0;
    snprintf(command, sizeof(command),
             "mkdir -p \"$TMPDIR/Used game/32Silicon\" && cp '%s' \"$TMPDIR/Used game/32Silicon/game\" && "
             "ln -s '%s' \"$TMPDIR/Used game/game\"", argv[0], runtime);
    if (system(command)) return 2;
    int status = system("unset S32_NO_LOG_FILE S32_RECORD S32_RECORD_PID; \"$TMPDIR/Used game/game\" go >/dev/null 2>&1");
    printf("ended with %d\n", WEXITSTATUS(status));
    snprintf(command, sizeof(command), "%s/Library/Logs/32Silicon/Used game.log", getenv("HOME"));
    f = fopen(command, "r");
    if (!f) return 3;
    while (fgets(line, sizeof(line), f)) {
        char *uses = strstr(line, "textures: "), *left = strstr(line, "draws left out: "), *depths = strstr(line, "depths: ");
        if (left) fputs(left, stdout);
        char *draws = uses ? strstr(uses, ", 0x0502 in draw_program") : NULL;
        if (draws) strcpy(draws, "\n");
        if (uses) fputs(uses, stdout);
        if (depths) fputs(depths, stdout);
    }
    fclose(f);
    return 0;
}
