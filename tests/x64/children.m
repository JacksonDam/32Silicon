// link: -fno-objc-arc -framework Foundation
// Programs for Intel that the program starts run in the same way, without Rosetta.
#import <Foundation/Foundation.h>
#include <mach-o/dyld.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/wait.h>

extern char **environ;
static char path[4096], name[100], folder[4096];

static int child(int argc, char **argv)
{
    int translated = 0;
    size_t size = sizeof(translated);
    char mine[4096];
    uint32_t length = sizeof(mine);
    sysctlbyname("sysctl.proc_translated", &translated, &size, NULL, 0);
    _NSGetExecutablePath(mine, &length);
    const char *mark = getenv("MARK");
    printf("  translated %d, path %d, MARK %s, X64 %d, first %s:", translated, strcmp(strrchr(mine, '/') + 1, name) == 0 || !strcmp(argv[0], "renamed"), mark ? mark : "none",
           getenv("X64_PROGRAM") != NULL, strstr(argv[0], "x64_children") ? "a link" : strrchr(argv[0], '/') ? strrchr(argv[0], '/') + 1 : argv[0]);
    for (int k = 1; k < argc; ++k) printf(" %s", strrchr(argv[k], '/') ? "path" : argv[k]);
    printf("\n");
    fflush(stdout);
    return 7;
}

static void show(const char *what, int error, pid_t pid)
{
    int status = 0;
    if (!error && pid > 0) waitpid(pid, &status, 0);
    printf("%s: %d, status %d\n", what, error, WIFEXITED(status) ? WEXITSTATUS(status) : -status);
    fflush(stdout);
}

#define FORKED(call) do { pid_t pid = fork(); if (!pid) { call; printf("  error %d\n", errno); fflush(stdout); _exit(1); } show(#call, 0, pid); } while (0)

int main(int argc, char **argv)
{
    uint32_t size = sizeof(path);
    _NSGetExecutablePath(path, &size);
    snprintf(name, sizeof(name), "%s", strrchr(path, '/') + 1);
    if (argc > 1) return child(argc, argv);
    snprintf(folder, sizeof(folder), "%.*s", (int)(strrchr(path, '/') - path), path);
    char *arguments[] = {"renamed", "child", "a b", NULL}, *environment[] = {"MARK=given", "HOME=/", NULL}, *echo[] = {"echo", "  native", NULL};
    setenv("MARK", "set", 1);
    setenv("PATH", [[NSString stringWithFormat:@"/nowhere:%s:/bin", folder] UTF8String], 1);
    fflush(stdout);
    FORKED(execv(path, arguments));
    FORKED(execve(path, arguments, environment));
    FORKED(execvp(name, arguments));
    FORKED(execvP(name, folder, arguments));
    FORKED(execl(path, path, "child", "1", "2", "3", "4", "5", "6", "7", NULL));
    FORKED(execle(path, path, "child", "1", "2", "3", "4", "5", "6", "7", NULL, environment));
    FORKED(execlp(name, name, "child", NULL));
    FORKED(execv("/bin/echo", echo));
    FORKED(execvp("echo", echo));
    FORKED(execv("/nowhere/at/all", arguments));

    pid_t pid = 0;
    int ends[2];
    char text[500] = {0};
    pipe(ends);
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, ends[1], 1);
    posix_spawn_file_actions_addclose(&actions, ends[0]);
    int error = posix_spawn(&pid, path, &actions, NULL, arguments, environment);
    close(ends[1]);
    read(ends[0], text, sizeof(text) - 1);
    printf("%s", text);
    show("posix_spawn", error, pid);
    posix_spawnattr_t attributes;
    cpu_type_t intel = CPU_TYPE_X86_64;
    size_t count = 0;
    posix_spawnattr_init(&attributes);
    posix_spawnattr_setbinpref_np(&attributes, 1, &intel, &count);
    posix_spawnattr_setflags(&attributes, POSIX_SPAWN_CLOEXEC_DEFAULT);
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_addinherit_np(&actions, 1);
    error = posix_spawnp(&pid, name, &actions, &attributes, arguments, environ);
    show("posix_spawnp", error, pid);
    char *asked[] = {"sysctl", "-n", "sysctl.proc_translated", NULL};
    error = posix_spawn(&pid, "/usr/sbin/sysctl", &actions, &attributes, asked, environ);
    show("posix_spawn native, asked for Intel", error, pid);
    error = posix_spawnp(&pid, "echo", NULL, NULL, echo, environ);
    show("posix_spawnp native", error, pid);
    show("posix_spawnp nothing", posix_spawnp(&pid, "there is no such thing", NULL, NULL, echo, environ), 0);

    @autoreleasepool {
        NSTask *task = [[NSTask new] autorelease];
        [task setLaunchPath:@(path)];
        [task setArguments:@[@"child", @"task"]];
        [task launch];
        [task waitUntilExit];
        printf("task: %d\n", [task terminationStatus]);
        fflush(stdout);
        NSString *file = [NSTemporaryDirectory() stringByAppendingPathComponent:[NSString stringWithFormat:@"x64_children_%d", getpid()]];
        NSString *link = [file stringByAppendingString:@"_link"];
        symlink(path, [link fileSystemRepresentation]);
        [[NSString stringWithFormat:@"#! %@ child\nnothing\n", link] writeToFile:file atomically:YES encoding:NSUTF8StringEncoding error:NULL];
        chmod([file fileSystemRepresentation], 0755);
        char *words[] = {"script", "more", NULL};
        error = posix_spawn(&pid, [file fileSystemRepresentation], NULL, NULL, words, environ);
        waitpid(pid, NULL, 0);
        printf("script: %d\n", error);
        unlink([file fileSystemRepresentation]);
        unlink([link fileSystemRepresentation]);
    }
    return 0;
}
