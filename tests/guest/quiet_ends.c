/* A program that ends before it shows anything says why in its log: how it ended, and what it looked for in vain. */
#include <dlfcn.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;
static char folder[1024];

static const char *in(const char *name)
{
    static char path[4][1200];
    static int next;
    char *out = path[next++ % 4];
    snprintf(out, sizeof(path[0]), "%s/%s", folder, name);
    return out;
}

/* a program for a PowerPC Mac, as far as anyone reads who can't run it */
static void write_powerpc(const char *path, int type)
{
    unsigned char bytes[8192] = {0xfe, 0xed, 0xfa, 0xce, 0, 0, 0, 18, 0, 0, 0, 0, 0, 0, 0, (unsigned char)type};
    FILE *f = fopen(path, "wb");
    fwrite(bytes, 1, sizeof(bytes), f);
    fclose(f);
    chmod(path, 0755);
}

static int start(const char *program, const char *how)
{
    char *arguments[] = {(char *)program, (char *)how, NULL};
    pid_t pid;
    int status;
    if (posix_spawn(&pid, program, NULL, NULL, arguments, environ)) return -1;
    waitpid(pid, &status, 0);
    return WIFEXITED(status) ? WEXITSTATUS(status) : -WTERMSIG(status);
}

static void stop(int number)
{
    (void)number;
    _exit(0);
}

static __attribute__((noinline, noreturn)) void give_up(int status)
{
    exit(status);
}

static __attribute__((noinline)) void fall(int number, int by_kill)
{
    if (by_kill) kill(getpid(), number);
    else raise(number);
    printf("still there\n");
}

/* what a run leaves that could not write its end any more */
static void leave_record(void)
{
    char path[1300];
    pid_t gone = fork();
    if (!gone) _exit(0);
    waitpid(gone, NULL, 0);
    snprintf(path, sizeof(path), "%s/Library/Logs/32Silicon/Quiet game.record.json", getenv("HOME"));
    FILE *f = fopen(path, "w");
    fprintf(f, "{\"program\": \"game\", \"duration\": 12.00, \"frames\": 40, \"windows\": 1, \"notes\": [], \"pid\": %d, \"crash\": \"\", "
            "\"fatal\": \"\", \"exit\": \"running\", \"status\": 0}\n", (int)gone);
    fclose(f);
}

static int act(const char *how)
{
    if (!strcmp(how, "file")) {
        struct stat st;
        stat(in("Data/level.pak"), &st);
        open(in("Data/other.pak"), O_RDONLY);
        access("/usr/lib/none", F_OK);
        if (!fopen(in("Data/game.pak"), "rb")) give_up(1);
    }
    if (!strcmp(how, "library") && !dlopen(in("plugin.dylib"), RTLD_NOW) && !dlopen(in("missing.dylib"), RTLD_NOW)) give_up(2);
    if (!strcmp(how, "helper")) return start(in("helper"), "") + start(in("gone"), "") + 5;
    if (!strcmp(how, "child")) return start(in("child"), "status") == 9 ? 0 : 1;
    if (!strcmp(how, "status")) return 9;
    if (!strcmp(how, "shell")) {
        char command[1300];
        snprintf(command, sizeof(command), "'%s'", in("helper"));
        return (system(command) != 0) + (system("exit 4") != 0);
    }
    if (!strcmp(how, "instead")) execl(in("child"), "child", "status", NULL);
    if (!strcmp(how, "kill")) fall(SIGKILL, 1);
    if (!strcmp(how, "trap")) fall(SIGTRAP, 0);
    if (!strcmp(how, "segv")) fall(SIGSEGV, 0);
    if (!strcmp(how, "bus")) fall(SIGBUS, 1);
    if (!strcmp(how, "handler")) {
        signal(SIGUSR1, stop);
        raise(SIGUSR1);
    }
    return 0;
}

static void show(const char *path)
{
    char line[4096];
    FILE *f = fopen(path, "r");
    while (f && fgets(line, sizeof(line), f)) {
        char *text = strstr(line, "32silicon: ");
        if (!text || strstr(text, "guest sample: ")) continue;
        text += 11;
        if (text[0] == '2' && strlen(text) > 21) text += 21;
        for (char *at; (at = strstr(text, folder));) memmove(at, at + strlen(folder) + 1, strlen(at + strlen(folder) + 1) + 1);
        char *system = strstr(text, " on macOS"), *time = strstr(text, " after "), *offset = strstr(text, "+0x");
        if (system) strcpy(system, "\n");
        if (offset) strcpy(offset, "\n");
        if (time) memmove(time + 7, time + 7 + strspn(time + 7, "0123456789."), strlen(time + 7 + strspn(time + 7, "0123456789.")) + 1);
        printf("  %s", text);
    }
    if (f) fclose(f);
}

int main(int argc, char **argv)
{
    if (argc == 3 && !strcmp(argv[1], "go")) {
        snprintf(folder, sizeof(folder), "%s", getenv("S32_TEST_FOLDER"));
        return act(argv[2]);
    }
    if (argc == 2) return act(argv[1]);
    char runtime[1024] = "", command[4096], base[900];
    FILE *f = popen("ps -o comm= -p $PPID", "r");
    if (!f || !fgets(runtime, sizeof(runtime), f)) return 1;
    pclose(f);
    runtime[strcspn(runtime, "\n")] = 0;
    if (!realpath(getenv("TMPDIR"), base)) return 2;
    snprintf(folder, sizeof(folder), "%s/Quiet game", base);
    snprintf(command, sizeof(command), "mkdir -p '%s/32Silicon' && cp '%s' '%s/32Silicon/game' && cp '%s' '%s/child' && ln -s '%s' '%s/game'",
             folder, argv[0], folder, argv[0], folder, runtime, folder);
    if (system(command)) return 3;
    write_powerpc(in("helper"), 2);
    write_powerpc(in("plugin.dylib"), 6);
    setenv("S32_TEST_FOLDER", folder, 1);
    unsetenv("S32_NO_LOG_FILE");
    unsetenv("S32_RECORD");
    unsetenv("S32_RECORD_PID");
    static const char *const ways[] = {"end", "file", "library", "helper", "child", "instead", "shell", "kill", "trap", "segv", "bus", "handler", "after"};
    snprintf(base, sizeof(base), "%s/Library/Logs/32Silicon/Quiet game.log", getenv("HOME"));
    for (unsigned k = 0; k < sizeof(ways) / sizeof(ways[0]); ++k) {
        unlink(base);
        if (!strcmp(ways[k], "after")) leave_record();
        snprintf(command, sizeof(command), "'%s/game' go %s >/dev/null 2>&1", folder, ways[k]);
        int status = system(command);
        printf("%s: %d\n", ways[k], WEXITSTATUS(status));
        show(base);
    }
    return 0;
}
