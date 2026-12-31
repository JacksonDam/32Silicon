/* The functions about files with inode numbers of 32 bits. Programs for macOS 10.5 and before call them, and only Intel has
   them. This folder is Intel code. */
#define _DARWIN_NO_64_BIT_INODE
#include <dirent.h>
#include <errno.h>
#include <fts.h>
#include <ftw.h>
#include <pthread.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>

struct dirent64 __DARWIN_STRUCT_DIRENTRY;

extern int new_stat(const char *, struct stat64 *) __asm("_stat$INODE64");
extern int new_lstat(const char *, struct stat64 *) __asm("_lstat$INODE64");
extern int new_fstat(int, struct stat64 *) __asm("_fstat$INODE64");
extern int new_fstatat(int, const char *, struct stat64 *, int) __asm("_fstatat$INODE64");
extern int new_statfs(const char *, struct statfs64 *) __asm("_statfs$INODE64");
extern int new_fstatfs(int, struct statfs64 *) __asm("_fstatfs$INODE64");
extern int new_getfsstat(struct statfs64 *, int, int) __asm("_getfsstat$INODE64");
extern struct dirent64 *new_readdir(DIR *) __asm("_readdir$INODE64");
extern int new_closedir(DIR *) __asm("_closedir$NOCANCEL");

static int narrow(int result, const struct stat64 *from, struct stat *to)
{
    if (result) return result;
    memset(to, 0, sizeof(*to));
#define SAME(f) to->f = from->f
    SAME(st_dev), SAME(st_mode), SAME(st_nlink), SAME(st_uid), SAME(st_gid), SAME(st_rdev), SAME(st_atimespec), SAME(st_mtimespec);
    SAME(st_ctimespec), SAME(st_size), SAME(st_blocks), SAME(st_blksize), SAME(st_flags), SAME(st_gen);
    to->st_ino = (ino_t)from->st_ino;
    return 0;
}

int stat(const char *path, struct stat *out)
{
    struct stat64 s;
    return narrow(new_stat(path, &s), &s, out);
}

int lstat(const char *path, struct stat *out)
{
    struct stat64 s;
    return narrow(new_lstat(path, &s), &s, out);
}

int fstat(int file, struct stat *out)
{
    struct stat64 s;
    return narrow(new_fstat(file, &s), &s, out);
}

int fstatat(int folder, const char *path, struct stat *out, int flags)
{
    struct stat64 s;
    return narrow(new_fstatat(folder, path, &s, flags), &s, out);
}

static int narrow_volume(int result, const struct statfs64 *from, struct statfs *to)
{
    if (result) return result;
    memset(to, 0, sizeof(*to));
    to->f_otype = to->f_type = (short)from->f_type;
    to->f_oflags = (short)from->f_flags;
    to->f_bsize = from->f_bsize;
    to->f_iosize = from->f_iosize;
    to->f_blocks = (long)from->f_blocks;
    to->f_bfree = (long)from->f_bfree;
    to->f_bavail = (long)from->f_bavail;
    to->f_files = (long)from->f_files;
    to->f_ffree = (long)from->f_ffree;
    SAME(f_fsid), SAME(f_owner);
    to->f_flags = from->f_flags;
    strlcpy(to->f_fstypename, from->f_fstypename, sizeof(to->f_fstypename));
    strlcpy(to->f_mntonname, from->f_mntonname, sizeof(to->f_mntonname));
    strlcpy(to->f_mntfromname, from->f_mntfromname, sizeof(to->f_mntfromname));
    return 0;
}

int statfs(const char *path, struct statfs *out)
{
    struct statfs64 s;
    return narrow_volume(new_statfs(path, &s), &s, out);
}

int fstatfs(int file, struct statfs *out)
{
    struct statfs64 s;
    return narrow_volume(new_fstatfs(file, &s), &s, out);
}

int getfsstat(struct statfs *out, int size, int flags)
{
    if (!out) return new_getfsstat(NULL, 0, flags);
    int room = size / (int)sizeof(*out);
    struct statfs64 *s = calloc((size_t)room + 1, sizeof(*s));
    int count = s ? new_getfsstat(s, room * (int)sizeof(*s), flags) : -1;
    for (int k = 0; k < count; ++k) narrow_volume(0, &s[k], &out[k]);
    free(s);
    return count;
}

int getmntinfo(struct statfs **out, int flags)
{
    static struct statfs *volumes;
    int count = getfsstat(NULL, 0, MNT_NOWAIT) + 4;
    volumes = reallocf(volumes, (size_t)count * sizeof(*volumes));
    if (!volumes) return 0;
    *out = volumes;
    count = getfsstat(volumes, count * (int)sizeof(*volumes), flags);
    return count < 0 ? 0 : count;
}

/* Folders. An entry lives until the next one of the same folder. */

struct folder {
    struct folder *next;
    DIR *of;
    struct dirent entry;
};
static struct folder *folders;
static pthread_mutex_t folders_lock = PTHREAD_MUTEX_INITIALIZER;

static struct dirent *narrow_entry(const struct dirent64 *from, struct dirent *to)
{
    size_t length = from->d_namlen < sizeof(to->d_name) ? from->d_namlen : sizeof(to->d_name) - 1;
    to->d_ino = (ino_t)from->d_ino;
    to->d_type = from->d_type;
    to->d_namlen = (uint8_t)length;
    to->d_reclen = (uint16_t)((offsetof(struct dirent, d_name) + length + 4) & ~(size_t)3);
    memcpy(to->d_name, from->d_name, length);
    to->d_name[length] = '\0';
    return to;
}

struct dirent *readdir(DIR *of)
{
    struct dirent64 *entry = new_readdir(of);
    if (!entry) return NULL;
    pthread_mutex_lock(&folders_lock);
    struct folder *f = folders;
    while (f && f->of != of) f = f->next;
    if (!f && (f = calloc(1, sizeof(*f)))) {
        f->of = of;
        f->next = folders;
        folders = f;
    }
    pthread_mutex_unlock(&folders_lock);
    return f ? narrow_entry(entry, &f->entry) : NULL;
}

int readdir_r(DIR *of, struct dirent *entry, struct dirent **result)
{
    int before = errno;
    errno = 0;
    struct dirent64 *found = new_readdir(of);
    int error = errno;
    errno = before;
    *result = found ? narrow_entry(found, entry) : NULL;
    return found ? 0 : error;
}

int closedir(DIR *of)
{
    pthread_mutex_lock(&folders_lock);
    for (struct folder **at = &folders; *at; at = &(*at)->next) {
        if ((*at)->of != of) continue;
        struct folder *gone = *at;
        *at = gone->next;
        free(gone);
        break;
    }
    pthread_mutex_unlock(&folders_lock);
    return new_closedir(of);
}

int alphasort(const struct dirent **a, const struct dirent **b) { return strcoll((*a)->d_name, (*b)->d_name); }

int scandir(const char *path, struct dirent ***out, int (*choose)(const struct dirent *), int (*compare)(const struct dirent **, const struct dirent **))
{
    DIR *of = opendir(path);
    if (!of) return -1;
    size_t count = 0, room = 0;
    struct dirent **list = NULL, entry, *found;
    int error = 0;
    while (!(error = readdir_r(of, &entry, &found)) && found) {
        if (choose && !choose(found)) continue;
        if (count == room && !(list = reallocf(list, (room = room * 2 + 16) * sizeof(*list)))) break;
        if (!(list[count] = malloc(sizeof(entry)))) break;
        memcpy(list[count++], found, sizeof(entry));
    }
    closedir(of);
    if (found || error) {
        while (list && count) free(list[--count]);
        free(list);
        errno = error ? error : ENOMEM;
        return -1;
    }
    if (compare && count) qsort(list, count, sizeof(*list), (int (*)(const void *, const void *))compare);
    *out = list ? list : malloc(sizeof(*list));
    return (int)count;
}

/* Trees of files */

static __thread int (*each)(const char *, const struct stat *, int);
static __thread int (*each_with_more)(const char *, const struct stat *, int, struct FTW *);
extern int new_ftw(const char *, int (*)(const char *, const struct stat64 *, int), int) __asm("_ftw$INODE64");
extern int new_nftw(const char *, int (*)(const char *, const struct stat64 *, int, struct FTW *), int, int) __asm("_nftw$INODE64");

static int do_each(const char *path, const struct stat64 *s, int kind)
{
    struct stat old;
    return each(path, (narrow(0, s, &old), &old), kind);
}

static int do_each_with_more(const char *path, const struct stat64 *s, int kind, struct FTW *more)
{
    struct stat old;
    return each_with_more(path, (narrow(0, s, &old), &old), kind, more);
}

int ftw(const char *path, int (*function)(const char *, const struct stat *, int), int depth)
{
    __typeof__(each) before = each;
    each = function;
    int result = new_ftw(path, do_each, depth);
    each = before;
    return result;
}

int nftw(const char *path, int (*function)(const char *, const struct stat *, int, struct FTW *), int depth, int flags)
{
    __typeof__(each_with_more) before = each_with_more;
    each_with_more = function;
    int result = new_nftw(path, do_each_with_more, depth, flags);
    each_with_more = before;
    return result;
}

/* fts: every entry of the system's gets one with the old layout, held by its fts_pointer. */

typedef struct entry64 {
    struct entry64 *fts_cycle, *fts_parent, *fts_link;
    long fts_number;
    void *fts_pointer;
    char *fts_accpath, *fts_path;
    int fts_errno, fts_symfd;
    unsigned short fts_pathlen, fts_namelen;
    uint64_t fts_ino;
    dev_t fts_dev;
    nlink_t fts_nlink;
    short fts_level;
    unsigned short fts_info, fts_flags, fts_instr;
    struct stat64 *fts_statp;
    char fts_name[1];
} entry64;

struct old_entry {
    struct old_entry *next;
    entry64 *of;
    struct stat s;
    FTSENT e;
};

struct tree {
    FTS shown;
    FTS *real;
    struct old_entry *entries;
    int (*compare)(const FTSENT **, const FTSENT **);
};

extern FTS *new_fts_open(char *const *, int, int (*)(const entry64 **, const entry64 **)) __asm("_fts_open$INODE64");
extern entry64 *new_fts_read(FTS *) __asm("_fts_read$INODE64");
extern entry64 *new_fts_children(FTS *, int) __asm("_fts_children$INODE64");
extern int new_fts_set(FTS *, entry64 *, int) __asm("_fts_set$INODE64");
extern int new_fts_close(FTS *) __asm("_fts_close$INODE64");
static __thread struct tree *sorting;

static FTSENT *old(struct tree *t, entry64 *n)
{
    if (!n) return NULL;
    struct old_entry *o = n->fts_pointer;
    if (!o) {
        if (!(o = calloc(1, sizeof(*o) + n->fts_namelen))) return NULL;
        o->of = n;
        o->next = t->entries;
        t->entries = n->fts_pointer = o;
        memcpy(o->e.fts_name, n->fts_name, n->fts_namelen + 1u);
        o->e.fts_namelen = n->fts_namelen;
        o->e.fts_statp = &o->s;
    }
    FTSENT *e = &o->e;
#define TAKE(f) e->f = n->f
    TAKE(fts_accpath), TAKE(fts_path), TAKE(fts_errno), TAKE(fts_symfd), TAKE(fts_pathlen), TAKE(fts_dev), TAKE(fts_nlink), TAKE(fts_level), TAKE(fts_info);
    e->fts_flags = n->fts_flags;
    e->fts_instr = n->fts_instr;
    e->fts_ino = (ino_t)n->fts_ino;
    if (n->fts_statp && n->fts_info != FTS_NS && n->fts_info != FTS_NSOK) narrow(0, n->fts_statp, &o->s);
    e->fts_parent = old(t, n->fts_parent);
    if (n->fts_info == FTS_DC) e->fts_cycle = old(t, n->fts_cycle);
    return e;
}

static int compare_entries(const entry64 **a, const entry64 **b)
{
    const FTSENT *x = old(sorting, (entry64 *)*a), *y = old(sorting, (entry64 *)*b);
    return sorting->compare(&x, &y);
}

FTS *fts_open(char *const *paths, int options, int (*compare)(const FTSENT **, const FTSENT **))
{
    struct tree *t = calloc(1, sizeof(*t));
    if (!t) return NULL;
    t->compare = compare;
    t->shown.fts_options = options;
    sorting = t;
    if ((t->real = new_fts_open(paths, options, compare ? compare_entries : NULL))) return &t->shown;
    int error = errno;
    free(t);
    errno = error;
    return NULL;
}

FTSENT *fts_read(FTS *f)
{
    struct tree *t = sorting = (struct tree *)f;
    return t->shown.fts_cur = old(t, new_fts_read(t->real));
}

FTSENT *fts_children(FTS *f, int options)
{
    struct tree *t = sorting = (struct tree *)f;
    entry64 *first = new_fts_children(t->real, options);
    for (entry64 *n = first; n; n = n->fts_link) {
        FTSENT *e = old(t, n);
        if (e) e->fts_link = old(t, n->fts_link);
    }
    return old(t, first);
}

int fts_set(FTS *f, FTSENT *e, int instruction)
{
    struct tree *t = (struct tree *)f;
    return new_fts_set(t->real, ((struct old_entry *)((char *)e - offsetof(struct old_entry, e)))->of, instruction);
}

int fts_close(FTS *f)
{
    struct tree *t = (struct tree *)f;
    int result = new_fts_close(t->real), error = errno;
    for (struct old_entry *o = t->entries, *next; o; o = next) {
        next = o->next;
        free(o);
    }
    free(t);
    errno = error;
    return result;
}
