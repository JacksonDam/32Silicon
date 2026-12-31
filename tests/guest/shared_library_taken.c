// sdk: 10.6
/* A program saves in a folder of /Library/Application Support that is there already and that only root can change today. */
#include <Carbon/Carbon.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define SHARED "/Library/Application Support"
#define TAKEN SHARED "/Apple"
#pragma clang diagnostic ignored "-Wdeprecated-declarations"

static UniCharCount uni(const char *s, UniChar *out)
{
    UniCharCount n = 0;
    for (; s[n]; ++n) out[n] = (UniChar)(unsigned char)s[n];
    return n;
}

static int listed(const char *path, const char *name)
{
    int found = 0;
    DIR *d = opendir(path);
    for (struct dirent *e; d && (e = readdir(d));) found += !strcmp(e->d_name, name);
    if (d) closedir(d);
    return found;
}

static int ended;
static OSStatus last;

static void by_path(FSFileOperationRef op, const char *item, FSFileOperationStage stage, OSStatus err, CFDictionaryRef d, void *info)
{
    (void)op, (void)item, (void)d, (void)info;
    last = err;
    ended = stage == kFSOperationStageComplete;
}

static void by_ref(FSFileOperationRef op, const FSRef *item, FSFileOperationStage stage, OSStatus err, CFDictionaryRef d, void *info)
{
    (void)item;
    by_path(op, NULL, stage, err, d, info);
}

static FSFileOperationRef operation(void)
{
    FSFileOperationRef op = FSFileOperationCreate(NULL);
    FSFileOperationScheduleWithRunLoop(op, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
    ended = 0;
    return op;
}

static int wait_for(OSStatus err, const char *path)
{
    struct stat st;
    for (int k = 0; !err && !ended && k < 200; ++k) CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, true);
    return err ? err : last ? last : stat(path, &st) ? 1 : 0;
}

/* a file from elsewhere, into the shared folder and into the one that is there */
static void copies(void)
{
    char from[1024], *path = NULL;
    const char *temporary = getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp";
    FSRef file, shared, made;
    struct stat st;
    snprintf(from, sizeof(from), "%s/32Silicon taken.txt", temporary);
    fclose(fopen(from, "w"));
    FSPathMakeRef((const UInt8 *)from, &file, NULL);
    FSPathMakeRef((const UInt8 *)SHARED, &shared, NULL);
    printf("copied by path %d", (int)FSPathCopyObjectSync(from, TAKEN, CFSTR("32Silicon a"), &path, 0));
    printf(" %d %d", (int)FSPathCopyObjectSync(from, SHARED, CFSTR("32Silicon b"), &path, 0), stat(SHARED "/32Silicon b", &st));
    printf(", by reference %d", (int)FSCopyObjectSync(&file, &shared, CFSTR("32Silicon c"), &made, 0));
    printf(", in the background %d", wait_for(FSPathCopyObjectAsync(operation(), from, TAKEN, CFSTR("32Silicon d"), 0, by_path, 0.1, NULL), TAKEN "/32Silicon d"));
    printf(" %d", wait_for(FSCopyObjectAsync(operation(), &file, &shared, CFSTR("32Silicon e"), 0, by_ref, 0.1, NULL), SHARED "/32Silicon e"));
    printf(", moved on %d", (int)FSPathMoveObjectSync(TAKEN "/32Silicon a", SHARED, CFSTR("32Silicon f"), &path, 0));
    printf(" %d %d\n", stat(TAKEN "/32Silicon a", &st), stat(SHARED "/32Silicon f", &st));
    printf("deleted %d %d %d", unlink(SHARED "/32Silicon b"), unlink(SHARED "/32Silicon c"), unlink(TAKEN "/32Silicon d"));
    printf(" %d %d %d\n", unlink(SHARED "/32Silicon e"), unlink(SHARED "/32Silicon f"), unlink(from));
}

int main(void)
{
    struct stat st;
    FSRef shared, folder, made, file, parent;
    UniChar name[64];
    char text[32] = "", path[1024] = "";
    int there = mkdir(TAKEN, 0755) == 0 || errno == EEXIST;
    printf("there %d, may write %d\n", there, access(TAKEN, W_OK));
    printf("folder %d", mkdir(TAKEN "/32Silicon taken", 0755));
    printf(", again %d", mkdir(TAKEN "/32Silicon taken", 0755) == -1 && errno == EEXIST);
    printf(", in a missing one %d\n", mkdir(TAKEN "/32Silicon missing/x", 0755) == -1 && errno == ENOENT);
    FILE *f = fopen(TAKEN "/32Silicon taken/save.txt", "w");
    printf("saved %d", f && fputs("saved", f) >= 0 && fclose(f) == 0);
    f = fopen(TAKEN "/32Silicon taken/save.txt", "r");
    if (f) fgets(text, sizeof(text), f), fclose(f);
    printf(" \"%s\", listed %d %d\n", text, listed(TAKEN, "32Silicon taken"), listed(TAKEN "/32Silicon taken", "save.txt"));

    OSErr err = FSFindFolder(kLocalDomain, kApplicationSupportFolderType, kDontCreateFolder, &shared);
    if (!err) err = FSMakeFSRefUnicode(&shared, uni("Apple", name), name, kTextEncodingUnknown, &folder);
    printf("references: %d", err);
    err = FSMakeFSRefUnicode(&folder, uni("32Silicon taken", name), name, kTextEncodingUnknown, &made);
    if (!err) err = FSGetCatalogInfo(&made, kFSCatInfoNone, NULL, NULL, NULL, &parent);
    printf(" %d, the parent %d", err, FSCompareFSRefs(&parent, &folder) == noErr);
    err = FSCreateFileUnicode(&folder, uni("32Silicon file", name), name, kFSCatInfoNone, NULL, &file, NULL);
    printf(", file %d", err);
    printf(" %d", stat(TAKEN "/32Silicon file", &st));
    printf(", deleted %d", FSDeleteObject(&file));
    FSRefMakePath(&folder, (UInt8 *)path, sizeof(path));
    printf(", %s\n", path);
    printf("removed %d %d", unlink(TAKEN "/32Silicon taken/save.txt"), rmdir(TAKEN "/32Silicon taken"));
    printf(", there %d\n", stat(TAKEN "/32Silicon taken", &st));
    copies();
    return 0;
}
