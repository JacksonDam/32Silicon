// The log names each shader that is refused, with the line, and tells when pictures stop to come and how many shaders and
// programs were compiled. A program that is linked again is no other program.
#include "gl_offscreen.h"
#include <fcntl.h>
#include <pthread.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

static GLuint shader(GLenum type, const char *text)
{
    GLint ok = 0;
    char log[400];
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &text, NULL);
    glCompileShader(s);
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) glGetShaderInfoLog(s, sizeof(log), NULL, log);
    return s;
}

static GLuint program(const char *vertex, const char *fragment)
{
    GLint ok = 0;
    GLuint p = glCreateProgram();
    glAttachShader(p, shader(GL_VERTEX_SHADER, vertex));
    glAttachShader(p, shader(GL_FRAGMENT_SHADER, fragment));
    glLinkProgram(p);
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    return p;
}

static void *wait_here(void *unused)
{
    pause();
    return unused;
}

static int child(void)
{
    static const char *vertex = "uniform vec4 VConstFloat[240];\nattribute vec4 eON_AttrPosition0;\nvarying vec4 c;\n"
                                "void main() { gl_Position = eON_AttrPosition0 * VConstFloat[2]; c = VConstFloat[3]; }\n";
    pthread_t thread;
    GLuint twice;
    char many[2000] = "uniform vec4 PConstFloat[224];\nvec4 Temporary0;\nvoid main()\n{\n  Temporary0 = PConstFloat[3]";
    if (!offscreen_open(16, 16, 0, 0)) return 1;
    program(vertex, "varying vec4 c;\nvoid main() { gl_FragData[0] = c; }\n");
    twice = program(vertex, "varying vec4 c;\nvoid main() { gl_FragData[0] = c.wzyx; }\n");
    glBindAttribLocation(twice, 1, "eON_AttrPosition0");
    glLinkProgram(twice);
    shader(GL_FRAGMENT_SHADER, "uniform vec4 PConstFloat[224];\nvoid main()\n{\n    gl_FragData[0] = Temporary7 * PConstFloat[1];\n}\n");
    shader(GL_VERTEX_SHADER, "#version 120\nvoid main()\n{\n  gl_Position = wrong(gl_Vertex);\n}\n");
    for (int k = 0; k < 40; ++k) strcat(many, " + PConstFloat[4]");
    strcat(many, " + absent;\n  gl_FragData[0] = Temporary0;\n}\n");
    shader(GL_FRAGMENT_SHADER, many);
    program(vertex, "vec4 half_of(vec4 v);\nvarying vec4 c;\nvoid main() { gl_FragData[0] = half_of(c); }\n");
    pthread_create(&thread, NULL, wait_here, NULL);
    CGLFlushDrawable(offscreen_context);
    sleep(6);
    _exit(0);
}

static void assembly(GLenum target, GLuint name, const char *text)
{
    glBindProgramARB(target, name);
    glProgramStringARB(target, GL_PROGRAM_FORMAT_ASCII_ARB, (GLsizei)strlen(text), text);
}

static int assembly_child(void)
{
    if (!offscreen_open(16, 16, 0, 0)) return 1;
    assembly(GL_FRAGMENT_PROGRAM_ARB, 9, "!!ARBfp1.0\nMOV result.color, absent;\nEND\n");
    assembly(GL_VERTEX_PROGRAM_ARB, 7, "!!ARBvp1.0\nMOV result.position, vertex.position;\nMOV result.color, vertex.color;\nEND\n");
    assembly(GL_FRAGMENT_PROGRAM_ARB, 8, "!!ARBfp1.0\nMOV result.color, fragment.color;\nEND\n");
    glEnable(GL_VERTEX_PROGRAM_ARB);
    glEnable(GL_FRAGMENT_PROGRAM_ARB);
    glRectf(-1, -1, 1, 1);
    glDisable(GL_FRAGMENT_PROGRAM_ARB);
    glRectf(-1, -1, 1, 1);
    glFinish();
    exit(0);
}

static FILE *run(const char *program, char *kind)
{
    char path[1200], record[1200];
    posix_spawn_file_actions_t files;
    char *arguments[] = {(char *)program, kind, NULL};
    pid_t pid;
    int status = 0;
    snprintf(path, sizeof(path), "%s/Library", getenv("HOME"));
    mkdir(path, 0755);
    strcat(path, "/Logs");
    mkdir(path, 0755);
    strcat(path, "/32Silicon");
    mkdir(path, 0755);
    snprintf(path + strlen(path), 64, "/Shader log %d.log", (int)getpid());
    snprintf(record, sizeof(record), "%s/shader_log %d.json", getenv("TMPDIR"), (int)getpid());
    unsetenv("S32_NO_LOG_FILE");
    unsetenv("S32_RECORD_PID");
    setenv("S32_RECORD", record, 1);
    posix_spawn_file_actions_init(&files);
    posix_spawn_file_actions_addopen(&files, 2, path, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (posix_spawn(&pid, program, &files, NULL, arguments, environ)) return NULL;
    waitpid(pid, &status, 0);
    printf("child: %d\n", WIFEXITED(status) ? WEXITSTATUS(status) : -WTERMSIG(status));
    FILE *f = fopen(path, "r");
    unlink(path);
    unlink(record);
    return f;
}

int main(int argc, char **argv)
{
    static const char *names[] = {"the check of ARB vertex program 7", "the check of ARB fragment program 8",
                                  "the translation of ARB programs 7 and 8", "the translation of ARB vertex program 7", "the vertex shader of ARB programs 7 and 8",
                                  "the fragment shader of ARB programs 7 and 8", "Metal's pipeline for ARB programs 7 and 8",
                                  "the vertex shader of ARB vertex program 7", "Metal's pipeline for ARB vertex program 7", "program 0"};
    enum { NAMES = sizeof(names) / sizeof(names[0]) };
    char line[4096];
    int stacks = 0, seconds, shaders, programs, refused, links, runs, pipelines, found[NAMES] = {0};
    unsigned long frames;
    if (argc == 2) return strcmp(argv[1], "assembly") ? child() : assembly_child();
    setenv("S32_STALL_SECONDS", "2", 1);
    FILE *f = run(argv[0], "child");
    while (f && fgets(line, sizeof(line), f)) {
        stacks += !strncmp(line, "  main thread: ", 15) || !strncmp(line, "  another thread: ", 18);
        if (strstr(line, "mgl: ")) printf("%s", line + 11);
        if (sscanf(line, "32silicon: no new OpenGL picture for %d s, %lu until now; %d shaders and %d programs so far, %d refused (%d links, "
                   "%d runs of Metal's compiler, %d pipelines)", &seconds, &frames, &shaders, &programs, &refused, &links, &runs, &pipelines) == 8)
            printf("no new picture: %d, after %lu, shaders: %d, programs: %d, refused: %d, links: %d, runs: %d, pipelines: %d\n", seconds >= 2,
                   frames, shaders, programs, refused, links, runs >= 4, pipelines);
    }
    printf("threads: %d\n", stacks);
    if (f) fclose(f);
    setenv("S32_SLOW_SHADERS", "0", 1);
    f = run(argv[0], "assembly");
    while (f && fgets(line, sizeof(line), f)) {
        if (strstr(line, "did not load")) printf("%s", line + 11);
        for (int k = 0; k < NAMES; ++k) found[k] += strstr(line, names[k]) != NULL;
        if (sscanf(line, "32silicon:   %d shaders and %d programs so far, %d refused (%d links", &shaders, &programs, &refused, &links) == 4)
            printf("shaders: %d, programs: %d, refused: %d, links: %d\n", shaders, programs, refused, links);
    }
    for (int k = 0; k < NAMES; ++k) printf("%s: %d\n", names[k], found[k]);
    if (f) fclose(f);
    return 0;
}
