#include "load.h"
#include "../launch.h"
#include "../log.h"

#include <CoreFoundation/CoreFoundation.h>
#include <libgen.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern char **environ;

void s32_record_fatal(const char *message) {}

static int start_again(const char *program, char **argv, const char *how)
{
    s32_error("could not start again: %s", strerror(x64_start(NULL, program, NULL, NULL, POSIX_SPAWN_SETEXEC, argv, environ, how)));
    return 71;
}

/* The path without links: the frameworks take the program's bundle from it. */
static char *without_links(const char *path)
{
    char copy[PATH_MAX], real[PATH_MAX], *result = NULL;
    snprintf(copy, sizeof(copy), "%s", path);
    const char *slash = strrchr(path, '/');
    return slash && realpath(dirname(copy), real) && asprintf(&result, "%s%s", real, slash) > 0 ? result : strdup(path);
}

/* In an app that was made to start another program. */
static int run_wrapped(struct launch *launch, int argc, char **argv)
{
    char *found = launch->logical ? NULL : launch_bundle_executable(launch->program);
    char *program = without_links(launch->logical ? launch->logical : found ? found : launch->program);
    const char *image = launch->logical ? launch->program : program;
    if (launch_is_script(image)) return launch_run_script(image, argc, argv, launch_script_prepared);
    if (!launch->helper && launch_has_own_name(argv[0])) argv[0] = program;
    if (launch->logical) setenv("X64_IMAGE", image, 1);
    return start_again(program, argv, launch->helper ? "run" : "app");
}

static int begin(int argc, char **argv)
{
    struct launch launch = {0};
    if (argc > 2 && !strcmp(argv[1], X64_RUN)) return start_again(argv[2], argv + 2, "run");
    int launched = launch_from_bundle(&launch);
    if (launched > 0 || (launched < 0 && launch_bare(&launch))) return run_wrapped(&launch, argc, argv);
    int check = argc > 1 && !strcmp(argv[1], "--check"), json = check && argc > 2 && !strcmp(argv[2], "--json");
    if (argc >= 2 + check + json) return start_again(argv[1 + check + json], argv + 1 + check + json, json ? "json" : check ? "check" : "run");
    char path[PATH_MAX];
    uint32_t size = sizeof(path);
    if (!_NSGetExecutablePath(path, &size) && strstr(path, ".app/Contents/MacOS/")) {
        static const char why[] = "the app does not say any more which program 32Silicon is to run. Patch or export the app again";
        launch_log_by_name();
        s32_error("%s", why);
        x64_not_loaded(why);
        return 66;
    }
    fprintf(stderr, "usage: x64silicon [--check [--json]] <x86_64 program> [arguments...]\n");
    return 64;
}

int main(int argc, char **argv)
{
    const char *started = getenv("X64_STARTED"), *program = getenv("X64_PROGRAM"), *image = getenv("X64_IMAGE");
    if (!started || !program) return begin(argc, argv);
    int check = !strcmp(started, "check"), json = !strcmp(started, "json"), app = !strcmp(started, "app");
    program = strdup(program);
    if (image) {
        x64_shown_path = program;
        program = strdup(image);
    }
    CFBundleGetMainBundle();
    x64_started();
    s32_log_init();
    if (json) return x64_check_json(program);
    if (check) return x64_check(program);
    int status = x64_main(program, argc, argv, environ);
    if (app && x64_load_error[0]) x64_not_loaded(x64_load_error);
    return status;
}
