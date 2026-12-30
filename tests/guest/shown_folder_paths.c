// sdk: 10.6
/* An exported app sees its folder by the path of a link. To the app that link is the folder: no alias, and part of its HFS path. */
#include <Carbon/Carbon.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void hfs_path(const char *label, const char *path, Boolean directory)
{
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, (CFIndex)strlen(path), directory);
    CFStringRef text = CFURLCopyFileSystemPath(url, kCFURLHFSPathStyle);
    char s[2048] = "";
    CFStringGetCString(text, s, sizeof(s), kCFStringEncodingUTF8);
    const char *end = strstr(s, ":link");
    printf("%s ends in %s\n", label, end ? end : "another place");
    CFURLRef back = CFURLCreateWithFileSystemPath(NULL, text, kCFURLHFSPathStyle, directory);
    char again[1024] = "";
    CFURLGetFileSystemRepresentation(back, true, (UInt8 *)again, sizeof(again));
    printf("  and leads back %d\n", access(again, F_OK) == 0);
    CFRelease(back);
    CFRelease(text);
    CFRelease(url);
}

int main(void)
{
    char tmp[PATH_MAX], real[PATH_MAX], shown[PATH_MAX], other[PATH_MAX], path[PATH_MAX];
    if (!realpath(getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp", tmp)) return 1;
    snprintf(real, sizeof(real), "%s/the folder of the app", tmp);
    snprintf(shown, sizeof(shown), "%s/link", tmp);
    snprintf(other, sizeof(other), "%s/other", tmp);
    mkdir(real, 0755);
    symlink(real, shown);
    symlink(real, other);
    snprintf(path, sizeof(path), "%s/a:b.txt", real);
    FILE *f = fopen(path, "w");
    if (!f) return 1;
    fclose(f);
    setenv("S32_GUEST_FOLDER", real, 1);
    setenv("S32_SHOWN_FOLDER", shown, 1);

    const char *paths[] = {real, shown, other};
    const char *labels[] = {"the real path", "the link", "another link"};
    for (int k = 0; k < 3; ++k) {
        FSRef ref;
        Boolean directory = 9, alias = 9, changed = 9;
        OSStatus err = FSPathMakeRefWithOptions((const UInt8 *)paths[k], kFSPathMakeRefDoNotFollowLeafSymlink, &ref, &directory);
        printf("%s: %d, a directory %d\n", labels[k], (int)err, directory);
        err = FSIsAliasFile(&ref, &alias, &directory);
        printf("  alias %d, a directory %d (%d)\n", alias, directory, (int)err);
        err = FSResolveAliasFile(&ref, true, &directory, &changed);
        printf("  resolved %d, a directory %d, was an alias %d\n", (int)err, directory, changed);
        struct stat st;
        lstat(paths[k], &st);
        printf("  lstat says directory %d\n", S_ISDIR(st.st_mode) != 0);
    }
    hfs_path("the folder", shown, true);
    hfs_path("the real folder", real, true);
    snprintf(path, sizeof(path), "%s/a:b.txt", shown);
    hfs_path("a file", path, false);
    snprintf(path, sizeof(path), "%s 2", shown);
    mkdir(path, 0755);
    hfs_path("a neighbour", path, true);
    return 0;
}
