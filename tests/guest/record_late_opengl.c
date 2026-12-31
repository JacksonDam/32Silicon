// A program that makes its OpenGL context late: the time without a picture counts from then on, and the first message says where
// the threads are.
#include "gl_offscreen.h"
#include <fcntl.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

int main(int argc, char **argv)
{
    char path[1200], record[1200], line[4096];
    posix_spawn_file_actions_t files;
    char *arguments[] = {argv[0], "child", NULL};
    pid_t pid;
    int status = 0, stacks = 0, seconds, messages = 0, first = 0;
    unsigned long frames = 0;
    if (argc == 2) {
        sleep(5);
        if (!offscreen_open(16, 16, 0, 0)) return 1;
        sleep(5);
        _exit(0);
    }
    snprintf(path, sizeof(path), "%s/Library", getenv("HOME"));
    mkdir(path, 0755);
    strcat(path, "/Logs");
    mkdir(path, 0755);
    strcat(path, "/32Silicon");
    mkdir(path, 0755);
    snprintf(path + strlen(path), 64, "/Late OpenGL %d.log", (int)getpid());
    snprintf(record, sizeof(record), "%s/record_late_opengl %d.json", getenv("TMPDIR"), (int)getpid());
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
        stacks += !strncmp(line, "  main thread: ", 15);
        if (sscanf(line, "32silicon: no new OpenGL picture for %d s, %lu until now", &seconds, &frames) == 2 && !messages++) first = seconds;
    }
    printf("messages: %d, after 2 to 4 s: %d, pictures: %lu, main thread: %d\n", messages, first >= 2 && first <= 4, frames, stacks);
    if (f) fclose(f);
    unlink(path);
    unlink(record);
    return 0;
}
