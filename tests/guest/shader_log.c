// The log names each shader that is refused, with the line, and tells when pictures stop to come and which shaders were compiled.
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
    char many[2000] = "uniform vec4 PConstFloat[224];\nvec4 Temporary0;\nvoid main()\n{\n  Temporary0 = PConstFloat[3]";
    if (!offscreen_open(16, 16, 0, 0)) return 1;
    program(vertex, "varying vec4 c;\nvoid main() { gl_FragData[0] = c; }\n");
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

int main(int argc, char **argv)
{
    char path[1200], record[1200], line[4096];
    posix_spawn_file_actions_t files;
    char *arguments[] = {argv[0], "child", NULL};
    pid_t pid;
    int status = 0, stacks = 0, seconds, compiled, refused;
    unsigned long frames;
    if (argc == 2) return child();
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
    setenv("S32_STALL_SECONDS", "2", 1);
    posix_spawn_file_actions_init(&files);
    posix_spawn_file_actions_addopen(&files, 2, path, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (posix_spawn(&pid, argv[0], &files, NULL, arguments, environ)) return 1;
    waitpid(pid, &status, 0);
    printf("child: %d\n", WIFEXITED(status) ? WEXITSTATUS(status) : -WTERMSIG(status));
    FILE *f = fopen(path, "r");
    while (f && fgets(line, sizeof(line), f)) {
        stacks += !strncmp(line, "  main thread: ", 15) || !strncmp(line, "  another thread: ", 18);
        if (strstr(line, "mgl: ")) printf("%s", line + 11);
        if (sscanf(line, "32silicon: no new OpenGL picture for %d s, %lu until now; %d shader compilations so far, %d refused", &seconds, &frames,
                   &compiled, &refused) == 4)
            printf("no new picture: %d, after %lu, shaders: %d, refused: %d\n", seconds >= 2, frames, compiled > 7, refused);
    }
    printf("threads: %d\n", stacks);
    if (f) fclose(f);
    unlink(path);
    unlink(record);
    return 0;
}
