#include "shown_folder.h"
#include "bridge.h"
#include "carbon_files.h"
#include "cf.h"
#include "copied_links.h"
#include "handles.h"
#include "../log.h"

#include <CoreServices/CoreServices.h>
#include <DiskArbitration/DiskArbitration.h>
#include <errno.h>
#include <fcntl.h>
#include <fts.h>
#include <limits.h>
#include <pthread.h>
#include <pthread/introspection.h>
#include <removefile.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <time.h>
#include <unistd.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

extern OSStatus host_FSPathMakeRef(const UInt8 *, FSRef *, Boolean *) __asm("_FSPathMakeRef");
extern OSStatus host_FSPathMakeRefWithOptions(const UInt8 *, OptionBits, FSRef *, Boolean *) __asm("_FSPathMakeRefWithOptions");
extern OSStatus host_FSRefMakePath(const FSRef *, UInt8 *, UInt32) __asm("_FSRefMakePath");
extern OSStatus host_FNNotify(const FSRef *, FNMessage, OptionBits) __asm("_FNNotify");
extern OSStatus host_FNSubscribe(const FSRef *, FNSubscriptionUPP, void *, OptionBits, FNSubscriptionRef *) __asm("_FNSubscribe");
extern OSStatus host_FNGetDirectoryForSubscription(FNSubscriptionRef, FSRef *) __asm("_FNGetDirectoryForSubscription");
extern OSStatus host_FSCopyObjectAsync(FSFileOperationRef, const FSRef *, const FSRef *, CFStringRef, OptionBits,
                                       FSFileOperationStatusProcPtr, CFTimeInterval, FSFileOperationClientContext *)
    __asm("_FSCopyObjectAsync");
extern OSStatus host_FSMoveObjectAsync(FSFileOperationRef, const FSRef *, const FSRef *, CFStringRef, OptionBits,
                                       FSFileOperationStatusProcPtr, CFTimeInterval, FSFileOperationClientContext *)
    __asm("_FSMoveObjectAsync");
extern OSStatus host_FSMoveObjectToTrashAsync(FSFileOperationRef, const FSRef *, OptionBits, FSFileOperationStatusProcPtr,
                                              CFTimeInterval, FSFileOperationClientContext *) __asm("_FSMoveObjectToTrashAsync");
extern OSStatus host_FSMoveObjectToTrashSync(const FSRef *, FSRef *, OptionBits) __asm("_FSMoveObjectToTrashSync");
extern OSStatus host_FSFileOperationCopyStatus(FSFileOperationRef, FSRef *, FSFileOperationStage *, OSStatus *,
                                               CFDictionaryRef *, void **) __asm("_FSFileOperationCopyStatus");
extern CFTypeID host_FSFileOperationGetTypeID(void) __asm("_FSFileOperationGetTypeID");
extern OSStatus host_FSGetAsyncMountStatus(FSVolumeOperation, FSMountStatus *, OSStatus *, FSVolumeRefNum *, void **)
    __asm("_FSGetAsyncMountStatus");
extern OSStatus host_FSGetAsyncUnmountStatus(FSVolumeOperation, FSUnmountStatus *, OSStatus *, FSVolumeRefNum *, pid_t *,
                                             void **) __asm("_FSGetAsyncUnmountStatus");
extern OSStatus host_FSGetAsyncEjectStatus(FSVolumeOperation, FSEjectStatus *, OSStatus *, FSVolumeRefNum *, pid_t *,
                                           void **) __asm("_FSGetAsyncEjectStatus");

#define FAIL(c, v)                      \
    do {                                \
        R32(c, (uint32_t)(int32_t)(v)); \
        return;                         \
    } while (0)

enum { FS_REF = 80, CAT_INFO = 144 };

static int32_t call_bridge(const char *name, uint32_t *args, unsigned n)
{
    uint32_t fn = bridge_lookup(name);
    if (!fn) return unimpErr;
    return (int16_t)cpu_call(fn, args, n);
}

static int copy_path(uint32_t ref, char *out, size_t size)
{
    const char *p = ref ? s32_fsref_path(ref) : NULL;
    return p && strlcpy(out, p, size) < size;
}

static int host_ref(const char *path, FSRef *out) { return host_FSPathMakeRef((const UInt8 *)path, out, NULL) == noErr; }

/* a link itself, not what it names */
static int link_path(const char *path, char *out, size_t size)
{
    char parent[PATH_MAX], real[PATH_MAX];
    s32_parent_path(path, parent, sizeof(parent));
    if (!realpath(parent, real)) return 0;
    s32_join(out, size, real, s32_base_name(path));
    s32_show_folder(out, size);
    return 1;
}

static void store_item(uint32_t ref, const char *path)
{
    char item[PATH_MAX];
    struct stat st;
    if (s32_lstat(path, &st) == 0 && S_ISLNK(st.st_mode) && link_path(path, item, sizeof(item))) s32_fsref_store_exact(ref, item);
    else s32_fsref_store(ref, path);
}

static int guest_ref_from_host(const FSRef *ref, uint32_t out)
{
    char path[PATH_MAX];
    if (!ref || !out || host_FSRefMakePath(ref, (UInt8 *)path, sizeof(path)) != noErr) return 0;
    store_item(out, path);
    return 1;
}

static int guest_host_ref(uint32_t guest, FSRef *out)
{
    char path[PATH_MAX];
    return copy_path(guest, path, sizeof(path)) && host_ref(path, out);
}

static int host_item(const char *path, FSRef *out)
{
    return host_FSPathMakeRefWithOptions((const UInt8 *)path, kFSPathMakeRefDoNotFollowLeafSymlink, out, NULL) == noErr;
}

static int guest_host_item(uint32_t guest, FSRef *out)
{
    char path[PATH_MAX];
    return copy_path(guest, path, sizeof(path)) && host_item(path, out);
}

static int32_t move_object(uint32_t ref, uint32_t dir, uint32_t out)
{
    char from[PATH_MAX], to[PATH_MAX], target[PATH_MAX];
    struct stat st;
    if (!copy_path(ref, from, sizeof(from)) || !copy_path(dir, to, sizeof(to)))
        return (int32_t)s32_bad_fsref(ref && dir);
    if (stat(to, &st) != 0) return fnfErr;
    if (!S_ISDIR(st.st_mode)) return errFSNotAFolder;
    size_t n = strlen(from);
    if (!strncmp(to, from, n) && (to[n] == 0 || to[n] == '/')) return badMovErr;
    s32_join(target, sizeof(target), to, s32_base_name(from));
    if (!strcmp(target, from)) {
        if (out) s32_fsref_store(out, target);
        return noErr;
    }
    if (s32_lstat(target, &st) == 0) return dupFNErr;
    if (s32_rename(from, target) != 0) return s32_errno_oserr(errno);
    if (out) s32_fsref_store(out, target);
    return noErr;
}

static int32_t exchange_objects(uint32_t a, uint32_t b)
{
    char pa[PATH_MAX], pb[PATH_MAX];
    if (!copy_path(a, pa, sizeof(pa)) || !copy_path(b, pb, sizeof(pb))) return (int32_t)s32_bad_fsref(a && b);
    uint32_t sa = gcalloc(1, 70), sb = gcalloc(1, 70);
    s32_spec_store(sa, pa);
    s32_spec_store(sb, pb);
    uint32_t args[2] = {sa, sb};
    int32_t err = call_bridge("_FSpExchangeFiles", args, 2);
    gfree(sa);
    gfree(sb);
    return err;
}

static int32_t unlink_object(uint32_t ref)
{
    char path[PATH_MAX];
    if (!copy_path(ref, path, sizeof(path))) return (int32_t)s32_bad_fsref(ref);
    return s32_delete_path(path, 0);
}

BRIDGE(b_FSMoveObject) { R32(c, (uint32_t)move_object(A(c, 0), A(c, 1), A(c, 2))); }
BRIDGE(b_FSExchangeObjects) { R32(c, (uint32_t)exchange_objects(A(c, 0), A(c, 1))); }
BRIDGE(b_FSUnlinkObject) { R32(c, (uint32_t)unlink_object(A(c, 0))); }

static void sync_copy_or_move(struct gcall *c, int move)
{
    char from[PATH_MAX], to[PATH_MAX], *target = NULL;
    if (!copy_path(A(c, 0), from, sizeof(from))) FAIL(c, A(c, 0) ? (uint32_t)fnfErr : s32_bad_fsref(0));
    if (!copy_path(A(c, 1), to, sizeof(to))) FAIL(c, A(c, 1) ? (uint32_t)ioErr : s32_bad_fsref(0));
    CFStringRef name = (CFStringRef)s32_cf_from_guest(A(c, 2));
    OSStatus err = s32_copy_or_move(from, to, name, &target, A(c, 4), move);
    if (!err && target) {
        if (move) s32_node_moved(from, target);
        if (A(c, 3)) store_item(A(c, 3), target);
    }
    free(target);
    R32(c, (uint32_t)err);
}

BRIDGE(b_FSCopyObjectSync) { sync_copy_or_move(c, 0); }
BRIDGE(b_FSMoveObjectSync) { sync_copy_or_move(c, 1); }

static int32_t fork_of(uint32_t length, uint32_t name)
{
    static const char resource[] = "RESOURCE_FORK";
    if (!length) return 0;
    if (!name) return -1;
    if (length != sizeof(resource) - 1) return -1;
    for (uint32_t k = 0; k < length; ++k)
        if (gr16(name + 2 * k) != (uint16_t)resource[k]) return -1;
    return 1;
}

BRIDGE(b_FSCreateFork)
{
    char path[PATH_MAX];
    if (!copy_path(A(c, 0), path, sizeof(path))) FAIL(c, s32_bad_fsref(A(c, 0)));
    int kind = fork_of(A(c, 1), A(c, 2));
    if (kind < 0) FAIL(c, errFSBadForkName);
    struct stat st;
    if (kind == 0) FAIL(c, stat(path, &st) == 0 && st.st_size == 0 ? noErr : errFSForkExists);
    if (getxattr(path, XATTR_RESOURCEFORK_NAME, NULL, 0, 0, 0) > 0) FAIL(c, errFSForkExists);
    R32(c, noErr);
}

BRIDGE(b_FSDeleteFork)
{
    char path[PATH_MAX];
    if (!copy_path(A(c, 0), path, sizeof(path))) FAIL(c, s32_bad_fsref(A(c, 0)));
    int kind = fork_of(A(c, 1), A(c, 2));
    if (kind < 0) FAIL(c, errFSBadForkName);
    if (kind == 0) FAIL(c, truncate(path, 0) == 0 ? noErr : s32_errno_oserr(errno));
    if (removexattr(path, XATTR_RESOURCEFORK_NAME, 0) != 0 && errno != ENOATTR) FAIL(c, s32_errno_oserr(errno));
    R32(c, noErr);
}

static void store_fork_name(uint32_t out, int resource)
{
    static const char name[] = "RESOURCE_FORK";
    if (!out) return;
    gw16(out, resource ? (uint16_t)(sizeof(name) - 1) : 0);
    for (uint32_t k = 0; resource && k < sizeof(name) - 1; ++k) gw16(out + 2 + 2 * k, (uint16_t)name[k]);
}

static void put64(uint32_t at, uint64_t v)
{
    gw32(at, (uint32_t)v);
    gw32(at + 4, (uint32_t)(v >> 32));
}

BRIDGE(b_FSIterateForks)
{
    char path[PATH_MAX];
    struct stat st;
    uint32_t it = A(c, 1);
    if (!copy_path(A(c, 0), path, sizeof(path)) || stat(path, &st) != 0) FAIL(c, s32_bad_fsref(A(c, 0)));
    if (!it) FAIL(c, paramErr);
    uint32_t index = gr32(it) ? gr16(it + 4) : 0;
    uint64_t rsize = s32_resource_fork_size(path);
    int has_resource = getxattr(path, XATTR_RESOURCEFORK_NAME, NULL, 0, 0, 0) >= 0;
    if (S_ISDIR(st.st_mode) && index == 0) index = 1;
    if (index > 1 || (index == 1 && !has_resource)) FAIL(c, errFSNoMoreItems);
    store_fork_name(A(c, 2), index == 1);
    uint64_t size = index ? rsize : (uint64_t)s32_file_size(path, st.st_size);
    uint64_t physical = index ? (rsize + 4095) & ~(uint64_t)4095 : (uint64_t)st.st_blocks * 512;
    if (A(c, 3)) put64(A(c, 3), size);
    if (A(c, 4)) put64(A(c, 4), physical);
    gw32(it, 1);
    gw16(it + 4, (uint16_t)(index + 1));
    R32(c, noErr);
}

static int range_start(int fd, uint32_t mode, int64_t offset, int64_t *out)
{
    struct stat st;
    switch (mode & 3) {
    case fsFromStart: *out = offset; break;
    case fsFromLEOF:
        if (fstat(fd, &st) != 0) return 0;
        *out = st.st_size + offset;
        break;
    default: *out = lseek(fd, 0, SEEK_CUR) + offset; break;
    }
    return *out >= 0;
}

BRIDGE(b_FSAllocateFork)
{
    int fd = s32_fork_fd((int16_t)A(c, 0));
    uint32_t flags = A(c, 1) & 0xffff;
    int64_t start;
    if (A(c, 7)) put64(A(c, 7), (uint64_t)A(c, 5) | (uint64_t)A(c, 6) << 32);
    if (fd < 0) FAIL(c, fnOpnErr);
    if (flags & ~0x1fu) FAIL(c, errFSBadAllocFlags);
    if (!range_start(fd, A(c, 2) & 0xffff, (int64_t)((uint64_t)A(c, 3) | (uint64_t)A(c, 4) << 32), &start)) FAIL(c, posErr);
    int64_t want = (int64_t)((uint64_t)A(c, 5) | (uint64_t)A(c, 6) << 32), end = start + want;
    struct stat st;
    int64_t physical = fstat(fd, &st) == 0 ? (int64_t)st.st_blocks * 512 : 0;
    int64_t grow = want > 0 && end > physical ? ((end + 4095) & ~(int64_t)4095) - physical : 0;
    fstore_t store = {F_ALLOCATEALL, F_PEOFPOSMODE, 0, grow, 0};
    if (flags & kFSAllocContiguousMask) store.fst_flags |= F_ALLOCATECONTIG;
    if (grow && fcntl(fd, F_PREALLOCATE, &store) != 0 && (flags & kFSAllocAllOrNothingMask) && errno == ENOSPC)
        FAIL(c, dskFulErr);
    if (A(c, 7)) put64(A(c, 7), (uint64_t)grow);
    R32(c, noErr);
}

BRIDGE(b_FSLockRange) { R32(c, s32_fork_fd((int16_t)A(c, 0)) < 0 ? (uint32_t)rfNumErr : (uint32_t)errFSOperationNotSupported); }

BRIDGE(b_FSGetForkCBInfo)
{
    int16_t refnum = (int16_t)A(c, 0);
    uint32_t iterator = A(c, 2);
    if (!refnum) {
        if (!iterator) FAIL(c, paramErr);
        int index = (int16_t)gr16(iterator);
        refnum = s32_fork_at_index(index + 1);
        if (!refnum) FAIL(c, errFSNoMoreItems);
        gw16(iterator, (uint16_t)(index + 1));
    }
    struct s32_fork f;
    if (!s32_fork_info(refnum, &f)) FAIL(c, fnOpnErr);
    struct stat st;
    fstat(f.fd, &st);
    const char *path = s32_node_path(f.node);
    uint64_t size = (uint64_t)st.st_size;
    if (A(c, 3)) gw16(A(c, 3), (uint16_t)refnum);
    if (A(c, 4)) {
        uint32_t o = A(c, 4);
        for (int k = 0; k < 48; ++k) gw8(o + (uint32_t)k, 0);
        gw8(o, (uint8_t)((f.writable ? kioFCBWriteMask : 0) | (f.resource ? kioFCBResourceMask : 0)));
        gw8(o + 1, (uint8_t)f.permission);
        gw16(o + 2, (uint16_t)(path ? s32_volume_of(path) : S32_VOLUME_REFNUM));
        gw32(o + 8, f.node);
        gw32(o + 12, f.resource);
        put64(o + 16, (uint64_t)lseek(f.fd, 0, SEEK_CUR));
        put64(o + 24, size);
        put64(o + 32, f.resource ? (size + 4095) & ~(uint64_t)4095 : (uint64_t)st.st_blocks * 512);
    }
    if (A(c, 5) && path) s32_fsref_store(A(c, 5), path);
    store_fork_name(A(c, 6), f.resource);
    R32(c, noErr);
}

BRIDGE(b_FSCreateFileAndOpenForkUnicode)
{
    uint32_t newref = A(c, 9) ? A(c, 9) : gcalloc(1, FS_REF);
    uint32_t create[7] = {A(c, 0), A(c, 1), A(c, 2), A(c, 3), A(c, 4), newref, 0};
    int32_t err = call_bridge("_FSCreateFileUnicode", create, 7);
    if (!err) {
        uint32_t open[5] = {newref, A(c, 5), A(c, 6), (uint32_t)(int8_t)A(c, 7), A(c, 8)};
        err = call_bridge("_FSOpenFork", open, 5);
    }
    if (!A(c, 9)) gfree(newref);
    R32(c, (uint32_t)err);
}

BRIDGE(b_FSPathMakeRefWithOptions)
{
    const char *path = s32_system_file(AS(c, 0));
    struct stat st;
    if (!path || !A(c, 2)) FAIL(c, paramErr);
    int follow = !(A(c, 1) & kFSPathMakeRefDoNotFollowLeafSymlink);
    if ((follow ? stat(path, &st) : s32_lstat(path, &st)) != 0) FAIL(c, fnfErr);
    char canonical[PATH_MAX];
    if (follow) {
        if (!realpath(path, canonical)) FAIL(c, fnfErr);
    } else if (!link_path(path, canonical, sizeof(canonical))) {
        FAIL(c, fnfErr);
    }
    if (follow) s32_fsref_store(A(c, 2), canonical);
    else s32_fsref_store_exact(A(c, 2), canonical);
    if (A(c, 3)) gw8(A(c, 3), S_ISDIR(st.st_mode));
    R32(c, noErr);
}

BRIDGE(b_FSIsFSRefValid)
{
    char path[PATH_MAX];
    struct stat st;
    R32(c, copy_path(A(c, 0), path, sizeof(path)) && s32_lstat(path, &st) == 0);
}

BRIDGE(b_FSResolveNodeID)
{
    if (!s32_volume_ok((int16_t)A(c, 0))) FAIL(c, nsvErr);
    if (!A(c, 2)) FAIL(c, paramErr);
    const char *path = A(c, 1) == S32_ROOT_ID ? s32_volume_path((int16_t)A(c, 0)) : s32_node_path(A(c, 1));
    struct stat st;
    if (!path || s32_lstat(path, &st) != 0) FAIL(c, fnfErr);
    s32_fsref_store(A(c, 2), path);
    R32(c, noErr);
}

BRIDGE(b_FSGetTemporaryDirectoryForReplaceObject)
{
    char path[PATH_MAX], parent[PATH_MAX];
    if (!copy_path(A(c, 0), path, sizeof(path))) FAIL(c, s32_bad_fsref(A(c, 0)));
    if (!A(c, 1)) FAIL(c, paramErr);
    struct stat file, folder;
    s32_parent_path(path, parent, sizeof(parent));
    char temporary[PATH_MAX];
    if (s32_folder_path(kUserDomain, 'temp', 1, temporary, sizeof(temporary)) == noErr && stat(path, &file) == 0 &&
        stat(temporary, &folder) == 0 && file.st_dev == folder.st_dev)
        strlcpy(parent, temporary, sizeof(parent));
    s32_fsref_store(A(c, 1), parent);
    R32(c, noErr);
}

static void cf_name(uint32_t guest, char *out, size_t size, const char *fallback)
{
    CFStringRef s = (CFStringRef)s32_cf_from_guest(guest);
    if (!s || CFGetTypeID(s) != CFStringGetTypeID() || !CFStringGetFileSystemRepresentation(s, out, (CFIndex)size))
        strlcpy(out, fallback, size);
}

static void copy_metadata(const char *from, const char *to)
{
    uint8_t info[32];
    struct stat st;
    if (s32_finder_info_read(from, info)) s32_finder_info_write(to, info);
    if (stat(from, &st) == 0) {
        chmod(to, st.st_mode & 07777);
        s32_set_dates(to, 1, st.st_birthtimespec, st.st_mtimespec);
    }
}

BRIDGE(b_FSReplaceObject)
{
    char orig[PATH_MAX], repl[PATH_MAX], parent[PATH_MAX], name[PATH_MAX], dest[PATH_MAX], tempdir[PATH_MAX];
    char tempname[PATH_MAX], backup[PATH_MAX];
    struct stat so, sr;
    uint32_t flags = A(c, 5);
    if (!copy_path(A(c, 0), orig, sizeof(orig)) || !copy_path(A(c, 1), repl, sizeof(repl)))
        FAIL(c, s32_bad_fsref(A(c, 0) && A(c, 1)));
    if (s32_lstat(orig, &so) != 0 || s32_lstat(repl, &sr) != 0) FAIL(c, fnfErr);
    s32_parent_path(orig, parent, sizeof(parent));
    cf_name(A(c, 2), name, sizeof(name), s32_base_name(orig));
    s32_join(dest, sizeof(dest), parent, name);
    if (!A(c, 4) || !copy_path(A(c, 4), tempdir, sizeof(tempdir))) strlcpy(tempdir, parent, sizeof(tempdir));
    char fallback[PATH_MAX];
    snprintf(fallback, sizeof(fallback), "%s~", s32_base_name(orig));
    cf_name(A(c, 3), tempname, sizeof(tempname), fallback);
    s32_join(backup, sizeof(backup), tempdir, tempname);
    if (!(flags & kFSReplaceObjectReplaceMetadata)) copy_metadata(orig, repl);
    if (flags & kFSReplaceObjectSaveOriginalAsABackup) {
        if (s32_rename(orig, backup) != 0) FAIL(c, s32_errno_oserr(errno));
    } else if (!strcmp(dest, orig) && S_ISDIR(so.st_mode) == S_ISDIR(sr.st_mode)) {
        int32_t err = exchange_objects(A(c, 0), A(c, 1));
        if (!err) {
            if (flags & kFSReplaceObjectReplaceMetadata) copy_metadata(repl, orig);
            removefile(repl, NULL, REMOVEFILE_RECURSIVE);
            if (A(c, 6)) s32_fsref_store(A(c, 6), orig);
            FAIL(c, noErr);
        }
    }
    if (s32_rename(repl, dest) != 0) FAIL(c, s32_errno_oserr(errno));
    if (strcmp(dest, orig) && !(flags & kFSReplaceObjectSaveOriginalAsABackup) && s32_lstat(orig, &so) == 0)
        removefile(orig, NULL, REMOVEFILE_RECURSIVE);
    if (A(c, 6)) s32_fsref_store(A(c, 6), dest);
    R32(c, noErr);
}

struct search {
    uint32_t iterator;
    FTS *fts;
};

static struct search searches[16];

static int name_matches(const char *path, uint32_t bits, const UniChar *name, uint32_t length)
{
    if (!(bits & (fsSBPartialName | fsSBFullName))) return 1;
    CFStringRef want = CFStringCreateWithCharacters(NULL, name, (CFIndex)length);
    CFStringRef have = CFStringCreateWithFileSystemRepresentation(NULL, s32_base_name(path));
    int ok = 0;
    if (want && have) {
        if (bits & fsSBFullName) ok = CFStringCompare(have, want, kCFCompareCaseInsensitive) == kCFCompareEqualTo;
        else ok = CFStringFind(have, want, kCFCompareCaseInsensitive).location != kCFNotFound;
    }
    if (want) CFRelease(want);
    if (have) CFRelease(have);
    return ok;
}

BRIDGE(b_FSCatalogSearch)
{
    uint32_t iterator = A(c, 0), criteria = A(c, 1), max = A(c, 2), which = A(c, 5);
    uint32_t infos = A(c, 6), refs = A(c, 7), specs = A(c, 8), names = A(c, 9);
    const char *root = s32_iterator_path(iterator);
    if (!root) FAIL(c, errFSIteratorNotFound);
    if (!criteria) FAIL(c, errFSBadSearchParams);
    if (!max) FAIL(c, errFSBadItemCount);
    int32_t duration = (int32_t)gr32(criteria);
    uint32_t bits = gr32(criteria + 4), name_length = gr32(criteria + 8), name = gr32(criteria + 12);
    uint32_t info1 = gr32(criteria + 16), info2 = gr32(criteria + 20);
    if ((bits & (fsSBPartialName | fsSBFullName)) && (!name || !name_length)) FAIL(c, errFSBadSearchParams);
    struct search *s = NULL;
    for (int k = 0; k < 16 && !s; ++k)
        if (searches[k].iterator == iterator && searches[k].fts) s = &searches[k];
    if (!s) {
        for (int k = 0; k < 16 && !s; ++k)
            if (!searches[k].fts) s = &searches[k];
        if (!s) FAIL(c, memFullErr);
        char *paths[2] = {(char *)root, NULL};
        s->fts = fts_open(paths, FTS_PHYSICAL | FTS_NOCHDIR | FTS_XDEV, NULL);
        s->iterator = iterator;
        if (!s->fts) FAIL(c, s32_errno_oserr(errno));
    }
    UniChar *wanted = calloc(name_length + 1, sizeof(UniChar));
    for (uint32_t k = 0; k < name_length; ++k) wanted[k] = gr16(name + 2 * k);
    struct timespec t0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    double budget = duration > 0 ? duration / 1000.0 : duration < 0 ? -duration / 1e6 : 0;
    uint32_t count = 0;
    FTSENT *e = NULL;
    int ended = 0;
    while (count < max) {
        e = fts_read(s->fts);
        if (!e) {
            ended = 1;
            break;
        }
        if (e->fts_level == 0 || e->fts_info == FTS_DP || e->fts_info == FTS_DNR || e->fts_info == FTS_ERR) continue;
        struct stat st;
        if (s32_lstat(e->fts_path, &st) != 0) continue;
        int match = name_matches(e->fts_path, bits, wanted, name_length);
        if (match && (bits & fsSBFlAttrib) && info1 && info2) {
            uint16_t flags = S_ISDIR(st.st_mode) ? kFSNodeIsDirectoryMask : 0, mask = gr16(info2);
            match = (flags & mask) == (gr16(info1) & mask);
        }
        if (bits & fsSBNegate) match = !match;
        if (match) {
            if (infos) s32_fill_catalog(infos + CAT_INFO * count, which, e->fts_path, &st);
            if (refs) s32_fsref_store(refs + FS_REF * count, e->fts_path);
            if (specs) s32_spec_store(specs + 70 * count, e->fts_path);
            if (names) s32_unicode_name_store(names + 512 * count, e->fts_path);
            ++count;
        }
        if (budget > 0) {
            struct timespec t1;
            clock_gettime(CLOCK_MONOTONIC, &t1);
            if ((t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9 > budget) break;
        }
    }
    free(wanted);
    if (ended) {
        fts_close(s->fts);
        s->fts = NULL;
        s->iterator = 0;
    }
    if (A(c, 3)) gw32(A(c, 3), count);
    if (A(c, 4)) gw8(A(c, 4), 0);
    R32(c, ended ? (uint32_t)errFSNoMoreItems : noErr);
}

BRIDGE(b_FSCreateStringFromHFSUniStr)
{
    uint32_t s = A(c, 1);
    if (!s) FAIL(c, 0);
    uint32_t n = gr16(s);
    if (n > 255) n = 255;
    UniChar chars[255];
    for (uint32_t k = 0; k < n; ++k) chars[k] = gr16(s + 2 + 2 * k);
    R32(c, cf_give(CFStringCreateWithCharacters(NULL, chars, (CFIndex)n)));
}

BRIDGE(b_FSGetHFSUniStrFromString)
{
    CFStringRef s = (CFStringRef)s32_cf_from_guest(A(c, 0));
    uint32_t out = A(c, 1);
    if (!s || !out || CFGetTypeID(s) != CFStringGetTypeID()) FAIL(c, paramErr);
    CFIndex n = CFStringGetLength(s);
    if (n > 255) FAIL(c, errFSNameTooLong);
    UniChar chars[255];
    CFStringGetCharacters(s, CFRangeMake(0, n), chars);
    gw16(out, (uint16_t)n);
    for (CFIndex k = 0; k < n; ++k) gw16(out + 2 + 2 * (uint32_t)k, chars[k]);
    R32(c, noErr);
}

#define PB_CALL(fn, name, n, ...)              \
    static int32_t fn(uint32_t pb)              \
    {                                           \
        uint32_t args[n] = {__VA_ARGS__};       \
        return call_bridge(name, args, n);      \
    }

PB_CALL(pb_get_catalog, "_FSGetCatalogInfo", 6, gr32(pb + 28), gr32(pb + 32), gr32(pb + 36), gr32(pb + 68),
        gr32(pb + 52), gr32(pb + 56))
PB_CALL(pb_set_catalog, "_FSSetCatalogInfo", 3, gr32(pb + 28), gr32(pb + 32), gr32(pb + 36))
PB_CALL(pb_create_file, "_FSCreateFileUnicode", 7, gr32(pb + 28), gr32(pb + 40), gr32(pb + 44), gr32(pb + 32),
        gr32(pb + 36), gr32(pb + 60), gr32(pb + 52))
PB_CALL(pb_create_directory, "_FSCreateDirectoryUnicode", 8, gr32(pb + 28), gr32(pb + 40), gr32(pb + 44),
        gr32(pb + 32), gr32(pb + 36), gr32(pb + 60), gr32(pb + 52), pb + 48)
PB_CALL(pb_delete, "_FSDeleteObject", 1, gr32(pb + 28))
PB_CALL(pb_rename, "_FSRenameUnicode", 5, gr32(pb + 28), gr32(pb + 40), gr32(pb + 44), gr32(pb + 64), gr32(pb + 60))
PB_CALL(pb_make_ref, "_FSMakeFSRefUnicode", 5, gr32(pb + 28), gr32(pb + 40), gr32(pb + 44), gr32(pb + 64),
        gr32(pb + 60))
PB_CALL(pb_compare, "_FSCompareFSRefs", 2, gr32(pb + 28), gr32(pb + 56))
PB_CALL(pb_open_fork, "_FSOpenFork", 5, gr32(pb + 28), gr32(pb + 64), gr32(pb + 68), (uint32_t)(int8_t)gr8(pb + 27),
        pb + 24)
PB_CALL(pb_get_position, "_FSGetForkPosition", 2, (uint32_t)(int16_t)gr16(pb + 24), pb + 46)
PB_CALL(pb_set_position, "_FSSetForkPosition", 4, (uint32_t)(int16_t)gr16(pb + 24), gr16(pb + 44), gr32(pb + 46),
        gr32(pb + 50))
PB_CALL(pb_get_size, "_FSGetForkSize", 2, (uint32_t)(int16_t)gr16(pb + 24), pb + 46)
PB_CALL(pb_set_size, "_FSSetForkSize", 4, (uint32_t)(int16_t)gr16(pb + 24), gr16(pb + 44), gr32(pb + 46),
        gr32(pb + 50))
PB_CALL(pb_allocate, "_FSAllocateFork", 8, (uint32_t)(int16_t)gr16(pb + 24), gr16(pb + 54), gr16(pb + 44),
        gr32(pb + 46), gr32(pb + 50), gr32(pb + 56), gr32(pb + 60), pb + 56)
PB_CALL(pb_flush, "_FSFlushFork", 1, (uint32_t)(int16_t)gr16(pb + 24))
PB_CALL(pb_create_fork, "_FSCreateFork", 3, gr32(pb + 28), gr32(pb + 64), gr32(pb + 68))
PB_CALL(pb_delete_fork, "_FSDeleteFork", 3, gr32(pb + 28), gr32(pb + 64), gr32(pb + 68))
PB_CALL(pb_iterate_forks, "_FSIterateForks", 5, gr32(pb + 28), pb + 72, gr32(pb + 88), pb + 46, pb + 56)
PB_CALL(pb_get_volume, "_PBGetVolumeInfoSync", 1, pb)
PB_CALL(pb_set_volume, "_FSSetVolumeInfo", 3, (uint32_t)(int16_t)gr16(pb + 22), gr32(pb + 28), gr32(pb + 32))

static int32_t pb_move(uint32_t pb) { return move_object(gr32(pb + 28), gr32(pb + 56), gr32(pb + 60)); }
static int32_t pb_exchange(uint32_t pb) { return exchange_objects(gr32(pb + 28), gr32(pb + 56)); }
static int32_t pb_unlink(uint32_t pb) { return unlink_object(gr32(pb + 28)); }

static void pb_run(struct gcall *c, int32_t (*fn)(uint32_t pb), int async)
{
    if (A(c, 0)) s32_pb_call(c, fn, async);
    else R32(c, (uint32_t)paramErr);
}

#define PB_PAIR(sync, async, fn)         \
    BRIDGE(sync) { pb_run(c, fn, 0); }   \
    BRIDGE(async) { pb_run(c, fn, 1); }

PB_PAIR(b_PBGetCatalogInfoSync, b_PBGetCatalogInfoAsync, pb_get_catalog)
PB_PAIR(b_PBSetCatalogInfoSync, b_PBSetCatalogInfoAsync, pb_set_catalog)
PB_PAIR(b_PBCreateFileUnicodeSync, b_PBCreateFileUnicodeAsync, pb_create_file)
PB_PAIR(b_PBCreateDirectoryUnicodeSync, b_PBCreateDirectoryUnicodeAsync, pb_create_directory)
PB_PAIR(b_PBDeleteObjectSync, b_PBDeleteObjectAsync, pb_delete)
PB_PAIR(b_PBUnlinkObjectSync, b_PBUnlinkObjectAsync, pb_unlink)
PB_PAIR(b_PBMoveObjectSync, b_PBMoveObjectAsync, pb_move)
PB_PAIR(b_PBExchangeObjectsSync, b_PBExchangeObjectsAsync, pb_exchange)
PB_PAIR(b_PBRenameUnicodeSync, b_PBRenameUnicodeAsync, pb_rename)
PB_PAIR(b_PBMakeFSRefUnicodeSync, b_PBMakeFSRefUnicodeAsync, pb_make_ref)
PB_PAIR(b_PBCompareFSRefsSync, b_PBCompareFSRefsAsync, pb_compare)
PB_PAIR(b_PBOpenForkSync, b_PBOpenForkAsync, pb_open_fork)
PB_PAIR(b_PBGetForkPositionSync, b_PBGetForkPositionAsync, pb_get_position)
PB_PAIR(b_PBSetForkPositionSync, b_PBSetForkPositionAsync, pb_set_position)
PB_PAIR(b_PBGetForkSizeSync, b_PBGetForkSizeAsync, pb_get_size)
PB_PAIR(b_PBSetForkSizeSync, b_PBSetForkSizeAsync, pb_set_size)
PB_PAIR(b_PBAllocateForkSync, b_PBAllocateForkAsync, pb_allocate)
PB_PAIR(b_PBFlushForkSync, b_PBFlushForkAsync, pb_flush)
PB_PAIR(b_PBCreateForkSync, b_PBCreateForkAsync, pb_create_fork)
PB_PAIR(b_PBDeleteForkSync, b_PBDeleteForkAsync, pb_delete_fork)
PB_PAIR(b_PBIterateForksSync, b_PBIterateForksAsync, pb_iterate_forks)
PB_PAIR(b_PBSetVolumeInfoSync, b_PBSetVolumeInfoAsync, pb_set_volume)

BRIDGE(b_PBGetVolumeInfoAsync) { pb_run(c, pb_get_volume, 1); }

static int16_t vref(uint32_t v) { return (int16_t)v; }

BRIDGE(b_FSSetVolumeInfo) { R32(c, s32_volume_ok(vref(A(c, 0))) ? (uint32_t)paramErr : (uint32_t)nsvErr); }

BRIDGE(b_FSFlushVolume)
{
    if (!s32_volume_ok(vref(A(c, 0)))) FAIL(c, nsvErr);
    s32_flush_disks();
    R32(c, noErr);
}

BRIDGE(b_FSGetVolumeParms)
{
    uint32_t pb = gcalloc(1, 64);
    gw16(pb + 22, (uint16_t)vref(A(c, 0)));
    gw32(pb + 32, A(c, 1));
    gw32(pb + 36, A(c, 2));
    uint32_t args[1] = {pb};
    int32_t err = call_bridge("_PBHGetVolParmsSync", args, 1);
    gfree(pb);
    R32(c, (uint32_t)err);
}

BRIDGE(b_FSGetVolumeMountInfoSize) { R32(c, s32_volume_ok(vref(A(c, 0))) ? (uint32_t)ioErr : (uint32_t)nsvErr); }
BRIDGE(b_FSGetVolumeMountInfo) { R32(c, s32_volume_ok(vref(A(c, 0))) ? (uint32_t)errFSBadBuffer : (uint32_t)nsvErr); }
BRIDGE(b_FSVolumeMount) { R32(c, (uint32_t)ioErr); }

BRIDGE(b_FSCopyURLForVolume)
{
    if (!A(c, 1)) FAIL(c, paramErr);
    if (!s32_volume_ok(vref(A(c, 0)))) FAIL(c, nsvErr);
    const char *root = s32_volume_path(vref(A(c, 0)));
    gw32(A(c, 1), cf_give(CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)root, (CFIndex)strlen(root), true)));
    R32(c, noErr);
}

static int volume_disk(int16_t volume, char *out, size_t size)
{
    struct statfs fs;
    const char *root = s32_volume_path(volume);
    if (!root || statfs(root, &fs) != 0) return 0;
    const char *name = fs.f_mntfromname;
    if (!strncmp(name, "/dev/", 5)) name += 5;
    return strlcpy(out, name, size) < size;
}

BRIDGE(b_FSCopyDiskIDForVolume)
{
    char disk[MNAMELEN];
    if (!A(c, 1)) FAIL(c, paramErr);
    if (!s32_volume_ok(vref(A(c, 0)))) FAIL(c, nsvErr);
    if (!volume_disk(vref(A(c, 0)), disk, sizeof(disk))) FAIL(c, ioErr);
    gw32(A(c, 1), cf_give(CFStringCreateWithCString(NULL, disk, kCFStringEncodingUTF8)));
    R32(c, noErr);
}

BRIDGE(b_FSCopyDADiskForVolume)
{
    char disk[MNAMELEN];
    if (!A(c, 1)) FAIL(c, paramErr);
    if (!s32_volume_ok(vref(A(c, 0)))) FAIL(c, nsvErr);
    if (!volume_disk(vref(A(c, 0)), disk, sizeof(disk))) FAIL(c, ioErr);
    DASessionRef session = DASessionCreate(NULL);
    DADiskRef d = session ? DADiskCreateFromBSDName(NULL, session, disk) : NULL;
    if (session) CFRelease(session);
    if (!d) FAIL(c, nsvErr);
    gw32(A(c, 1), cf_give(d));
    R32(c, noErr);
}

static int16_t volume_on_disk(const char *name)
{
    char disk[MNAMELEN];
    int16_t volume;
    for (uint32_t k = 1; name && (volume = s32_volume_at(k)); ++k) {
        if (volume_disk(volume, disk, sizeof(disk)) && !strcmp(name, disk)) return volume;
    }
    return 0;
}

BRIDGE(b_FSGetVolumeForDADisk)
{
    DADiskRef d = (DADiskRef)s32_cf_from_guest(A(c, 0));
    if (!d || !A(c, 1)) FAIL(c, paramErr);
    int16_t volume = volume_on_disk(DADiskGetBSDName(d));
    if (!volume) FAIL(c, nsvErr);
    gw16(A(c, 1), (uint16_t)volume);
    R32(c, noErr);
}

BRIDGE(b_FSGetVolumeForDiskID)
{
    CFStringRef s = (CFStringRef)s32_cf_from_guest(A(c, 0));
    char name[MNAMELEN];
    if (!s || !A(c, 1) || !CFStringGetCString(s, name, sizeof(name), kCFStringEncodingUTF8)) FAIL(c, paramErr);
    int16_t volume = volume_on_disk(name);
    if (!volume) FAIL(c, nsvErr);
    gw16(A(c, 1), (uint16_t)volume);
    R32(c, noErr);
}

BRIDGE(b_FSMountLocalVolumeSync)
{
    if (!A(c, 0) || !A(c, 2)) FAIL(c, paramErr);
    gw16(A(c, 2), 0);
    R32(c, (uint32_t)ioErr);
}

BRIDGE(b_FSMountServerVolumeSync) { R32(c, (uint32_t)(A(c, 0) && A(c, 4) ? errFSOperationNotSupported : paramErr)); }

static int32_t unmount_result(uint32_t v, uint32_t dissenter)
{
    if (dissenter) gw32(dissenter, s32_volume_ok(vref(v)) ? (uint32_t)-1 : 0);
    return s32_volume_ok(vref(v)) ? fBsyErr : nsvErr;
}

BRIDGE(b_FSUnmountVolumeSync) { R32(c, (uint32_t)unmount_result(A(c, 0), A(c, 2))); }
BRIDGE(b_FSUnmountVolumeAsync) { R32(c, (uint32_t)unmount_result(A(c, 0), 0)); }

static void *op_host(uint32_t guest) { return guest && handle_is(guest) ? handle_host(guest) : NULL; }

BRIDGE(b_FSGetAsyncMountStatus)
{
    FSVolumeOperation op = op_host(A(c, 0));
    FSMountStatus status = 0;
    OSStatus result = 0;
    FSVolumeRefNum v = 0;
    void *data = NULL;
    if (!op) FAIL(c, paramErr);
    OSStatus err = host_FSGetAsyncMountStatus(op, &status, &result, &v, &data);
    if (err) FAIL(c, err);
    if (A(c, 1)) gw32(A(c, 1), status);
    if (A(c, 2)) gw32(A(c, 2), (uint32_t)result);
    if (A(c, 3)) gw16(A(c, 3), (uint16_t)v);
    if (A(c, 4)) gw32(A(c, 4), (uint32_t)(uintptr_t)data);
    R32(c, (uint32_t)err);
}

static void unmount_status(struct gcall *c, int eject)
{
    FSVolumeOperation op = op_host(A(c, 0));
    UInt32 status = 0;
    OSStatus result = 0;
    FSVolumeRefNum v = 0;
    pid_t who = 0;
    void *data = NULL;
    if (!op) FAIL(c, paramErr);
    OSStatus err = eject ? host_FSGetAsyncEjectStatus(op, &status, &result, &v, &who, &data)
                         : host_FSGetAsyncUnmountStatus(op, &status, &result, &v, &who, &data);
    if (err) FAIL(c, err);
    if (A(c, 1)) gw32(A(c, 1), status);
    if (A(c, 2)) gw32(A(c, 2), (uint32_t)result);
    if (A(c, 3)) gw16(A(c, 3), (uint16_t)v);
    if (A(c, 4)) gw32(A(c, 4), (uint32_t)who);
    if (A(c, 5)) gw32(A(c, 5), (uint32_t)(uintptr_t)data);
    R32(c, (uint32_t)err);
}

BRIDGE(b_FSGetAsyncUnmountStatus) { unmount_status(c, 0); }
BRIDGE(b_FSGetAsyncEjectStatus) { unmount_status(c, 1); }

struct file_op {
    FSFileOperationRef host;
    uint32_t guest, callback, info, retain, release;
    int references;
    struct s32_link *link;
    struct file_op *next;
};

/* Between two volumes macOS reads ahead on another thread, which can still look at the stack of the thread that copied
   after that one has ended, and crash. So the thread made in such a call ends a little later. */
enum { COPY_THREADS = 256 };
static __thread int copy_begins;
static _Atomic(pthread_t) copy_threads[COPY_THREADS];
static pthread_introspection_hook_t next_hook;

static void copy_thread_hook(unsigned event, pthread_t thread, void *address, size_t size)
{
    if (event == PTHREAD_INTROSPECTION_THREAD_CREATE ? copy_begins : event == PTHREAD_INTROSPECTION_THREAD_TERMINATE) {
        pthread_t from = event == PTHREAD_INTROSPECTION_THREAD_CREATE ? NULL : thread, to = from ? NULL : thread;
        for (int k = 0; k < COPY_THREADS; ++k) {
            pthread_t there = from;
            if (atomic_load_explicit(&copy_threads[k], memory_order_relaxed) != from) continue;
            if (!atomic_compare_exchange_strong(&copy_threads[k], &there, to)) continue;
            if (from) sleep(2);
            break;
        }
    }
    if (next_hook) next_hook(event, thread, address, size);
}

static void install_copy_hook(void) { next_hook = pthread_introspection_hook_install(copy_thread_hook); }

void s32_copy_begins(int begins)
{
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, install_copy_hook);
    copy_begins = begins;
}

static struct file_op *file_ops;
static pthread_mutex_t op_lock = PTHREAD_MUTEX_INITIALIZER;

static struct file_op *op_record(FSFileOperationRef host)
{
    struct file_op *r = file_ops;
    while (r && r->host != host) r = r->next;
    return r;
}

static void op_status(FSFileOperationRef op, const FSRef *item, FSFileOperationStage stage, OSStatus error,
                      CFDictionaryRef status, void *info)
{
    struct file_op *r = info;
    const char *made = s32_link_made(r->link, error);
    FSRef link;
    (void)op;
    if (made) {
        if (host_item(made, &link)) item = &link;
        status = s32_link_status(status);
        error = noErr;
    }
    if (error) {
        char path[PATH_MAX] = "a file";
        if (item) host_FSRefMakePath(item, (UInt8 *)path, sizeof(path));
        s32_warn("could not copy or move %s: error %d", path, (int)error);
    }
    if (r->callback) {
        uint32_t ref = gcalloc(1, FS_REF);
        int have = guest_ref_from_host(item, ref);
        uint32_t args[6] = {r->guest, have ? ref : 0, stage, (uint32_t)error, s32_cf_to_guest(status), r->info};
        cpu_call(r->callback, args, 6);
        gfree(ref);
    }
    if (made && status) CFRelease(status);
}

static const void *op_retain(const void *info)
{
    struct file_op *r = (struct file_op *)info;
    if (__atomic_add_fetch(&r->references, 1, __ATOMIC_ACQ_REL) == 1 && r->retain) {
        uint32_t args[1] = {r->info};
        r->info = (uint32_t)cpu_call(r->retain, args, 1);
    }
    return info;
}

static void op_forget(struct file_op *r)
{
    pthread_mutex_lock(&op_lock);
    struct file_op **link = &file_ops;
    while (*link && *link != r) link = &(*link)->next;
    if (*link) *link = r->next;
    pthread_mutex_unlock(&op_lock);
    s32_link_free(r->link);
    free(r);
}

static void op_release(const void *info)
{
    struct file_op *r = (struct file_op *)info;
    if (__atomic_sub_fetch(&r->references, 1, __ATOMIC_ACQ_REL) > 0) return;
    if (r->release) {
        uint32_t args[1] = {r->info};
        cpu_call(r->release, args, 1);
    }
    op_forget(r);
}

static struct file_op *start_op(struct gcall *c, unsigned cb_arg, unsigned ctx_arg, FSFileOperationClientContext *host_ctx)
{
    FSFileOperationRef op = (FSFileOperationRef)s32_cf_from_guest(A(c, 0));
    if (!op) return NULL;
    struct file_op *r = calloc(1, sizeof(*r));
    uint32_t ctx = A(c, ctx_arg);
    r->host = op;
    r->guest = A(c, 0);
    r->callback = A(c, cb_arg);
    if (ctx) {
        r->info = gr32(ctx + 4);
        r->retain = gr32(ctx + 8);
        r->release = gr32(ctx + 12);
    }
    pthread_mutex_lock(&op_lock);
    r->next = file_ops;
    file_ops = r;
    pthread_mutex_unlock(&op_lock);
    *host_ctx = (FSFileOperationClientContext){0, r, op_retain, op_release, NULL};
    return r;
}

static void op_started(struct gcall *c, struct file_op *r, OSStatus err)
{
    if (!__atomic_load_n(&r->references, __ATOMIC_ACQUIRE)) op_forget(r);
    R32(c, (uint32_t)err);
}

static void copy_or_move(struct gcall *c, int move)
{
    FSRef src, dir;
    FSFileOperationClientContext ctx;
    char from[PATH_MAX], given[PATH_MAX], there[PATH_MAX];
    if (!copy_path(A(c, 1), from, sizeof(from)) || !host_item(from, &src)) FAIL(c, fnfErr);
    if (!copy_path(A(c, 2), given, sizeof(given))) FAIL(c, fnfErr);
    CFStringRef name = (CFStringRef)s32_cf_from_guest(A(c, 3));
    const char *to = s32_copy_folder(from, given, name, there, sizeof(there));
    if (!host_ref(to, &dir)) FAIL(c, fnfErr);
    struct file_op *r = start_op(c, 5, 8, &ctx);
    if (!r) FAIL(c, paramErr);
    double interval = AD(c, 6);
    r->link = s32_link_new(from, to, name, move);
    s32_copy_begins(1);
    OSStatus err = move ? host_FSMoveObjectAsync(r->host, &src, &dir, name, A(c, 4), op_status, interval, &ctx)
                        : host_FSCopyObjectAsync(r->host, &src, &dir, name, A(c, 4), op_status, interval, &ctx);
    s32_copy_begins(0);
    op_started(c, r, err);
}

BRIDGE(b_FSCopyObjectAsync) { copy_or_move(c, 0); }
BRIDGE(b_FSMoveObjectAsync) { copy_or_move(c, 1); }

BRIDGE(b_FSMoveObjectToTrashAsync)
{
    FSRef src;
    FSFileOperationClientContext ctx;
    if (!guest_host_item(A(c, 1), &src)) FAIL(c, fnfErr);
    struct file_op *r = start_op(c, 3, 6, &ctx);
    if (!r) FAIL(c, paramErr);
    s32_copy_begins(1);
    OSStatus err = host_FSMoveObjectToTrashAsync(r->host, &src, A(c, 2), op_status, AD(c, 4), &ctx);
    s32_copy_begins(0);
    op_started(c, r, err);
}

BRIDGE(b_FSMoveObjectToTrashSync)
{
    FSRef src, target;
    char path[PATH_MAX];
    if (!copy_path(A(c, 0), path, sizeof(path)) || !host_item(path, &src)) FAIL(c, fnfErr);
    OSStatus err = host_FSMoveObjectToTrashSync(&src, &target, A(c, 2));
    if (!err) {
        char moved[PATH_MAX];
        if (host_FSRefMakePath(&target, (UInt8 *)moved, sizeof(moved)) == noErr) {
            s32_node_moved(path, moved);
            if (A(c, 1)) store_item(A(c, 1), moved);
        }
    }
    R32(c, (uint32_t)err);
}

BRIDGE(b_FSFileOperationCopyStatus)
{
    FSFileOperationRef op = (FSFileOperationRef)s32_cf_from_guest(A(c, 0));
    if (!op) FAIL(c, paramErr);
    FSRef item;
    FSFileOperationStage stage = 0;
    OSStatus error = 0;
    CFDictionaryRef dict = NULL;
    void *info = NULL;
    OSStatus err = host_FSFileOperationCopyStatus(op, &item, &stage, &error, A(c, 4) ? &dict : NULL, &info);
    if (!err) {
        pthread_mutex_lock(&op_lock);
        struct file_op *r = op_record(op);
        uint32_t guest_info = r ? r->info : 0;
        pthread_mutex_unlock(&op_lock);
        const char *made = r ? s32_link_made(r->link, error) : NULL;
        if (made) {
            host_item(made, &item);
            CFDictionaryRef done = s32_link_status(dict);
            if (dict) CFRelease(dict);
            dict = done;
            error = noErr;
        }
        if (A(c, 1) && !guest_ref_from_host(&item, A(c, 1))) memset(AP(c, 1), 0, FS_REF);
        if (A(c, 2)) gw32(A(c, 2), stage);
        if (A(c, 3)) gw32(A(c, 3), (uint32_t)error);
        if (A(c, 4)) gw32(A(c, 4), dict ? cf_give(dict) : 0);
        if (A(c, 5)) gw32(A(c, 5), guest_info);
    }
    R32(c, (uint32_t)err);
}

BRIDGE(b_FSFileOperationGetTypeID) { R32(c, (uint32_t)host_FSFileOperationGetTypeID()); }
BRIDGE(b_FSFileSecurityGetTypeID) { R32(c, (uint32_t)FSFileSecurityGetTypeID()); }

static FSFileSecurityRef security(uint32_t guest) { return (FSFileSecurityRef)s32_cf_from_guest(guest); }

BRIDGE(b_FSFileSecurityGetOwnerUUID)
{
    if (!security(A(c, 0)) || !A(c, 1)) FAIL(c, paramErr);
    R32(c, (uint32_t)FSFileSecurityGetOwnerUUID(security(A(c, 0)), AP(c, 1)));
}

BRIDGE(b_FSFileSecuritySetOwnerUUID)
{
    if (!security(A(c, 0))) FAIL(c, paramErr);
    R32(c, (uint32_t)FSFileSecuritySetOwnerUUID(security(A(c, 0)), AP(c, 1)));
}

BRIDGE(b_FSFileSecurityGetGroupUUID)
{
    if (!security(A(c, 0)) || !A(c, 1)) FAIL(c, paramErr);
    R32(c, (uint32_t)FSFileSecurityGetGroupUUID(security(A(c, 0)), AP(c, 1)));
}

BRIDGE(b_FSFileSecuritySetGroupUUID)
{
    if (!security(A(c, 0))) FAIL(c, paramErr);
    R32(c, (uint32_t)FSFileSecuritySetGroupUUID(security(A(c, 0)), AP(c, 1)));
}

BRIDGE(b_FSFileSecurityCopyAccessControlList)
{
    acl_t acl = NULL;
    if (!security(A(c, 0)) || !A(c, 1)) FAIL(c, paramErr);
    OSStatus err = FSFileSecurityCopyAccessControlList(security(A(c, 0)), &acl);
    if (!err) gw32(A(c, 1), acl ? handle_for_opaque(acl) : 0);
    R32(c, (uint32_t)err);
}

BRIDGE(b_FSFileSecuritySetAccessControlList)
{
    if (!security(A(c, 0))) FAIL(c, paramErr);
    acl_t acl = A(c, 1) && handle_is(A(c, 1)) ? handle_host(A(c, 1)) : NULL;
    if (A(c, 1) && !acl) FAIL(c, paramErr);
    R32(c, (uint32_t)FSFileSecuritySetAccessControlList(security(A(c, 0)), acl));
}

struct subscription {
    FNSubscriptionRef host;
    uint32_t handle, callback, refcon;
};

static struct subscription subs[64];
static pthread_mutex_t sub_lock = PTHREAD_MUTEX_INITIALIZER;

static void fn_callback(FNMessage message, OptionBits flags, void *refcon, FNSubscriptionRef subscription)
{
    struct subscription *s = refcon;
    pthread_mutex_lock(&sub_lock);
    struct subscription copy = *s;
    pthread_mutex_unlock(&sub_lock);
    if (!copy.callback) return;
    uint32_t args[4] = {message, flags, copy.refcon, copy.handle ? copy.handle : handle_for_opaque(subscription)};
    cpu_call(copy.callback, args, 4);
}

BRIDGE(b_FNSubscribe)
{
    FSRef dir;
    if (!A(c, 1) || !A(c, 4)) FAIL(c, paramErr);
    if (!guest_host_ref(A(c, 0), &dir)) FAIL(c, errFSBadFSRef);
    pthread_mutex_lock(&sub_lock);
    struct subscription *s = NULL;
    for (int k = 0; k < 64 && !s; ++k)
        if (!subs[k].callback) s = &subs[k];
    if (s) *s = (struct subscription){NULL, 0, A(c, 1), A(c, 2)};
    pthread_mutex_unlock(&sub_lock);
    if (!s) FAIL(c, memFullErr);
    FNSubscriptionRef ref = NULL;
    OSStatus err = host_FNSubscribe(&dir, fn_callback, s, A(c, 3), &ref);
    if (err || !ref) {
        s->callback = 0;
        FAIL(c, err ? err : paramErr);
    }
    s->host = ref;
    s->handle = handle_for_opaque(ref);
    gw32(A(c, 4), s->handle);
    R32(c, noErr);
}

BRIDGE(b_FNNotify)
{
    FSRef ref;
    if (!guest_host_ref(A(c, 0), &ref)) FAIL(c, errFSBadFSRef);
    R32(c, (uint32_t)host_FNNotify(&ref, A(c, 1), A(c, 2)));
}

BRIDGE(b_FNGetDirectoryForSubscription)
{
    FNSubscriptionRef sub = A(c, 0) && handle_is(A(c, 0)) ? handle_host(A(c, 0)) : NULL;
    FSRef ref;
    if (!sub || !A(c, 1)) FAIL(c, paramErr);
    OSStatus err = host_FNGetDirectoryForSubscription(sub, &ref);
    if (!err && !guest_ref_from_host(&ref, A(c, 1))) err = errFSBadFSRef;
    R32(c, (uint32_t)err);
}

static int32_t enclosed(int16_t domain, uint32_t type, const char *path, uint32_t out)
{
    uint32_t spec = gcalloc(1, 70);
    s32_spec_store(spec, path);
    uint32_t args[4] = {(uint32_t)domain, type, spec, out};
    int32_t err = call_bridge("_FSpDetermineIfSpecIsEnclosedByFolder", args, 4);
    gfree(spec);
    return err;
}

BRIDGE(b_FSDetermineIfRefIsEnclosedByFolder)
{
    char path[PATH_MAX];
    if (!A(c, 3)) FAIL(c, paramErr);
    if (!copy_path(A(c, 2), path, sizeof(path))) FAIL(c, errFSBadFSRef);
    R32(c, (uint32_t)enclosed((int16_t)A(c, 0), A(c, 1), path, A(c, 3)));
}

BRIDGE(b_DetermineIfPathIsEnclosedByFolder)
{
    const char *p = AS(c, 2);
    char path[PATH_MAX];
    if (!p || !A(c, 4)) FAIL(c, paramErr);
    if (!(uint8_t)A(c, 3) && realpath(p, path)) p = path;
    R32(c, (uint32_t)enclosed((int16_t)A(c, 0), A(c, 1), p, A(c, 4)));
}

BRIDGE(b_FolderNoop) { R32(c, noErr); }

static const struct bridge_def defs[] = {
    BFN("_FSMoveObject", b_FSMoveObject),
    BFN("_FSCopyObjectSync", b_FSCopyObjectSync),
    BFN("_FSMoveObjectSync", b_FSMoveObjectSync),
    BFN("_FSExchangeObjects", b_FSExchangeObjects),
    BFN("_FSUnlinkObject", b_FSUnlinkObject),
    BFN("_FSCreateFork", b_FSCreateFork),
    BFN("_FSDeleteFork", b_FSDeleteFork),
    BFN("_FSIterateForks", b_FSIterateForks),
    BFN("_FSAllocateFork", b_FSAllocateFork),
    BFN("_FSLockRange", b_FSLockRange),
    BFN("_FSUnlockRange", b_FSLockRange),
    BFN("_FSGetForkCBInfo", b_FSGetForkCBInfo),
    BFN("_FSCreateFileAndOpenForkUnicode", b_FSCreateFileAndOpenForkUnicode),
    BFN("_FSPathMakeRefWithOptions", b_FSPathMakeRefWithOptions),
    BFN("_FSIsFSRefValid", b_FSIsFSRefValid),
    BFN("_FSResolveNodeID", b_FSResolveNodeID),
    BFN("_FSGetTemporaryDirectoryForReplaceObject", b_FSGetTemporaryDirectoryForReplaceObject),
    BFN("_FSReplaceObject", b_FSReplaceObject),
    BFN("_FSCatalogSearch", b_FSCatalogSearch),
    BFN("_FSCreateStringFromHFSUniStr", b_FSCreateStringFromHFSUniStr),
    BFN("_FSGetHFSUniStrFromString", b_FSGetHFSUniStrFromString),
    BFN("_PBGetCatalogInfoSync", b_PBGetCatalogInfoSync),
    BFN("_PBGetCatalogInfoAsync", b_PBGetCatalogInfoAsync),
    BFN("_PBSetCatalogInfoSync", b_PBSetCatalogInfoSync),
    BFN("_PBSetCatalogInfoAsync", b_PBSetCatalogInfoAsync),
    BFN("_PBCreateFileUnicodeSync", b_PBCreateFileUnicodeSync),
    BFN("_PBCreateFileUnicodeAsync", b_PBCreateFileUnicodeAsync),
    BFN("_PBCreateDirectoryUnicodeSync", b_PBCreateDirectoryUnicodeSync),
    BFN("_PBCreateDirectoryUnicodeAsync", b_PBCreateDirectoryUnicodeAsync),
    BFN("_PBDeleteObjectSync", b_PBDeleteObjectSync),
    BFN("_PBDeleteObjectAsync", b_PBDeleteObjectAsync),
    BFN("_PBUnlinkObjectSync", b_PBUnlinkObjectSync),
    BFN("_PBUnlinkObjectAsync", b_PBUnlinkObjectAsync),
    BFN("_PBMoveObjectSync", b_PBMoveObjectSync),
    BFN("_PBMoveObjectAsync", b_PBMoveObjectAsync),
    BFN("_PBExchangeObjectsSync", b_PBExchangeObjectsSync),
    BFN("_PBExchangeObjectsAsync", b_PBExchangeObjectsAsync),
    BFN("_PBRenameUnicodeSync", b_PBRenameUnicodeSync),
    BFN("_PBRenameUnicodeAsync", b_PBRenameUnicodeAsync),
    BFN("_PBMakeFSRefUnicodeSync", b_PBMakeFSRefUnicodeSync),
    BFN("_PBMakeFSRefUnicodeAsync", b_PBMakeFSRefUnicodeAsync),
    BFN("_PBCompareFSRefsSync", b_PBCompareFSRefsSync),
    BFN("_PBCompareFSRefsAsync", b_PBCompareFSRefsAsync),
    BFN("_PBOpenForkSync", b_PBOpenForkSync),
    BFN("_PBOpenForkAsync", b_PBOpenForkAsync),
    BFN("_PBGetForkPositionSync", b_PBGetForkPositionSync),
    BFN("_PBGetForkPositionAsync", b_PBGetForkPositionAsync),
    BFN("_PBSetForkPositionSync", b_PBSetForkPositionSync),
    BFN("_PBSetForkPositionAsync", b_PBSetForkPositionAsync),
    BFN("_PBGetForkSizeSync", b_PBGetForkSizeSync),
    BFN("_PBGetForkSizeAsync", b_PBGetForkSizeAsync),
    BFN("_PBSetForkSizeSync", b_PBSetForkSizeSync),
    BFN("_PBSetForkSizeAsync", b_PBSetForkSizeAsync),
    BFN("_PBAllocateForkSync", b_PBAllocateForkSync),
    BFN("_PBAllocateForkAsync", b_PBAllocateForkAsync),
    BFN("_PBFlushForkSync", b_PBFlushForkSync),
    BFN("_PBFlushForkAsync", b_PBFlushForkAsync),
    BFN("_PBCreateForkSync", b_PBCreateForkSync),
    BFN("_PBCreateForkAsync", b_PBCreateForkAsync),
    BFN("_PBDeleteForkSync", b_PBDeleteForkSync),
    BFN("_PBDeleteForkAsync", b_PBDeleteForkAsync),
    BFN("_PBIterateForksSync", b_PBIterateForksSync),
    BFN("_PBIterateForksAsync", b_PBIterateForksAsync),
    BFN("_PBGetVolumeInfoAsync", b_PBGetVolumeInfoAsync),
    BFN("_PBSetVolumeInfoSync", b_PBSetVolumeInfoSync),
    BFN("_PBSetVolumeInfoAsync", b_PBSetVolumeInfoAsync),
    BFN("_FSSetVolumeInfo", b_FSSetVolumeInfo),
    BFN("_FSFlushVolume", b_FSFlushVolume),
    BFN("_FSGetVolumeParms", b_FSGetVolumeParms),
    BFN("_FSGetVolumeMountInfoSize", b_FSGetVolumeMountInfoSize),
    BFN("_FSGetVolumeMountInfo", b_FSGetVolumeMountInfo),
    BFN("_FSVolumeMount", b_FSVolumeMount),
    BFN("_FSCopyURLForVolume", b_FSCopyURLForVolume),
    BFN("_FSCopyDiskIDForVolume", b_FSCopyDiskIDForVolume),
    BFN("_FSCopyDADiskForVolume", b_FSCopyDADiskForVolume),
    BFN("_FSGetVolumeForDADisk", b_FSGetVolumeForDADisk),
    BFN("_FSGetVolumeForDiskID", b_FSGetVolumeForDiskID),
    BFN("_FSMountLocalVolumeSync", b_FSMountLocalVolumeSync),
    BFN("_FSMountServerVolumeSync", b_FSMountServerVolumeSync),
    BFN("_FSUnmountVolumeSync", b_FSUnmountVolumeSync),
    BFN("_FSUnmountVolumeAsync", b_FSUnmountVolumeAsync),
    BFN("_FSEjectVolumeSync", b_FSUnmountVolumeSync),
    BFN("_FSEjectVolumeAsync", b_FSUnmountVolumeAsync),
    BFN("_FSGetAsyncMountStatus", b_FSGetAsyncMountStatus),
    BFN("_FSGetAsyncUnmountStatus", b_FSGetAsyncUnmountStatus),
    BFN("_FSGetAsyncEjectStatus", b_FSGetAsyncEjectStatus),
    BFN("_InvokeFSVolumeMountUPP", bridge_upp_invoke4),
    BFN("_InvokeFSVolumeUnmountUPP", bridge_upp_invoke5),
    BFN("_InvokeFSVolumeEjectUPP", bridge_upp_invoke5),
    BFN("_FSCopyObjectAsync", b_FSCopyObjectAsync),
    BFN("_FSMoveObjectAsync", b_FSMoveObjectAsync),
    BFN("_FSMoveObjectToTrashAsync", b_FSMoveObjectToTrashAsync),
    BFN("_FSMoveObjectToTrashSync", b_FSMoveObjectToTrashSync),
    BFN("_FSFileOperationCopyStatus", b_FSFileOperationCopyStatus),
    BFN("_FSFileOperationGetTypeID", b_FSFileOperationGetTypeID),
    BFN("_FSFileSecurityGetTypeID", b_FSFileSecurityGetTypeID),
    BFN("_FSFileSecurityGetOwnerUUID", b_FSFileSecurityGetOwnerUUID),
    BFN("_FSFileSecuritySetOwnerUUID", b_FSFileSecuritySetOwnerUUID),
    BFN("_FSFileSecurityGetGroupUUID", b_FSFileSecurityGetGroupUUID),
    BFN("_FSFileSecuritySetGroupUUID", b_FSFileSecuritySetGroupUUID),
    BFN("_FSFileSecurityCopyAccessControlList", b_FSFileSecurityCopyAccessControlList),
    BFN("_FSFileSecuritySetAccessControlList", b_FSFileSecuritySetAccessControlList),
    BFN("_FNSubscribe", b_FNSubscribe),
    BFN("_FNNotify", b_FNNotify),
    BFN("_FNGetDirectoryForSubscription", b_FNGetDirectoryForSubscription),
    BFN("_FSDetermineIfRefIsEnclosedByFolder", b_FSDetermineIfRefIsEnclosedByFolder),
    BFN("_DetermineIfPathIsEnclosedByFolder", b_DetermineIfPathIsEnclosedByFolder),
    BFN("_ReleaseFolder", b_FolderNoop),
    BFN("_InvalidateFolderDescriptorCache", b_FolderNoop),
};

void fs_more_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
