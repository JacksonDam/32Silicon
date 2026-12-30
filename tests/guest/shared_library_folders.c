// sdk: 10.6
/* Administrators could make folders in /Library/Application Support. What a program makes there it must find again, by every
   kind of path, and what others installed there must stay visible. */
#include <Carbon/Carbon.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define FOLDER "/Library/Application Support/32Silicon test folder"

static UniCharCount uni(const char *s, UniChar *out)
{
    UniCharCount n = 0;
    for (; s[n]; ++n) out[n] = (UniChar)(unsigned char)s[n];
    return n;
}

static void look(const char *when)
{
    FSRef shared, found, by_path;
    FSSpec spec;
    UniChar name[64];
    struct stat st;
    OSErr err = FSFindFolder(kLocalDomain, kApplicationSupportFolderType, kDontCreateFolder, &shared);
    OSErr child = FSMakeFSRefUnicode(&shared, uni("32Silicon test folder", name), name, kTextEncodingUnknown, &found);
    OSStatus path = FSPathMakeRef((const UInt8 *)FOLDER, &by_path, NULL);
    SInt16 volume;
    SInt32 directory;
    FindFolder(kLocalDomain, kApplicationSupportFolderType, kDontCreateFolder, &volume, &directory);
    OSErr old = FSMakeFSSpec(volume, directory, (const UInt8 *)"\025" "32Silicon test folder", &spec);
    printf("%s: folder %d, child %d, path %d, spec %d, stat %d\n", when, err, child, (int)path, old, stat(FOLDER, &st));
    if (!child && !path) printf("  the same folder %d\n", FSCompareFSRefs(&found, &by_path) == noErr);
}

static void clean(void)
{
    remove(FOLDER "/a.txt");
    remove(FOLDER "/b.txt");
    remove(FOLDER "/c.txt");
    rmdir(FOLDER);
}

int main(void)
{
    FSRef shared, made;
    UniChar name[64];
    struct stat st;
    char text[32] = "";
    clean();
    look("before");
    printf("may write %d\n", access("/Library/Application Support", W_OK));
    FSFindFolder(kLocalDomain, kApplicationSupportFolderType, kCreateFolder, &shared);
    printf("made %d\n", FSCreateDirectoryUnicode(&shared, uni("32Silicon test folder", name), name, 0, NULL, &made, NULL, NULL));
    look("after");
    printf("again %d\n", FSCreateDirectoryUnicode(&shared, uni("32Silicon test folder", name), name, 0, NULL, &made, NULL, NULL));

    FILE *f = fopen(FOLDER "/a.txt", "w");
    if (f) {
        fputs("shared", f);
        fclose(f);
    }
    printf("renamed %d\n", rename(FOLDER "/a.txt", FOLDER "/b.txt"));
    FSRef file;
    SInt16 fork = 0;
    HFSUniStr255 data;
    ByteCount got = 0;
    FSGetDataForkName(&data);
    OSErr err = FSMakeFSRefUnicode(&made, uni("b.txt", name), name, kTextEncodingUnknown, &file);
    if (!err) err = FSOpenFork(&file, data.length, data.unicode, fsRdPerm, &fork);
    if (!err) FSReadFork(fork, fsAtMark, 0, sizeof(text) - 1, text, &got);
    if (fork) FSCloseFork(fork);
    printf("read %d \"%s\"\n", err, text);

    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)FOLDER "/c.txt", strlen(FOLDER "/c.txt"), false);
    CFWriteStreamRef stream = CFWriteStreamCreateWithFile(NULL, url);
    printf("stream %d\n", CFWriteStreamOpen(stream) && CFWriteStreamWrite(stream, (const UInt8 *)"abc", 3) == 3);
    CFWriteStreamClose(stream);
    int entries = 0;
    DIR *dir = opendir(FOLDER);
    for (struct dirent *e; dir && (e = readdir(dir));) entries += e->d_name[0] != '.';
    if (dir) closedir(dir);
    printf("%d files\n", entries);
    clean();
    look("removed");
    printf("in a missing folder %d\n", mkdir(FOLDER "/x", 0755) == -1 && errno == ENOENT);

    char path[256] = "";
    err = FSMakeFSRefUnicode(&shared, uni("CrashReporter", name), name, kTextEncodingUnknown, &file);
    if (!err) FSRefMakePath(&file, (UInt8 *)path, sizeof(path));
    printf("an installed one %d %s, stat %d\n", err, path, stat("/Library/Application Support/CrashReporter", &st));
    return 0;
}
