/* What the log says about a program that gives up: where, what it had written, what it handled, and its memory. */
#include <dlfcn.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

static char folder[1024];
static volatile int handled;

static const char *in(const char *name)
{
    static char path[1200];
    snprintf(path, sizeof(path), "%s/%s", folder, name);
    return path;
}

static void divided(int number, siginfo_t *info, void *context)
{
    (void)number, (void)info;
    handled = 1;
    ((ucontext_t *)context)->uc_mcontext->__ss.__eip += 2;
}

/* through pointers, so that the compiler does not know that they never return */
static void (*volatile quit)(int) = exit, (*volatile quit_now)(int) = _exit, (*volatile stop)(void) = abort;

static __attribute__((noinline)) void leave(const char *why, int how)
{
    const char *volatile kept = why;
    if (how == 1) quit_now(3);
    if (how == 2) stop();
    if (how == 3) raise(SIGABRT);
    quit(kept ? 3 : 4);
    kept = NULL;
}

static void *(*volatile take)(size_t) = malloc;

static __attribute__((noinline)) void fill_address_space(void)
{
    while (mmap(NULL, 64 << 20, PROT_NONE, MAP_ANON | MAP_PRIVATE, -1, 0) != MAP_FAILED) {}
    while (take(1 << 20)) {}
}

static int act(const char *how)
{
    static unsigned short wide[120];
    static char text[240];
    if (!strcmp(how, "fine")) return 0;
    FILE *f = fopen(in("game.txt"), "w");
    for (int k = 1; k < 6; ++k) fprintf(f, "line %d of the game's messages for someone@example.com\n", k);
    if (strcmp(how, "unwritten")) fclose(f);
    fclose(fopen(in("Data/first.pak"), "w"));
    fclose(fopen(in("Data/level 9.pak"), "r") ?: fopen(in("Data/first.pak"), "r"));
    if (!strcmp(how, "fault")) {
        struct sigaction action = {.sa_sigaction = divided, .sa_flags = SA_SIGINFO};
        sigaction(SIGFPE, &action, NULL);
        __asm__ volatile("xorl %%ecx, %%ecx\n\tmovl $1, %%eax\n\txorl %%edx, %%edx\n\tdivl %%ecx" : : : "eax", "ecx", "edx");
        if (!handled) return 7;
        leave(NULL, 0);
    }
    if (!strcmp(how, "memory")) fill_address_space();
    if (!strcmp(how, "main")) return 5;
    snprintf(text, sizeof(text), "Serial size mismatch in the level, account 12345678901234567");
    for (int k = 0; text[k] && k < 119; ++k) wide[k] = (unsigned char)text[k];
    leave(!strcmp(how, "wide") ? (const char *)wide : text, !strcmp(how, "_exit") ? 1 : !strcmp(how, "abort") ? 2 : !strcmp(how, "raise") ? 3 : 0);
    return 6;
}

static void cut(char *text, const char *from)
{
    char *at = strstr(text, from);
    if (at) strcpy(at, "\n");
}

static void show(const char *path)
{
    char line[4096];
    int calls = 0;
    FILE *f = fopen(path, "r");
    while (f && fgets(line, sizeof(line), f)) {
        cut(line, " MB of addresses");
        cut(line, " of this Mac's");
        cut(line, " s ago");
        cut(line, " after ");
        for (char *at; (at = strstr(line, folder));) memmove(at, at + strlen(folder), strlen(at + strlen(folder)) + 1);
        cut(line, "+0x");
        if (strstr(line, "return addresses")) calls = 1;
        if (calls && strstr(line, " _leave")) printf("  called from leave\n"), calls = 0;
        static const char *const shown[] = {"guest sample", "its 4096", "times no room", "handled signal", "text on its stack", "it opened", "did not find", "the end of", "    line", "ended ("};
        for (unsigned k = 0; k < sizeof(shown) / sizeof(shown[0]); ++k) {
            char *at = strstr(line, shown[k]);
            if (!at) continue;
            if (shown[k][0] == 't' && strstr(shown[k], "room")) printf("  no room was left\n");
            else printf("  %s", line + strspn(line, " "));
            break;
        }
    }
    if (f) fclose(f);
}

int main(int argc, char **argv)
{
    if (argc == 3 && !strcmp(argv[1], "go")) {
        snprintf(folder, sizeof(folder), "%s", getenv("S32_TEST_FOLDER"));
        return act(argv[2]);
    }
    char runtime[1024] = "", command[4096], base[900];
    FILE *f = popen("ps -o comm= -p $PPID", "r");
    if (!f || !fgets(runtime, sizeof(runtime), f)) return 1;
    pclose(f);
    runtime[strcspn(runtime, "\n")] = 0;
    if (!realpath(getenv("TMPDIR"), base)) return 2;
    snprintf(folder, sizeof(folder), "%s/Loud game", base);
    snprintf(command, sizeof(command), "mkdir -p '%s/32Silicon' '%s/Data' && cp '%s' '%s/32Silicon/game' && ln -s '%s' '%s/game'", folder, folder, argv[0],
             folder, runtime, folder);
    if (system(command)) return 3;
    setenv("S32_TEST_FOLDER", folder, 1);
    unsetenv("S32_NO_LOG_FILE");
    unsetenv("S32_RECORD");
    unsetenv("S32_RECORD_PID");
    static const char *const ways[] = {"exit", "wide", "_exit", "abort", "raise", "fault", "memory", "main", "unwritten", "fine"};
    snprintf(base, sizeof(base), "%s/Library/Logs/32Silicon/Loud game.log", getenv("HOME"));
    for (unsigned k = 0; k < sizeof(ways) / sizeof(ways[0]); ++k) {
        unlink(base);
        snprintf(command, sizeof(command), "'%s/game' go %s >/dev/null 2>&1", folder, ways[k]);
        int status = system(command);
        printf("%s: %d\n", ways[k], WEXITSTATUS(status));
        show(base);
    }
    return 0;
}
