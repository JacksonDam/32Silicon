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

/* Administrators could write to these, and programs kept there what all users share. Only root can today. So what is not
   there and cannot be made there goes to a folder of the user's, and is looked for in it. */
static const char *const shared[] = {"/Library/Application Support", "/Library/Preferences", "/Library/Audio"};
enum { NSHARED = sizeof(shared) / sizeof(shared[0]) };

#define USERS "/Library/Application Support/32Silicon"

static _Atomic int working_in; /* 1 + the one of them that relative paths start in */

/* A Mac answers with the first of them when a program names no domain. The program gets the user's, where every call can
   write. What is not in that one is looked for in the shared one. Here it is as HOME has it and without links. */
static _Atomic(char *) users[2];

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

void s32_library_any_domain(void)
{
    const char *home = s32_home();
    char path[PATH_MAX], real[PATH_MAX];
    if (!home || !*home || (size_t)snprintf(path, sizeof(path), "%s%s", home, shared[0]) >= sizeof(path)) return;
    if (users[0] && !strcmp(users[0], path)) return;
    if (!realpath(path, real) && realpath(home, real)) strlcat(real, shared[0], sizeof(real));
    users[1] = strdup(real);
    users[0] = strdup(path);
}

static const char *users_part(const char *path)
{
    static const char ours[] = "32Silicon";
    for (int k = 0; path && *path == '/' && k < 2; ++k) {
        const char *rest = users[k] ? inside(path, users[k]) : NULL;
        if (rest && *rest) return strcspn(rest, "/") == sizeof(ours) - 1 && !strncasecmp(rest, ours, sizeof(ours) - 1) ? NULL : rest;
    }
    return NULL;
}

static void make_folders(const char *path)
{
    char folder[PATH_MAX];
    if (strlcpy(folder, path, sizeof(folder)) >= sizeof(folder)) return;
    for (char *p = strchr(folder + 1, '/'); p; p = strchr(p + 1, '/')) {
        *p = '\0';
        mkdir(folder, 0755);
        *p = '/';
    }
    mkdir(folder, 0755);
}

static int is_folder(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

/* name is where in path the names below the shared folder begin */
static int in_bundle(const char *path, size_t name)
{
    char part[PATH_MAX];
    for (size_t n = name + strcspn(path + name, "/");; n += 1 + strcspn(path + n + 1, "/")) {
        if ((size_t)snprintf(part, sizeof(part), "%.*s/Contents", (int)n, path) >= sizeof(part) || access(part, F_OK) == 0) return 1;
        if (!path[n]) return 0;
    }
}

/* A folder that is only in the shared one is made in the user's too, so that calls that know nothing of this can write in it. */
static const char *users_file(const char *path, const char *rest, char *out, size_t size)
{
    char all[PATH_MAX];
    struct stat st;
    if (lstat(path, &st) == 0 || errno != ENOENT) return path;
    if ((size_t)snprintf(all, sizeof(all), "%s/%s", shared[0], rest) >= sizeof(all)) return path;
    if (s32_library_file(all, out, size) == all && strlcpy(out, all, size) >= size) return path;
    if (stat(out, &st) != 0) return path;
    if (!S_ISDIR(st.st_mode) || in_bundle(out, strlen(out) - strlen(rest))) return out;
    make_folders(path);
    return is_folder(path) ? path : out;
}

static int can_be_made(const char *path, size_t folder)
{
    char there[PATH_MAX];
    if (strlcpy(there, path, sizeof(there)) >= sizeof(there)) return 1;
    for (char *slash; (slash = strrchr(there, '/')) && (size_t)(slash - there) >= folder;) {
        *slash = '\0';
        if (access(there, W_OK) == 0) return 1;
        if (errno != ENOENT) return 0;
    }
    return 0;
}

const char *s32_library_file(const char *path, char *out, size_t size)
{
    size_t k;
    const char *mine = users_part(path), *rest = mine ? NULL : shared_part(path, &k);
    char there[PATH_MAX];
    struct stat st;
    if (mine) return users_file(path, mine, out, size);
    if (!rest || !*rest || (size_t)snprintf(there, sizeof(there), "%s/%s", shared[k], rest) >= sizeof(there)) return path;
    if (lstat(there, &st) == 0 || errno != ENOENT || can_be_made(there, strlen(shared[k])) || !instead(k, there, sizeof(there)))
        return path;
    return (size_t)snprintf(out, size, "%s%s", there, rest) < size ? out : path;
}

/* before something is made at a path from s32_library_file */
void s32_library_ready(const char *path)
{
    char base[PATH_MAX], folder[PATH_MAX], known[PATH_MAX];
    const char *slash = strrchr(path, '/');
    if (!slash) return;
    snprintf(folder, sizeof(folder), "%.*s", (int)(slash - path), path);
    if (users_part(folder)) s32_library_file(folder, known, sizeof(known));
    for (size_t k = 0; k < NSHARED; ++k) {
        if (!instead(k, base, sizeof(base)) || strncmp(path, base, strlen(base)) || is_folder(folder)) continue;
        const char *rest = path + strlen(base);
        snprintf(known, sizeof(known), "%s/%.*s", shared[k], slash > rest ? (int)(slash - rest) : 0, rest);
        if (is_folder(known)) make_folders(folder);
    }
}

/* The folder the program knows, for the one of the user's that stands for it: the end of path, or path */
const char *s32_library_folder(const char *path)
{
    const char *stand_in = strstr(path, USERS "/"), *known = stand_in ? stand_in + strlen(USERS) : NULL;
    for (size_t k = 0; known && k < NSHARED; ++k) {
        size_t n = strlen(shared[k]);
        if (!strncmp(known, shared[k], n) && (!known[n] || (known[n] == '/' && is_folder(known)))) return known;
    }
    return path;
}

int s32_library_behind(const char *path, char *out, size_t size)
{
    size_t k;
    char all[PATH_MAX], base[PATH_MAX];
    const char *mine = users_part(path), *rest = mine ? NULL : shared_part(path, &k);
    if (mine) {
        if ((size_t)snprintf(all, sizeof(all), "%s/%s", shared[0], mine) >= sizeof(all)) return 0;
        if (s32_library_file(all, out, size) == all) strlcpy(out, all, size);
        return is_folder(out);
    }
    if (!rest || access(shared[k], W_OK) == 0 || !instead(k, base, sizeof(base))) return 0;
    return (size_t)snprintf(out, size, "%s%s", base, rest) < size && is_folder(out);
}

int s32_access(const char *path, int mode)
{
    size_t k;
    const char *rest = mode & W_OK ? shared_part(path, &k) : NULL;
    return access(path, rest && (!*rest || is_folder(path)) ? mode & ~W_OK : mode);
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
    if (length < 6 || length >= size || strcmp(path + length - 5, "/rsrc") || s32_os_release() > 6) return path;
    snprintf(file, sizeof(file), "%.*s", (int)(length - 5), path);
    if (stat(file, &st) != 0 || !S_ISREG(st.st_mode)) return path;
    int link = lstat(file, &st) == 0 && S_ISLNK(st.st_mode) && realpath(file, target);
    return (size_t)snprintf(out, size, "%s/..namedfork/rsrc", link ? target : file) < size ? out : path;
}

/* Apple's programs moved to /System/Applications in macOS 10.15, and System Preferences got another name in macOS 13. */
static const char *moved_program(const char *path, char *out, size_t size)
{
    static const char before[] = "/Applications/", preferences[] = "System Preferences.app";
    struct stat st;
    if (strncmp(path, before, sizeof(before) - 1) || lstat(path, &st) == 0 || errno != ENOENT) return path;
    const char *rest = path + sizeof(before) - 1, *more = rest + sizeof(preferences) - 1;
    if ((size_t)snprintf(out, size, "/System%s", path) < size && lstat(out, &st) == 0) return out;
    if (strncmp(rest, preferences, sizeof(preferences) - 1) || (*more && *more != '/')) return path;
    return (size_t)snprintf(out, size, "/System/Applications/System Settings.app%s", more) < size && lstat(out, &st) == 0 ? out : path;
}

const char *s32_old_path(const char *path)
{
    static _Thread_local char files[2][PATH_MAX];
    static _Thread_local unsigned turn;
    if (!path) return path;
    char library[PATH_MAX], *out = files[turn & 1];
    const char *found = s32_library_file(path, library, sizeof(library));
    if (found == path) found = moved_program(path, library, sizeof(library));
    const char *fork = fork_path(found, out, PATH_MAX);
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

static int can_be_replaced(const char *file)
{
    char folder[PATH_MAX];
    const char *slash = strrchr(file, '/');
    if (!slash || access(file, W_OK) != 0) return 0;
    snprintf(folder, sizeof(folder), "%.*s", (int)(slash - file), file);
    return access(folder, W_OK) == 0;
}

const char *s32_new_file(const char *path)
{
    const char *file = s32_system_file(path);
    if (!file) return file;
    if (file != path && users_part(path) && !can_be_replaced(file)) file = path;
    if (file != path || users_part(path)) s32_library_ready(file);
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
