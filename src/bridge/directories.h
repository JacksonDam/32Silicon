#ifndef S32_DIRECTORIES_H
#define S32_DIRECTORIES_H

#include <dirent.h>
#include <stddef.h>
#include <stdint.h>

/* Directory streams in the order of an HFS+ disk: by name, ignoring case. */
struct s32_dir;
struct s32_dir *s32_opendir(const char *path);
struct s32_dir *s32_fdopendir(int fd);
const struct dirent *s32_readdir(struct s32_dir *d);
void s32_rewinddir(struct s32_dir *d);
long s32_telldir(struct s32_dir *d);
void s32_seekdir(struct s32_dir *d, long position);
int s32_dirfd(struct s32_dir *d);
int s32_closedir(struct s32_dir *d);
uint32_t s32_count_entries(const char *path);
void s32_fill_dirent(uint32_t at, const struct dirent *e, int wide);

struct __CFArray;
const struct __CFArray *s32_folder_order(const struct __CFArray *items);
size_t s32_fold_name(const char *name, size_t length, uint16_t *key, size_t room);
void s32_note_list(const char *folder, const char *name); /* what a property list says, for the log */
int s32_name_order(const char *a, const char *b);
int s32_path_order(const char *a, const char *b);

#endif
