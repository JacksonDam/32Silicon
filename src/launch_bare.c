#include "launch.h"
#include "log.h"
#include "bridge/shown_folder.h"

#include <errno.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

void launch_log_to_file(const char *title, int helper)
{
    if ((isatty(2) && getenv("TERM")) || getenv("S32_NO_LOG_FILE") || !geteuid()) return; /* root's file would stay in the user's folder */
    const char *home = getenv("HOME");
    char directory[PATH_MAX], path[PATH_MAX];
    const char *parts[] = {"/Library", "/Library/Logs", "/Library/Logs/32Silicon"};
    for (size_t k = 0; k < sizeof(parts) / sizeof(parts[0]); ++k) {
        snprintf(directory, sizeof(directory), "%s%s", home ? home : "/tmp", parts[k]);
        mkdir(directory, 0755);
    }
    snprintf(path, sizeof(path), "%s/%s.log", directory, title);
    struct stat out;
    int read_by_another = helper && fstat(1, &out) == 0 && !S_ISCHR(out.st_mode);
    int file = open(path, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (file < 0) return;
    dup2(file, 2);
    if (file != 2) close(file);
    setvbuf(stderr, NULL, _IONBF, 0);
    s32_log_opened(path);
    if (read_by_another) return;
    dup2(2, 1);
    setvbuf(stdout, NULL, _IOLBF, 0);
}

/* for a runtime that lacks the library it reads its app with: the app's log bears the name of its folder */
void launch_log_by_name(void)
{
    char path[PATH_MAX];
    uint32_t length = sizeof(path);
    if (s32_log_in_file() || _NSGetExecutablePath(path, &length) != 0) return;
    char *end = strstr(path, ".app/Contents/MacOS/");
    if (!end) return;
    *end = '\0';
    char *title = strrchr(path, '/');
    launch_log_to_file(title ? title + 1 : path, 0);
}

void launch_default_record(const char *title)
{
    const char *home = getenv("HOME");
    if (getenv("S32_RECORD") || !home || !geteuid()) return;
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/Library/Logs/32Silicon", home);
    if (access(path, F_OK) != 0) return;
    snprintf(path, sizeof(path), "%s/Library/Logs/32Silicon/%s.record.json", home, title);
    setenv("S32_RECORD", path, 1);
}

static int regular_file(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

/* The 32-bit program that was moved aside when the runtime took its place. */
int launch_wrapped_image(const char *program, char image[PATH_MAX])
{
    const char *slash = strrchr(program, '/');
    int folder = slash ? (int)(slash - program) : 1;
    const char *dir = slash ? program : ".", *name = slash ? slash + 1 : program;
    if (snprintf(image, PATH_MAX, "%.*s/32Silicon/%s", folder, dir, name) < PATH_MAX && regular_file(image)) return 1;
    return snprintf(image, PATH_MAX, "%.*s/../SharedSupport/32Silicon/Images/%s", folder, dir, name) < PATH_MAX &&
           regular_file(image);
}

int launch_bare(struct launch *out)
{
    char executable[PATH_MAX], guest[PATH_MAX], title[256];
    uint32_t length = sizeof(executable);
    if (_NSGetExecutablePath(executable, &length) != 0) return 0;
    char *slash = strrchr(executable, '/');
    if (!slash) return 0;
    *slash = '\0';
    snprintf(guest, sizeof(guest), "%s/32Silicon/%s", executable, slash + 1);
    if (access(guest, F_OK) != 0) return 0;
    const char *folder = strrchr(executable, '/');
    snprintf(title, sizeof(title), "%s", folder ? folder + 1 : slash + 1);
    for (char *p = title; *p; ++p)
        if (*p == '/') *p = '-';
    *slash = '/';
    out->helper = strstr(executable, ".app/Contents/") != NULL;
    launch_log_to_file(title, out->helper);
    s32_log_init();
    launch_default_record(title);
    out->program = strdup(guest);
    s32_show_folder(executable, sizeof(executable));
    out->logical = strdup(executable);
    return 1;
}

int launch_is_script(const char *path)
{
    char magic[2] = {0};
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 0;
    ssize_t n = read(fd, magic, 2);
    close(fd);
    return n == 2 && magic[0] == '#' && magic[1] == '!';
}

int launch_run_script(const char *script, int argc, char **argv, int (*prepared)(const char *bundle))
{
    char bundle[PATH_MAX];
    snprintf(bundle, sizeof(bundle), "%s", script);
    char *contents = NULL;
    for (char *found = strstr(bundle, "/Contents/MacOS/"); found; found = strstr(found + 1, "/Contents/MacOS/"))
        contents = found;
    if (contents) *contents = '\0';
    if (!contents || !prepared(bundle)) {
        s32_error("%s is a script, and the programs it starts have not been prepared; export the app with "
                  "the 32Silicon app to run it", script);
        return 66;
    }
    char *script_argv[argc + 1];
    script_argv[0] = (char *)script;
    for (int k = 1; k < argc; ++k) script_argv[k] = argv[k];
    script_argv[argc] = NULL;
    if (s32_log_in_file()) s32_note("running the script %s", script);
    else s32_debug("running the script %s", script);
    fflush(stdout);
    fflush(stderr);
    execv(script, script_argv);
    s32_error("could not run %s: %s", script, strerror(errno));
    return 71;
}

/* Some launchers put the first option where the program's name belongs, and the game looks for it there. */
int launch_has_own_name(const char *name)
{
    char own[PATH_MAX];
    uint32_t size = sizeof(own);
    if (!name || !*name || _NSGetExecutablePath(own, &size) != 0) return 1;
    const char *a = strrchr(name, '/'), *b = strrchr(own, '/');
    return !strcmp(a ? a + 1 : name, b ? b + 1 : own);
}
