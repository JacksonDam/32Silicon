// sdk: 10.6
/* The less common calls that make or find files in /Library/Application Support */
#include <Carbon/Carbon.h>
#include <db.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <fts.h>
#include <ftw.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>
#define F "/Library/Application Support/32Silicon calls folder"
int openat(int, const char *, int, ...);

static int seen;
static int step(const char *p, const struct stat *s, int f) { ++seen; return 0; }

static int gone(const char *p, const struct stat *s, int f, struct FTW *w) { return remove(p); }

int main(void)
{
    nftw(F, gone, 8, FTW_DEPTH | FTW_PHYS);
    struct stat st;
    char dir[] = F "/dXXXXXX", *roots[] = {F, NULL}, text[8] = "";
    printf("mkdir %d\n", mkdir(F, 0755));
    printf("mkdtemp %d, there %d\n", mkdtemp(dir) == dir, stat(dir, &st));
    gzFile z = gzopen(F "/z.gz", "wb");
    int put = z ? gzwrite(z, "abc", 3) : -1;
    if (z) gzclose(z);
    z = gzopen(F "/z.gz", "rb");
    int got = z ? gzread(z, text, 7) : -1;
    if (z) gzclose(z);
    printf("gzopen %d %d %s\n", put, got, text);
    DB *db = dbopen(F "/base.db", O_CREAT | O_RDWR, 0644, DB_HASH, NULL);
    printf("dbopen %d", db != NULL);
    if (db) db->close(db);
    printf(", there %d\n", stat(F "/base.db", &st));
    FTS *t = fts_open(roots, FTS_PHYSICAL | FTS_NOCHDIR, NULL);
    int n = 0;
    for (FTSENT *e; t && (e = fts_read(t));) n += e->fts_info == FTS_F || e->fts_info == FTS_D;
    if (t) fts_close(t);
    printf("fts %d, ftw %d %d\n", n, ftw(F, step, 8), seen);
    int shared = open("/Library/Application Support", O_RDONLY), folder = open(F, O_RDONLY);
    int file = openat(folder, "at.txt", O_CREAT | O_WRONLY, 0644);
    printf("openat in the folder %d, there %d\n", file >= 0, stat(F "/at.txt", &st));
    printf("fchdir %d, there %d\n", fchdir(shared), stat("32Silicon calls folder/at.txt", &st));
    int other = openat(folder, "second.txt", O_CREAT | O_WRONLY, 0644);
    printf("openat beside another working folder %d, there %d\n", other >= 0, stat(F "/second.txt", &st));
    FSRef ref;
    FSCatalogInfo info;
    int err = FSPathMakeRef((const UInt8 *)"/Library/Application Support", &ref, NULL);
    if (!err) err = FSGetCatalogInfo(&ref, kFSCatInfoUserPrivs, &info, NULL, NULL, NULL);
    printf("catalog %d, may write %d\n", err, (info.userPrivileges & kioACUserNoMakeChangesMask) == 0);
    printf("removed %d, there %d\n", nftw(F, gone, 8, FTW_DEPTH | FTW_PHYS), stat(F, &st));
    return 0;
}
