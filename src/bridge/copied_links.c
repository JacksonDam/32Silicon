#include "copied_links.h"

#include "bridge.h"
#include "carbon_files.h"
#include "../log.h"

#include <copyfile.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

/* To copy an item that is itself a link, macOS makes an empty file and turns that into the link. While any program has the
   file open, one that looks at everything new for example, it gives up with fBsyErr and leaves the file behind. */
struct s32_link {
    char from[PATH_MAX], to[PATH_MAX];
    int move, made;
    pthread_mutex_t lock;
};

static int target_path(const char *from, const char *folder, CFStringRef name, char *out, size_t size)
{
    char text[NAME_MAX * 3 + 1];
    if (!from || !folder) return 0;
    if (name && !CFStringGetFileSystemRepresentation(name, text, sizeof(text))) return 0;
    if (!name) strlcpy(text, s32_base_name(from), sizeof(text));
    for (char *p = text; name && (p = strchr(p, '/'));) *p = ':';
    return (size_t)snprintf(out, size, "%s/%s", folder, text) < size;
}

const char *s32_copy_folder(const char *from, const char *folder, CFStringRef name, char *out, size_t size)
{
    char target[PATH_MAX];
    if (!folder || access(folder, W_OK) == 0 || !target_path(from, folder, name, target, sizeof(target))) return folder;
    if (s32_library_file(target, out, size) == target) return folder;
    s32_library_ready(out);
    *strrchr(out, '/') = '\0';
    return out;
}

struct s32_link *s32_link_new(const char *from, const char *folder, CFStringRef name, int move)
{
    struct stat st;
    if (!from || lstat(from, &st) != 0 || !S_ISLNK(st.st_mode)) return NULL;
    struct s32_link *l = calloc(1, sizeof(*l));
    strlcpy(l->from, from, sizeof(l->from));
    l->move = move;
    pthread_mutex_init(&l->lock, NULL);
    if (target_path(from, folder, name, l->to, sizeof(l->to))) return l;
    s32_link_free(l);
    return NULL;
}

void s32_link_free(struct s32_link *l)
{
    if (l) pthread_mutex_destroy(&l->lock);
    free(l);
}

const char *s32_link_made(struct s32_link *l, OSStatus error)
{
    struct stat st;
    if (!l || error != fBsyErr) return NULL;
    pthread_mutex_lock(&l->lock);
    if (!l->made && lstat(l->to, &st) == 0 && S_ISREG(st.st_mode) && !st.st_size && unlink(l->to) == 0 &&
        copyfile(l->from, l->to, NULL, COPYFILE_ALL | COPYFILE_NOFOLLOW) == 0) {
        l->made = !l->move || unlink(l->from) == 0;
        s32_debug("made the link %s, which macOS left as an empty file", l->to);
    }
    int made = l->made;
    pthread_mutex_unlock(&l->lock);
    return made ? l->to : NULL;
}

CFDictionaryRef s32_link_status(CFDictionaryRef status)
{
    const CFStringRef keys[][3] = {
        {kFSOperationTotalBytesKey, kFSOperationBytesCompleteKey, kFSOperationBytesRemainingKey},
        {kFSOperationTotalObjectsKey, kFSOperationObjectsCompleteKey, kFSOperationObjectsRemainingKey},
        {kFSOperationTotalUserVisibleObjectsKey, kFSOperationUserVisibleObjectsCompleteKey, kFSOperationUserVisibleObjectsRemainingKey}};
    const int none = 0, one = 1;
    CFMutableDictionaryRef all = status ? CFDictionaryCreateMutableCopy(NULL, 0, status) : NULL;
    for (int k = 0; all && k < 3; ++k) {
        CFNumberRef total = CFDictionaryGetValue(all, keys[k][0]), zero = CFNumberCreate(NULL, kCFNumberIntType, &none);
        CFNumberRef count = total ? CFRetain(total) : CFNumberCreate(NULL, kCFNumberIntType, &one);
        if (total || CFDictionaryContainsKey(all, keys[k][1])) CFDictionarySetValue(all, keys[k][1], count);
        if (total || CFDictionaryContainsKey(all, keys[k][2])) CFDictionarySetValue(all, keys[k][2], zero);
        CFRelease(count);
        CFRelease(zero);
    }
    return all;
}

OSStatus s32_copy_or_move(const char *from, const char *folder, CFStringRef name, char **target, OptionBits options, int move)
{
    char there[PATH_MAX];
    folder = s32_copy_folder(from, folder, name, there, sizeof(there));
    struct s32_link *l = s32_link_new(from, folder, name, move);
    OSStatus err = (move ? FSPathMoveObjectSync : FSPathCopyObjectSync)(from, folder, name, target, options);
    const char *made = s32_link_made(l, err);
    if (made && target) *target = strdup(made);
    s32_link_free(l);
    return made ? noErr : err;
}
