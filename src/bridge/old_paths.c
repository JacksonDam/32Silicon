#include "bridge.h"
#include "../loader/loader.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Administrators could write to these two, and programs kept there what all users share. Only root can today. So what is not
   there and cannot be made there goes to a folder of the user's, and is looked for in it. */
static const char *const shared[] = {"/Library/Application Support", "/Library/Preferences"};
enum { NSHARED = sizeof(shared) / sizeof(shared[0]) };

#define USERS "/Library/Application Support/32Silicon"

static _Atomic int working_in; /* 1 + the one of them that relative paths start in */

static int instead(size_t k, char *out, size_t size)
{
    const char *home = s32_home();
    int n = home && *home ? snprintf(out, size, "%s" USERS "%s/", home, shared[k]) : 0;
    return n > 0 && (size_t)n < size;
}

static const char *past_slashes(const char *p)
{
    while (*p == '/' || (*p == '.' && (p[1] == '/' || !p[1]))) ++p;
    return p;
}

/* What follows the folder in a path, NULL for a path that leads elsewhere */
static const char *inside(const char *path, const char *folder)
{
    while (*folder == '/') {
        if (*path != '/') return NULL;
        path = past_slashes(path);
        for (++folder; *folder && *folder != '/'; ++folder, ++path)
            if (tolower((unsigned char)*path) != tolower((unsigned char)*folder)) return NULL;
    }
    return !*path ? path : *path == '/' ? past_slashes(path) : NULL;
}

static const char *shared_part(const char *path, size_t *which)
{
    if (!path || !*path) return NULL;
    if (*path != '/') {
        *which = (size_t)working_in - 1;
        return working_in ? past_slashes(path) : NULL;
    }
    for (size_t k = 0; k < NSHARED; ++k) {
        const char *rest = inside(path, shared[k]);
        *which = k;
        if (rest) return rest;
    }
    return NULL;
}

const char *s32_library_file(const char *path, char *out, size_t size)
{
    size_t k;
    const char *rest = shared_part(path, &k);
    size_t name = rest ? strcspn(rest, "/") : 0;
    char there[PATH_MAX];
    struct stat st;
    if (!name || (size_t)snprintf(there, sizeof(there), "%s/%.*s", shared[k], (int)name, rest) >= sizeof(there)) return path;
    if (lstat(there, &st) == 0 || errno != ENOENT || access(shared[k], W_OK) == 0 || !instead(k, there, sizeof(there)))
        return path;
    return (size_t)snprintf(out, size, "%s%s", there, rest) < size ? out : path;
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

/* The folder the program knows, for the one of the user's that stands for it */
const char *s32_library_folder(const char *path)
{
    const char *users = strstr(path, USERS "/");
    for (size_t k = 0; users && k < NSHARED; ++k)
        if (!strcmp(users + strlen(USERS), shared[k])) return shared[k];
    return path;
}

/* For one of the shared folders its name, and in out the user's folder with the rest of what it holds */
const char *s32_library_rest(const char *path, char *out, size_t size)
{
    size_t k;
    const char *rest = shared_part(path, &k);
    return rest && !*rest && access(shared[k], W_OK) != 0 && instead(k, out, size) ? shared[k] : NULL;
}

int s32_access(const char *path, int mode)
{
    size_t k;
    const char *rest = mode & W_OK ? shared_part(path, &k) : NULL;
    return access(path, rest && !*rest ? mode & ~W_OK : mode);
}

int s32_chdir(int result)
{
    char now[PATH_MAX];
    int saved = errno, found = 0;
    if (result) return result;
    if (getcwd(now, sizeof(now)))
        for (int k = 0; k < NSHARED; ++k)
            if (!strcasecmp(now, shared[k])) found = k + 1;
    working_in = found;
    errno = saved;
    return result;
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

/* The files the program asked for last in the folders where settings are kept */
enum { KEPT = 128 };
static pthread_mutex_t settings_lock = PTHREAD_MUTEX_INITIALIZER;
static struct { char *path; uint32_t hash; } settings[KEPT];
static unsigned nsettings;

void s32_note_settings(const char *path)
{
    static const char *const folders[] = {"/Library/Application Support/", "/Library/Preferences/", "/Documents/"};
    static const char steam[] = "/Library/Application Support/Steam/";
    const char *home = path && *path == '/' ? s32_home() : NULL;
    size_t length = home ? strlen(home) : 0;
    if (!length || strncmp(path, home, length)) return;
    int kept = 0;
    for (size_t k = 0; k < sizeof(folders) / sizeof(folders[0]); ++k) kept |= !strncmp(path + length, folders[k], strlen(folders[k]));
    if (!kept || !strncmp(path + length, steam, sizeof(steam) - 1)) return;
    uint32_t hash = 2166136261u;
    for (const char *p = path; *p; ++p) hash = (hash ^ (uint8_t)*p) * 16777619u;
    pthread_mutex_lock(&settings_lock);
    int known = 0;
    for (unsigned k = 0; k < KEPT && k < nsettings && !known; ++k) known = settings[k].hash == hash && !strcmp(settings[k].path, path);
    if (!known) {
        unsigned k = nsettings++ % KEPT;
        free(settings[k].path);
        settings[k].path = strdup(path);
        settings[k].hash = hash;
    }
    pthread_mutex_unlock(&settings_lock);
}

unsigned s32_settings_noted(void)
{
    pthread_mutex_lock(&settings_lock);
    unsigned n = nsettings;
    pthread_mutex_unlock(&settings_lock);
    return n;
}

char *s32_settings_file(unsigned k)
{
    pthread_mutex_lock(&settings_lock);
    char *path = k < KEPT && k < nsettings ? strdup(settings[k].path) : NULL;
    pthread_mutex_unlock(&settings_lock);
    return path;
}
