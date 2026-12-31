#ifndef S32_SHOWN_FOLDER_H
#define S32_SHOWN_FOLDER_H

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static inline size_t s32_within(const char *path, const char *folder)
{
    size_t length = folder ? strlen(folder) : 0;
    return length && !strncmp(path, folder, length) && (!path[length] || path[length] == '/') ? length : 0;
}

/* Foundation leaves /private out of the paths in /private/var and /private/tmp. */
static inline const char *s32_without_private(const char *path) { return path && !strncmp(path, "/private/", 9) ? path + 8 : NULL; }

/* An exported app's folder goes by the link that launch.c made for it. */
static inline void s32_show_folder(char *path, size_t size)
{
    const char *folder = getenv("S32_GUEST_FOLDER"), *shown = getenv("S32_SHOWN_FOLDER");
    if (!folder || !shown) return;
    size_t length = s32_within(path, folder);
    if (!length) length = s32_within(path, s32_without_private(folder));
    if (!length) length = s32_within(path, s32_without_private(shown));
    if (!length) return;
    char result[PATH_MAX];
    if ((size_t)snprintf(result, sizeof(result), "%s%s", shown, path + length) < sizeof(result)) strlcpy(path, result, size);
}

/* The program is not to know that it is a link: Qt 4 looks at every folder above its program, and lost its path there. */
static inline int s32_is_shown_folder(const char *path)
{
    const char *shown = path ? getenv("S32_SHOWN_FOLDER") : NULL;
    const char *bare = s32_without_private(shown);
    return shown && (!strcmp(path, shown) || (bare && !strcmp(path, bare)));
}

/* For functions that would show the link: the folder itself. */
static inline const char *s32_behind_link(const char *path)
{
    const char *folder = s32_is_shown_folder(path) ? getenv("S32_GUEST_FOLDER") : NULL;
    return folder ? folder : path;
}

static inline int s32_lstat(const char *path, struct stat *st) { return s32_is_shown_folder(path) ? stat(path, st) : lstat(path, st); }

#endif
