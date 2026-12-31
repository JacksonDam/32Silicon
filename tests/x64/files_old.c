// link: -D_DARWIN_NO_64_BIT_INODE
// The functions about files as programs for macOS 10.5 call them, with inode numbers of 32 bits.
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <fts.h>
#include <ftw.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>

static int chosen(const struct dirent *e) { return e->d_name[0] != '.'; }
static int each(const char *path, const struct stat *s, int kind)
{
    static int count;
    printf("ftw %s %lld %d\n", path, S_ISDIR(s->st_mode) ? 0 : (long long)s->st_size, kind);
    return ++count == 4 ? 7 : 0;
}
static int more(const char *path, const struct stat *s, int kind, struct FTW *f)
{
    if (kind != FTW_D && kind != FTW_DP) printf("nftw %s %lld %d\n", path + f->base, (long long)s->st_size, f->level);
    return 0;
}
static int by_name(const FTSENT **a, const FTSENT **b) { return strcmp((*a)->fts_name, (*b)->fts_name); }

int main(void)
{
    char folder[] = "/tmp/x64_files_XXXXXX";
    mkdtemp(folder);
    chdir(folder);
    mkdir("sub", 0755);
    for (int k = 0; k < 4; ++k) {
        char name[32];
        snprintf(name, sizeof(name), k == 3 ? "sub/part" : "file%d", k);
        int f = open(name, O_CREAT | O_WRONLY, 0600);
        write(f, "0123456789", (size_t)k * 3 + 1);
        close(f);
    }
    symlink("file1", "link");

    struct stat a, b, c;
    printf("%zu %zu %zu\n", sizeof(struct stat), sizeof(struct dirent), sizeof(struct statfs));
    printf("%d %d %d\n", stat("file2", &a), lstat("link", &b), stat("absent", &c));
    printf("%lld %o %d %d\n", (long long)a.st_size, a.st_mode, a.st_nlink, a.st_uid == getuid());
    printf("%lld %o %ld\n", (long long)b.st_size, b.st_mode & S_IFMT, (long)a.st_blksize);
    int file = open("file2", O_RDONLY);
    printf("%d %d %d\n", fstat(file, &c), c.st_ino == a.st_ino, memcmp(&a, &c, sizeof(a)));
    int (*by_pointer)(const char *, struct stat *) = dlsym(RTLD_DEFAULT, "stat");
    memset(&c, 1, sizeof(c));
    printf("%d %d\n", by_pointer("file2", &c), memcmp(&a, &c, sizeof(a)));

    DIR *d = opendir(".");
    struct dirent *e, one, *result;
    int count = 0, names = 0, right = 0;
    while ((e = readdir(d))) {
        ++count;
        names += e->d_namlen == strlen(e->d_name);
        lstat(e->d_name, &c);
        right += c.st_ino == e->d_ino && (c.st_mode & S_IFMT) >> 12 == e->d_type;
    }
    printf("%d %d %d\n", count, names, right);
    rewinddir(d);
    count = 0;
    while (!readdir_r(d, &one, &result) && result) count += strlen(one.d_name);
    printf("%d\n", count);
    closedir(d);

    struct dirent **list;
    int n = scandir(".", &list, chosen, alphasort);
    for (int k = 0; k < n; ++k) printf("%s %d\n", list[k]->d_name, list[k]->d_type);

    struct statfs v, *all;
    printf("%d %s %s\n", statfs("/", &v), v.f_fstypename, v.f_mntonname);
    n = getmntinfo(&all, MNT_NOWAIT);
    int root = 0;
    for (int k = 0; k < n; ++k) root += !strcmp(all[k].f_mntonname, "/");
    printf("%d %d %d\n", n == getfsstat(NULL, 0, MNT_NOWAIT), root, all[0].f_bsize == v.f_bsize);

    char *const paths[] = {".", NULL};
    FTS *t = fts_open(paths, FTS_PHYSICAL | FTS_NOCHDIR, by_name);
    for (FTSENT *f; (f = fts_read(t));) {
        if (f->fts_info == FTS_D && !strcmp(f->fts_name, "sub")) f->fts_number = 9;
        printf("fts %d %s %s %d %lld %ld %d\n", f->fts_info, f->fts_path, f->fts_name, f->fts_level, S_ISDIR(f->fts_statp->st_mode) ? 0 : (long long)f->fts_statp->st_size,
               f->fts_number, f->fts_ino == f->fts_statp->st_ino);
        if (f->fts_level == 1) printf("  in %s\n", f->fts_parent->fts_name);
    }
    printf("%d\n", fts_close(t));
    printf("%d\n", ftw("sub", each, 5));
    nftw("sub", more, 5, FTW_PHYS);

    const char *const gone[] = {"sub/part", "sub", "file0", "file1", "file2", "link"};
    for (int k = 0; k < 6; ++k) remove(gone[k]);
    printf("%d\n", rmdir(folder));
    return 0;
}
