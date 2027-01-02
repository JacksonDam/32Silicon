#include "bridge.h"
#include "carbon_files.h"
#include "directories.h"
#include "shown_folder.h"
#include "../log.h"

#include <CoreFoundation/CoreFoundation.h>
#include <dirent.h>
#include <dispatch/dispatch.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <limits.h>
#include <pthread.h>
#include <pwd.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <unistd.h>

enum {
    unimpErr = -4,
    nsvErr = -35,
    ioErr = -36,
    bdNamErr = -37,
    fnOpnErr = -38,
    eofErr = -39,
    tmfoErr = -42,
    fnfErr = -43,
    fLckdErr = -45,
    fBsyErr = -47,
    dupFNErr = -48,
    paramErr = -50,
    rfNumErr = -51,
    permErr = -54,
    wrPermErr = -61,
    dirNFErr = -120,
    badMovErr = -122,
    notAFileErr = -1302,
    errFSNotAFolder = -1407,
    fidNotFound = -1300,
    fidExists = -1301,
    afpAccessDenied = -5000,
    afpItemNotFound = -5012,
    afpObjectTypeErr = -5025,
    afpIconTypeError = -5030,
};

static const char *const FINFO = "442222", *const FXINFO = "22221124";
static const char *const DINFO = "22222222", *const DXINFO = "2241124";

void s32_pascal_from_guest(uint32_t address, uint8_t out[256])
{
    out[0] = 0;
    if (!address) return;
    out[0] = gr8(address);
    memcpy(out + 1, g2h(address + 1), out[0]);
}

static int host_component(const uint8_t *mac, size_t length, char *out, size_t size)
{
    CFStringRef s = CFStringCreateWithBytes(NULL, mac, (CFIndex)length, kCFStringEncodingMacRoman, false);
    if (!s) return 0;
    CFMutableStringRef m = CFStringCreateMutableCopy(NULL, 0, s);
    CFRelease(s);
    CFStringFindAndReplace(m, CFSTR("/"), CFSTR(":"), CFRangeMake(0, CFStringGetLength(m)), 0);
    int ok = CFStringGetFileSystemRepresentation(m, out, (CFIndex)size);
    CFRelease(m);
    return ok && strlen(out) <= 255 && strcmp(out, ".") && strcmp(out, "..");
}

static int mac_bytes(CFStringRef s, CFRange range, UInt8 lossy, uint8_t *out, size_t room, CFIndex *used)
{
    *used = 0;
    CFIndex converted = CFStringGetBytes(s, range, kCFStringEncodingMacRoman, lossy, false, out, (CFIndex)room, used);
    return converted == range.length;
}

/* A name that is too long, or not of Mac Roman, ends with a number that finds it again. */
static void short_name(const char *path, const char *name, size_t most, uint32_t (*number)(const char *path), uint8_t *out)
{
    out[0] = 0;
    CFStringRef s = CFStringCreateWithFileSystemRepresentation(NULL, name);
    if (!s) return;
    CFMutableStringRef m = CFStringCreateMutableCopy(NULL, 0, s);
    CFRelease(s);
    CFStringNormalize(m, kCFStringNormalizationFormC);
    CFStringFindAndReplace(m, CFSTR(":"), CFSTR("/"), CFRangeMake(0, CFStringGetLength(m)), 0);
    CFIndex length = CFStringGetLength(m), used = 0;
    uint8_t bytes[S32_MAC_NAME_MAX + 1];
    if (mac_bytes(m, CFRangeMake(0, length), 0, bytes, sizeof(bytes), &used) && used <= (CFIndex)most) {
        out[0] = (uint8_t)used;
        memcpy(out + 1, bytes, (size_t)used);
        CFRelease(m);
        return;
    }
    char suffix[16];
    snprintf(suffix, sizeof(suffix), "#%X", number(path));
    CFRange dot = CFStringFind(m, CFSTR("."), kCFCompareBackwards);
    uint8_t extension[8];
    CFIndex extension_length = 0;
    if (dot.location > 0 && length - dot.location <= 6 &&
        !mac_bytes(m, CFRangeMake(dot.location, length - dot.location), 0, extension, sizeof(extension), &extension_length))
        extension_length = 0;
    CFIndex stem_end = extension_length ? dot.location : length;
    size_t room = most - strlen(suffix) - (size_t)extension_length;
    uint8_t stem[S32_MAC_NAME_MAX];
    CFIndex stem_used = 0;
    mac_bytes(m, CFRangeMake(0, stem_end), '?', stem, room, &stem_used);
    out[0] = (uint8_t)(stem_used + (CFIndex)strlen(suffix) + extension_length);
    memcpy(out + 1, stem, (size_t)stem_used);
    memcpy(out + 1 + stem_used, suffix, strlen(suffix));
    memcpy(out + 1 + stem_used + strlen(suffix), extension, (size_t)extension_length);
    CFRelease(m);
}

/* the same number each time the program runs, which may have kept the name */
static uint32_t volume_name_number(const char *root) { return s32_path_hash(root) & 0xffff; }

void s32_volume_name(const char *root, uint8_t out[S32_VOLUME_NAME_MAX + 1])
{
    char name[NAME_MAX + 1];
    short_name(root, s32_disk_name(root, name, sizeof(name)), S32_VOLUME_NAME_MAX, volume_name_number, out);
}

void s32_mac_name(const char *path, uint8_t out[S32_MAC_NAME_MAX + 1])
{
    struct s32_volume v;
    if (s32_is_volume_root(path) && s32_volume_get(s32_volume_of(path), &v)) memcpy(out, v.mac_name, (size_t)v.mac_name[0] + 1);
    else short_name(path, s32_base_name(path), S32_MAC_NAME_MAX, s32_node_id, out);
}

static int volume_matches(int16_t vref, const uint8_t *name, size_t length)
{
    struct s32_volume v;
    if (!s32_volume_get(vref, &v)) return 0;
    CFStringRef a = CFStringCreateWithBytes(NULL, name, (CFIndex)length, kCFStringEncodingMacRoman, false);
    CFStringRef b = CFStringCreateWithBytes(NULL, v.mac_name + 1, v.mac_name[0], kCFStringEncodingMacRoman, false);
    int same = a && b && CFStringCompare(a, b, kCFCompareCaseInsensitive) == kCFCompareEqualTo;
    if (a) CFRelease(a);
    if (b) CFRelease(b);
    return same;
}

static int volume_root(const uint8_t *name, size_t length, char *out, size_t size)
{
    char host[PATH_MAX], path[PATH_MAX];
    if (volume_matches(S32_VOLUME_REFNUM, name, length)) return strlcpy(out, "/", size) != 0;
    if (host_component(name, length, host, sizeof(host))) {
        snprintf(path, sizeof(path), "%s%s", s32_volumes_folder(), host);
        s32_canonical(path, out, size);
        if (s32_is_volume_root(out)) return 1;
    }
    int16_t vref;
    for (uint32_t k = 1; (vref = s32_other_volume(k, 1)); ++k) {
        const char *root = volume_matches(vref, name, length) ? s32_volume_path(vref) : NULL;
        if (root) return strlcpy(out, root, size) != 0;
    }
    return 0;
}

static int demangle(const char *directory, const uint8_t *mac, size_t length, char *out, size_t size)
{
    size_t n = strlen(directory);
    if (!strncmp(s32_volumes_folder(), directory, n) && !strcmp(s32_volumes_folder() + n, "/")) return volume_root(mac, length, out, size);
    const uint8_t *hash = NULL;
    for (size_t k = 0; k < length; ++k) {
        if (mac[k] == '#') hash = mac + k;
    }
    if (!hash) return 0;
    uint32_t id = 0;
    const uint8_t *p = hash + 1, *end = mac + length;
    int digits = 0;
    for (; p < end && *p != '.'; ++p, ++digits) {
        int v = *p >= '0' && *p <= '9' ? *p - '0' : *p >= 'A' && *p <= 'F' ? *p - 'A' + 10 : -1;
        if (v < 0 || digits >= 8) return 0;
        id = id << 4 | (uint32_t)v;
    }
    const char *found = digits ? s32_node_path(id) : NULL;
    if (!found) return 0;
    char parent[PATH_MAX];
    s32_parent_path(found, parent, sizeof(parent));
    struct stat st;
    if (strcmp(parent, directory) || s32_lstat(found, &st) != 0) return 0;
    uint8_t name[S32_MAC_NAME_MAX + 1];
    s32_mac_name(found, name);
    if (name[0] != length || memcmp(name + 1, mac, length)) return 0;
    strlcpy(out, found, size);
    return 1;
}

static void canonical_leaf(const char *path, char *out, size_t size)
{
    struct stat st;
    if (s32_lstat(path, &st) == 0 && S_ISLNK(st.st_mode)) {
        char parent[PATH_MAX], clean[PATH_MAX];
        s32_parent_path(path, parent, sizeof(parent));
        s32_canonical(parent, clean, sizeof(clean));
        s32_join(out, size, clean, s32_base_name(path));
    } else {
        s32_canonical(path, out, size);
    }
}

static pthread_mutex_t default_lock = PTHREAD_MUTEX_INITIALIZER;
static char default_directory[PATH_MAX];

static void default_dir(char *out, size_t size)
{
    pthread_mutex_lock(&default_lock);
    if (!default_directory[0]) {
        char cwd[PATH_MAX];
        s32_canonical(getcwd(cwd, sizeof(cwd)) ? cwd : "/", default_directory, sizeof(default_directory));
    }
    strlcpy(out, default_directory, size);
    pthread_mutex_unlock(&default_lock);
}

int16_t s32_default_volume(void)
{
    char path[PATH_MAX];
    default_dir(path, sizeof(path));
    return s32_volume_of(path);
}

enum { KIND_MISSING, KIND_FILE, KIND_DIR };

static int volume_or_drive(int16_t vref) { return vref > 0 || s32_volume_ok(vref); }

static int16_t volume_number(int16_t vref)
{
    if (vref > 0) {
        vref = (int16_t)(S32_VOLUME_REFNUM + 1 - vref);
        if (vref > 0 || !s32_volume_ok(vref)) vref = S32_VOLUME_REFNUM;
    }
    return vref ? vref : s32_default_volume();
}

int16_t s32_resolve(int16_t vref, int32_t dir, const uint8_t *name, char *out, size_t size)
{
    out[0] = '\0';
    size_t length = name ? name[0] : 0;
    const uint8_t *text = name ? name + 1 : NULL;
    const uint8_t *colon = length ? memchr(text, ':', length) : NULL;
    int full = colon && colon != text; /* it names its volume itself */
    if (!full && !volume_or_drive(vref)) return nsvErr;
    char current[PATH_MAX];
    if (full || (length && !colon && dir == S32_ROOT_PARENT_ID)) {
        size_t n = colon ? (size_t)(colon - text) : length;
        if (!volume_root(text, n, current, sizeof(current))) return nsvErr;
        text += n;
        length -= n;
    } else if (dir == S32_ROOT_PARENT_ID) {
        return dirNFErr;
    } else if (dir == 0) {
        default_dir(current, sizeof(current));
        const char *root = vref < 0 && s32_volume_of(current) != vref ? s32_volume_path(vref) : NULL;
        if (root) strlcpy(current, root, sizeof(current));
    } else {
        const char *p = dir == S32_ROOT_ID ? s32_volume_path(volume_number(vref)) : s32_node_path((uint32_t)dir);
        struct stat st;
        if (!p || stat(p, &st) != 0) return fnfErr;
        if (!S_ISDIR(st.st_mode)) return dirNFErr;
        strlcpy(current, p, sizeof(current));
    }
    int kind = KIND_DIR;
    size_t i = length && text[0] == ':' ? 1 : 0;
    while (i < length) {
        if (text[i] == ':') {
            if (kind != KIND_DIR || s32_is_volume_root(current)) return dirNFErr;
            char parent[PATH_MAX];
            s32_parent_path(current, parent, sizeof(parent));
            strlcpy(current, parent, sizeof(current));
            ++i;
            continue;
        }
        size_t j = i;
        while (j < length && text[j] != ':') ++j;
        if (kind != KIND_DIR) return dirNFErr;
        char host[PATH_MAX], next[PATH_MAX];
        if (!host_component(text + i, j - i, host, sizeof(host))) return bdNamErr;
        s32_join(next, sizeof(next), current, host);
        struct stat st;
        if (s32_lstat(next, &st) == 0 || demangle(current, text + i, j - i, next, sizeof(next))) {
            int last = j >= length || j + 1 >= length;
            if (last) canonical_leaf(next, current, sizeof(current));
            else s32_canonical(next, current, sizeof(current));
            kind = stat(current, &st) == 0 ? (S_ISDIR(st.st_mode) ? KIND_DIR : KIND_FILE) : (last ? KIND_FILE : KIND_MISSING);
        } else {
            strlcpy(current, next, sizeof(current));
            kind = KIND_MISSING;
        }
        i = j < length ? j + 1 : j;
    }
    strlcpy(out, current, size);
    return kind == KIND_MISSING ? fnfErr : noErr;
}

int16_t s32_resolve_guest(int16_t vref, int32_t dir, uint32_t name, char *out, size_t size)
{
    uint8_t text[256];
    s32_pascal_from_guest(name, text);
    return s32_resolve(vref, dir, name ? text : NULL, out, size);
}

static size_t last_component_length(const uint8_t *name)
{
    size_t length = name[0], start = length;
    while (start && name[start] == ':') --start;
    size_t end = start;
    while (start && name[start] != ':') --start;
    return end - start;
}

int s32_spec_store(uint32_t spec, const char *path)
{
    if (!spec || !path[0]) return 0;
    uint8_t name[S32_MAC_NAME_MAX + 1];
    s32_mac_name(path, name);
    gw16(spec, (uint16_t)s32_volume_of(path));
    gw32(spec + 2, s32_parent_dir_id(path));
    memset(g2h(spec + 6), 0, 64);
    memcpy(g2h(spec + 6), name, (size_t)name[0] + 1);
    return 1;
}

int16_t s32_spec_path(uint32_t spec, char *out, size_t size)
{
    if (!spec) return paramErr;
    uint8_t name[256];
    s32_pascal_from_guest(spec + 6, name);
    if (name[0] > S32_MAC_NAME_MAX) name[0] = S32_MAC_NAME_MAX;
    return s32_resolve((int16_t)gr16(spec), (int32_t)gr32(spec + 2), name, out, size);
}

static void store_pascal(uint32_t out, const uint8_t *name)
{
    if (out) memcpy(g2h(out), name, (size_t)name[0] + 1);
}

static void store_mac_name(uint32_t out, const char *path)
{
    if (!out) return;
    uint8_t name[S32_MAC_NAME_MAX + 1];
    s32_mac_name(path, name);
    store_pascal(out, name);
}

BRIDGE(b_FSMakeFSSpec)
{
    uint8_t name[256];
    char path[PATH_MAX];
    s32_pascal_from_guest(A(c, 2), name);
    int16_t err = s32_resolve((int16_t)A(c, 0), (int32_t)A(c, 1), A(c, 2) ? name : NULL, path, sizeof(path));
    if (err == fnfErr && last_component_length(name) > S32_MAC_NAME_MAX) err = bdNamErr;
    if (err == noErr || err == fnfErr) s32_spec_store(A(c, 3), path);
    R32(c, (uint32_t)(int32_t)err);
}

static int16_t spec_existing(uint32_t spec, char *path, size_t size, struct stat *st)
{
    int16_t err = s32_spec_path(spec, path, size);
    if (!err && stat(path, st) != 0 && s32_lstat(path, st) != 0) err = fnfErr;
    return err;
}

BRIDGE(b_FSpMakeFSRef)
{
    char path[PATH_MAX];
    struct stat st;
    int16_t err = spec_existing(A(c, 0), path, sizeof(path), &st);
    if (!err) s32_fsref_store(A(c, 1), path);
    R32(c, (uint32_t)(int32_t)err);
}

BRIDGE(b_FSMakeFSRef)
{
    char path[PATH_MAX];
    int16_t err = s32_resolve_guest((int16_t)A(c, 0), (int32_t)A(c, 1), A(c, 2), path, sizeof(path));
    if (!err) s32_fsref_store(A(c, 3), path);
    R32(c, (uint32_t)(int32_t)err);
}

static int16_t get_finfo(int16_t err, const char *path, uint32_t out)
{
    struct stat st;
    if (err) return err == nsvErr || err == dirNFErr ? fnfErr : err;
    if (stat(path, &st) != 0) return fnfErr;
    if (S_ISDIR(st.st_mode)) return fnfErr;
    uint8_t finder[32];
    s32_finder_info_read(path, finder);
    if (out) s32_swap_fields(g2h(out), finder, FINFO);
    return noErr;
}

static int16_t write_finder(const char *path, const uint8_t finder[32])
{
    int16_t err = (int16_t)s32_finder_info_write(path, finder);
    struct stat st;
    if (err == permErr && stat(path, &st) == 0 && s32_is_locked(&st)) err = fLckdErr;
    return err;
}

static int16_t set_finfo(int16_t err, const char *path, uint32_t in)
{
    struct stat st;
    if (err) return err;
    if (stat(path, &st) != 0) return fnfErr;
    if (S_ISDIR(st.st_mode)) return fnfErr;
    if (!in) return paramErr;
    uint8_t finder[32];
    s32_finder_info_read(path, finder);
    s32_swap_fields(finder, g2h(in), FINFO);
    return write_finder(path, finder);
}

static int16_t create_file(int16_t err, const char *path, uint32_t creator, uint32_t type)
{
    if (err == noErr) return dupFNErr;
    if (err != fnfErr) return err;
    s32_library_ready(path);
    int fd = open(path, O_CREAT | O_EXCL | O_WRONLY, 0644);
    if (fd < 0) {
        s32_note_refused(path);
        return s32_errno_oserr(errno);
    }
    close(fd);
    uint8_t finder[32] = {0};
    for (int k = 0; k < 4; ++k) {
        finder[k] = (uint8_t)(type >> (24 - 8 * k));
        finder[4 + k] = (uint8_t)(creator >> (24 - 8 * k));
    }
    s32_finder_info_write(path, finder);
    return noErr;
}

static int16_t create_directory(int16_t err, const char *path, uint32_t id_out)
{
    if (err == noErr) return dupFNErr;
    if (err != fnfErr) return err;
    s32_library_ready(path);
    if (mkdir(path, 0755) != 0) {
        s32_note_refused(path);
        return s32_errno_oserr(errno);
    }
    if (id_out) gw32(id_out, s32_path_node(path));
    return noErr;
}

static int16_t delete_item(int16_t err, const char *path)
{
    if (err) return err;
    if (!strcmp(path, "/")) return fBsyErr;
    return s32_delete_path(path, 1);
}

static int16_t rename_item(int16_t err, const char *path, uint32_t new_name)
{
    if (err) return err;
    uint8_t name[256];
    s32_pascal_from_guest(new_name, name);
    if (!name[0]) return dupFNErr;
    if (memchr(name + 1, ':', name[0]) || name[0] > S32_MAC_NAME_MAX) return bdNamErr;
    if (!strcmp(path, "/")) return paramErr;
    char host[PATH_MAX], parent[PATH_MAX], target[PATH_MAX];
    if (!host_component(name + 1, name[0], host, sizeof(host))) return bdNamErr;
    s32_parent_path(path, parent, sizeof(parent));
    s32_join(target, sizeof(target), parent, host);
    struct stat st;
    if (s32_lstat(path, &st) == 0 && s32_is_locked(&st)) return fLckdErr;
    if (s32_rename(path, target) != 0) return s32_errno_oserr(errno);
    return noErr;
}

static int16_t lock_item(int16_t err, const char *path, int locked)
{
    struct stat st;
    if (err) return err;
    if (stat(path, &st) != 0) return fnfErr;
    s32_set_lock(path, locked);
    return noErr;
}

static int16_t open_item(int16_t err, const char *path, int resource, int8_t permission, uint32_t refnum_out)
{
    int16_t refnum = 0;
    if (!err) err = s32_open_fork(path, resource, permission, &refnum);
    if (refnum_out) gw16(refnum_out, (uint16_t)refnum);
    return err;
}

static int16_t move_item(int16_t err, const char *path, int16_t dest_err, const char *destination)
{
    if (err) return err;
    if (dest_err) return dest_err == dirNFErr ? errFSNotAFolder : dest_err;
    struct stat st;
    if (stat(destination, &st) != 0) return fnfErr;
    if (!S_ISDIR(st.st_mode)) return errFSNotAFolder;
    size_t n = strlen(path);
    if (!strcmp(path, "/") || (!strncmp(destination, path, n) && (destination[n] == '/' || !destination[n])))
        return badMovErr;
    char target[PATH_MAX];
    s32_join(target, sizeof(target), destination, s32_base_name(path));
    if (s32_lstat(path, &st) == 0 && s32_is_locked(&st)) return fLckdErr;
    if (s32_rename(path, target) != 0) return s32_errno_oserr(errno);
    return noErr;
}

static int16_t exchange_items(int16_t err, const char *a, int16_t err_b, const char *b)
{
    if (err) return err;
    if (err_b) return err_b;
    struct stat sa, sb;
    if (stat(a, &sa) != 0 || stat(b, &sb) != 0) return fnfErr;
    if (S_ISDIR(sa.st_mode) || S_ISDIR(sb.st_mode)) return notAFileErr;
    if (s32_is_locked(&sa) || s32_is_locked(&sb)) return fLckdErr;
    uint8_t finder_a[32], finder_b[32];
    s32_finder_info_read(a, finder_a);
    s32_finder_info_read(b, finder_b);
    if (renamex_np(a, b, RENAME_SWAP) != 0) {
        char temporary[PATH_MAX];
        snprintf(temporary, sizeof(temporary), "%s.s32-exchange", a);
        if (rename(a, temporary) != 0) return s32_errno_oserr(errno);
        if (rename(b, a) != 0) {
            rename(temporary, a);
            return s32_errno_oserr(errno);
        }
        rename(temporary, b);
    }
    s32_finder_info_write(a, finder_a);
    s32_finder_info_write(b, finder_b);
    s32_set_dates(a, 1, sa.st_birthtimespec, sa.st_birthtimespec);
    s32_set_dates(b, 1, sb.st_birthtimespec, sb.st_birthtimespec);
    return noErr;
}

#define SPEC_CALL(expr)                                                                                                \
    do {                                                                                                               \
        char path[PATH_MAX];                                                                                           \
        int16_t err = s32_spec_path(A(c, 0), path, sizeof(path));                                                      \
        R32(c, (uint32_t)(int32_t)(expr));                                                                             \
    } while (0)

#define H_CALL(expr)                                                                                                   \
    do {                                                                                                               \
        char path[PATH_MAX];                                                                                           \
        int16_t err = s32_resolve_guest((int16_t)A(c, 0), (int32_t)A(c, 1), A(c, 2), path, sizeof(path));              \
        R32(c, (uint32_t)(int32_t)(expr));                                                                             \
    } while (0)

BRIDGE(b_FSpGetFInfo) { SPEC_CALL(get_finfo(err, path, A(c, 1))); }
BRIDGE(b_FSpSetFInfo) { SPEC_CALL(set_finfo(err, path, A(c, 1))); }
BRIDGE(b_FSpCreate) { SPEC_CALL(create_file(err, path, A(c, 1), A(c, 2))); }
BRIDGE(b_FSpDirCreate) { SPEC_CALL(create_directory(err, path, A(c, 2))); }
BRIDGE(b_FSpDelete) { SPEC_CALL(delete_item(err, path)); }
BRIDGE(b_FSpRename) { SPEC_CALL(rename_item(err, path, A(c, 1))); }
BRIDGE(b_FSpSetFLock) { SPEC_CALL(lock_item(err, path, 1)); }
BRIDGE(b_FSpRstFLock) { SPEC_CALL(lock_item(err, path, 0)); }
BRIDGE(b_FSpOpenDF) { SPEC_CALL(open_item(err, path, 0, (int8_t)A(c, 1), A(c, 2))); }
BRIDGE(b_FSpOpenRF) { SPEC_CALL(open_item(err, path, 1, (int8_t)A(c, 1), A(c, 2))); }

BRIDGE(b_FSpCatMove)
{
    char path[PATH_MAX], destination[PATH_MAX];
    int16_t err = s32_spec_path(A(c, 0), path, sizeof(path));
    int16_t dest_err = s32_spec_path(A(c, 1), destination, sizeof(destination));
    R32(c, (uint32_t)(int32_t)move_item(err, path, dest_err, destination));
}

BRIDGE(b_FSpExchangeFiles)
{
    char a[PATH_MAX], b[PATH_MAX];
    int16_t err = s32_spec_path(A(c, 0), a, sizeof(a));
    int16_t err_b = s32_spec_path(A(c, 1), b, sizeof(b));
    R32(c, (uint32_t)(int32_t)exchange_items(err, a, err_b, b));
}

static int16_t name_err(int16_t err, uint32_t name) { return name && gr8(name) ? err : bdNamErr; }

BRIDGE(b_HCreate) { H_CALL(create_file(name_err(err, A(c, 2)), path, A(c, 3), A(c, 4))); }
BRIDGE(b_HDelete) { H_CALL(delete_item(err, path)); }
BRIDGE(b_HRename) { H_CALL(rename_item(err, path, A(c, 3))); }
BRIDGE(b_DirCreate) { H_CALL(create_directory(name_err(err, A(c, 2)), path, A(c, 3))); }
BRIDGE(b_HGetFInfo) { H_CALL(get_finfo(err, path, A(c, 3))); }
BRIDGE(b_HSetFInfo) { H_CALL(set_finfo(err, path, A(c, 3))); }
BRIDGE(b_HSetFLock) { H_CALL(lock_item(err, path, 1)); }
BRIDGE(b_HRstFLock) { H_CALL(lock_item(err, path, 0)); }
BRIDGE(b_HOpenDF) { H_CALL(open_item(err, path, 0, (int8_t)A(c, 3), A(c, 4))); }
BRIDGE(b_HOpenRF) { H_CALL(open_item(err, path, 1, (int8_t)A(c, 3), A(c, 4))); }

BRIDGE(b_HGetVol)
{
    char path[PATH_MAX];
    default_dir(path, sizeof(path));
    int16_t vref = s32_volume_of(path);
    const char *root = s32_volume_path(vref);
    if (A(c, 0)) store_mac_name(A(c, 0), root ? root : "/");
    if (A(c, 1)) gw16(A(c, 1), (uint16_t)vref);
    if (A(c, 2)) gw32(A(c, 2), s32_dir_id(path));
    R32(c, noErr);
}

BRIDGE(b_GetVol)
{
    char path[PATH_MAX];
    default_dir(path, sizeof(path));
    int16_t vref = s32_volume_of(path);
    const char *root = s32_volume_path(vref);
    if (A(c, 0)) store_mac_name(A(c, 0), root ? root : "/");
    if (A(c, 1)) gw16(A(c, 1), (uint16_t)vref);
    R32(c, noErr);
}

static int16_t set_default_directory(int16_t vref, int32_t dir, uint32_t name)
{
    char path[PATH_MAX], root[PATH_MAX];
    uint8_t text[256];
    s32_pascal_from_guest(name, text);
    int16_t err = s32_resolve(vref, dir, text, path, sizeof(path));
    if (err == fnfErr && text[0] && !memchr(text + 1, ':', text[0]) && volume_root(text + 1, text[0], root, sizeof(root)))
        err = s32_resolve(s32_volume_of(root), dir, NULL, path, sizeof(path)); /* the name that HGetVol gave */
    struct stat st;
    if (!err && (stat(path, &st) != 0 || !S_ISDIR(st.st_mode))) err = dirNFErr;
    if (!err) {
        pthread_mutex_lock(&default_lock);
        strlcpy(default_directory, path, sizeof(default_directory));
        pthread_mutex_unlock(&default_lock);
    }
    return err;
}

BRIDGE(b_HSetVol) { R32(c, (uint32_t)(int32_t)set_default_directory((int16_t)A(c, 1), (int32_t)A(c, 2), A(c, 0))); }

BRIDGE(b_FindFolder)
{
    char path[PATH_MAX], clean[PATH_MAX];
    int err = s32_folder_path((int16_t)A(c, 0), A(c, 1), (uint8_t)A(c, 2) != 0, path, sizeof(path));
    if (!err) {
        s32_canonical(path, clean, sizeof(clean));
        if (A(c, 3)) gw16(A(c, 3), (uint16_t)s32_volume_of(clean));
        if (A(c, 4)) gw32(A(c, 4), s32_dir_id(clean));
    }
    R32(c, (uint32_t)err);
}

BRIDGE(b_NewIOCompletionUPP) { R32(c, A(c, 0)); }
BRIDGE(b_DisposeIOCompletionUPP) { (void)c; }

BRIDGE(b_InvokeIOCompletionUPP)
{
    uint32_t pb = A(c, 0);
    if (A(c, 1)) cpu_call(A(c, 1), &pb, 1);
}

static uint32_t pin32(uint64_t v)
{
    return v > 0x7fffffffu ? 0x7fffffffu : (uint32_t)v;
}

static uint8_t file_attributes(const char *path, const struct stat *st)
{
    if (S_ISDIR(st->st_mode)) return (uint8_t)(0x10 | (s32_is_locked(st) ? 0x01 : 0));
    int open_forks = s32_node_open_forks(s32_node_id(path));
    return (uint8_t)((s32_is_locked(st) ? 0x01 : 0) | (open_forks & 2 ? 0x04 : 0) | (open_forks & 1 ? 0x08 : 0) |
                     (open_forks ? 0x80 : 0));
}

static void fill_file_lengths(uint32_t pb, const char *path, const struct stat *st)
{
    uint64_t rsrc = s32_resource_fork_size(path);
    gw16(pb + 52, 0);
    gw32(pb + 54, pin32((uint64_t)s32_file_size(path, st->st_size)));
    gw32(pb + 58, pin32((uint64_t)st->st_blocks * 512));
    gw16(pb + 62, 0);
    gw32(pb + 64, pin32(rsrc));
    gw32(pb + 68, pin32((rsrc + 4095) & ~(uint64_t)4095));
    gw32(pb + 72, s32_mac_seconds(st->st_birthtimespec.tv_sec));
    gw32(pb + 76, s32_mac_seconds(st->st_mtimespec.tv_sec));
}

static void fill_cat_info(uint32_t pb, const char *path, const struct stat *st)
{
    uint8_t finder[32];
    s32_finder_info_read(path, finder);
    int directory = S_ISDIR(st->st_mode);
    int16_t vref = volume_number((int16_t)gr16(pb + 22));
    memset(g2h(pb + 52), 0, directory ? 52 : 56);
    gw16(pb + 24, 0);
    gw8(pb + 30, file_attributes(path, st));
    gw8(pb + 31, 0);
    s32_swap_fields(g2h(pb + 32), finder, directory ? DINFO : FINFO);
    gw32(pb + 48, directory ? s32_dir_id_on(vref, path) : s32_node_id(path));
    if (directory) {
        uint32_t valence = s32_count_entries(path);
        gw16(pb + 52, (uint16_t)(valence > 0xffff ? 0xffff : valence));
        gw32(pb + 72, s32_mac_seconds(st->st_birthtimespec.tv_sec));
        gw32(pb + 76, s32_mac_seconds(st->st_mtimespec.tv_sec));
    } else {
        fill_file_lengths(pb, path, st);
    }
    gw32(pb + 80, 0);
    s32_swap_fields(g2h(pb + 84), finder + 16, directory ? DXINFO : FXINFO);
    gw32(pb + 100, s32_parent_dir_id_on(vref, path));
    if (!directory) gw32(pb + 104, 0);
}

struct listing {
    char *path;
    struct timespec modified, modified_behind;
    ino_t inode;
    char **names;
    size_t count;
};

enum { LISTINGS = 4 };
static struct listing listings[LISTINGS];
static pthread_mutex_t listing_lock = PTHREAD_MUTEX_INITIALIZER;

static void listing_free(struct listing *l)
{
    for (size_t k = 0; k < l->count; ++k) free(l->names[k]);
    free(l->names);
    free(l->path);
    memset(l, 0, sizeof(*l));
}

static int listing_entry(const char *directory, int index, int files_only, char *out, size_t size)
{
    struct stat st, more = {0};
    char behind[PATH_MAX];
    if (stat(directory, &st) != 0 || !S_ISDIR(st.st_mode)) return dirNFErr;
    if (s32_library_behind(directory, behind, sizeof(behind))) stat(behind, &more);
    pthread_mutex_lock(&listing_lock);
    struct listing *l = NULL;
    for (int k = 0; k < LISTINGS && !l; ++k) {
        struct listing *candidate = &listings[k];
        if (candidate->path && !strcmp(candidate->path, directory) && candidate->inode == st.st_ino &&
            candidate->modified.tv_sec == st.st_mtimespec.tv_sec &&
            candidate->modified.tv_nsec == st.st_mtimespec.tv_nsec &&
            candidate->modified_behind.tv_sec == more.st_mtimespec.tv_sec &&
            candidate->modified_behind.tv_nsec == more.st_mtimespec.tv_nsec)
            l = candidate;
    }
    if (!l) {
        l = &listings[LISTINGS - 1];
        listing_free(l);
        memmove(&listings[1], &listings[0], sizeof(listings[0]) * (LISTINGS - 1));
        l = &listings[0];
        memset(l, 0, sizeof(*l));
        l->path = strdup(directory);
        l->modified = st.st_mtimespec;
        l->modified_behind = more.st_mtimespec;
        l->inode = st.st_ino;
        size_t room = 0;
        struct s32_dir *d = s32_opendir(directory);
        for (const struct dirent *e; d && (e = s32_readdir(d));) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            if (l->count == room) {
                room = room ? room * 2 : 64;
                l->names = realloc(l->names, room * sizeof(*l->names));
            }
            l->names[l->count++] = strdup(e->d_name);
        }
        if (d) s32_closedir(d);
    }
    int16_t err = fnfErr;
    for (size_t k = 0; k < l->count; ++k) {
        char path[PATH_MAX];
        if (index > 1 && !files_only) {
            --index;
            continue;
        }
        s32_join(path, sizeof(path), directory, l->names[k]);
        if (files_only && stat(path, &st) == 0 && S_ISDIR(st.st_mode)) continue;
        if (--index == 0) {
            strlcpy(out, path, size);
            err = noErr;
            break;
        }
    }
    pthread_mutex_unlock(&listing_lock);
    return err;
}

static int16_t pb_target(uint32_t pb, int16_t index, int files_only, char *path, size_t size)
{
    int16_t vref = (int16_t)gr16(pb + 22);
    int32_t dir = (int32_t)gr32(pb + 48);
    uint32_t name = gr32(pb + 18);
    if (index > 0) {
        char directory[PATH_MAX];
        int16_t err = s32_resolve(vref, dir, NULL, directory, sizeof(directory));
        if (err) return err == dirNFErr ? errFSNotAFolder : err;
        return (int16_t)listing_entry(directory, index, files_only, path, size);
    }
    if (index < 0) {
        int16_t err = s32_resolve(vref, dir, NULL, path, size);
        struct stat st;
        if (!err && (stat(path, &st) != 0 || !S_ISDIR(st.st_mode))) err = dirNFErr;
        return err;
    }
    return s32_resolve_guest(vref, dir, name, path, size);
}

static int16_t pb_get_cat_info(uint32_t pb)
{
    int16_t index = (int16_t)gr16(pb + 28);
    char path[PATH_MAX];
    int16_t err = pb_target(pb, index, 0, path, sizeof(path));
    struct stat st;
    if (!err && stat(path, &st) != 0 && s32_lstat(path, &st) != 0) err = fnfErr;
    if (err) return err == nsvErr || err == dirNFErr ? fnfErr : err;
    if (index != 0) store_mac_name(gr32(pb + 18), path);
    fill_cat_info(pb, path, &st);
    return noErr;
}

static int16_t pb_set_cat_info(uint32_t pb)
{
    char path[PATH_MAX];
    int16_t err = s32_resolve_guest((int16_t)gr16(pb + 22), (int32_t)gr32(pb + 48), gr32(pb + 18), path, sizeof(path));
    struct stat st;
    if (!err && stat(path, &st) != 0) err = fnfErr;
    if (err) return err;
    int directory = S_ISDIR(st.st_mode);
    uint8_t finder[32];
    s32_finder_info_read(path, finder);
    s32_swap_fields(finder, g2h(pb + 32), directory ? DINFO : FINFO);
    s32_swap_fields(finder + 16, g2h(pb + 84), directory ? DXINFO : FXINFO);
    err = write_finder(path, finder);
    struct timespec created = {s32_unix_seconds(gr32(pb + 72)), 0}, modified = {s32_unix_seconds(gr32(pb + 76)), 0};
    s32_set_dates(path, 3, created, modified);
    return err;
}

static int16_t pb_hget_finfo(uint32_t pb)
{
    int16_t index = (int16_t)gr16(pb + 28);
    char path[PATH_MAX];
    int16_t err = pb_target(pb, index > 0 ? index : 0, 1, path, sizeof(path));
    struct stat st;
    if (!err && stat(path, &st) != 0) err = fnfErr;
    if (!err && S_ISDIR(st.st_mode)) err = fnfErr;
    if (err) return err == nsvErr || err == dirNFErr ? fnfErr : err;
    if (index > 0) store_mac_name(gr32(pb + 18), path);
    uint8_t finder[32];
    s32_finder_info_read(path, finder);
    gw16(pb + 24, 0);
    gw8(pb + 30, file_attributes(path, &st));
    s32_swap_fields(g2h(pb + 32), finder, FINFO);
    fill_file_lengths(pb, path, &st);
    return noErr;
}

static int16_t pb_hset_finfo(uint32_t pb)
{
    char path[PATH_MAX];
    int16_t err = s32_resolve_guest((int16_t)gr16(pb + 22), (int32_t)gr32(pb + 48), gr32(pb + 18), path, sizeof(path));
    err = set_finfo(err, path, pb + 32);
    if (err) return err;
    struct timespec created = {s32_unix_seconds(gr32(pb + 72)), 0}, modified = {s32_unix_seconds(gr32(pb + 76)), 0};
    s32_set_dates(path, 3, created, modified);
    return noErr;
}

static void volume_counts(const struct s32_volume *v, uint32_t *block, uint16_t *total, uint16_t *free_blocks)
{
    uint64_t pinned_total = v->total_bytes, pinned_free = v->free_bytes;
    uint32_t size = v->block_size ? v->block_size : 4096;
    while (size < 32768 && pinned_total / size > 0xffff) size *= 2;
    *block = size;
    *total = (uint16_t)(pinned_total / size > 0xffff ? 0xffff : pinned_total / size);
    *free_blocks = (uint16_t)(pinned_free / size > 0xffff ? 0xffff : pinned_free / size);
}

static int16_t pb_get_vinfo(uint32_t pb, int extended)
{
    int16_t index = (int16_t)gr16(pb + 28), vref = (int16_t)gr16(pb + 22);
    uint32_t name = gr32(pb + 18);
    if (index > 0) {
        vref = s32_volume_at((uint32_t)index);
    } else if (index < 0 && name && gr8(name)) {
        uint8_t text[256];
        char root[PATH_MAX];
        s32_pascal_from_guest(name, text);
        const uint8_t *colon = memchr(text + 1, ':', text[0]);
        if (!volume_root(text + 1, colon ? (size_t)(colon - text - 1) : text[0], root, sizeof(root))) return nsvErr;
        vref = s32_volume_of(root);
    } else {
        vref = volume_number(vref);
    }
    struct s32_volume v;
    if (!vref || !s32_volume_get(vref, &v)) return nsvErr;
    store_pascal(name, v.mac_name);
    gw16(pb + 22, (uint16_t)vref);
    if (!extended) gw32(pb + 24, 0);
    gw32(pb + 30, s32_mac_seconds(v.created));
    gw32(pb + 34, s32_mac_seconds(v.modified));
    gw16(pb + 38, v.locked ? 0x8000 : 0);
    uint32_t root_files = 0;
    DIR *d = vref == S32_VOLUME_REFNUM ? opendir("/") : NULL; /* macOS may ask the user before it lists another disk */
    struct dirent *e;
    while (d && (e = readdir(d))) {
        if (e->d_type != DT_DIR) ++root_files;
    }
    if (d) closedir(d);
    gw16(pb + 40, (uint16_t)(root_files > 0xffff ? 0xffff : root_files));
    gw16(pb + 42, 0);
    gw16(pb + 44, 0);
    uint32_t block;
    uint16_t total, free_blocks;
    volume_counts(&v, &block, &total, &free_blocks);
    gw16(pb + 46, total);
    gw32(pb + 48, block);
    gw32(pb + 52, block);
    gw16(pb + 56, 0);
    gw32(pb + 58, 0);
    gw16(pb + 62, free_blocks);
    gw16(pb + 64, v.hfs ? 0x482B : 0);
    gw16(pb + 66, 0);
    gw16(pb + 68, 0);
    gw16(pb + 70, 0);
    gw32(pb + 72, 0);
    gw16(pb + 76, 0);
    gw32(pb + 78, 0);
    gw32(pb + 82, (uint32_t)(v.files > 0xffffffffu ? 0xffffffffu : v.files));
    gw32(pb + 86, 0);
    memset(g2h(pb + 90), 0, 32);
    if (extended) {
        gw64(pb + 122, v.total_bytes);
        gw64(pb + 130, v.free_bytes);
    }
    return noErr;
}

static int16_t pb_hget_vinfo(uint32_t pb) { return pb_get_vinfo(pb, 0); }
static int16_t pb_xget_vinfo(uint32_t pb) { return pb_get_vinfo(pb, 1); }
/* the older block is the first half of the one that knows folders */
static int16_t pb_flat_get_vinfo(uint32_t pb)
{
    enum { FLAT = 64, WHOLE = 122 };
    uint32_t whole = gcalloc(1, WHOLE);
    memcpy(gp(whole), gp(pb), FLAT);
    int16_t err = pb_get_vinfo(whole, 0);
    memcpy(gp(pb), gp(whole), FLAT);
    gfree(whole);
    return err;
}

static int16_t pb_get_fcb_info(uint32_t pb)
{
    int16_t index = (int16_t)gr16(pb + 28), refnum = (int16_t)gr16(pb + 24);
    if (index > 0) {
        refnum = s32_fork_at_index(index);
        if (!refnum) return fnOpnErr;
        gw16(pb + 24, (uint16_t)refnum);
    }
    struct s32_fork f;
    if (!refnum) return paramErr;
    if (!s32_fork_info(refnum, &f)) return fnOpnErr;
    const char *path = s32_node_path(f.node);
    struct stat st, on_disk;
    if (fstat(f.fd, &st) != 0) return fnOpnErr;
    if (path) store_mac_name(gr32(pb + 18), path);
    int locked = path && stat(path, &on_disk) == 0 && s32_is_locked(&on_disk);
    int16_t vref = path ? s32_volume_of(path) : S32_VOLUME_REFNUM;
    gw16(pb + 22, (uint16_t)vref);
    gw32(pb + 32, f.node);
    gw16(pb + 36, (uint16_t)((f.writable ? 0x0100 : 0) | (f.resource ? 0x0200 : 0) | (locked ? 0x2000 : 0)));
    gw16(pb + 38, 0);
    gw32(pb + 40, pin32((uint64_t)st.st_size));
    gw32(pb + 44, pin32(((uint64_t)st.st_size + 4095) & ~(uint64_t)4095));
    gw32(pb + 48, pin32((uint64_t)lseek(f.fd, 0, SEEK_CUR)));
    gw16(pb + 52, (uint16_t)vref);
    gw32(pb + 54, 0);
    gw32(pb + 58, path ? s32_parent_dir_id(path) : 0);
    return noErr;
}

static int16_t pb_open(uint32_t pb, int resource)
{
    char path[PATH_MAX];
    int16_t err = s32_resolve_guest((int16_t)gr16(pb + 22), (int32_t)gr32(pb + 48), gr32(pb + 18), path, sizeof(path));
    return open_item(err, path, resource, (int8_t)gr8(pb + 27), pb + 24);
}

static int16_t pb_hopen_df(uint32_t pb) { return pb_open(pb, 0); }
static int16_t pb_hopen_rf(uint32_t pb) { return pb_open(pb, 1); }

#define PB_PATH(pb, path)                                                                                              \
    char path[PATH_MAX];                                                                                               \
    int16_t err = s32_resolve_guest((int16_t)gr16(pb + 22), (int32_t)gr32(pb + 48), gr32(pb + 18), path, sizeof(path))

static int16_t pb_hcreate(uint32_t pb)
{
    PB_PATH(pb, path);
    return create_file(err, path, 0, 0);
}

static int16_t pb_dir_create(uint32_t pb)
{
    PB_PATH(pb, path);
    return create_directory(err, path, pb + 48);
}

static int16_t pb_hdelete(uint32_t pb)
{
    PB_PATH(pb, path);
    return delete_item(err, path);
}

static int16_t pb_hrename(uint32_t pb)
{
    PB_PATH(pb, path);
    return rename_item(err, path, gr32(pb + 28));
}

static int16_t pb_hset_flock(uint32_t pb)
{
    PB_PATH(pb, path);
    return lock_item(err, path, 1);
}

static int16_t pb_hrst_flock(uint32_t pb)
{
    PB_PATH(pb, path);
    return lock_item(err, path, 0);
}

static int16_t pb_make_fsspec(uint32_t pb)
{
    uint8_t name[256];
    char path[PATH_MAX];
    s32_pascal_from_guest(gr32(pb + 18), name);
    int16_t err = s32_resolve((int16_t)gr16(pb + 22), (int32_t)gr32(pb + 48), gr32(pb + 18) ? name : NULL, path,
                              sizeof(path));
    if (err == fnfErr && last_component_length(name) > S32_MAC_NAME_MAX) err = bdNamErr;
    if (err == noErr || err == fnfErr) s32_spec_store(gr32(pb + 28), path);
    return err;
}

static int16_t pb_make_fsref(uint32_t pb)
{
    PB_PATH(pb, path);
    if (!err) s32_fsref_store(gr32(pb + 60), path);
    return err;
}

static int16_t pb_cat_move(uint32_t pb)
{
    PB_PATH(pb, path);
    char destination[PATH_MAX];
    int16_t dest_err = s32_resolve_guest((int16_t)gr16(pb + 22), (int32_t)gr32(pb + 36), gr32(pb + 28), destination,
                                         sizeof(destination));
    return move_item(err, path, dest_err, destination);
}

static int16_t pb_exchange_files(uint32_t pb)
{
    PB_PATH(pb, path);
    char other[PATH_MAX];
    int16_t err_b = s32_resolve_guest((int16_t)gr16(pb + 22), (int32_t)gr32(pb + 36), gr32(pb + 28), other, sizeof(other));
    return exchange_items(err, path, err_b, other);
}

static int pb_fd(uint32_t pb)
{
    return s32_fork_fd((int16_t)gr16(pb + 24));
}

static int16_t pb_transfer(uint32_t pb, int write_op)
{
    int fd = pb_fd(pb);
    gw32(pb + 40, 0);
    if (fd < 0) return fnOpnErr;
    uint16_t mode = gr16(pb + 44);
    int32_t offset = (int32_t)gr32(pb + 46), mark = (int32_t)lseek(fd, 0, SEEK_CUR);
    int16_t err = write_op ? s32_position_write(fd, mode, offset) : s32_set_position(fd, mode, offset);
    if (err) {
        gw32(pb + 40, 0);
        if (err == eofErr) gw32(pb + 46, write_op ? 0 : (uint32_t)((mode & 3) == 3 ? mark + offset : offset));
        return err;
    }
    uint32_t want = gr32(pb + 36), done = 0;
    if (!err && (int32_t)want < 0) err = paramErr;
    if (!err && want) {
        uint8_t *buffer = g2h(gr32(pb + 32));
        if (write_op) {
            ssize_t n = write(fd, buffer, want);
            if (n < 0) err = errno == EBADF ? wrPermErr : ioErr;
            else done = (uint32_t)n;
        } else if (mode & 0x80) {
            uint8_t newline = (uint8_t)(mode >> 8);
            while (done < want) {
                ssize_t n = read(fd, buffer + done, 1);
                if (n <= 0) break;
                if (buffer[done++] == newline) break;
            }
            if (done < want && (done == 0 || buffer[done - 1] != newline)) err = eofErr;
        } else {
            ssize_t n = read(fd, buffer, want);
            if (n < 0) err = ioErr;
            else done = (uint32_t)n;
            if (!err && done < want) err = eofErr;
        }
    }
    gw32(pb + 40, done);
    gw32(pb + 46, (uint32_t)lseek(fd, 0, SEEK_CUR));
    return err;
}

static int16_t pb_read(uint32_t pb) { return pb_transfer(pb, 0); }
static int16_t pb_write(uint32_t pb) { return pb_transfer(pb, 1); }
static int16_t pb_close(uint32_t pb) { return s32_fork_close((int16_t)gr16(pb + 24)); }

static int16_t pb_get_eof(uint32_t pb)
{
    int fd = pb_fd(pb);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) != 0) return rfNumErr;
    gw32(pb + 28, pin32((uint64_t)st.st_size));
    return noErr;
}

static int16_t pb_set_eof(uint32_t pb)
{
    int fd = pb_fd(pb);
    if (fd < 0) return rfNumErr;
    int32_t size = (int32_t)gr32(pb + 28);
    return (int16_t)s32_resize_fork(fd, size);
}

static int16_t pb_get_fpos(uint32_t pb)
{
    int fd = pb_fd(pb);
    if (fd < 0) return fnOpnErr;
    gw32(pb + 36, 0);
    gw32(pb + 40, 0);
    gw16(pb + 44, 0);
    gw32(pb + 46, (uint32_t)lseek(fd, 0, SEEK_CUR));
    return noErr;
}

static int16_t pb_set_fpos(uint32_t pb)
{
    int fd = pb_fd(pb);
    if (fd < 0) return fnOpnErr;
    int16_t err = s32_move_mark(fd, gr16(pb + 44), (int32_t)gr32(pb + 46));
    gw32(pb + 46, (uint32_t)lseek(fd, 0, SEEK_CUR));
    return err;
}

static int16_t pb_flush_file(uint32_t pb)
{
    int fd = pb_fd(pb);
    if (fd < 0) return rfNumErr;
    fsync(fd);
    return noErr;
}

static int16_t pb_allocate(uint32_t pb)
{
    gw32(pb + 40, gr32(pb + 36));
    return s32_allocate((int16_t)gr16(pb + 24), pb + 40);
}

static void pb_finish(struct gcall *c, int16_t err)
{
    gw16(A(c, 0) + 16, (uint16_t)err);
    R32(c, (uint32_t)(int32_t)err);
}

#define PB_PAIR(name, fn)                                                                                              \
    static int32_t name##_job(uint32_t pb) { return fn(pb); }                                                          \
    BRIDGE(b_##name##Sync) { s32_pb_call(c, name##_job, 0); }                                                          \
    BRIDGE(b_##name##Async) { s32_pb_call(c, name##_job, 1); }

#define PB_REFUSED(name, fn)                                                                                           \
    static int32_t name##_job(uint32_t pb) { return fn(pb); }                                                          \
    BRIDGE(b_##name##Sync) { s32_pb_call(c, name##_job, 0); }                                                          \
    BRIDGE(b_##name##Async) { R32(c, (uint32_t)paramErr); }

PB_PAIR(PBGetCatInfo, pb_get_cat_info)
PB_PAIR(PBSetCatInfo, pb_set_cat_info)
PB_PAIR(PBHGetVInfo, pb_hget_vinfo)
PB_PAIR(PBGetVInfo, pb_flat_get_vinfo)
PB_PAIR(PBXGetVolInfo, pb_xget_vinfo)
PB_PAIR(PBGetFCBInfo, pb_get_fcb_info)
PB_PAIR(PBHOpenDF, pb_hopen_df)
PB_PAIR(PBHOpen, pb_hopen_df)
PB_PAIR(PBHOpenRF, pb_hopen_rf)
PB_PAIR(PBHCreate, pb_hcreate)
PB_PAIR(PBDirCreate, pb_dir_create)
PB_PAIR(PBHDelete, pb_hdelete)
PB_PAIR(PBHRename, pb_hrename)
PB_PAIR(PBHGetFInfo, pb_hget_finfo)
PB_PAIR(PBHSetFInfo, pb_hset_finfo)
PB_PAIR(PBHSetFLock, pb_hset_flock)
PB_PAIR(PBHRstFLock, pb_hrst_flock)
PB_PAIR(PBMakeFSSpec, pb_make_fsspec)
PB_PAIR(PBMakeFSRef, pb_make_fsref)
PB_PAIR(PBCatMove, pb_cat_move)
PB_PAIR(PBExchangeFiles, pb_exchange_files)

static int32_t pb_read_job(uint32_t pb) { return pb_read(pb); }

BRIDGE(b_PBReadSync) { s32_pb_call(c, pb_read_job, 0); }

BRIDGE(b_PBReadAsync)
{
    if (pb_fd(A(c, 0)) < 0) R32(c, (uint32_t)fnOpnErr);
    else s32_pb_call(c, pb_read_job, 1);
}

PB_PAIR(PBWrite, pb_write)
PB_PAIR(PBClose, pb_close)
PB_PAIR(PBGetEOF, pb_get_eof)
PB_PAIR(PBSetEOF, pb_set_eof)
PB_PAIR(PBGetFPos, pb_get_fpos)
PB_PAIR(PBSetFPos, pb_set_fpos)
PB_PAIR(PBFlushFile, pb_flush_file)
PB_PAIR(PBAllocate, pb_allocate)

void s32_fill_cat_info(uint32_t pb, const char *path, const struct stat *st) { fill_cat_info(pb, path, st); }

static int16_t volume_named(uint32_t name, int16_t vref)
{
    if (name && gr8(name)) {
        uint8_t text[256];
        s32_pascal_from_guest(name, text);
        const uint8_t *colon = memchr(text + 1, ':', text[0]);
        size_t n = colon ? (size_t)(colon - text - 1) : text[0];
        char root[PATH_MAX];
        if (n && volume_root(text + 1, n, root, sizeof(root))) return s32_volume_of(root);
        if (n && colon) return 0;
    }
    return volume_or_drive(vref) ? volume_number(vref) : 0;
}

BRIDGE(b_GetVRefNum)
{
    struct s32_fork f;
    if (!s32_fork_info((int16_t)A(c, 0), &f)) {
        R32(c, (uint32_t)fnOpnErr);
        return;
    }
    const char *path = s32_node_path(f.node);
    if (A(c, 1)) gw16(A(c, 1), (uint16_t)(path ? s32_volume_of(path) : S32_VOLUME_REFNUM));
    R32(c, noErr);
}

/* macOS waits for all its disks here, which Mac OS X did not, and some programs do this while a window moves. */
void s32_flush_disks(void)
{
    static _Atomic int waiting;
    if (atomic_exchange(&waiting, 1)) return;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
        atomic_store(&waiting, 0);
        sync();
    });
}

static int16_t flush_volume(uint32_t name, int16_t vref)
{
    if (!volume_named(name, vref)) return nsvErr;
    s32_flush_disks();
    return noErr;
}

BRIDGE(b_FlushVol) { R32(c, (uint32_t)(int32_t)flush_volume(A(c, 0), (int16_t)A(c, 1))); }
BRIDGE(b_UnmountVol) { R32(c, (uint32_t)(int32_t)(volume_named(A(c, 0), (int16_t)A(c, 1)) ? fBsyErr : nsvErr)); }

static int16_t pb_flush_vol(uint32_t pb) { return flush_volume(gr32(pb + 18), (int16_t)gr16(pb + 22)); }
static int16_t pb_unmount_vol(uint32_t pb) { return volume_named(gr32(pb + 18), (int16_t)gr16(pb + 22)) ? fBsyErr : nsvErr; }

static int16_t pb_hget_vol(uint32_t pb)
{
    char path[PATH_MAX];
    default_dir(path, sizeof(path));
    int16_t vref = s32_volume_of(path);
    const char *root = s32_volume_path(vref);
    store_mac_name(gr32(pb + 18), root ? root : "/");
    gw16(pb + 22, (uint16_t)vref);
    gw32(pb + 28, 0);
    gw16(pb + 32, (uint16_t)vref);
    gw32(pb + 48, s32_dir_id(path));
    return noErr;
}

static int16_t pb_hset_vol(uint32_t pb) { return set_default_directory((int16_t)gr16(pb + 22), (int32_t)gr32(pb + 48), gr32(pb + 18)); }

static uint32_t device_name(const char *root)
{
    static struct device {
        uint32_t name;
        struct device *next;
    } *devices;
    static pthread_mutex_t devices_lock = PTHREAD_MUTEX_INITIALIZER;
    struct statfs fs;
    const char *name = "";
    if (statfs(root, &fs) == 0) {
        name = fs.f_mntfromname;
        if (!strncmp(name, "/dev/", 5)) name += 5;
    }
    pthread_mutex_lock(&devices_lock);
    struct device *d = devices;
    while (d && strcmp(g2h(d->name), name)) d = d->next;
    if (!d) {
        d = calloc(1, sizeof(*d));
        d->name = bridge_data_alloc((uint32_t)strlen(name) + 1);
        memcpy(g2h(d->name), name, strlen(name) + 1);
        d->next = devices;
        devices = d;
    }
    pthread_mutex_unlock(&devices_lock);
    return d->name;
}

static int16_t pb_get_vol_parms(uint32_t pb)
{
    int16_t vref = volume_named(gr32(pb + 18), (int16_t)gr16(pb + 22));
    const char *root = vref ? s32_volume_path(vref) : NULL;
    if (!root) return nsvErr;
    uint32_t buffer = gr32(pb + 32);
    int32_t want = (int32_t)gr32(pb + 36);
    if (!buffer) return paramErr;
    uint32_t extended = 0x10ac243eu, device = device_name(root);
    if (pathconf(root, _PC_CASE_SENSITIVE) == 1) extended |= 1u << 22;
    uint8_t parms[32];
    memset(parms, 0, sizeof(parms));
    uint16_t version = 5;
    uint32_t attributes = 0x00001448u, max_name = 85;
    memcpy(parms, &version, 2);
    memcpy(parms + 2, &attributes, 4);
    memcpy(parms + 20, &extended, 4);
    memcpy(parms + 24, &device, 4);
    memcpy(parms + 28, &max_name, 4);
    uint32_t count = want < 0 ? 0 : want > 32 ? 32 : (uint32_t)want;
    memcpy(g2h(buffer), parms, count);
    gw32(pb + 40, count);
    return noErr;
}

static int16_t pb_set_vinfo(uint32_t pb) { return volume_named(gr32(pb + 18), (int16_t)gr16(pb + 22)) ? afpAccessDenied : nsvErr; }

BRIDGE(b_AllocContig) { R32(c, (uint32_t)(int32_t)s32_allocate((int16_t)A(c, 0), A(c, 1))); }

BRIDGE(b_CatMove)
{
    char path[PATH_MAX], destination[PATH_MAX];
    int16_t vref = (int16_t)A(c, 0);
    int16_t err = s32_resolve_guest(vref, (int32_t)A(c, 1), A(c, 2), path, sizeof(path));
    uint32_t new_name = A(c, 4) && gr8(A(c, 4)) ? A(c, 4) : 0;
    int16_t dest_err = s32_resolve_guest(vref, (int32_t)A(c, 3), new_name, destination, sizeof(destination));
    R32(c, (uint32_t)(int32_t)move_item(err, path, dest_err, destination));
}

static int16_t id_target(uint32_t pb, char *path, size_t size, struct stat *st)
{
    int16_t err = s32_resolve_guest((int16_t)gr16(pb + 22), (int32_t)gr32(pb + 48), gr32(pb + 18), path, size);
    if (!err && stat(path, st) != 0 && s32_lstat(path, st) != 0) err = fnfErr;
    if (!err && S_ISDIR(st->st_mode)) err = notAFileErr;
    return err;
}

static int16_t pb_create_file_id_ref(uint32_t pb)
{
    char path[PATH_MAX];
    struct stat st;
    int16_t err = id_target(pb, path, sizeof(path), &st);
    if (err) return err;
    gw32(pb + 54, s32_node_id(path));
    return fidExists;
}

static int16_t pb_delete_file_id_ref(uint32_t pb)
{
    char path[PATH_MAX];
    struct stat st;
    if (!gr32(pb + 18) && s32_volume_ok((int16_t)gr16(pb + 22))) return s32_node_path(gr32(pb + 54)) ? noErr : fidNotFound;
    return id_target(pb, path, sizeof(path), &st);
}

static int16_t pb_resolve_file_id_ref(uint32_t pb)
{
    int16_t vref = (int16_t)gr16(pb + 22);
    if (!s32_volume_ok(vref)) return nsvErr;
    const char *found = s32_node_path(gr32(pb + 54));
    if (!found) return fidNotFound;
    char path[PATH_MAX];
    strlcpy(path, found, sizeof(path));
    struct stat st;
    if (stat(path, &st) != 0 && s32_lstat(path, &st) != 0) return fidNotFound;
    gw32(pb + 48, s32_parent_dir_id_on(volume_number(vref), path));
    store_mac_name(gr32(pb + 18), path);
    return noErr;
}

static int16_t pb_open_deny(uint32_t pb)
{
    PB_PATH(pb, path);
    return err ? err : paramErr;
}

static int16_t pb_hopen_deny(uint32_t pb) { return pb_open_deny(pb); }
static int16_t pb_hopen_rf_deny(uint32_t pb) { return pb_open_deny(pb); }

static int16_t pb_lock_range(uint32_t pb)
{
    if (pb_fd(pb) < 0) return rfNumErr;
    int32_t count = (int32_t)gr32(pb + 36);
    if ((gr16(pb + 44) & 3) == 1 && (int32_t)gr32(pb + 46) < 0) return paramErr;
    return count < -1 || !count ? paramErr : noErr;
}

static int16_t pb_unlock_range(uint32_t pb)
{
    if (pb_fd(pb) < 0) return rfNumErr;
    int32_t count = (int32_t)gr32(pb + 36);
    return count < -1 || !count ? paramErr : noErr;
}

static uint8_t rights_from_mode(unsigned bits) { return (uint8_t)((bits & 1 ? 1 : 0) | (bits & 4 ? 2 : 0) | (bits & 2 ? 4 : 0)); }
static mode_t mode_from_rights(uint8_t rights) { return (mode_t)((rights & 1 ? 1 : 0) | (rights & 2 ? 4 : 0) | (rights & 4 ? 2 : 0)); }

static int16_t access_target(uint32_t pb, char *path, size_t size, struct stat *st)
{
    int16_t err = s32_resolve_guest((int16_t)gr16(pb + 22), (int32_t)gr32(pb + 48), gr32(pb + 18), path, size);
    if (!err && stat(path, st) != 0) err = fnfErr;
    if (!err && !S_ISDIR(st->st_mode)) err = afpObjectTypeErr;
    return err;
}

static int16_t pb_hget_dir_access(uint32_t pb)
{
    char path[PATH_MAX];
    struct stat st;
    int16_t err = access_target(pb, path, sizeof(path), &st);
    if (err) return err;
    uint8_t own = (uint8_t)((access(path, X_OK) == 0 ? 1 : 0) | (access(path, R_OK) == 0 ? 2 : 0) |
                            (s32_access(path, W_OK) == 0 ? 4 : 0) | (st.st_uid == getuid() ? 0x80 : 0));
    uint32_t value = (uint32_t)own << 24 | (uint32_t)rights_from_mode(st.st_mode & 7) << 16 |
                     (uint32_t)rights_from_mode((st.st_mode >> 3) & 7) << 8 | rights_from_mode((st.st_mode >> 6) & 7);
    gw32(pb + 36, (uint32_t)st.st_uid);
    gw32(pb + 40, (uint32_t)st.st_gid);
    gw32(pb + 44, value);
    return noErr;
}

static int16_t pb_hset_dir_access(uint32_t pb)
{
    char path[PATH_MAX];
    struct stat st;
    int16_t err = access_target(pb, path, sizeof(path), &st);
    if (err) return err;
    uint32_t value = gr32(pb + 44);
    mode_t mode = (st.st_mode & 07000) | mode_from_rights((uint8_t)value) << 6 | mode_from_rights((uint8_t)(value >> 8)) << 3 |
                  mode_from_rights((uint8_t)(value >> 16));
    if (chmod(path, mode) != 0) return afpAccessDenied;
    uid_t owner = (uid_t)gr32(pb + 36);
    gid_t group = (gid_t)gr32(pb + 40);
    if ((owner != st.st_uid || group != st.st_gid) && chown(path, owner, group) != 0) return afpAccessDenied;
    return noErr;
}

static void store_mac_text(uint32_t out, const char *text, unsigned limit)
{
    if (!out) return;
    uint8_t bytes[256];
    CFStringRef s = CFStringCreateWithCString(NULL, text, kCFStringEncodingUTF8);
    CFIndex used = 0;
    if (s) CFStringGetBytes(s, CFRangeMake(0, CFStringGetLength(s)), kCFStringEncodingMacRoman, '?', false, bytes + 1, limit, &used);
    if (s) CFRelease(s);
    bytes[0] = (uint8_t)used;
    memcpy(g2h(out), bytes, (size_t)used + 1);
}

static int16_t pb_hmap_id(uint32_t pb)
{
    int16_t type = (int16_t)gr16(pb + 26);
    uint32_t id = gr32(pb + 32);
    char buffer[4096], name[256] = "";
    if (type == 1) {
        struct passwd pw, *found = NULL;
        if (getpwuid_r((uid_t)id, &pw, buffer, sizeof(buffer), &found) == 0 && found) strlcpy(name, pw.pw_name, sizeof(name));
    } else if (type == 2) {
        struct group gr, *found = NULL;
        if (getgrgid_r((gid_t)id, &gr, buffer, sizeof(buffer), &found) == 0 && found) strlcpy(name, gr.gr_name, sizeof(name));
    } else {
        return paramErr;
    }
    if (!name[0]) return fnfErr;
    store_mac_text(gr32(pb + 28), name, 31);
    return noErr;
}

static int16_t pb_hmap_name(uint32_t pb)
{
    int16_t type = (int16_t)gr16(pb + 26);
    if (type != 3 && type != 4) return paramErr;
    uint32_t address = gr32(pb + 28);
    if (!address || !gr8(address)) {
        gw32(pb + 32, 0);
        return noErr;
    }
    char name[1024] = "", buffer[4096];
    CFStringRef s = CFStringCreateWithBytes(NULL, g2h(address + 1), gr8(address), kCFStringEncodingMacRoman, false);
    if (s) CFStringGetCString(s, name, sizeof(name), kCFStringEncodingUTF8);
    if (s) CFRelease(s);
    if (type == 3) {
        struct passwd pw, *found = NULL;
        if (getpwnam_r(name, &pw, buffer, sizeof(buffer), &found) != 0 || !found) return fnfErr;
        gw32(pb + 32, (uint32_t)pw.pw_uid);
    } else {
        struct group gr, *found = NULL;
        if (getgrnam_r(name, &gr, buffer, sizeof(buffer), &found) != 0 || !found) return fnfErr;
        gw32(pb + 32, (uint32_t)gr.gr_gid);
    }
    return noErr;
}

static int16_t pb_unsupported(uint32_t pb)
{
    (void)pb;
    return paramErr;
}

static int16_t pb_cat_search(uint32_t pb)
{
    gw32(pb + 32, 0);
    return s32_volume_ok((int16_t)gr16(pb + 22)) ? paramErr : nsvErr;
}

enum { DESKTOP_REFNUM = 1, COMMENT_MAX = 200 };
static const char comment_attribute[] = "com.apple.metadata:kMDItemFinderComment";

struct appl_entry {
    uint32_t creator, node;
    struct appl_entry *next;
};

struct icon_entry {
    uint32_t creator, type, size;
    uint8_t icon_type;
    uint8_t *bytes;
    struct icon_entry *next;
};

static pthread_mutex_t desktop_lock = PTHREAD_MUTEX_INITIALIZER;
static struct appl_entry *appls;
static struct icon_entry *icons;

/* Every volume has its database. */
static int16_t desktop_volume(uint32_t pb)
{
    int16_t refnum = (int16_t)gr16(pb + 24), vref = (int16_t)(S32_VOLUME_REFNUM + DESKTOP_REFNUM - refnum);
    return refnum >= DESKTOP_REFNUM && s32_volume_ok(vref) ? vref : 0;
}

static int16_t desktop_ref(uint32_t pb) { return desktop_volume(pb) ? noErr : rfNumErr; }

static int16_t desktop_item(uint32_t pb, char *path, size_t size)
{
    int16_t volume = desktop_volume(pb);
    if (!volume) return rfNumErr;
    int16_t err = s32_resolve_guest(volume, (int32_t)gr32(pb + 48), gr32(pb + 18), path, size);
    struct stat st;
    if (!err && s32_lstat(path, &st) != 0) err = fnfErr;
    return err;
}

static int16_t pb_dt_get_path(uint32_t pb)
{
    int16_t vref = volume_named(gr32(pb + 18), (int16_t)gr16(pb + 22));
    gw16(pb + 24, vref ? (uint16_t)(S32_VOLUME_REFNUM + DESKTOP_REFNUM - vref) : 0);
    return vref ? noErr : nsvErr;
}

static int16_t pb_dt_open_inform(uint32_t pb)
{
    int16_t err = pb_dt_get_path(pb);
    if (!err) gw32(pb + 28, 1);
    return err;
}

static int16_t pb_dt_set_comment(uint32_t pb)
{
    char path[PATH_MAX];
    int16_t err = desktop_item(pb, path, sizeof(path));
    if (err) return err;
    int32_t length = (int32_t)gr32(pb + 36);
    if (length < 0) length = 0;
    if (length > COMMENT_MAX) length = COMMENT_MAX;
    uint32_t buffer = gr32(pb + 32);
    CFStringRef text = CFStringCreateWithBytes(NULL, buffer ? g2h(buffer) : (const uint8_t *)"", buffer ? length : 0,
                                               kCFStringEncodingMacRoman, false);
    CFDataRef data = text ? CFPropertyListCreateData(NULL, text, kCFPropertyListBinaryFormat_v1_0, 0, NULL) : NULL;
    if (data && setxattr(path, comment_attribute, CFDataGetBytePtr(data), (size_t)CFDataGetLength(data), 0, 0) != 0)
        err = s32_errno_oserr(errno);
    if (!data) err = ioErr;
    if (data) CFRelease(data);
    if (text) CFRelease(text);
    return err;
}

static CFStringRef read_comment(const char *path)
{
    ssize_t size = getxattr(path, comment_attribute, NULL, 0, 0, 0);
    if (size <= 0) return NULL;
    uint8_t *bytes = malloc((size_t)size);
    size = getxattr(path, comment_attribute, bytes, (size_t)size, 0, 0);
    CFDataRef data = size > 0 ? CFDataCreate(NULL, bytes, size) : NULL;
    free(bytes);
    CFPropertyListRef value = data ? CFPropertyListCreateWithData(NULL, data, kCFPropertyListImmutable, NULL, NULL) : NULL;
    if (data) CFRelease(data);
    if (value && CFGetTypeID(value) != CFStringGetTypeID()) {
        CFRelease(value);
        value = NULL;
    }
    return value;
}

static int16_t pb_dt_get_comment(uint32_t pb)
{
    char path[PATH_MAX];
    int16_t err = desktop_item(pb, path, sizeof(path));
    if (err) return err;
    CFStringRef text = read_comment(path);
    if (!text) return afpItemNotFound;
    uint8_t bytes[1024];
    CFIndex used = 0;
    CFStringGetBytes(text, CFRangeMake(0, CFStringGetLength(text)), kCFStringEncodingMacRoman, '?', false, bytes,
                     sizeof(bytes), &used);
    CFRelease(text);
    int32_t want = (int32_t)gr32(pb + 36);
    uint32_t copy = want <= 0 ? 0 : (uint32_t)want < (uint32_t)used ? (uint32_t)want : (uint32_t)used;
    if (copy && gr32(pb + 32)) memcpy(g2h(gr32(pb + 32)), bytes, copy);
    gw32(pb + 40, (uint32_t)used);
    return noErr;
}

static int16_t pb_dt_remove_comment(uint32_t pb)
{
    char path[PATH_MAX];
    int16_t err = desktop_item(pb, path, sizeof(path));
    if (err) return err;
    if (removexattr(path, comment_attribute, 0) != 0) return errno == ENOATTR ? afpItemNotFound : s32_errno_oserr(errno);
    return noErr;
}

static int16_t pb_dt_add_appl(uint32_t pb)
{
    char path[PATH_MAX];
    int16_t err = desktop_item(pb, path, sizeof(path));
    if (err) return err;
    uint32_t creator = gr32(pb + 52), node = s32_node_id(path);
    pthread_mutex_lock(&desktop_lock);
    for (struct appl_entry **link = &appls; *link;) {
        struct appl_entry *e = *link;
        if (e->node == node && e->creator == creator) {
            *link = e->next;
            free(e);
        } else {
            link = &e->next;
        }
    }
    struct appl_entry *e = calloc(1, sizeof(*e));
    e->creator = creator;
    e->node = node;
    e->next = appls;
    appls = e;
    pthread_mutex_unlock(&desktop_lock);
    return noErr;
}

extern int32_t LSFindApplicationForInfo(uint32_t creator, CFStringRef bundle, CFStringRef name, void *ref, CFURLRef *url);

static int launch_services_application(uint32_t creator, char *out, size_t size)
{
    CFURLRef url = NULL;
    int ok = LSFindApplicationForInfo(creator, NULL, NULL, NULL, &url) == 0 && url &&
             CFURLGetFileSystemRepresentation(url, true, (UInt8 *)out, (CFIndex)size);
    if (url) CFRelease(url);
    if (!ok) return 0;
    char clean[PATH_MAX];
    s32_canonical(out, clean, sizeof(clean));
    strlcpy(out, clean, size);
    return 1;
}

static int16_t pb_dt_get_appl(uint32_t pb)
{
    int16_t volume = desktop_volume(pb);
    if (!volume) return rfNumErr;
    uint32_t creator = gr32(pb + 52);
    int16_t index = (int16_t)gr16(pb + 26);
    char path[PATH_MAX] = "";
    int any = 0;
    pthread_mutex_lock(&desktop_lock);
    int n = index > 1 ? index : 1;
    for (struct appl_entry *e = appls; e; e = e->next) {
        if (e->creator != creator) continue;
        any = 1;
        if (--n == 0) {
            const char *p = s32_node_path(e->node);
            if (p) strlcpy(path, p, sizeof(path));
            break;
        }
    }
    pthread_mutex_unlock(&desktop_lock);
    if (!any && index <= 1 && !launch_services_application(creator, path, sizeof(path))) path[0] = 0;
    struct stat st;
    if (!path[0] || stat(path, &st) != 0) return afpItemNotFound;
    store_mac_name(gr32(pb + 18), path);
    gw32(pb + 100, s32_parent_dir_id_on(volume, path));
    gw32(pb + 28, s32_mac_seconds(st.st_birthtimespec.tv_sec));
    return noErr;
}

static int16_t pb_dt_remove_appl(uint32_t pb)
{
    char path[PATH_MAX];
    int16_t err = desktop_item(pb, path, sizeof(path));
    if (err) return err;
    uint32_t creator = gr32(pb + 52), node = s32_node_id(path);
    err = afpItemNotFound;
    pthread_mutex_lock(&desktop_lock);
    for (struct appl_entry **link = &appls; *link; link = &(*link)->next) {
        struct appl_entry *e = *link;
        if (e->node == node && e->creator == creator) {
            *link = e->next;
            free(e);
            err = noErr;
            break;
        }
    }
    pthread_mutex_unlock(&desktop_lock);
    return err;
}

static uint32_t icon_size(uint8_t type)
{
    static const uint32_t sizes[] = {0, 256, 512, 1024, 64, 128, 256};
    return type >= 1 && type <= 6 ? sizes[type] : 0;
}

static struct icon_entry *find_icon(uint32_t creator, uint32_t type, uint8_t icon_type)
{
    for (struct icon_entry *e = icons; e; e = e->next) {
        if (e->creator == creator && e->type == type && e->icon_type == icon_type) return e;
    }
    return NULL;
}

uint32_t s32_desktop_icon(uint32_t creator, uint32_t type, uint8_t icon_type, uint8_t *out, uint32_t room)
{
    pthread_mutex_lock(&desktop_lock);
    struct icon_entry *e = find_icon(creator, type, icon_type);
    uint32_t n = e ? (e->size < room ? e->size : room) : 0;
    if (n) memcpy(out, e->bytes, n);
    pthread_mutex_unlock(&desktop_lock);
    return n;
}

static int16_t pb_dt_add_icon(uint32_t pb)
{
    int16_t err = desktop_ref(pb);
    if (err) return err;
    uint8_t icon_type = gr8(pb + 45);
    uint32_t size = icon_size(icon_type), buffer = gr32(pb + 32);
    if (!size || gr32(pb + 36) != size) return afpIconTypeError;
    if (!buffer) return paramErr;
    uint32_t creator = gr32(pb + 52), type = gr32(pb + 56);
    pthread_mutex_lock(&desktop_lock);
    struct icon_entry *e = find_icon(creator, type, icon_type);
    if (!e) {
        e = calloc(1, sizeof(*e));
        e->creator = creator;
        e->type = type;
        e->icon_type = icon_type;
        struct icon_entry **link = &icons;
        while (*link) link = &(*link)->next;
        *link = e;
    }
    free(e->bytes);
    e->bytes = malloc(size);
    memcpy(e->bytes, g2h(buffer), size);
    e->size = size;
    pthread_mutex_unlock(&desktop_lock);
    return noErr;
}

static int16_t pb_dt_get_icon(uint32_t pb)
{
    int16_t err = desktop_ref(pb);
    if (err) return err;
    pthread_mutex_lock(&desktop_lock);
    struct icon_entry *e = find_icon(gr32(pb + 52), gr32(pb + 56), gr8(pb + 45));
    if (e) {
        int32_t want = (int32_t)gr32(pb + 36);
        uint32_t copy = want <= 0 ? 0 : (uint32_t)want < e->size ? (uint32_t)want : e->size;
        if (copy && gr32(pb + 32)) memcpy(g2h(gr32(pb + 32)), e->bytes, copy);
        gw32(pb + 40, e->size);
    }
    pthread_mutex_unlock(&desktop_lock);
    return e ? noErr : afpItemNotFound;
}

static int16_t pb_dt_get_icon_info(uint32_t pb)
{
    int16_t err = desktop_ref(pb);
    if (err) return err;
    uint32_t creator = gr32(pb + 52);
    int16_t index = (int16_t)gr16(pb + 26);
    err = afpItemNotFound;
    pthread_mutex_lock(&desktop_lock);
    for (struct icon_entry *e = icons; e && index > 0; e = e->next) {
        if (e->creator != creator || --index) continue;
        gw8(pb + 45, e->icon_type);
        gw32(pb + 56, e->type);
        gw32(pb + 40, e->size);
        gw32(pb + 28, 0);
        err = noErr;
    }
    pthread_mutex_unlock(&desktop_lock);
    return err;
}

static void desktop_clear(void)
{
    pthread_mutex_lock(&desktop_lock);
    while (appls) {
        struct appl_entry *e = appls;
        appls = e->next;
        free(e);
    }
    while (icons) {
        struct icon_entry *e = icons;
        icons = e->next;
        free(e->bytes);
        free(e);
    }
    pthread_mutex_unlock(&desktop_lock);
}

static int16_t pb_dt_reset(uint32_t pb)
{
    int16_t err = desktop_ref(pb);
    if (!err) desktop_clear();
    return err;
}

static int16_t pb_dt_delete(uint32_t pb)
{
    if (!volume_named(gr32(pb + 18), (int16_t)gr16(pb + 22))) return nsvErr;
    desktop_clear();
    return noErr;
}

static int16_t pb_dt_get_info(uint32_t pb)
{
    int16_t volume = desktop_volume(pb);
    if (!volume) return rfNumErr;
    uint32_t count = 0;
    pthread_mutex_lock(&desktop_lock);
    for (struct appl_entry *e = appls; e; e = e->next) ++count;
    for (struct icon_entry *e = icons; e; e = e->next) ++count;
    pthread_mutex_unlock(&desktop_lock);
    gw16(pb + 22, (uint16_t)volume);
    gw32(pb + 48, S32_ROOT_ID);
    gw16(pb + 26, (uint16_t)(count > 0x7fff ? 0x7fff : count));
    gw32(pb + 64, 0);
    gw32(pb + 68, 0);
    return noErr;
}

static int16_t pb_not_implemented(uint32_t pb)
{
    (void)pb;
    return unimpErr;
}

static int16_t pb_no_error(uint32_t pb)
{
    (void)pb;
    return noErr;
}

PB_PAIR(PBFlushVol, pb_flush_vol)
PB_PAIR(PBHGetVol, pb_hget_vol)
PB_PAIR(PBHSetVol, pb_hset_vol)
PB_PAIR(PBHGetVolParms, pb_get_vol_parms)
PB_PAIR(PBSetVInfo, pb_set_vinfo)
PB_PAIR(PBAllocContig, pb_allocate)
PB_PAIR(PBCreateFileIDRef, pb_create_file_id_ref)
PB_PAIR(PBDeleteFileIDRef, pb_delete_file_id_ref)
PB_PAIR(PBResolveFileIDRef, pb_resolve_file_id_ref)
PB_PAIR(PBHOpenDeny, pb_hopen_deny)
PB_PAIR(PBHOpenRFDeny, pb_hopen_rf_deny)
PB_PAIR(PBLockRange, pb_lock_range)
PB_PAIR(PBUnlockRange, pb_unlock_range)
PB_PAIR(PBHGetDirAccess, pb_hget_dir_access)
PB_PAIR(PBHSetDirAccess, pb_hset_dir_access)
PB_PAIR(PBHMapID, pb_hmap_id)
PB_PAIR(PBHMapName, pb_hmap_name)
PB_PAIR(PBCatSearch, pb_cat_search)
PB_REFUSED(PBGetXCatInfo, pb_unsupported)
PB_PAIR(PBHCopyFile, pb_unsupported)
PB_REFUSED(PBHMoveRename, pb_unsupported)
PB_REFUSED(PBGetUGEntry, pb_unsupported)
PB_REFUSED(PBHGetLogInInfo, pb_not_implemented)
PB_REFUSED(PBShare, pb_unsupported)
PB_REFUSED(PBUnshare, pb_unsupported)
PB_REFUSED(PBGetForeignPrivs, pb_unsupported)
PB_REFUSED(PBSetForeignPrivs, pb_unsupported)
PB_PAIR(PBDTSetComment, pb_dt_set_comment)
PB_PAIR(PBDTGetComment, pb_dt_get_comment)
PB_PAIR(PBDTRemoveComment, pb_dt_remove_comment)
PB_PAIR(PBDTAddAPPL, pb_dt_add_appl)
PB_PAIR(PBDTGetAPPL, pb_dt_get_appl)
PB_PAIR(PBDTRemoveAPPL, pb_dt_remove_appl)
PB_PAIR(PBDTAddIcon, pb_dt_add_icon)
PB_PAIR(PBDTGetIcon, pb_dt_get_icon)
PB_PAIR(PBDTGetIconInfo, pb_dt_get_icon_info)
PB_PAIR(PBDTReset, pb_dt_reset)
PB_PAIR(PBDTDelete, pb_dt_delete)
PB_PAIR(PBDTGetInfo, pb_dt_get_info)
PB_PAIR(PBDTFlush, pb_no_error)

BRIDGE(b_PBUnmountVol) { pb_finish(c, pb_unmount_vol(A(c, 0))); }
BRIDGE(b_PBDTGetPath) { pb_finish(c, pb_dt_get_path(A(c, 0))); }
BRIDGE(b_PBDTOpenInform) { pb_finish(c, pb_dt_open_inform(A(c, 0))); }
BRIDGE(b_PBDTCloseDown) { pb_finish(c, noErr); }
BRIDGE(b_PBMountInfoUnsupported) { pb_finish(c, paramErr); }
BRIDGE(b_PBVolumeMount) { pb_finish(c, ioErr); }

static const struct bridge_def defs[] = {
    BFN("_FSMakeFSSpec", b_FSMakeFSSpec),
    BFN("_FSpMakeFSRef", b_FSpMakeFSRef),
    BFN("_FSMakeFSRef", b_FSMakeFSRef),
    BFN("_FSpGetFInfo", b_FSpGetFInfo),
    BFN("_FSpSetFInfo", b_FSpSetFInfo),
    BFN("_FSpCreate", b_FSpCreate),
    BFN("_FSpDirCreate", b_FSpDirCreate),
    BFN("_FSpDelete", b_FSpDelete),
    BFN("_FSpRename", b_FSpRename),
    BFN("_FSpCatMove", b_FSpCatMove),
    BFN("_FSpExchangeFiles", b_FSpExchangeFiles),
    BFN("_FSpSetFLock", b_FSpSetFLock),
    BFN("_FSpRstFLock", b_FSpRstFLock),
    BFN("_FSpOpenDF", b_FSpOpenDF),
    BFN("_FSpOpenRF", b_FSpOpenRF),
    BFN("_HCreate", b_HCreate),
    BFN("_HDelete", b_HDelete),
    BFN("_HRename", b_HRename),
    BFN("_DirCreate", b_DirCreate),
    BFN("_HGetFInfo", b_HGetFInfo),
    BFN("_HSetFInfo", b_HSetFInfo),
    BFN("_HSetFLock", b_HSetFLock),
    BFN("_HRstFLock", b_HRstFLock),
    BFN("_HOpenDF", b_HOpenDF),
    BFN("_HOpen", b_HOpenDF),
    BFN("_HOpenRF", b_HOpenRF),
    BFN("_HGetVol", b_HGetVol),
    BFN("_GetVol", b_GetVol),
    BFN("_HSetVol", b_HSetVol),
    BFN("_FindFolder", b_FindFolder),
    BFN("_NewIOCompletionUPP", b_NewIOCompletionUPP),
    BFN("_DisposeIOCompletionUPP", b_DisposeIOCompletionUPP),
    BFN("_InvokeIOCompletionUPP", b_InvokeIOCompletionUPP),
    BFN("_PBGetCatInfoSync", b_PBGetCatInfoSync),
    BFN("_PBGetCatInfoAsync", b_PBGetCatInfoAsync),
    BFN("_PBSetCatInfoSync", b_PBSetCatInfoSync),
    BFN("_PBSetCatInfoAsync", b_PBSetCatInfoAsync),
    BFN("_PBGetVInfoSync", b_PBGetVInfoSync),
    BFN("_PBGetVInfoAsync", b_PBGetVInfoAsync),
    BFN("_PBHGetVInfoSync", b_PBHGetVInfoSync),
    BFN("_PBHGetVInfoAsync", b_PBHGetVInfoAsync),
    BFN("_PBXGetVolInfoSync", b_PBXGetVolInfoSync),
    BFN("_PBXGetVolInfoAsync", b_PBXGetVolInfoAsync),
    BFN("_PBGetFCBInfoSync", b_PBGetFCBInfoSync),
    BFN("_PBGetFCBInfoAsync", b_PBGetFCBInfoAsync),
    BFN("_PBHOpenDFSync", b_PBHOpenDFSync),
    BFN("_PBHOpenDFAsync", b_PBHOpenDFAsync),
    BFN("_PBHOpenSync", b_PBHOpenSync),
    BFN("_PBHOpenAsync", b_PBHOpenAsync),
    BFN("_PBHOpenRFSync", b_PBHOpenRFSync),
    BFN("_PBHOpenRFAsync", b_PBHOpenRFAsync),
    BFN("_PBHCreateSync", b_PBHCreateSync),
    BFN("_PBHCreateAsync", b_PBHCreateAsync),
    BFN("_PBDirCreateSync", b_PBDirCreateSync),
    BFN("_PBDirCreateAsync", b_PBDirCreateAsync),
    BFN("_PBHDeleteSync", b_PBHDeleteSync),
    BFN("_PBHDeleteAsync", b_PBHDeleteAsync),
    BFN("_PBHRenameSync", b_PBHRenameSync),
    BFN("_PBHRenameAsync", b_PBHRenameAsync),
    BFN("_PBHGetFInfoSync", b_PBHGetFInfoSync),
    BFN("_PBHGetFInfoAsync", b_PBHGetFInfoAsync),
    BFN("_PBHSetFInfoSync", b_PBHSetFInfoSync),
    BFN("_PBHSetFInfoAsync", b_PBHSetFInfoAsync),
    BFN("_PBHSetFLockSync", b_PBHSetFLockSync),
    BFN("_PBHSetFLockAsync", b_PBHSetFLockAsync),
    BFN("_PBHRstFLockSync", b_PBHRstFLockSync),
    BFN("_PBHRstFLockAsync", b_PBHRstFLockAsync),
    BFN("_PBMakeFSSpecSync", b_PBMakeFSSpecSync),
    BFN("_PBMakeFSSpecAsync", b_PBMakeFSSpecAsync),
    BFN("_PBMakeFSRefSync", b_PBMakeFSRefSync),
    BFN("_PBMakeFSRefAsync", b_PBMakeFSRefAsync),
    BFN("_PBCatMoveSync", b_PBCatMoveSync),
    BFN("_PBCatMoveAsync", b_PBCatMoveAsync),
    BFN("_PBExchangeFilesSync", b_PBExchangeFilesSync),
    BFN("_PBExchangeFilesAsync", b_PBExchangeFilesAsync),
    BFN("_PBReadSync", b_PBReadSync),
    BFN("_PBReadAsync", b_PBReadAsync),
    BFN("_PBWriteSync", b_PBWriteSync),
    BFN("_PBWriteAsync", b_PBWriteAsync),
    BFN("_PBCloseSync", b_PBCloseSync),
    BFN("_PBCloseAsync", b_PBCloseAsync),
    BFN("_PBGetEOFSync", b_PBGetEOFSync),
    BFN("_PBGetEOFAsync", b_PBGetEOFAsync),
    BFN("_PBSetEOFSync", b_PBSetEOFSync),
    BFN("_PBSetEOFAsync", b_PBSetEOFAsync),
    BFN("_PBGetFPosSync", b_PBGetFPosSync),
    BFN("_PBGetFPosAsync", b_PBGetFPosAsync),
    BFN("_PBSetFPosSync", b_PBSetFPosSync),
    BFN("_PBSetFPosAsync", b_PBSetFPosAsync),
    BFN("_PBFlushFileSync", b_PBFlushFileSync),
    BFN("_PBFlushFileAsync", b_PBFlushFileAsync),
    BFN("_PBAllocateSync", b_PBAllocateSync),
    BFN("_PBAllocateAsync", b_PBAllocateAsync),
    BFN("_GetVRefNum", b_GetVRefNum),
    BFN("_FlushVol", b_FlushVol),
    BFN("_UnmountVol", b_UnmountVol),
    BFN("_Eject", b_UnmountVol),
    BFN("_AllocContig", b_AllocContig),
    BFN("_CatMove", b_CatMove),
    BFN("_PBFlushVolSync", b_PBFlushVolSync),
    BFN("_PBFlushVolAsync", b_PBFlushVolAsync),
    BFN("_PBHGetVolSync", b_PBHGetVolSync),
    BFN("_PBHGetVolAsync", b_PBHGetVolAsync),
    BFN("_PBHSetVolSync", b_PBHSetVolSync),
    BFN("_PBHSetVolAsync", b_PBHSetVolAsync),
    BFN("_PBHGetVolParmsSync", b_PBHGetVolParmsSync),
    BFN("_PBHGetVolParmsAsync", b_PBHGetVolParmsAsync),
    BFN("_PBSetVInfoSync", b_PBSetVInfoSync),
    BFN("_PBSetVInfoAsync", b_PBSetVInfoAsync),
    BFN("_PBAllocContigSync", b_PBAllocContigSync),
    BFN("_PBAllocContigAsync", b_PBAllocContigAsync),
    BFN("_PBCreateFileIDRefSync", b_PBCreateFileIDRefSync),
    BFN("_PBCreateFileIDRefAsync", b_PBCreateFileIDRefAsync),
    BFN("_PBDeleteFileIDRefSync", b_PBDeleteFileIDRefSync),
    BFN("_PBDeleteFileIDRefAsync", b_PBDeleteFileIDRefAsync),
    BFN("_PBResolveFileIDRefSync", b_PBResolveFileIDRefSync),
    BFN("_PBResolveFileIDRefAsync", b_PBResolveFileIDRefAsync),
    BFN("_PBHOpenDenySync", b_PBHOpenDenySync),
    BFN("_PBHOpenDenyAsync", b_PBHOpenDenyAsync),
    BFN("_PBHOpenRFDenySync", b_PBHOpenRFDenySync),
    BFN("_PBHOpenRFDenyAsync", b_PBHOpenRFDenyAsync),
    BFN("_PBLockRangeSync", b_PBLockRangeSync),
    BFN("_PBLockRangeAsync", b_PBLockRangeAsync),
    BFN("_PBUnlockRangeSync", b_PBUnlockRangeSync),
    BFN("_PBUnlockRangeAsync", b_PBUnlockRangeAsync),
    BFN("_PBHGetDirAccessSync", b_PBHGetDirAccessSync),
    BFN("_PBHGetDirAccessAsync", b_PBHGetDirAccessAsync),
    BFN("_PBHSetDirAccessSync", b_PBHSetDirAccessSync),
    BFN("_PBHSetDirAccessAsync", b_PBHSetDirAccessAsync),
    BFN("_PBHMapIDSync", b_PBHMapIDSync),
    BFN("_PBHMapIDAsync", b_PBHMapIDAsync),
    BFN("_PBHMapNameSync", b_PBHMapNameSync),
    BFN("_PBHMapNameAsync", b_PBHMapNameAsync),
    BFN("_PBCatSearchSync", b_PBCatSearchSync),
    BFN("_PBCatSearchAsync", b_PBCatSearchAsync),
    BFN("_PBGetXCatInfoSync", b_PBGetXCatInfoSync),
    BFN("_PBGetXCatInfoAsync", b_PBGetXCatInfoAsync),
    BFN("_PBHCopyFileSync", b_PBHCopyFileSync),
    BFN("_PBHCopyFileAsync", b_PBHCopyFileAsync),
    BFN("_PBHMoveRenameSync", b_PBHMoveRenameSync),
    BFN("_PBHMoveRenameAsync", b_PBHMoveRenameAsync),
    BFN("_PBGetUGEntrySync", b_PBGetUGEntrySync),
    BFN("_PBGetUGEntryAsync", b_PBGetUGEntryAsync),
    BFN("_PBHGetLogInInfoSync", b_PBHGetLogInInfoSync),
    BFN("_PBHGetLogInInfoAsync", b_PBHGetLogInInfoAsync),
    BFN("_PBShareSync", b_PBShareSync),
    BFN("_PBShareAsync", b_PBShareAsync),
    BFN("_PBUnshareSync", b_PBUnshareSync),
    BFN("_PBUnshareAsync", b_PBUnshareAsync),
    BFN("_PBGetForeignPrivsSync", b_PBGetForeignPrivsSync),
    BFN("_PBGetForeignPrivsAsync", b_PBGetForeignPrivsAsync),
    BFN("_PBSetForeignPrivsSync", b_PBSetForeignPrivsSync),
    BFN("_PBSetForeignPrivsAsync", b_PBSetForeignPrivsAsync),
    BFN("_PBDTSetCommentSync", b_PBDTSetCommentSync),
    BFN("_PBDTSetCommentAsync", b_PBDTSetCommentAsync),
    BFN("_PBDTGetCommentSync", b_PBDTGetCommentSync),
    BFN("_PBDTGetCommentAsync", b_PBDTGetCommentAsync),
    BFN("_PBDTRemoveCommentSync", b_PBDTRemoveCommentSync),
    BFN("_PBDTRemoveCommentAsync", b_PBDTRemoveCommentAsync),
    BFN("_PBDTAddAPPLSync", b_PBDTAddAPPLSync),
    BFN("_PBDTAddAPPLAsync", b_PBDTAddAPPLAsync),
    BFN("_PBDTGetAPPLSync", b_PBDTGetAPPLSync),
    BFN("_PBDTGetAPPLAsync", b_PBDTGetAPPLAsync),
    BFN("_PBDTRemoveAPPLSync", b_PBDTRemoveAPPLSync),
    BFN("_PBDTRemoveAPPLAsync", b_PBDTRemoveAPPLAsync),
    BFN("_PBDTAddIconSync", b_PBDTAddIconSync),
    BFN("_PBDTAddIconAsync", b_PBDTAddIconAsync),
    BFN("_PBDTGetIconSync", b_PBDTGetIconSync),
    BFN("_PBDTGetIconAsync", b_PBDTGetIconAsync),
    BFN("_PBDTGetIconInfoSync", b_PBDTGetIconInfoSync),
    BFN("_PBDTGetIconInfoAsync", b_PBDTGetIconInfoAsync),
    BFN("_PBDTResetSync", b_PBDTResetSync),
    BFN("_PBDTResetAsync", b_PBDTResetAsync),
    BFN("_PBDTDeleteSync", b_PBDTDeleteSync),
    BFN("_PBDTDeleteAsync", b_PBDTDeleteAsync),
    BFN("_PBDTGetInfoSync", b_PBDTGetInfoSync),
    BFN("_PBDTGetInfoAsync", b_PBDTGetInfoAsync),
    BFN("_PBDTFlushSync", b_PBDTFlushSync),
    BFN("_PBDTFlushAsync", b_PBDTFlushAsync),
    BFN("_PBUnmountVol", b_PBUnmountVol),
    BFN("_PBDTGetPath", b_PBDTGetPath),
    BFN("_PBDTOpenInform", b_PBDTOpenInform),
    BFN("_PBDTCloseDown", b_PBDTCloseDown),
    BFN("_PBGetVolMountInfoSize", b_PBMountInfoUnsupported),
    BFN("_PBGetVolMountInfo", b_PBMountInfoUnsupported),
    BFN("_PBVolumeMount", b_PBVolumeMount),
};

void bridge_carbon_fsspec_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
