#include <CoreServices/CoreServices.h>

#include "carbon_files.h"
#include "cf.h"
#include "cfm.h"
#include "copied_links.h"
#include "shown_folder.h"
#include "../log.h"

#include <limits.h>
#include <pthread.h>
#include <stdlib.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

#define FAIL(c, v)                      \
    do {                                \
        R32(c, (uint32_t)(int32_t)(v)); \
        return;                         \
    } while (0)

static void *opaque(uint32_t handle)
{
    return handle && handle_is(handle) ? handle_host(handle) : NULL;
}

static int32_t call(const char *name, const uint32_t *args, unsigned n)
{
    uint32_t fn = bridge_lookup(name);
    if (!fn) {
        s32_warn("%s is not bridged; the parameter-block call that needs it fails with unimpErr", name);
        return unimpErr;
    }
    return (int32_t)(int16_t)(uint32_t)cpu_call(fn, args, n);
}

#define PB(name, ...)                                        \
    static int32_t pb_##name(uint32_t pb) __VA_ARGS__        \
    BRIDGE(b_PB##name##Sync)                                 \
    {                                                        \
        if (!A(c, 0)) FAIL(c, paramErr);                     \
        s32_pb_call(c, pb_##name, 0);                        \
    }                                                        \
    BRIDGE(b_PB##name##Async)                                \
    {                                                        \
        if (!A(c, 0)) FAIL(c, paramErr);                     \
        s32_pb_call(c, pb_##name, 1);                        \
    }

PB(OpenIterator, {
    const uint32_t args[] = {gr32(pb + 28), gr32(pb + 20), pb + 24};
    return call("_FSOpenIterator", args, 3);
})

PB(CloseIterator, {
    const uint32_t args[] = {gr32(pb + 24)};
    return call("_FSCloseIterator", args, 1);
})

PB(GetCatalogInfoBulk, {
    const uint32_t args[] = {gr32(pb + 24), gr32(pb + 32), pb + 36, pb + 18, gr32(pb + 40),
                             gr32(pb + 44), gr32(pb + 48), gr32(pb + 52), gr32(pb + 56)};
    return call("_FSGetCatalogInfoBulk", args, 9);
})

PB(CatalogSearch, {
    const uint32_t args[] = {gr32(pb + 24), gr32(pb + 60), gr32(pb + 32), pb + 36, pb + 18, gr32(pb + 40),
                             gr32(pb + 44), gr32(pb + 48), gr32(pb + 52), gr32(pb + 56)};
    return call("_FSCatalogSearch", args, 10);
})

static int host_ref(uint32_t guest, FSRef *out, OptionBits options)
{
    const char *path = guest ? s32_fsref_path(guest) : NULL;
    return path && FSPathMakeRefWithOptions((const UInt8 *)path, options, out, NULL) == noErr;
}

static void guest_ref(const FSRef *ref, uint32_t out)
{
    char path[PATH_MAX];
    if (out && FSRefMakePath(ref, (UInt8 *)path, sizeof(path)) == noErr) s32_fsref_store(out, path);
}

PB(FSCopyFile, {
    FSRef source, parent, made;
    if (!host_ref(gr32(pb + 28), &source, kFSPathMakeRefDoNotFollowLeafSymlink) || !host_ref(gr32(pb + 56), &parent, kFSPathMakeRefDefaultOptions)) return errFSBadFSRef;
    if (gr32(pb + 36) || gr32(pb + 52) || gr32(pb + 68)) s32_warn("PBFSCopyFile: catInfo, spec and outName are not converted");
    FSRefParam host;
    memset(&host, 0, sizeof(host));
    host.ioVRefNum = (FSVolumeRefNum)gr16(pb + 22);
    host.ref = &source;
    host.parentRef = &parent;
    host.whichInfo = gr32(pb + 32);
    host.nameLength = gr32(pb + 40);
    host.name = gp(gr32(pb + 44));
    host.ioDirID = gr32(pb + 48);
    host.newRef = gr32(pb + 60) ? &made : NULL;
    host.textEncodingHint = gr32(pb + 64);
    OSStatus err = PBFSCopyFileSync(&host);
    if (err == noErr && host.newRef) guest_ref(&made, gr32(pb + 60));
    return err;
})

PB(FSResolveNodeID, {
    const uint32_t args[] = {(uint32_t)(int32_t)(int16_t)gr16(pb + 22), gr32(pb + 48), gr32(pb + 60)};
    return call("_FSResolveNodeID", args, 3);
})

PB(FlushVolume, {
    const uint32_t args[] = {(uint32_t)(int32_t)(int16_t)gr16(pb + 22)};
    return call("_FSFlushVolume", args, 1);
})

PB(CreateFileAndOpenForkUnicode, {
    const uint32_t args[] = {gr32(pb + 18), gr32(pb + 22), gr32(pb + 26), gr32(pb + 30), gr32(pb + 34),
                             gr32(pb + 38), gr32(pb + 42), (uint32_t)(int32_t)(int8_t)gr8(pb + 46), pb + 48, gr32(pb + 50)};
    return call("_FSCreateFileAndOpenForkUnicode", args, 10);
})

PB(GetForkCBInfo, {
    const uint32_t args[] = {(uint32_t)(int32_t)(int16_t)gr16(pb + 18), (uint32_t)(int32_t)(int16_t)gr16(pb + 20), pb + 22, pb + 24,
                             gr32(pb + 30), gr32(pb + 26), gr32(pb + 34)};
    return call("_FSGetForkCBInfo", args, 7);
})

static int32_t range(uint32_t pb, const char *name)
{
    const uint32_t args[] = {(uint32_t)(int32_t)(int16_t)gr16(pb + 18), gr16(pb + 28), gr32(pb + 30), gr32(pb + 34),
                             gr32(pb + 20), gr32(pb + 24), pb + 38};
    return call(name, args, 7);
}

PB(XLockRange, { return range(pb, "_FSLockRange"); })
PB(XUnlockRange, { return range(pb, "_FSUnlockRange"); })

struct subscription {
    FNSubscriptionRef host;
    uint32_t handle, callback, refcon;
    struct subscription *next;
};

static struct subscription *subscriptions;
static pthread_mutex_t sub_lock = PTHREAD_MUTEX_INITIALIZER;

static void fn_callback(FNMessage message, OptionBits flags, void *refcon, FNSubscriptionRef subscription)
{
    struct subscription *s = refcon;
    const uint32_t args[] = {message, flags, s->refcon, s->handle ? s->handle : handle_for_opaque(subscription)};
    if (s->callback) cpu_call(s->callback, args, 4);
}

BRIDGE(b_FNSubscribeByPath)
{
    if (!A(c, 0) || !A(c, 1) || !A(c, 4)) FAIL(c, paramErr);
    struct subscription *s = calloc(1, sizeof(*s));
    s->callback = A(c, 1);
    s->refcon = A(c, 2);
    FNSubscriptionRef ref = NULL;
    OSStatus err = FNSubscribeByPath(AP(c, 0), fn_callback, s, A(c, 3), &ref);
    if (err || !ref) {
        free(s);
        gw32(A(c, 4), 0);
        FAIL(c, err ? err : paramErr);
    }
    s->host = ref;
    s->handle = handle_for_opaque(ref);
    pthread_mutex_lock(&sub_lock);
    s->next = subscriptions;
    subscriptions = s;
    pthread_mutex_unlock(&sub_lock);
    gw32(A(c, 4), s->handle);
    R32(c, noErr);
}

BRIDGE(b_FNUnsubscribe)
{
    FNSubscriptionRef ref = opaque(A(c, 0));
    if (!ref) FAIL(c, paramErr);
    OSStatus err = FNUnsubscribe(ref);
    pthread_mutex_lock(&sub_lock);
    for (struct subscription **link = &subscriptions; *link; link = &(*link)->next)
        if ((*link)->host == ref) {
            struct subscription *s = *link;
            *link = s->next;
            free(s);
            break;
        }
    pthread_mutex_unlock(&sub_lock);
    R32(c, (uint32_t)err);
}

BRIDGE(b_FNNotifyByPath)
{
    if (!A(c, 0)) FAIL(c, paramErr);
    R32(c, (uint32_t)FNNotifyByPath(AP(c, 0), A(c, 1), A(c, 2)));
}

BRIDGE(b_FNNotifyAll) { R32(c, (uint32_t)FNNotifyAll(A(c, 0), A(c, 1))); }

BRIDGE(b_FSCreateVolumeOperation)
{
    if (!A(c, 0)) FAIL(c, paramErr);
    FSVolumeOperation op = NULL;
    OSStatus err = FSCreateVolumeOperation(&op);
    gw32(A(c, 0), err == noErr ? handle_for_opaque(op) : 0);
    R32(c, (uint32_t)err);
}

BRIDGE(b_FSDisposeVolumeOperation)
{
    FSVolumeOperation op = opaque(A(c, 0));
    if (!op) FAIL(c, paramErr);
    handle_detach(A(c, 0));
    OSStatus err = FSDisposeVolumeOperation(op);
    if (err == noErr) handle_drop(A(c, 0));
    R32(c, (uint32_t)err);
}

BRIDGE(b_FSCancelVolumeOperation)
{
    FSVolumeOperation op = opaque(A(c, 0));
    R32(c, op ? (uint32_t)FSCancelVolumeOperation(op) : (uint32_t)paramErr);
}

static void mount_refused(struct gcall *c, unsigned operation, unsigned run_loop, int32_t err)
{
    if (!A(c, 0) || !A(c, operation) || !A(c, run_loop) || !A(c, run_loop + 1)) FAIL(c, paramErr);
    s32_debug("%s: refused (mounting changes machine-wide state)", bridge_current_name(c));
    R32(c, (uint32_t)err);
}

BRIDGE(b_FSMountLocalVolumeAsync) { mount_refused(c, 2, 6, ioErr); }
BRIDGE(b_FSMountServerVolumeAsync) { mount_refused(c, 4, 8, errFSOperationNotSupported); }

struct stream {
    uint32_t callback;
    uint32_t context[5];
    int references;
    int cf_types;
};

static const void *stream_retain(const void *info)
{
    struct stream *s = (struct stream *)info;
    if (__atomic_add_fetch(&s->references, 1, __ATOMIC_ACQ_REL) == 1 && s->context[2]) {
        const uint32_t args[] = {s->context[1]};
        s->context[1] = (uint32_t)cpu_call(s->context[2], args, 1);
    }
    return info;
}

static void stream_release(const void *info)
{
    struct stream *s = (struct stream *)info;
    if (__atomic_sub_fetch(&s->references, 1, __ATOMIC_ACQ_REL) > 0) return;
    if (s->context[3]) {
        const uint32_t args[] = {s->context[1]};
        cpu_call(s->context[3], args, 1);
    }
    free(s);
}

static CFStringRef stream_describe(const void *info)
{
    const struct stream *s = info;
    const uint32_t args[] = {s->context[1]};
    return s32_cf_from_guest((uint32_t)cpu_call(s->context[4], args, 1));
}

static void stream_callback(ConstFSEventStreamRef ref, void *info, size_t n, void *paths, const FSEventStreamEventFlags flags[],
                            const FSEventStreamEventId ids[])
{
    struct stream *s = info;
    uint32_t block = gcalloc(n ? n : 1, 4 + 4 + 8);
    uint32_t gpaths = block, gflags = block + 4 * (uint32_t)n, gids = gflags + 4 * (uint32_t)n;
    uint32_t path_list = 0;
    CFMutableArrayRef shown = NULL;
    if (s->cf_types) {
        shown = CFArrayCreateMutableCopy(NULL, 0, paths);
        for (CFIndex k = 0; k < CFArrayGetCount(shown); ++k) {
            CFStringRef path = cf_shown_path(CFRetain(CFArrayGetValueAtIndex(shown, k)));
            CFArraySetValueAtIndex(shown, k, path);
            CFRelease(path);
        }
        path_list = s32_cf_to_guest(shown);
    } else {
        for (size_t k = 0; k < n; ++k) {
            char path[PATH_MAX];
            strlcpy(path, ((char **)paths)[k], sizeof(path));
            s32_show_folder(path, sizeof(path));
            gw32(gpaths + 4 * (uint32_t)k, gstrdup(path));
        }
        path_list = gpaths;
    }
    for (size_t k = 0; k < n; ++k) {
        gw32(gflags + 4 * (uint32_t)k, flags[k]);
        gw64(gids + 8 * (uint32_t)k, ids[k]);
    }
    const uint32_t args[] = {handle_for_opaque(ref), s->context[1], (uint32_t)n, path_list, gflags, gids};
    cpu_call(s->callback, args, 6);
    if (shown) CFRelease(shown);
    else
        for (size_t k = 0; k < n; ++k) gfree(gr32(gpaths + 4 * (uint32_t)k));
    gfree(block);
}

static void create_stream(struct gcall *c, int device)
{
    unsigned paths = device ? 4 : 3, since = paths + 1, latency = since + 2, flags = latency + 2;
    CFArrayRef watched = A(c, 1) ? cf_array_of_objects(CFA(c, paths)) : NULL;
    if (!watched) {
        R32(c, 0);
        return;
    }
    struct stream *s = calloc(1, sizeof(*s));
    s->callback = A(c, 1);
    if (A(c, 2))
        for (int k = 0; k < 5; ++k) s->context[k] = gr32(A(c, 2) + 4 * (uint32_t)k);
    s->cf_types = (A(c, flags) & kFSEventStreamCreateFlagUseCFTypes) != 0;
    FSEventStreamContext cx = {0, s, stream_retain, stream_release, s->context[4] ? stream_describe : NULL};
    FSEventStreamEventId start = (uint64_t)AQ(c, since);
    FSEventStreamRef ref =
        device ? FSEventStreamCreateRelativeToDevice(cf_allocator_in(A(c, 0)), stream_callback, &cx, (dev_t)A(c, 3), watched,
                                                     start, AD(c, latency), A(c, flags))
               : FSEventStreamCreate(cf_allocator_in(A(c, 0)), stream_callback, &cx, watched, start, AD(c, latency), A(c, flags));
    CFRelease(watched);
    if (!__atomic_load_n(&s->references, __ATOMIC_ACQUIRE)) free(s);
    R32(c, ref ? handle_for_opaque(ref) : 0);
}

BRIDGE(b_FSEventStreamCreate) { create_stream(c, 0); }
BRIDGE(b_FSEventStreamCreateRelativeToDevice) { create_stream(c, 1); }

BRIDGE(b_FSEventStreamSetExclusionPaths)
{
    FSEventStreamRef ref = opaque(A(c, 0));
    CFArrayRef paths = cf_array_of_objects(CFA(c, 1));
    RBOOL(c, ref && paths && FSEventStreamSetExclusionPaths(ref, paths));
    if (paths) CFRelease(paths);
}

BRIDGE(b_FSEventStreamSetDispatchQueue)
{
    FSEventStreamRef ref = opaque(A(c, 0));
    if (ref) FSEventStreamSetDispatchQueue(ref, s32_dispatch_queue_host(A(c, 1)));
}

static FSFileSecurityRef security(uint32_t guest) { return (FSFileSecurityRef)s32_cf_from_guest(guest); }

BRIDGE(b_FSFileSecurityCreateWithFSPermissionInfo)
{
    uint32_t g = A(c, 1);
    if (!g) {
        R32(c, 0);
        return;
    }
    FSPermissionInfo p;
    memset(&p, 0, sizeof(p));
    p.userID = gr32(g);
    p.groupID = gr32(g + 4);
    p.reserved1 = gr8(g + 8);
    p.userAccess = gr8(g + 9);
    p.mode = gr16(g + 10);
    p.fileSec = security(gr32(g + 12));
    FSFileSecurityRef fs = FSFileSecurityCreateWithFSPermissionInfo(cf_allocator_in(A(c, 0)), &p);
    R32(c, fs ? cf_give(fs) : 0);
}

BRIDGE(b_FSFileSecurityGetOwner)
{
    if (!security(A(c, 0)) || !A(c, 1)) FAIL(c, paramErr);
    R32(c, (uint32_t)FSFileSecurityGetOwner(security(A(c, 0)), AP(c, 1)));
}

BRIDGE(b_FSFileSecurityGetGroup)
{
    if (!security(A(c, 0)) || !A(c, 1)) FAIL(c, paramErr);
    R32(c, (uint32_t)FSFileSecurityGetGroup(security(A(c, 0)), AP(c, 1)));
}

BRIDGE(b_FSFileSecurityGetMode)
{
    if (!security(A(c, 0)) || !A(c, 1)) FAIL(c, paramErr);
    R32(c, (uint32_t)FSFileSecurityGetMode(security(A(c, 0)), AP(c, 1)));
}

BRIDGE(b_FSFileSecuritySetOwner)
{
    if (!security(A(c, 0))) FAIL(c, paramErr);
    R32(c, (uint32_t)FSFileSecuritySetOwner(security(A(c, 0)), A(c, 1)));
}

BRIDGE(b_FSFileSecuritySetGroup)
{
    if (!security(A(c, 0))) FAIL(c, paramErr);
    R32(c, (uint32_t)FSFileSecuritySetGroup(security(A(c, 0)), A(c, 1)));
}

BRIDGE(b_FSFileSecuritySetMode)
{
    if (!security(A(c, 0))) FAIL(c, paramErr);
    R32(c, (uint32_t)FSFileSecuritySetMode(security(A(c, 0)), (UInt16)A(c, 1)));
}

static FSFileOperationRef operation(uint32_t guest) { return (FSFileOperationRef)s32_cf_from_guest(guest); }

BRIDGE(b_FSFileOperationCancel)
{
    FSFileOperationRef op = operation(A(c, 0));
    R32(c, op ? (uint32_t)FSFileOperationCancel(op) : (uint32_t)paramErr);
}

static void moved(int32_t err, const char *from, const char *to)
{
    if (err == noErr && from && to) {
        char a[PATH_MAX], b[PATH_MAX];
        s32_canonical(from, a, sizeof(a));
        s32_canonical(to, b, sizeof(b));
        s32_node_moved(a, b);
    }
}

static void give_path(uint32_t out, char *path)
{
    if (out) gw32(out, path ? gstrdup(path) : 0);
    free(path);
}

BRIDGE(b_FSPathCopyObjectSync)
{
    if (!A(c, 0) || !A(c, 1)) FAIL(c, paramErr);
    char *target = NULL;
    OSStatus err = s32_copy_or_move(s32_system_file(AS(c, 0)), s32_system_file(AS(c, 1)), CFA(c, 2), A(c, 3) ? &target : NULL, A(c, 4), 0);
    give_path(A(c, 3), target);
    R32(c, (uint32_t)err);
}

BRIDGE(b_FSPathMoveObjectSync)
{
    if (!A(c, 0) || !A(c, 1)) FAIL(c, paramErr);
    char *target = NULL;
    const char *from = s32_system_file(AS(c, 0));
    OSStatus err = s32_copy_or_move(from, s32_system_file(AS(c, 1)), CFA(c, 2), &target, A(c, 4), 1);
    moved(err, from, target);
    give_path(A(c, 3), target);
    R32(c, (uint32_t)err);
}

BRIDGE(b_FSPathMoveObjectToTrashSync)
{
    if (!A(c, 0)) FAIL(c, paramErr);
    char *target = NULL;
    const char *from = s32_system_file(AS(c, 0));
    OSStatus err = FSPathMoveObjectToTrashSync(from, &target, A(c, 2));
    moved(err, from, target);
    give_path(A(c, 1), target);
    R32(c, (uint32_t)err);
}

BRIDGE(b_FSPathGetTemporaryDirectoryForReplaceObject)
{
    if (!A(c, 0) || !A(c, 1)) FAIL(c, paramErr);
    R32(c, (uint32_t)FSPathGetTemporaryDirectoryForReplaceObject(AS(c, 0), AP(c, 1), A(c, 2), A(c, 3)));
}

struct status {
    uint32_t callback;
    uint32_t context[5];
    int references;
    struct s32_link *link;
    struct status *next;
};

static struct status *statuses;
static pthread_mutex_t status_lock = PTHREAD_MUTEX_INITIALIZER;

static int known_status(const void *info)
{
    pthread_mutex_lock(&status_lock);
    struct status *s = statuses;
    while (s && s != info) s = s->next;
    pthread_mutex_unlock(&status_lock);
    return s != NULL;
}

static const void *status_retain(const void *info)
{
    struct status *s = (struct status *)info;
    if (__atomic_add_fetch(&s->references, 1, __ATOMIC_ACQ_REL) == 1 && s->context[2]) {
        const uint32_t args[] = {s->context[1]};
        s->context[1] = (uint32_t)cpu_call(s->context[2], args, 1);
    }
    return info;
}

static void status_release(const void *info)
{
    struct status *s = (struct status *)info;
    if (__atomic_sub_fetch(&s->references, 1, __ATOMIC_ACQ_REL) > 0) return;
    if (s->context[3]) {
        const uint32_t args[] = {s->context[1]};
        cpu_call(s->context[3], args, 1);
    }
    pthread_mutex_lock(&status_lock);
    for (struct status **link = &statuses; *link; link = &(*link)->next)
        if (*link == s) {
            *link = s->next;
            break;
        }
    pthread_mutex_unlock(&status_lock);
    s32_link_free(s->link);
    free(s);
}

static CFStringRef status_describe(const void *info)
{
    const struct status *s = info;
    const uint32_t args[] = {s->context[1]};
    return s32_cf_from_guest((uint32_t)cpu_call(s->context[4], args, 1));
}

static void status_callback(FSFileOperationRef op, const char *item, FSFileOperationStage stage, OSStatus error,
                            CFDictionaryRef dict, void *info)
{
    struct status *s = info;
    const char *made = s32_link_made(s->link, error);
    if (made) dict = s32_link_status(dict);
    uint32_t path = made || item ? gstrdup(made ? made : item) : 0;
    const uint32_t args[] = {s32_cf_to_guest(op), path, stage, (uint32_t)(made ? noErr : error), s32_cf_to_guest(dict), s->context[1]};
    cpu_call(s->callback, args, 6);
    if (path) gfree(path);
    if (made && dict) CFRelease(dict);
}

static struct status *status_new(uint32_t callback, uint32_t context)
{
    struct status *s = calloc(1, sizeof(*s));
    s->callback = callback;
    if (context)
        for (int k = 0; k < 5; ++k) s->context[k] = gr32(context + 4 * (uint32_t)k);
    return s;
}

static FSFileOperationClientContext status_context(struct status *s)
{
    return (FSFileOperationClientContext){0, s, status_retain, status_release, s->context[4] ? status_describe : NULL};
}

static void status_started(struct status *s)
{
    if (!__atomic_load_n(&s->references, __ATOMIC_ACQUIRE)) {
        s32_link_free(s->link);
        free(s);
        return;
    }
    pthread_mutex_lock(&status_lock);
    s->next = statuses;
    statuses = s;
    pthread_mutex_unlock(&status_lock);
}

BRIDGE(b_FSPathMoveObjectToTrashAsync)
{
    FSFileOperationRef op = operation(A(c, 0));
    if (!op || !A(c, 1)) FAIL(c, paramErr);
    struct status *s = status_new(A(c, 3), A(c, 6));
    FSFileOperationClientContext cx = status_context(s);
    s32_copy_begins(1);
    OSStatus err = FSPathMoveObjectToTrashAsync(op, s32_system_file(AS(c, 1)), A(c, 2), s->callback ? status_callback : NULL, AD(c, 4), &cx);
    s32_copy_begins(0);
    status_started(s);
    R32(c, (uint32_t)err);
}

static void path_operation(struct gcall *c, int move)
{
    FSFileOperationRef op = operation(A(c, 0));
    if (!op || !A(c, 1) || !A(c, 2)) FAIL(c, paramErr);
    struct status *s = status_new(A(c, 5), A(c, 8));
    FSFileOperationClientContext cx = status_context(s);
    char there[PATH_MAX];
    CFStringRef name = s32_cf_from_guest(A(c, 3));
    const char *from = s32_system_file(AS(c, 1));
    const char *to = s32_copy_folder(from, s32_system_file(AS(c, 2)), name, there, sizeof(there));
    s->link = s32_link_new(from, to, name, move);
    s32_copy_begins(1);
    OSStatus err = (move ? FSPathMoveObjectAsync : FSPathCopyObjectAsync)(op, from, to, name, A(c, 4),
                                                                          s->callback ? status_callback : NULL, AD(c, 6), &cx);
    s32_copy_begins(0);
    status_started(s);
    R32(c, (uint32_t)err);
}

BRIDGE(b_FSPathCopyObjectAsync) { path_operation(c, 0); }
BRIDGE(b_FSPathMoveObjectAsync) { path_operation(c, 1); }

BRIDGE(b_FSPathFileOperationCopyStatus)
{
    FSFileOperationRef op = operation(A(c, 0));
    if (!op) FAIL(c, paramErr);
    char *item = NULL;
    FSFileOperationStage stage = 0;
    OSStatus error = 0;
    CFDictionaryRef dict = NULL;
    void *info = NULL;
    OSStatus err = FSPathFileOperationCopyStatus(op, A(c, 1) ? &item : NULL, &stage, &error, A(c, 4) ? &dict : NULL, &info);
    const char *made = !err && info && known_status(info) ? s32_link_made(((struct status *)info)->link, error) : NULL;
    if (made) {
        if (item) free(item), item = strdup(made);
        CFDictionaryRef done = s32_link_status(dict);
        if (dict) CFRelease(dict);
        dict = done;
        error = noErr;
    }
    give_path(A(c, 1), item);
    if (A(c, 2)) gw32(A(c, 2), stage);
    if (A(c, 3)) gw32(A(c, 3), (uint32_t)error);
    if (A(c, 4)) gw32(A(c, 4), cf_give(dict));
    if (A(c, 5)) {
        uint32_t g = 0;
        if (info && h_in_guest(info)) g = h2g(info);
        else if (info && known_status(info)) g = ((struct status *)info)->context[1];
        gw32(A(c, 5), g);
    }
    R32(c, (uint32_t)err);
}

static const struct bridge_def defs[] = {
    BFN("_PBOpenIteratorSync", b_PBOpenIteratorSync),
    BFN("_PBOpenIteratorAsync", b_PBOpenIteratorAsync),
    BFN("_PBCloseIteratorSync", b_PBCloseIteratorSync),
    BFN("_PBCloseIteratorAsync", b_PBCloseIteratorAsync),
    BFN("_PBGetCatalogInfoBulkSync", b_PBGetCatalogInfoBulkSync),
    BFN("_PBGetCatalogInfoBulkAsync", b_PBGetCatalogInfoBulkAsync),
    BFN("_PBCatalogSearchSync", b_PBCatalogSearchSync),
    BFN("_PBCatalogSearchAsync", b_PBCatalogSearchAsync),
    BFN("_PBFSCopyFileSync", b_PBFSCopyFileSync),
    BFN("_PBFSCopyFileAsync", b_PBFSCopyFileAsync),
    BFN("_PBFSResolveNodeIDSync", b_PBFSResolveNodeIDSync),
    BFN("_PBFSResolveNodeIDAsync", b_PBFSResolveNodeIDAsync),
    BFN("_PBFlushVolumeSync", b_PBFlushVolumeSync),
    BFN("_PBFlushVolumeAsync", b_PBFlushVolumeAsync),
    BFN("_PBCreateFileAndOpenForkUnicodeSync", b_PBCreateFileAndOpenForkUnicodeSync),
    BFN("_PBCreateFileAndOpenForkUnicodeAsync", b_PBCreateFileAndOpenForkUnicodeAsync),
    BFN("_PBGetForkCBInfoSync", b_PBGetForkCBInfoSync),
    BFN("_PBGetForkCBInfoAsync", b_PBGetForkCBInfoAsync),
    BFN("_PBXLockRangeSync", b_PBXLockRangeSync),
    BFN("_PBXLockRangeAsync", b_PBXLockRangeAsync),
    BFN("_PBXUnlockRangeSync", b_PBXUnlockRangeSync),
    BFN("_PBXUnlockRangeAsync", b_PBXUnlockRangeAsync),
    BFN("_FNSubscribeByPath", b_FNSubscribeByPath),
    BFN("_FNUnsubscribe", b_FNUnsubscribe),
    BFN("_FNNotifyByPath", b_FNNotifyByPath),
    BFN("_FNNotifyAll", b_FNNotifyAll),
    BFN("_FSCreateVolumeOperation", b_FSCreateVolumeOperation),
    BFN("_FSDisposeVolumeOperation", b_FSDisposeVolumeOperation),
    BFN("_FSCancelVolumeOperation", b_FSCancelVolumeOperation),
    BFN("_FSMountLocalVolumeAsync", b_FSMountLocalVolumeAsync),
    BFN("_FSMountServerVolumeAsync", b_FSMountServerVolumeAsync),
    BFN("_FSEventStreamCreate", b_FSEventStreamCreate),
    BFN("_FSEventStreamCreateRelativeToDevice", b_FSEventStreamCreateRelativeToDevice),
    BFN("_FSEventStreamSetExclusionPaths", b_FSEventStreamSetExclusionPaths),
    BFN("_FSEventStreamSetDispatchQueue", b_FSEventStreamSetDispatchQueue),
    BFN("_FSFileSecurityCreateWithFSPermissionInfo", b_FSFileSecurityCreateWithFSPermissionInfo),
    BFN("_FSFileSecurityGetOwner", b_FSFileSecurityGetOwner),
    BFN("_FSFileSecurityGetGroup", b_FSFileSecurityGetGroup),
    BFN("_FSFileSecurityGetMode", b_FSFileSecurityGetMode),
    BFN("_FSFileSecuritySetOwner", b_FSFileSecuritySetOwner),
    BFN("_FSFileSecuritySetGroup", b_FSFileSecuritySetGroup),
    BFN("_FSFileSecuritySetMode", b_FSFileSecuritySetMode),
    BFN("_FSFileOperationCancel", b_FSFileOperationCancel),
    BFN("_FSPathCopyObjectSync", b_FSPathCopyObjectSync),
    BFN("_FSPathMoveObjectSync", b_FSPathMoveObjectSync),
    BFN("_FSPathMoveObjectToTrashSync", b_FSPathMoveObjectToTrashSync),
    BFN("_FSPathCopyObjectAsync", b_FSPathCopyObjectAsync),
    BFN("_FSPathMoveObjectAsync", b_FSPathMoveObjectAsync),
    BFN("_FSPathMoveObjectToTrashAsync", b_FSPathMoveObjectToTrashAsync),
    BFN("_FSPathFileOperationCopyStatus", b_FSPathFileOperationCopyStatus),
    BFN("_FSPathGetTemporaryDirectoryForReplaceObject", b_FSPathGetTemporaryDirectoryForReplaceObject),
};

void fs_extra_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
