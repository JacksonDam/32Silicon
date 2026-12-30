/* HFS+ took FILE/rsrc for FILE/..namedfork/rsrc up to Mac OS X 10.6 (hfs_lookup.c of xnu 792 to 1504). */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/attr.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

static void put(const char *path, const char *text)
{
    FILE *f = fopen(path, "w");
    if (!f) return;
    fputs(text, f);
    fclose(f);
}

static void look(const char *path)
{
    struct stat st = {0}, link = {0};
    char text[32] = "", again[32] = "";
    int fd = open(path, O_RDONLY);
    if (fd >= 0) {
        read(fd, text, sizeof(text) - 1);
        close(fd);
    }
    FILE *f = fopen(path, "r");
    if (f) {
        fgets(again, sizeof(again), f);
        fclose(f);
    }
    int s = stat(path, &st), l = lstat(path, &link);
    printf("%s: open \"%s\", fopen \"%s\", stat %d size %d, lstat %d size %d\n", path, text, again, s, (int)st.st_size, l,
           (int)link.st_size);
}

/* Some calls refuse the resource fork since 10.5; they give the short path the same answer. */
static void compare(const char *path, const char *same)
{
    struct attrlist list = {ATTR_BIT_MAP_COUNT, 0, ATTR_CMN_OBJTYPE, 0, 0, 0, 0};
    struct { unsigned length, type; } reply[2] = {{0, 0}, {0, 0}};
    const char *paths[] = {path, same};
    int results[2][3], errors[2][3];
    for (int k = 0; k < 2; ++k) {
        errno = 0;
        results[k][0] = access(paths[k], R_OK);
        errors[k][0] = errno;
        results[k][1] = getattrlist(paths[k], &list, &reply[k], sizeof(reply[k]), 0);
        errors[k][1] = errno;
        results[k][2] = truncate(paths[k], 3);
        errors[k][2] = errno;
    }
    printf("access, getattrlist and truncate answer the same %d, %d, %d\n", results[0][0] == results[1][0] && errors[0][0] == errors[1][0],
           results[0][1] == results[1][1] && errors[0][1] == errors[1][1] && reply[0].type == reply[1].type,
           results[0][2] == results[1][2] && errors[0][2] == errors[1][2]);
}

int main(void)
{
    const char *tmp = getenv("TMPDIR");
    if (chdir(tmp ? tmp : "/tmp")) return 1;
    put("file", "data fork");
    put("file/..namedfork/rsrc", "resource fork");
    mkdir("folder", 0755);
    put("folder/rsrc", "a file");
    mkdir("empty", 0755);
    symlink("file", "link");

    look("file/rsrc");
    look("link/rsrc");
    look("folder/rsrc");
    look("empty/rsrc");
    look("nothing/rsrc");
    char full[1024], folder[1024];
    snprintf(full, sizeof(full), "%s/file/rsrc", getcwd(folder, sizeof(folder)));
    struct stat st;
    printf("a full path %d\n", stat(full, &st));

    int fd = open("file/rsrc", O_RDWR);
    printf("written %d\n", (int)pwrite(fd, "RESOURCE", 8, 0));
    close(fd);
    look("file/..namedfork/rsrc");
    compare("file/rsrc", "file/..namedfork/rsrc");
    look("file");
    remove("folder/rsrc");
    printf("the file in the folder is gone %d\n", access("folder/rsrc", F_OK) == -1 && errno == ENOENT);
    return 0;
}
