#include "load.h"
#include "x64.h"
#include "../log.h"

#include <CoreFoundation/CoreFoundation.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern char **environ;

void s32_record_fatal(const char *message) {}

int main(int argc, char **argv)
{
    const char *started = getenv("X64_STARTED"), *program = getenv("X64_PROGRAM");
    if (!started || !program) {
        int check = argc > 1 && !strcmp(argv[1], "--check");
        if (argc < 2 + check) {
            fprintf(stderr, "usage: x64silicon [--check] <x86_64 program> [arguments...]\n");
            return 64;
        }
        argv += 1 + check;
        fprintf(stderr, "x64silicon: %s\n", strerror(x64_start(NULL, argv[0], NULL, NULL, POSIX_SPAWN_SETEXEC, argv, environ, check ? "check" : "run")));
        return 71;
    }
    int check = !strcmp(started, "check");
    program = strdup(program);
    CFBundleGetMainBundle();
    x64_started(program);
    s32_log_init();
    return check ? x64_check(program) : x64_main(program, argc, argv, environ);
}
