// sdk: 10.6
/* Administrators could make folders in /Library/Application Support. What a program makes there it must find again, by every
   kind of path, and what others installed there must stay visible. */
#include <Carbon/Carbon.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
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

static OSErr full_path(const FSSpec *spec, char *out, size_t size)
{
    char below[1024];
    snprintf(out, size, "%.*s", spec->name[0], (const char *)spec->name + 1);
    for (long directory = spec->parID; directory != fsRtParID;) {
        CInfoPBRec pb = {{0}};
        Str255 name;
        pb.dirInfo.ioNamePtr = name;
        pb.dirInfo.ioVRefNum = spec->vRefNum;
        pb.dirInfo.ioDrDirID = directory;
        pb.dirInfo.ioFDirIndex = -1;
        OSErr err = PBGetCatInfoSync(&pb);
        if (err) return err;
        strlcpy(below, out, sizeof(below));
        if (directory == fsRtDirID) snprintf(out, size, "/%s", below);
        else snprintf(out, size, "%.*s/%s", name[0], (const char *)name + 1, below);
        directory = pb.dirInfo.ioDrParID;
    }
    return noErr;
}

/* Old programs make a full path from a file specification by asking for one parent after the other. */
static void parents(const char *when)
{
    SInt16 volume;
    SInt32 directory;
    FSSpec spec, up;
    FSRef ref, parent, shared;
    char path[1024] = "";
    FindFolder(kLocalDomain, kApplicationSupportFolderType, kDontCreateFolder, &volume, &directory);
    OSErr err = FSMakeFSSpec(volume, directory, (const UInt8 *)"\025" "32Silicon test folder", &spec);
    printf("%s: spec %d, in the folder given %d", when, err, spec.parID == directory);
    err = full_path(&spec, path, sizeof(path));
    printf(", its path %d %s", err, path);
    err = FSMakeFSSpec(spec.vRefNum, spec.parID, (const UInt8 *)"", &up);
    printf(", the parent %d %d\n", err, FSpMakeFSRef(&up, &ref));
    if (FSpMakeFSRef(&spec, &ref)) return;
    err = FSGetCatalogInfo(&ref, kFSCatInfoNone, NULL, NULL, NULL, &parent);
    FSFindFolder(kLocalDomain, kApplicationSupportFolderType, kDontCreateFolder, &shared);
    printf("  the parent of its reference %d, the shared folder %d\n", err, FSCompareFSRefs(&parent, &shared) == noErr);
}

static void other_paths(void)
{
    struct stat st;
    char name[] = FOLDER "/tXXXXXX", *more[] = {"32Silicon test folder", "./32Silicon test folder/d.txt"};
    int fd = creat(FOLDER "/d.txt", 0644);
    printf("creat %d", fd >= 0 && write(fd, "abc", 3) == 3);
    close(fd);
    printf(", doubled slashes %d %d", stat("//Library//Application Support//32Silicon test folder//d.txt", &st),
           stat("/Library/./Application Support/./32Silicon test folder", &st));
    printf(", another case %d", stat("/library/application support/32Silicon test folder", &st));
    printf(", chdir %d", chdir("/Library/Application Support"));
    printf(" %d %d", stat(more[0], &st), stat(more[1], &st));
    printf(" %d", mkdir("32Silicon test folder/e", 0755));
    printf(", chdir %d %d", chdir(FOLDER), stat("e", &st));
    printf(", chdir %d %d", chdir("/"), stat("32Silicon test folder", &st) == -1 && errno == ENOENT);
    fd = mkstemp(name);
    printf(", mkstemp %d %d %d\n", fd >= 0, !strncmp(name, FOLDER "/t", strlen(FOLDER "/t")) && !strstr(name, "XXXXXX"),
           unlink(name));
    close(fd);
    unlink(FOLDER "/d.txt");
    rmdir(FOLDER "/e");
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
    parents("not there yet");
    printf("may write %d\n", access("/Library/Application Support", W_OK));
    FSFindFolder(kLocalDomain, kApplicationSupportFolderType, kCreateFolder, &shared);
    printf("made %d\n", FSCreateDirectoryUnicode(&shared, uni("32Silicon test folder", name), name, 0, NULL, &made, NULL, NULL));
    look("after");
    parents("there");
    other_paths();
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
