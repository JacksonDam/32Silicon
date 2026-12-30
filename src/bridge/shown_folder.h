#ifndef S32_SHOWN_FOLDER_H
#define S32_SHOWN_FOLDER_H

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* An exported app's folder goes by the link that launch.c made for it. */
static inline void s32_show_folder(char *path, size_t size)
{
    const char *folder = getenv("S32_GUEST_FOLDER"), *shown = getenv("S32_SHOWN_FOLDER");
    size_t length = folder && shown ? strlen(folder) : 0;
    if (!length || strncmp(path, folder, length) || (path[length] && path[length] != '/')) return;
    char result[PATH_MAX];
    if ((size_t)snprintf(result, sizeof(result), "%s%s", shown, path + length) < sizeof(result)) strlcpy(path, result, size);
}

/* The program is not to know that it is a link: Qt 4 looks at every folder above its program, and lost its path there. */
static inline int s32_is_shown_folder(const char *path)
{
    const char *shown = path ? getenv("S32_SHOWN_FOLDER") : NULL;
    return shown && !strcmp(path, shown);
}

/* For functions that would show the link: the folder itself. */
static inline const char *s32_behind_link(const char *path)
{
    const char *folder = s32_is_shown_folder(path) ? getenv("S32_GUEST_FOLDER") : NULL;
    return folder ? folder : path;
}

static inline int s32_lstat(const char *path, struct stat *st) { return s32_is_shown_folder(path) ? stat(path, st) : lstat(path, st); }

#endif
