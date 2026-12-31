#include "x64.h"
#include "../log.h"

#include <CoreFoundation/CoreFoundation.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

extern char **environ;

enum { NO_RANDOM_ADDRESSES = 0x0100 };

/* Swift for Intel looks for objects without memory in the lowest bit of their address, here they have the highest one. */
static int brings_swift(const char *program)
{
    char path[PATH_MAX];
    const char *name = strrchr(program, '/');
    if (!name) return 0;
    snprintf(path, sizeof(path), "%.*s/../Frameworks/libswiftCore.dylib", (int)(name - program), program);
    return !access(path, F_OK);
}

/* A program without position-independent code needs its addresses, where macOS may have put something else, and the frameworks
   look at the arguments and at the program's bundle before main runs. */
static void start_again(char **argv, const char *how)
{
    char path[4096], program[PATH_MAX];
    uint32_t size = sizeof(path);
    posix_spawnattr_t attributes;
    if (_NSGetExecutablePath(path, &size)) return;
    setenv("X64_STARTED", how, 1);
    if (realpath(argv[0], program)) setenv("CFProcessPath", program, 1);
    if (brings_swift(argv[0])) setenv("OBJC_DISABLE_TAGGED_POINTERS", "YES", 1);
    const char *home = getenv("HOME");
    if (home && home[0]) setenv("CFFIXED_USER_HOME", home, 0);
    posix_spawnattr_init(&attributes);
    posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETEXEC | NO_RANDOM_ADDRESSES);
    int error = posix_spawn(NULL, path, NULL, &attributes, argv, environ);
    fprintf(stderr, "x64silicon: %s\n", strerror(error));
}

void s32_record_fatal(const char *message) {}

int main(int argc, char **argv)
{
    const char *started = getenv("X64_STARTED");
    if (!started) {
        int check = argc > 1 && !strcmp(argv[1], "--check");
        if (argc < 2 + check) {
            fprintf(stderr, "usage: x64silicon [--check] <x86_64 program> [arguments...]\n");
            return 64;
        }
        start_again(argv + 1 + check, check ? "check" : "run");
        return 71;
    }
    int check = !strcmp(started, "check");
    CFBundleGetMainBundle();
    unsetenv("X64_STARTED");
    unsetenv("CFProcessPath");
    if (brings_swift(argv[0])) unsetenv("OBJC_DISABLE_TAGGED_POINTERS");
    s32_log_init();
    return check ? x64_check(argv[0]) : x64_main(argc, argv, environ);
}
