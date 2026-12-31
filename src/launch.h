#ifndef S32_LAUNCH_H
#define S32_LAUNCH_H

#include <limits.h>

struct launch {
    char *program;
    char *logical;
    char *bundle;
    int helper;
};

void launch_log_to_file(const char *title, int helper);
void launch_default_record(const char *title);
int launch_bare(struct launch *out);
void launch_log_by_name(void);
int launch_wrapped_image(const char *program, char image[PATH_MAX]);
int launch_is_script(const char *path);
int launch_run_script(const char *script, int argc, char **argv, int (*prepared)(const char *bundle));
int launch_has_own_name(const char *name);

/* launch.c, on arm64 in libs32host.dylib */
int launch_from_bundle(struct launch *out);
char *launch_bundle_executable(const char *path);
int launch_script_prepared(const char *bundle);

#endif
