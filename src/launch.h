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

#endif
