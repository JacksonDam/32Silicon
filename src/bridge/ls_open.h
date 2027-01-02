#pragma once

#include <CoreServices/CoreServices.h>
#include <limits.h>

OSStatus s32_ls_check_items(CFArrayRef urls);
void s32_not_started(const char *path, const char *why);
/* put before the names of dyld settings a program gives its child, until that child takes them back */
#define S32_CHILD_DYLD "S32_CHILD_"
const char *s32_runtime_path(void);
int s32_is_guest_program(const char *path);
char **s32_tool_arguments(const char *path, char **args);
int s32_start_program(const char *path, char **argv, char **envp, pid_t *pid);

/* Whether s32_start_program started this process and it still runs; with a signal, it gets that too. */
int s32_started_program(pid_t pid, int signal);

/* The same for a process serial number at psn that this program got when it opened another one: the process or 0. */
pid_t s32_opened_process(uint32_t psn, int signal);

/* The programs that this one opened and that still run, by the low half of their serial numbers: the one after number (0
   for the first) or 0, the path that the program gave for one, and the program in there. */
uint32_t s32_next_opened(uint32_t number);
int s32_opened_app(uint32_t number, char app[PATH_MAX]);
int s32_opened_program(uint32_t number, char program[PATH_MAX]);
uint32_t s32_opened_number(pid_t pid);

/* Opens the documents of an 'odoc' event in such a program. procNotFound: it has to go another way. */
OSStatus s32_open_documents(uint32_t number, const AppleEvent *event);
