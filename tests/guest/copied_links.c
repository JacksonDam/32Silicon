#include <CoreServices/CoreServices.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

static char root[PATH_MAX];

static const char *at(const char *name)
{
    static char paths[4][PATH_MAX];
    static int k;
    char *p = paths[k++ % 4];
    snprintf(p, PATH_MAX, "%s/%s", root, name);
    return p;
}

static void show(const char *label, const char *name)
{
    char text[PATH_MAX] = "";
    struct stat st;
    if (lstat(at(name), &st) != 0) printf("%s: nothing\n", label);
    else if (S_ISLNK(st.st_mode)) printf("%s: link %ld to %s\n", label, (long)readlink(at(name), text, sizeof(text) - 1), text);
    else printf("%s: %s\n", label, S_ISDIR(st.st_mode) ? "folder" : "file");
}

static FSRef ref(const char *name)
{
    FSRef out;
    memset(&out, 0, sizeof(out));
    OSStatus err = FSPathMakeRefWithOptions((const UInt8 *)at(name), kFSPathMakeRefDoNotFollowLeafSymlink, &out, NULL);
    if (err) printf("%s: no reference, %d\n", name, (int)err);
    return out;
}

static OSStatus last;
static FSFileOperationStage stage;
static void status(FSFileOperationRef op, const FSRef *item, FSFileOperationStage s, OSStatus err, CFDictionaryRef d, void *info)
{
    (void)op, (void)item, (void)d, (void)info;
    stage = s;
    last = err;
}

static void in_background(const char *name, const char *folder, int move)
{
    FSRef source = ref(name), to = ref(folder);
    FSFileOperationRef op = FSFileOperationCreate(NULL);
    FSFileOperationScheduleWithRunLoop(op, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
    stage = kFSOperationStageUndefined;
    last = noErr;
    OptionBits options = kFSFileOperationOverwrite;
    OSStatus err = move ? FSMoveObjectAsync(op, &source, &to, NULL, options, status, 0.1, NULL)
                        : FSCopyObjectAsync(op, &source, &to, NULL, options, status, 0.1, NULL);
    for (int k = 0; !err && stage != kFSOperationStageComplete && k < 200; ++k) CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, true);
    printf("%s %s in the background: %d %d, %s\n", name, move ? "moved" : "copied", (int)err, (int)last, stage == kFSOperationStageComplete ? "complete" : "not complete");
    CFRelease(op);
}

int main(void)
{
    snprintf(root, sizeof(root), "%s/copied_links.%d", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp", getpid());
    const char *folders[] = {"", "Program.app", "one", "two", "three", "four"};
    for (int k = 0; k < 6; ++k) mkdir(at(folders[k]), 0755);
    fclose(fopen(at("Program.app/inside"), "w"));
    fclose(fopen(at("file"), "w"));
    symlink("Program.app", at("Short.app"));
    symlink("file", at("short"));
    symlink("nowhere", at("dangling"));

    in_background("Program.app", "one", 0);
    in_background("Short.app", "one", 0);
    in_background("short", "one", 0);
    in_background("dangling", "one", 0);
    show("folder", "one/Program.app");
    show("link to a folder", "one/Short.app");
    show("link to a file", "one/short");
    show("file nobody asked for", "one/file");
    show("link to nowhere", "one/dangling");

    FSRef source = ref("Short.app"), to = ref("two"), made;
    printf("copied at once: %d\n", (int)FSCopyObjectSync(&source, &to, NULL, &made, kFSFileOperationDefaultOptions));
    show("link", "two/Short.app");
    show("folder nobody asked for", "two/Program.app");
    UInt8 path[PATH_MAX] = "";
    FSRefMakePath(&made, path, sizeof(path));
    printf("reference to %s\n", strrchr((char *)path, '/') + 1);

    char *target = NULL;
    printf("copied by path: %d\n", (int)FSPathCopyObjectSync(at("Short.app"), at("three"), NULL, &target, kFSFileOperationDefaultOptions));
    show("link", "three/Short.app");
    printf("path of %s\n", target ? strrchr(target, '/') + 1 : "nothing");

    in_background("Short.app", "four", 1);
    show("moved link", "four/Short.app");
    show("link that was moved", "Short.app");
    show("folder it names", "Program.app");
    return 0;
}
