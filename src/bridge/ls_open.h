#pragma once

#include <CoreServices/CoreServices.h>

OSStatus s32_ls_check_items(CFArrayRef urls);
void s32_not_started(const char *path, const char *why);
/* put before the names of dyld settings a program gives its child, until that child takes them back */
#define S32_CHILD_DYLD "S32_CHILD_"
const char *s32_runtime_path(void);
int s32_is_guest_program(const char *path);
char **s32_tool_arguments(const char *path, char **args);
int s32_start_program(const char *path, char **argv, char **envp, pid_t *pid);
