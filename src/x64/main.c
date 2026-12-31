#include "x64.h"
#include "../log.h"

#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern char **environ;

enum { NO_RANDOM_ADDRESSES = 0x0100 };

/* A program without position-independent code needs its addresses, where macOS may have put something else. */
static void start_without_random_addresses(char **argv)
{
    extern const struct mach_header_64 _mh_execute_header;
    char path[4096];
    uint32_t size = sizeof(path);
    posix_spawnattr_t attributes;
    if ((uint64_t)&_mh_execute_header == X64_PLACE || getenv("X64_STARTED") || _NSGetExecutablePath(path, &size)) return;
    setenv("X64_STARTED", "1", 1);
    posix_spawnattr_init(&attributes);
    posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETEXEC | NO_RANDOM_ADDRESSES);
    posix_spawn(NULL, path, NULL, &attributes, argv, environ);
}

void s32_record_fatal(const char *message) {}

int main(int argc, char **argv)
{
    start_without_random_addresses(argv);
    unsetenv("X64_STARTED");
    s32_log_init();
    if (argc < 2) {
        fprintf(stderr, "usage: x64silicon [--check] <x86_64 program> [arguments...]\n");
        return 64;
    }
    if (!strcmp(argv[1], "--check") && argc == 3) return x64_check(argv[2]);
    return x64_main(argc - 1, argv + 1, environ);
}
