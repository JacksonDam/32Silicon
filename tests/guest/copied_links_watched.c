// sdk: 10.6
/* Links that are copied while somebody opens every new file at once, as programs do that look at all that is new */
#include <CoreServices/CoreServices.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum { TIMES = 25 };
static char root[PATH_MAX], from[PATH_MAX], to[PATH_MAX], made[PATH_MAX], seen[PATH_MAX];
static volatile int stop;
static int done, last;
static SInt32 objects;

static void *watch(void *unused)
{
    char path[PATH_MAX];
    (void)unused;
    while (!stop) {
        strlcpy(path, made, sizeof(path));
        int fd = open(path, O_RDONLY | O_NOFOLLOW);
        if (fd < 0) continue;
        usleep(2000);
        close(fd);
    }
    return NULL;
}

static void finished(OSStatus err, CFDictionaryRef d)
{
    CFNumberRef n = d ? CFDictionaryGetValue(d, kFSOperationObjectsCompleteKey) : NULL;
    objects = -1;
    if (n) CFNumberGetValue(n, kCFNumberSInt32Type, &objects);
    last = err;
    done = 1;
}

static void by_ref(FSFileOperationRef op, const FSRef *item, FSFileOperationStage stage, OSStatus err, CFDictionaryRef d, void *info)
{
    (void)op, (void)info;
    if (stage != kFSOperationStageComplete) return;
    finished(err, d);
    if (item) FSRefMakePath(item, (UInt8 *)seen, sizeof(seen));
}

static void by_path(FSFileOperationRef op, const char *item, FSFileOperationStage stage, OSStatus err, CFDictionaryRef d, void *info)
{
    (void)op, (void)info;
    if (stage != kFSOperationStageComplete) return;
    finished(err, d);
    strlcpy(seen, item ? item : "", sizeof(seen));
}

enum { REF_SYNC, PATH_SYNC, REF_ASYNC, PATH_ASYNC, REF_POLLED, PATH_POLLED, WAYS };
static const char *const names[] = {"FSCopyObjectSync", "FSPathCopyObjectSync", "FSCopyObjectAsync", "FSPathCopyObjectAsync",
                                    "FSFileOperationCopyStatus", "FSPathFileOperationCopyStatus"};

static OSStatus copy(int way, CFStringRef name)
{
    FSRef source, folder, target;
    char *path = NULL;
    OSStatus err;
    *seen = 0;
    objects = 1;
    if (way == PATH_SYNC) {
        err = FSPathCopyObjectSync(from, to, name, &path, kFSFileOperationDefaultOptions);
        if (path) strlcpy(seen, path, sizeof(seen));
        return err;
    }
    FSPathMakeRef((const UInt8 *)to, &folder, NULL);
    FSPathMakeRefWithOptions((const UInt8 *)from, kFSPathMakeRefDoNotFollowLeafSymlink, &source, NULL);
    if (way == REF_SYNC) {
        err = FSCopyObjectSync(&source, &folder, name, &target, kFSFileOperationDefaultOptions);
        if (!err) FSRefMakePath(&target, (UInt8 *)seen, sizeof(seen));
        return err;
    }
    FSFileOperationRef op = FSFileOperationCreate(NULL);
    FSFileOperationScheduleWithRunLoop(op, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
    done = 0;
    if (way == PATH_ASYNC || way == PATH_POLLED)
        err = FSPathCopyObjectAsync(op, from, to, name, kFSFileOperationOverwrite, way == PATH_ASYNC ? by_path : NULL, 0.1, NULL);
    else err = FSCopyObjectAsync(op, &source, &folder, name, kFSFileOperationOverwrite, way == REF_ASYNC ? by_ref : NULL, 0.1, NULL);
    for (int k = 0; !err && !done && k < 5000; ++k) {
        FSFileOperationStage stage = kFSOperationStageUndefined;
        CFDictionaryRef d = NULL;
        OSStatus error = 0;
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.002, true);
        if (way == REF_POLLED && !FSFileOperationCopyStatus(op, &target, &stage, &error, &d, NULL)) FSRefMakePath(&target, (UInt8 *)seen, sizeof(seen));
        if (way == PATH_POLLED && !FSPathFileOperationCopyStatus(op, &path, &stage, &error, &d, NULL)) strlcpy(seen, path ? path : "", sizeof(seen));
        if (stage == kFSOperationStageComplete) finished(error, d);
        if (d) CFRelease(d);
    }
    CFRelease(op);
    return err ? err : done ? last : 1;
}

int main(void)
{
    char text[PATH_MAX], real[PATH_MAX];
    pthread_t thread;
    snprintf(root, sizeof(root), "%s/copied_links_watched.%d", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp", getpid());
    mkdir(root, 0755);
    realpath(root, real);
    strlcpy(root, real, sizeof(root));
    snprintf(from, sizeof(from), "%s/Short.app", root);
    snprintf(to, sizeof(to), "%s/to", root);
    mkdir(to, 0755);
    symlink("nowhere", from);
    pthread_create(&thread, NULL, watch, NULL);
    for (int way = 0; way < WAYS; ++way) {
        int copied = 0, links = 0, told = 0, counted = 0;
        for (int k = 0; k < TIMES; ++k) {
            struct stat st;
            char name[32];
            snprintf(name, sizeof(name), "%c%d.app", 'a' + way, k);
            snprintf(made, sizeof(made), "%s/%s", to, name);
            CFStringRef s = CFStringCreateWithCString(NULL, name, kCFStringEncodingUTF8);
            copied += copy(way, s) == noErr;
            CFRelease(s);
            links += lstat(made, &st) == 0 && S_ISLNK(st.st_mode) && readlink(made, text, sizeof(text)) == 7;
            told += !strcmp(seen, made);
            counted += objects == 1;
        }
        printf("%s: %d copied, %d links, named %d, counted %d\n", names[way], copied, links, told, counted);
    }
    stop = 1;
    pthread_join(thread, NULL);
    return 0;
}
