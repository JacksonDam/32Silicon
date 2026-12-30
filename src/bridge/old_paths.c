#include "bridge.h"
#include "../loader/loader.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Administrators could write to these two, and programs kept there what all users share. Only root can today. So what is not
   there and cannot be made there goes to a folder of the user's, and is looked for in it. */
static const char *const shared[] = {"/Library/Application Support/", "/Library/Preferences/"};
enum { NSHARED = sizeof(shared) / sizeof(shared[0]) };

static int instead(size_t k, char *out, size_t size)
{
    const char *home = getenv("HOME");
    int n = home && *home ? snprintf(out, size, "%s/Library/Application Support/32Silicon%s", home, shared[k]) : 0;
    return n > 0 && (size_t)n < size;
}

const char *s32_library_file(const char *path, char *out, size_t size)
{
    if (!path || strncmp(path, "/Library/", 9)) return path;
    for (size_t k = 0; k < NSHARED; ++k) {
        size_t length = strlen(shared[k]);
        if (strncmp(path, shared[k], length)) continue;
        size_t name = strcspn(path + length, "/");
        char there[PATH_MAX];
        struct stat st;
        if (!name || (size_t)snprintf(there, sizeof(there), "%.*s", (int)(length + name), path) >= sizeof(there)) return path;
        if (lstat(there, &st) == 0 || errno != ENOENT || access(shared[k], W_OK) == 0 || !instead(k, there, sizeof(there)))
            return path;
        return (size_t)snprintf(out, size, "%s%s", there, path + length) < size ? out : path;
    }
    return path;
}

/* before something is made at a path from s32_library_file */
void s32_library_ready(const char *path)
{
    for (size_t k = 0; k < NSHARED; ++k) {
        char base[PATH_MAX];
        struct stat st;
        if (!instead(k, base, sizeof(base)) || strncmp(path, base, strlen(base)) || stat(base, &st) == 0) continue;
        for (char *p = strchr(base + 1, '/'); p; p = strchr(p + 1, '/')) {
            *p = '\0';
            mkdir(base, 0755);
            *p = '/';
        }
    }
}

/* HFS+ took FILE/rsrc for the resource fork of a file until 10.6 */
static const char *fork_path(const char *path, char *out, size_t size)
{
    size_t length = strlen(path);
    struct stat st;
    char file[PATH_MAX], target[PATH_MAX];
    if (length < 6 || length >= size || strcmp(path + length - 5, "/rsrc")) return path;
    snprintf(file, sizeof(file), "%.*s", (int)(length - 5), path);
    if (stat(file, &st) != 0 || !S_ISREG(st.st_mode)) return path;
    int link = lstat(file, &st) == 0 && S_ISLNK(st.st_mode) && realpath(file, target);
    return (size_t)snprintf(out, size, "%s/..namedfork/rsrc", link ? target : file) < size ? out : path;
}

const char *s32_old_path(const char *path)
{
    static _Thread_local char files[2][PATH_MAX];
    static _Thread_local unsigned turn;
    if (!path) return path;
    char library[PATH_MAX], *out = files[turn & 1];
    const char *found = s32_library_file(path, library, sizeof(library)), *fork = fork_path(found, out, PATH_MAX);
    if (fork == path) return path;
    if (fork != out) strlcpy(out, fork, PATH_MAX);
    ++turn;
    return out;
}

/* A patched program has the runtime at its path. A program that reads its file, like a projector with its film at the end, is to
   find itself there. */
const char *s32_program_file(const char *path)
{
    const char *shown = loader_process.executable_path, *image = loader_main ? loader_main->path : NULL;
    if (!path || !shown || !image || !strcmp(shown, image)) return path;
    const char *name = strrchr(path, '/'), *known = strrchr(shown, '/');
    if (strcmp(name ? name + 1 : path, known ? known + 1 : shown)) return path;
    struct stat a, b;
    return stat(path, &a) == 0 && stat(shown, &b) == 0 && a.st_ino == b.st_ino && a.st_dev == b.st_dev ? image : path;
}

int64_t s32_file_size(const char *path, int64_t size)
{
    const char *program = s32_program_file(path);
    struct stat st;
    return program != path && stat(program, &st) == 0 ? st.st_size : size;
}

const char *s32_read_file(const char *path) { return s32_program_file(s32_system_file(path)); }

const char *s32_new_file(const char *path)
{
    const char *file = s32_system_file(path);
    if (file && file != path) s32_library_ready(file);
    return file;
}

int s32_is_shared_library(const char *path)
{
    for (size_t k = 0; path && k < NSHARED; ++k) {
        size_t length = strlen(shared[k]) - 1;
        if (!strncmp(path, shared[k], length) && !path[length + (path[length] == '/')]) return 1;
    }
    return 0;
}
