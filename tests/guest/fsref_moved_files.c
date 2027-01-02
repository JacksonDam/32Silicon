/* References made one right after the other, while the files behind the same path change. */
#include <CoreServices/CoreServices.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char base[PATH_MAX];

static const char *in(const char *name)
{
    static char paths[4][PATH_MAX];
    static int turn;
    char *p = paths[turn++ & 3];
    snprintf(p, PATH_MAX, "%s/%s", base, name);
    return p;
}

static void make(const char *name)
{
    FILE *f = fopen(in(name), "w");
    fputs(name, f);
    fclose(f);
}

static void show(const char *what, const char *name)
{
    const char *path = in(name);
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, (CFIndex)strlen(path), false);
    FSRef ref;
    char out[PATH_MAX] = "none";
    if (CFURLGetFSRef(url, &ref)) FSRefMakePath(&ref, (UInt8 *)out, sizeof(out));
    CFRelease(url);
    size_t length = strlen(base);
    printf("%s: %s\n", what, strncmp(out, base, length) ? out : out + length + 1);
}

int main(void)
{
    char folder[] = "/tmp/fsref_moved.XXXXXX";
    realpath(mkdtemp(folder), base);
    mkdir(in("one"), 0755);
    mkdir(in("two"), 0755);
    make("one/file");
    make("two/file");
    symlink("one", in("now"));
    show("first", "now/file");
    show("again", "now/file");
    unlink(in("now"));
    symlink("two", in("now"));
    show("other folder", "now/file");
    rename(in("two/file"), in("two/File"));
    show("other case", "now/File");
    unlink(in("two/File"));
    show("gone", "now/File");
    make("two/File");
    show("new", "now/File");
    symlink("one/file", in("link"));
    show("link", "link");
    unlink(in("link"));
    symlink("two/File", in("link"));
    show("changed link", "link");
    char command[PATH_MAX + 16];
    snprintf(command, sizeof(command), "rm -rf '%s'", base);
    return system(command);
}
