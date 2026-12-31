#include "bridge.h"
#include "carbon_files.h"
#include "handles.h"
#include "shown_folder.h"
#include "../log.h"

#include <CoreFoundation/CoreFoundation.h>
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/fsgetpath.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>

enum {
    fnfErr = -43,
    paramErr = -50,
    nsvErr = -35,
    dirNFErr = -120,
    RECORD_MAGIC = 0x53333261,
    RECORD_HEADER = 160,
    FLAG_DIRECTORY = 1,
    FLAG_EXISTED = 2,
    kIsAlias = 0x8000,
};

static uint32_t session;
static pthread_once_t session_once = PTHREAD_ONCE_INIT;

static void session_init(void) { session = arc4random() | 1; }

static uint16_t be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint64_t be64(const uint8_t *p) { return (uint64_t)be32(p) << 32 | be32(p + 4); }
static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8), p[1] = (uint8_t)v; }
static void put32(uint8_t *p, uint32_t v) { put16(p, (uint16_t)(v >> 16)), put16(p + 2, (uint16_t)v); }
static void put64(uint8_t *p, uint64_t v) { put32(p, (uint32_t)(v >> 32)), put32(p + 4, (uint32_t)v); }

struct record {
    uint32_t user_type;
    uint16_t flags;
    uint32_t session, node, parent, type, creator;
    struct timespec created, volume_created;
    uint64_t fsid, inode;
    char path[PATH_MAX];
    char relative[PATH_MAX];
};

static void put_date(uint8_t *p, struct timespec t)
{
    uint8_t native[8];
    s32_utc_store(native, t);
    uint16_t high, fraction;
    uint32_t low;
    memcpy(&high, native, 2);
    memcpy(&low, native + 2, 4);
    memcpy(&fraction, native + 6, 2);
    put16(p, high);
    put32(p + 2, low);
    put16(p + 6, fraction);
}

static struct timespec get_date(const uint8_t *p)
{
    uint8_t native[8];
    uint16_t high = be16(p), fraction = be16(p + 6);
    uint32_t low = be32(p + 2);
    memcpy(native, &high, 2);
    memcpy(native + 2, &low, 4);
    memcpy(native + 6, &fraction, 2);
    return s32_utc_load(native);
}

static size_t components(const char *path, char parts[][256], size_t room)
{
    size_t n = 0;
    for (const char *p = path; *p && n < room;) {
        while (*p == '/') ++p;
        if (!*p) break;
        size_t k = 0;
        while (*p && *p != '/' && k < 255) parts[n][k++] = *p++;
        parts[n++][k] = 0;
        while (*p && *p != '/') ++p;
    }
    return n;
}

static void relative_path(const char *from, const char *target, char *out, size_t size)
{
    out[0] = 0;
    if (!from) return;
    char base[PATH_MAX];
    s32_parent_path(from, base, sizeof(base));
    static __thread char a[64][256], b[64][256];
    size_t na = components(base, a, 64), nb = components(target, b, 64), common = 0;
    while (common < na && common < nb && !strcmp(a[common], b[common])) ++common;
    size_t used = 0;
    for (size_t k = common; k < na && used < size; ++k) used += (size_t)snprintf(out + used, size - used, "../");
    for (size_t k = common; k < nb && used < size; ++k)
        used += (size_t)snprintf(out + used, size - used, "%s%s", b[k], k + 1 < nb ? "/" : "");
}

static const char *volume_root(const char *path)
{
    const char *root = s32_volume_path(s32_volume_of(path));
    return root ? root : "/";
}

static uint8_t *build(const char *path, int is_directory, const char *from, uint32_t user_type, uint32_t *size_out)
{
    pthread_once(&session_once, session_init);
    char clean[PATH_MAX], from_clean[PATH_MAX], relative[PATH_MAX];
    s32_canonical(path, clean, sizeof(clean));
    if (from) s32_canonical(from, from_clean, sizeof(from_clean));
    relative_path(from ? from_clean : NULL, clean, relative, sizeof(relative));
    struct stat st;
    int exists = stat(clean, &st) == 0;
    struct statfs fs;
    int have_fs = statfs(exists ? clean : "/", &fs) == 0;
    size_t path_length = strlen(clean), relative_length = strlen(relative);
    uint32_t size = (uint32_t)(RECORD_HEADER + 2 + path_length + 2 + relative_length);
    uint8_t *r = calloc(1, size);
    put32(r, user_type);
    put16(r + 4, (uint16_t)size);
    put32(r + 6, RECORD_MAGIC);
    put16(r + 10, 1);
    int directory = exists ? S_ISDIR(st.st_mode) : is_directory;
    put16(r + 12, (uint16_t)((directory ? FLAG_DIRECTORY : 0) | (exists ? FLAG_EXISTED : 0)));
    put32(r + 14, session);
    put32(r + 18, exists ? s32_node_id(clean) : 0);
    put32(r + 22, s32_parent_dir_id(clean));
    if (exists && !directory) {
        uint8_t finder[32];
        s32_finder_info_read(clean, finder);
        memcpy(r + 26, finder, 8);
    }
    struct timespec zero = {0, 0};
    put_date(r + 34, exists ? st.st_birthtimespec : zero);
    struct stat root;
    const char *volume = volume_root(clean);
    put_date(r + 42, stat(volume, &root) == 0 ? root.st_birthtimespec : zero);
    if (have_fs) {
        put32(r + 50, (uint32_t)fs.f_fsid.val[0]);
        put32(r + 54, (uint32_t)fs.f_fsid.val[1]);
    }
    put64(r + 58, exists ? (uint64_t)st.st_ino : 0);
    uint8_t name[S32_MAC_NAME_MAX + 1];
    s32_mac_name(volume, name);
    memcpy(r + 66, name, (size_t)(name[0] > 27 ? 27 : name[0]) + 1);
    r[66] = name[0] > 27 ? 27 : name[0];
    s32_mac_name(clean, name);
    memcpy(r + 94, name, (size_t)name[0] + 1);
    put16(r + RECORD_HEADER, (uint16_t)path_length);
    memcpy(r + RECORD_HEADER + 2, clean, path_length);
    put16(r + RECORD_HEADER + 2 + path_length, (uint16_t)relative_length);
    memcpy(r + RECORD_HEADER + 4 + path_length, relative, relative_length);
    *size_out = size;
    return r;
}

static int parse(const uint8_t *r, uint32_t available, struct record *out)
{
    memset(out, 0, sizeof(*out));
    if (available < RECORD_HEADER + 4 || be32(r + 6) != RECORD_MAGIC) return 0;
    uint32_t size = be16(r + 4);
    if (size > available || size < RECORD_HEADER + 4) return 0;
    out->user_type = be32(r);
    out->flags = be16(r + 12);
    out->session = be32(r + 14);
    out->node = be32(r + 18);
    out->parent = be32(r + 22);
    out->type = be32(r + 26);
    out->creator = be32(r + 30);
    out->created = get_date(r + 34);
    out->volume_created = get_date(r + 42);
    out->fsid = be64(r + 50);
    out->inode = be64(r + 58);
    uint32_t path_length = be16(r + RECORD_HEADER);
    if (RECORD_HEADER + 4 + path_length > size || path_length >= PATH_MAX) return 0;
    memcpy(out->path, r + RECORD_HEADER + 2, path_length);
    uint32_t relative_length = be16(r + RECORD_HEADER + 2 + path_length);
    if (RECORD_HEADER + 4 + path_length + relative_length > size || relative_length >= PATH_MAX) return 0;
    memcpy(out->relative, r + RECORD_HEADER + 4 + path_length, relative_length);
    return 1;
}

static int host_resolve_bookmark(CFDataRef bookmark, char *out, size_t size)
{
    if (!bookmark) return 0;
    Boolean stale = false;
    CFURLRef url = CFURLCreateByResolvingBookmarkData(NULL, bookmark, kCFURLBookmarkResolutionWithoutUIMask, NULL,
                                                      NULL, &stale, NULL);
    int ok = url && CFURLGetFileSystemRepresentation(url, true, (UInt8 *)out, (CFIndex)size);
    if (url) CFRelease(url);
    return ok;
}

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
static int foreign_resolve(const uint8_t *r, uint32_t size, char *out, size_t room)
{
    CFDataRef record = CFDataCreate(NULL, r, size);
    CFDataRef bookmark = record ? CFURLCreateBookmarkDataFromAliasRecord(NULL, record) : NULL;
    int ok = host_resolve_bookmark(bookmark, out, room);
    if (bookmark) CFRelease(bookmark);
    if (record) CFRelease(record);
    return ok;
}
#pragma clang diagnostic pop

static int exists(const char *path)
{
    struct stat st;
    return path && path[0] && s32_lstat(path, &st) == 0;
}

static void relative_candidate(const struct record *r, const char *from, char *candidate, size_t size)
{
    if (candidate[0] || !from || !r->relative[0]) return;
    char base[PATH_MAX], joined[PATH_MAX], clean[PATH_MAX];
    s32_parent_path(from, base, sizeof(base));
    s32_join(joined, sizeof(joined), base, r->relative);
    s32_canonical(joined, clean, sizeof(clean));
    if (exists(clean)) strlcpy(candidate, clean, size);
}

static int16_t resolve_ordered(const uint8_t *bytes, uint32_t size, const char *from, int relative_first, char *out,
                               size_t room, int *changed)
{
    struct record r;
    *changed = 0;
    if (!parse(bytes, size, &r)) return size >= 6 && foreign_resolve(bytes, size, out, room) ? noErr : paramErr;
    pthread_once(&session_once, session_init);
    const char *by_node = r.session == session && r.node ? s32_node_path(r.node) : NULL;
    char candidate[PATH_MAX] = "";
    if (relative_first) relative_candidate(&r, from, candidate, sizeof(candidate));
    if (!candidate[0] && exists(by_node)) strlcpy(candidate, by_node, sizeof(candidate));
    relative_candidate(&r, from, candidate, sizeof(candidate));
    if (!candidate[0] && exists(r.path)) strlcpy(candidate, r.path, sizeof(candidate));
    if (!candidate[0] && r.inode) {
        fsid_t fsid;
        fsid.val[0] = (int32_t)(r.fsid >> 32);
        fsid.val[1] = (int32_t)r.fsid;
        char found[PATH_MAX];
        if (fsgetpath(found, sizeof(found), &fsid, r.inode) > 0 && exists(found)) strlcpy(candidate, found, sizeof(candidate));
    }
    if (!candidate[0]) return fnfErr;
    struct stat st;
    *changed = strcmp(candidate, r.path) != 0 || (r.inode && stat(candidate, &st) == 0 && st.st_ino != r.inode);
    strlcpy(out, candidate, room);
    return noErr;
}

static int16_t resolve_bytes(const uint8_t *bytes, uint32_t size, const char *from, char *out, size_t room, int *changed)
{
    return resolve_ordered(bytes, size, from, 0, out, room, changed);
}

static void handle_replace(uint32_t handle, const uint8_t *record, uint32_t size)
{
    uint32_t old_block = gr32(handle), old_size = gr32(handle + 4);
    uint32_t old_record = old_block && old_size >= 6 ? be16(g2h(old_block) + 4) : old_size;
    uint32_t trailing = old_size > old_record ? old_size - old_record : 0;
    uint32_t block = gmalloc(size + trailing ? size + trailing : 1);
    if (!block) return;
    memcpy(g2h(block), record, size);
    if (trailing) memcpy(g2h(block + size), g2h(old_block + old_record), trailing);
    gw32(handle, block);
    gw32(handle + 4, size + trailing);
    gfree(old_block);
}

static int16_t resolve_handle(uint32_t alias, const char *from, char *out, size_t room, int *changed)
{
    *changed = 0;
    if (!alias || !gr32(alias)) return paramErr;
    uint32_t size = gr32(alias + 4);
    uint8_t *bytes = malloc(size ? size : 1);
    memcpy(bytes, g2h(gr32(alias)), size);
    int16_t err = resolve_bytes(bytes, size, from, out, room, changed);
    struct record r;
    if (!err && *changed && parse(bytes, size, &r)) {
        uint32_t fresh_size;
        uint8_t *fresh = build(out, r.flags & FLAG_DIRECTORY, NULL, r.user_type, &fresh_size);
        if (r.relative[0] && from) {
            free(fresh);
            fresh = build(out, r.flags & FLAG_DIRECTORY, from, r.user_type, &fresh_size);
        }
        handle_replace(alias, fresh, fresh_size);
        free(fresh);
    }
    free(bytes);
    return err;
}

static int16_t alias_to(const char *path, int is_directory, const char *from, uint32_t out, int missing_too)
{
    if (!out) return paramErr;
    struct stat st;
    if ((!missing_too && stat(path, &st) != 0) || (from && stat(from, &st) != 0)) {
        gw32(out, 0);
        return fnfErr;
    }
    uint32_t size;
    uint8_t *record = build(path, is_directory, from, 0, &size);
    uint32_t handle = s32_handle_from_bytes(record, size);
    free(record);
    gw32(out, handle);
    return handle ? noErr : -108;
}

static int16_t new_alias(const char *path, int is_directory, const char *from, uint32_t out)
{
    return alias_to(path, is_directory, from, out, 0);
}

static int16_t spec_target(uint32_t spec, char *path, size_t size)
{
    int16_t err = s32_spec_path(spec, path, size);
    return err == fnfErr ? noErr : err;
}

BRIDGE(b_FSNewAlias)
{
    const char *from = A(c, 0) ? s32_fsref_path(A(c, 0)) : NULL;
    const char *target = s32_fsref_path(A(c, 1));
    R32(c, target ? (uint32_t)(int32_t)new_alias(target, 0, from, A(c, 2)) : (uint32_t)S32_ERR_BAD_FSREF);
}

BRIDGE(b_FSNewAliasMinimal)
{
    const char *target = s32_fsref_path(A(c, 0));
    R32(c, target ? (uint32_t)(int32_t)new_alias(target, 0, NULL, A(c, 1)) : (uint32_t)S32_ERR_BAD_FSREF);
}

static int16_t unicode_target(uint32_t parent_ref, uint32_t length, uint32_t characters, char *out, size_t size)
{
    const char *parent = s32_fsref_path(parent_ref);
    if (!parent) return (int16_t)S32_ERR_BAD_FSREF;
    UniChar *buffer = malloc((length ? length : 1) * sizeof(UniChar));
    for (uint32_t k = 0; k < length; ++k) {
        buffer[k] = characters ? gr16(characters + 2 * k) : 0;
        if (buffer[k] == '/') buffer[k] = ':';
    }
    CFStringRef s = CFStringCreateWithCharacters(NULL, buffer, (CFIndex)length);
    free(buffer);
    char name[PATH_MAX];
    int ok = s && CFStringGetFileSystemRepresentation(s, name, sizeof(name));
    if (s) CFRelease(s);
    if (!ok) return paramErr;
    if (name[0]) s32_join(out, size, parent, name);
    else strlcpy(out, parent, size);
    return noErr;
}

static void new_alias_unicode(struct gcall *c, const char *from, unsigned first)
{
    char path[PATH_MAX];
    int16_t err = unicode_target(A(c, first), A(c, first + 1), A(c, first + 2), path, sizeof(path));
    if (err) {
        R32(c, (uint32_t)(int32_t)err);
        return;
    }
    uint32_t directory_flag = A(c, first + 4);
    struct stat st;
    int found = stat(path, &st) == 0;
    int is_directory = found ? S_ISDIR(st.st_mode) : directory_flag && gr8(directory_flag);
    err = alias_to(path, is_directory, from, A(c, first + 3), 1);
    if (!err && found && directory_flag) gw8(directory_flag, (uint8_t)is_directory);
    R32(c, (uint32_t)(int32_t)(err ? err : found ? noErr : fnfErr));
}

BRIDGE(b_FSNewAliasMinimalUnicode) { new_alias_unicode(c, NULL, 0); }

BRIDGE(b_FSNewAliasUnicode)
{
    new_alias_unicode(c, A(c, 0) ? s32_fsref_path(A(c, 0)) : NULL, 1);
}

BRIDGE(b_FSNewAliasFromPath)
{
    const char *from = AS(c, 0), *target = AS(c, 1);
    if (!target) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    struct stat st;
    int found = stat(target, &st) == 0;
    uint32_t directory_flag = A(c, 4);
    int is_directory = found ? S_ISDIR(st.st_mode) : directory_flag && gr8(directory_flag);
    int16_t err = alias_to(target, is_directory, from, A(c, 3), 1);
    if (!err && found && directory_flag) gw8(directory_flag, (uint8_t)is_directory);
    R32(c, (uint32_t)(int32_t)(err ? err : found ? noErr : fnfErr));
}

static void new_alias_spec(struct gcall *c, uint32_t from_spec, uint32_t target_spec, uint32_t out)
{
    char from[PATH_MAX], target[PATH_MAX];
    int16_t err = s32_spec_path(target_spec, target, sizeof(target));
    if (!err && from_spec) err = s32_spec_path(from_spec, from, sizeof(from));
    if (out) gw32(out, 0);
    if (!err) err = new_alias(target, 0, from_spec ? from : NULL, out);
    R32(c, (uint32_t)(int32_t)err);
}

BRIDGE(b_NewAlias) { new_alias_spec(c, A(c, 0), A(c, 1), A(c, 2)); }
BRIDGE(b_NewAliasMinimal) { new_alias_spec(c, 0, A(c, 0), A(c, 1)); }

BRIDGE(b_NewAliasMinimalFromFullPath)
{
    int16_t length = (int16_t)A(c, 0);
    if (length < 0 || length > 255 || (length && !A(c, 1))) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    uint8_t name[256];
    name[0] = (uint8_t)length;
    if (length) memcpy(name + 1, g2h(A(c, 1)), (size_t)length);
    if (!memchr(name + 1, ':', name[0])) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    char path[PATH_MAX];
    int16_t err = s32_resolve(S32_VOLUME_REFNUM, 0, name, path, sizeof(path));
    if (err == fnfErr) err = noErr;
    if (!err) err = new_alias(path, length && name[length] == ':', NULL, A(c, 4));
    R32(c, (uint32_t)(int32_t)err);
}

static void resolve_to_ref(struct gcall *c, const char *from, uint32_t alias, uint32_t target, uint32_t changed_out)
{
    char path[PATH_MAX];
    int changed = 0;
    int16_t err = resolve_handle(alias, from, path, sizeof(path), &changed);
    if (!err) s32_fsref_store(target, path);
    if (changed_out) gw8(changed_out, (uint8_t)(!err && changed));
    R32(c, (uint32_t)(int32_t)err);
}

BRIDGE(b_FSResolveAlias)
{
    resolve_to_ref(c, A(c, 0) ? s32_fsref_path(A(c, 0)) : NULL, A(c, 1), A(c, 2), A(c, 3));
}

BRIDGE(b_FSFollowFinderAlias)
{
    resolve_to_ref(c, A(c, 0) ? s32_fsref_path(A(c, 0)) : NULL, A(c, 1), A(c, 3), A(c, 4));
}

BRIDGE(b_ResolveAlias)
{
    char from[PATH_MAX], path[PATH_MAX];
    int have_from = A(c, 0) && s32_spec_path(A(c, 0), from, sizeof(from)) == noErr;
    int changed = 0;
    int16_t err = resolve_handle(A(c, 1), have_from ? from : NULL, path, sizeof(path), &changed);
    if (!err) {
        char clean[PATH_MAX];
        s32_canonical(path, clean, sizeof(clean));
        s32_spec_store(A(c, 2), clean);
    }
    if (A(c, 3)) gw8(A(c, 3), (uint8_t)(!err && changed));
    R32(c, (uint32_t)(int32_t)err);
}

static void update_alias(struct gcall *c, const char *from, const char *target, uint32_t alias, uint32_t changed_out)
{
    if (!target || !alias || !gr32(alias)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    uint32_t old_size = gr32(alias + 4);
    const uint8_t *old = g2h(gr32(alias));
    uint32_t user_type = old_size >= 4 ? be32(old) : 0;
    uint32_t size;
    uint8_t *record = build(target, 0, from, user_type, &size);
    handle_replace(alias, record, size);
    free(record);
    if (changed_out) gw8(changed_out, 1);
    R32(c, noErr);
}

BRIDGE(b_FSUpdateAlias)
{
    update_alias(c, A(c, 0) ? s32_fsref_path(A(c, 0)) : NULL, s32_fsref_path(A(c, 1)), A(c, 2), A(c, 3));
}

BRIDGE(b_UpdateAlias)
{
    char from[PATH_MAX], target[PATH_MAX];
    int have_from = A(c, 0) && s32_spec_path(A(c, 0), from, sizeof(from)) == noErr;
    int16_t err = spec_target(A(c, 1), target, sizeof(target));
    if (err) {
        R32(c, (uint32_t)(int32_t)err);
        return;
    }
    update_alias(c, have_from ? from : NULL, target, A(c, 2), A(c, 3));
}

static void native_date(uint8_t *at, struct timespec t)
{
    s32_utc_store(at, t);
}

BRIDGE(b_FSCopyAliasInfo)
{
    uint32_t alias = A(c, 0);
    struct record r;
    if (!alias || !gr32(alias) || !parse(g2h(gr32(alias)), gr32(alias + 4), &r)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    s32_unicode_name_store(A(c, 1), r.path);
    char clean[PATH_MAX];
    s32_canonical(r.path, clean, sizeof(clean));
    const char *volume = volume_root(clean);
    s32_unicode_name_store(A(c, 2), volume);
    if (A(c, 3)) {
        CFStringRef path = CFStringCreateWithFileSystemRepresentation(NULL, r.path);
        gw32(A(c, 3), path ? s32_cf_to_guest(path) : 0);
    }
    int existed = (r.flags & FLAG_EXISTED) != 0;
    uint32_t which = 0x01 | 0x08 | 0x10 | 0x20 | 0x40 | (existed ? 0x02 : 0) | (r.type || r.creator ? 0x04 : 0);
    if (A(c, 4)) gw32(A(c, 4), which);
    if (A(c, 5)) {
        uint8_t *p = g2h(A(c, 5));
        memset(p, 0, 42);
        native_date(p, r.volume_created);
        native_date(p + 8, r.created);
        memcpy(p + 16, &r.type, 4);
        memcpy(p + 20, &r.creator, 4);
        pthread_once(&session_once, session_init);
        uint32_t parent = r.session == session ? r.parent : s32_parent_dir_id(clean);
        uint32_t node = r.session == session && r.node ? r.node : existed ? s32_node_id(clean) : 0;
        memcpy(p + 24, &parent, 4);
        memcpy(p + 28, &node, 4);
        uint16_t signature = 0x482B;
        memcpy(p + 34, &signature, 2);
        p[36] = !strcmp(volume, "/");
        p[40] = (r.flags & FLAG_DIRECTORY) != 0;
    }
    R32(c, noErr);
}

BRIDGE(b_GetAliasInfo)
{
    uint32_t alias = A(c, 0), out = A(c, 2);
    int16_t index = (int16_t)A(c, 1);
    struct record r;
    if (!out || !alias || !gr32(alias) || !parse(g2h(gr32(alias)), gr32(alias + 4), &r)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    uint8_t name[S32_MAC_NAME_MAX + 1] = {0};
    if (index == -1) {
        s32_mac_name(volume_root(r.path), name);
    } else if (index >= 0) {
        char path[PATH_MAX], parent[PATH_MAX];
        strlcpy(path, r.path, sizeof(path));
        for (int k = 0; k < index && !s32_is_volume_root(path); ++k) {
            s32_parent_path(path, parent, sizeof(parent));
            strlcpy(path, parent, sizeof(path));
        }
        if (!s32_is_volume_root(path) || index == 0) s32_mac_name(path, name);
    }
    memcpy(g2h(out), name, (size_t)name[0] + 1);
    R32(c, noErr);
}

static int is_alias_file(const char *path, int *directory)
{
    struct stat st;
    if (s32_lstat(path, &st) != 0) return -1;
    if (S_ISLNK(st.st_mode)) return 1;
    *directory = S_ISDIR(st.st_mode);
    if (*directory) return 0;
    uint8_t finder[32];
    s32_finder_info_read(path, finder);
    return (be16(finder + 8) & kIsAlias) != 0;
}

BRIDGE(b_FSIsAliasFile)
{
    const char *path = s32_fsref_path(A(c, 0));
    int directory = 0, alias = path ? is_alias_file(path, &directory) : -1;
    if (alias < 0) {
        if (A(c, 1)) gw8(A(c, 1), 0);
        if (A(c, 2)) gw8(A(c, 2), 0);
        R32(c, path ? (uint32_t)fnfErr : (uint32_t)S32_ERR_BAD_FSREF);
        return;
    }
    if (A(c, 1)) gw8(A(c, 1), (uint8_t)alias);
    if (A(c, 2)) gw8(A(c, 2), (uint8_t)directory);
    R32(c, noErr);
}

uint8_t *s32_alias_record(const char *path, const char *from, uint32_t *size)
{
    return build(path, 0, from, 0, size);
}

int s32_alias_record_target(const uint8_t *bytes, uint32_t size, const char *from, char *out, size_t room)
{
    int changed;
    if (!resolve_bytes(bytes, size, from, out, room, &changed)) return 1;
    struct record *r = malloc(sizeof(*r));
    int known = parse(bytes, size, r) && r->path[0];
    if (known) strlcpy(out, r->path, room);
    free(r);
    return known;
}

int s32_alias_file_target(const char *path, char *out, size_t size, int *is_directory)
{
    uint8_t *bytes;
    uint32_t length;
    int changed;
    int16_t err = fnfErr;
    if (s32_resource_read(path, 1, 'alis', 0, &bytes, &length)) {
        err = resolve_bytes(bytes, length, path, out, size, &changed);
        free(bytes);
    }
    if (err) {
        CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, (CFIndex)strlen(path), false);
        CFDataRef bookmark = url ? CFURLCreateBookmarkDataFromFile(NULL, url, NULL) : NULL;
        if (host_resolve_bookmark(bookmark, out, size)) err = noErr;
        if (bookmark) CFRelease(bookmark);
        if (url) CFRelease(url);
    }
    struct stat st;
    if (!err && stat(out, &st) == 0) *is_directory = S_ISDIR(st.st_mode);
    else if (!err) err = fnfErr;
    return err;
}

static int16_t resolve_file(char *path, size_t size, int chains, int *directory, int *aliased)
{
    *aliased = 0;
    for (int depth = 0; depth < 10; ++depth) {
        int alias = is_alias_file(path, directory);
        if (alias < 0) return fnfErr;
        if (!alias) return noErr;
        char target[PATH_MAX];
        struct stat st;
        int16_t err = noErr;
        if (s32_lstat(path, &st) == 0 && S_ISLNK(st.st_mode)) {
            if (!realpath(path, target) || stat(target, &st) != 0) return fnfErr;
            *directory = S_ISDIR(st.st_mode);
        } else {
            err = (int16_t)s32_alias_file_target(path, target, sizeof(target), directory);
        }
        if (err) return err;
        s32_canonical(target, path, size);
        *aliased = 1;
        if (!chains) return noErr;
    }
    return fnfErr;
}

static void resolve_alias_file_ref(struct gcall *c)
{
    const char *found = s32_fsref_path(A(c, 0));
    if (!found) {
        R32(c, (uint32_t)S32_ERR_BAD_FSREF);
        return;
    }
    char path[PATH_MAX];
    strlcpy(path, found, sizeof(path));
    int directory = 0, aliased = 0;
    int16_t err = resolve_file(path, sizeof(path), (uint8_t)A(c, 1) != 0, &directory, &aliased);
    if (!err && aliased) s32_fsref_store(A(c, 0), path);
    if (A(c, 2)) gw8(A(c, 2), !err && directory);
    if (A(c, 3)) gw8(A(c, 3), !err && aliased);
    R32(c, (uint32_t)(int32_t)err);
}

BRIDGE(b_FSResolveAliasFile) { resolve_alias_file_ref(c); }
BRIDGE(b_FSResolveAliasFileWithMountFlags) { resolve_alias_file_ref(c); }

static void resolve_alias_file_spec(struct gcall *c)
{
    char path[PATH_MAX];
    int16_t err = s32_spec_path(A(c, 0), path, sizeof(path));
    int directory = 0, aliased = 0;
    if (!err) {
        err = resolve_file(path, sizeof(path), (uint8_t)A(c, 1) != 0, &directory, &aliased);
        uint8_t *bytes;
        uint32_t length;
        if (err && s32_resource_read(path, 1, 'alis', 0, &bytes, &length)) {
            char target[PATH_MAX];
            aliased = s32_alias_record_target(bytes, length, path, target, sizeof(target));
            if (aliased) strlcpy(path, target, sizeof(path));
            free(bytes);
        }
        if (aliased) s32_spec_store(A(c, 0), path);
        if (A(c, 2)) gw8(A(c, 2), !err && directory);
        if (A(c, 3)) gw8(A(c, 3), !err && aliased);
    }
    R32(c, (uint32_t)(int32_t)err);
}

BRIDGE(b_ResolveAliasFile) { resolve_alias_file_spec(c); }
BRIDGE(b_ResolveAliasFileWithMountFlags) { resolve_alias_file_spec(c); }

enum { kARMSearch = 0x100, kARMSearchMore = 0x200, kARMSearchRelFirst = 0x400 };

static int filter_rejects(uint32_t filter, uint32_t data, const char *path, int by_ref)
{
    if (!filter) return 0;
    uint32_t scratch = gcalloc(1, 108 + 64 + 80 + 4);
    if (!scratch) return 0;
    uint32_t pb = scratch, name = scratch + 108, ref = scratch + 172, quit = scratch + 252;
    uint32_t args[3] = {pb, quit, data};
    if (by_ref) {
        s32_fsref_store(ref, path);
        args[0] = ref;
    } else {
        struct stat st;
        gw16(pb + 22, (uint16_t)s32_volume_of(path));
        if (stat(path, &st) == 0 || s32_lstat(path, &st) == 0) s32_fill_cat_info(pb, path, &st);
        uint8_t mac[S32_MAC_NAME_MAX + 1];
        s32_mac_name(path, mac);
        memcpy(g2h(name), mac, (size_t)mac[0] + 1);
        gw32(pb + 18, name);
    }
    int rejected = (uint8_t)cpu_call(filter, args, 3) != 0;
    gfree(scratch);
    return rejected;
}

static int16_t match_alias(const char *from, uint32_t rules, uint32_t alias, uint32_t count, uint32_t list,
                           uint32_t needs_update, uint32_t filter, uint32_t data, int refs, int bulk)
{
    if (!(rules & (kARMSearch | kARMSearchMore | kARMSearchRelFirst)) || !alias || !gr32(alias) || !count ||
        (int16_t)gr16(count) < 1 || !list)
        return paramErr;
    uint32_t size = gr32(alias + 4);
    uint8_t *bytes = malloc(size ? size : 1);
    memcpy(bytes, g2h(gr32(alias)), size);
    char path[PATH_MAX];
    int changed = 0;
    int16_t err = resolve_ordered(bytes, size, from, (rules & kARMSearchRelFirst) != 0, path, sizeof(path), &changed);
    free(bytes);
    char clean[PATH_MAX];
    if (!err) s32_canonical(path, clean, sizeof(clean));
    int rejected = !err && filter_rejects(filter, data, clean, bulk);
    if (rejected) err = fnfErr;
    if (err) {
        gw16(count, rejected ? 1 : 0);
        if (needs_update) gw8(needs_update, 0);
        return err;
    }
    if (refs) s32_fsref_store(list, clean);
    else s32_spec_store(list, clean);
    gw16(count, 1);
    if (needs_update) gw8(needs_update, (uint8_t)changed);
    return noErr;
}

static void match_spec(struct gcall *c)
{
    char from[PATH_MAX];
    int have_from = A(c, 0) && s32_spec_path(A(c, 0), from, sizeof(from)) == noErr;
    R32(c, (uint32_t)(int32_t)match_alias(have_from ? from : NULL, A(c, 1), A(c, 2), A(c, 3), A(c, 4), A(c, 5), A(c, 6),
                                          A(c, 7), 0, 0));
}

static void match_ref(struct gcall *c, int bulk)
{
    const char *from = A(c, 0) ? s32_fsref_path(A(c, 0)) : NULL;
    R32(c, (uint32_t)(int32_t)match_alias(from, A(c, 1), A(c, 2), A(c, 3), A(c, 4), A(c, 5), A(c, 6), A(c, 7), 1, bulk));
}

BRIDGE(b_MatchAlias) { match_spec(c); }
BRIDGE(b_FSMatchAlias) { match_ref(c, 0); }
BRIDGE(b_FSMatchAliasBulk) { match_ref(c, 1); }

BRIDGE(b_FollowFinderAlias)
{
    char from[PATH_MAX], path[PATH_MAX];
    int have_from = A(c, 0) && s32_spec_path(A(c, 0), from, sizeof(from)) == noErr;
    int changed = 0;
    int16_t err = resolve_handle(A(c, 1), have_from ? from : NULL, path, sizeof(path), &changed);
    if (!err) {
        char clean[PATH_MAX];
        s32_canonical(path, clean, sizeof(clean));
        s32_spec_store(A(c, 3), clean);
    }
    if (A(c, 4)) gw8(A(c, 4), (uint8_t)(!err && changed));
    R32(c, (uint32_t)(int32_t)err);
}

BRIDGE(b_IsAliasFile)
{
    char path[PATH_MAX];
    int16_t err = s32_spec_path(A(c, 0), path, sizeof(path));
    int directory = 0, alias = err ? -1 : is_alias_file(path, &directory);
    if (A(c, 1)) gw8(A(c, 1), alias > 0);
    if (A(c, 2)) gw8(A(c, 2), (uint8_t)directory);
    R32(c, (uint32_t)(int32_t)(err ? err : alias < 0 ? fnfErr : noErr));
}

static uint32_t record_of(uint32_t alias)
{
    return alias && gr32(alias) && gr32(alias + 4) >= 6 ? gr32(alias) : 0;
}

BRIDGE(b_GetAliasSize)
{
    uint32_t r = record_of(A(c, 0));
    R32(c, r ? be16(g2h(r + 4)) : 0);
}

BRIDGE(b_GetAliasUserType)
{
    uint32_t r = record_of(A(c, 0));
    R32(c, r ? be32(g2h(r)) : 0);
}

BRIDGE(b_SetAliasUserType)
{
    uint32_t r = record_of(A(c, 0));
    if (r) put32(g2h(r), A(c, 1));
}

BRIDGE(b_GetAliasSizeFromPtr) { R32(c, A(c, 0) ? be16(g2h(A(c, 0) + 4)) : 0); }
BRIDGE(b_GetAliasUserTypeFromPtr) { R32(c, A(c, 0) ? be32(g2h(A(c, 0))) : 0); }

BRIDGE(b_SetAliasUserTypeWithPtr)
{
    if (A(c, 0)) put32(g2h(A(c, 0)), A(c, 1));
}

static const struct bridge_def defs[] = {
    BFN("_FSNewAlias", b_FSNewAlias),
    BFN("_FSNewAliasMinimal", b_FSNewAliasMinimal),
    BFN("_FSNewAliasMinimalUnicode", b_FSNewAliasMinimalUnicode),
    BFN("_FSNewAliasUnicode", b_FSNewAliasUnicode),
    BFN("_FSNewAliasFromPath", b_FSNewAliasFromPath),
    BFN("_NewAlias", b_NewAlias),
    BFN("_NewAliasMinimal", b_NewAliasMinimal),
    BFN("_NewAliasMinimalFromFullPath", b_NewAliasMinimalFromFullPath),
    BFN("_FSResolveAlias", b_FSResolveAlias),
    BFN("_FSResolveAliasWithMountFlags", b_FSResolveAlias),
    BFN("_FSFollowFinderAlias", b_FSFollowFinderAlias),
    BFN("_ResolveAlias", b_ResolveAlias),
    BFN("_ResolveAliasWithMountFlags", b_ResolveAlias),
    BFN("_FSUpdateAlias", b_FSUpdateAlias),
    BFN("_UpdateAlias", b_UpdateAlias),
    BFN("_FSCopyAliasInfo", b_FSCopyAliasInfo),
    BFN("_GetAliasInfo", b_GetAliasInfo),
    BFN("_FSIsAliasFile", b_FSIsAliasFile),
    BFN("_FSResolveAliasFile", b_FSResolveAliasFile),
    BFN("_FSResolveAliasFileWithMountFlags", b_FSResolveAliasFileWithMountFlags),
    BFN("_ResolveAliasFile", b_ResolveAliasFile),
    BFN("_ResolveAliasFileWithMountFlags", b_ResolveAliasFileWithMountFlags),
    BFN("_ResolveAliasFileWithMountFlagsNoUI", b_ResolveAliasFileWithMountFlags),
    BFN("_MatchAlias", b_MatchAlias),
    BFN("_MatchAliasNoUI", b_MatchAlias),
    BFN("_FSMatchAlias", b_FSMatchAlias),
    BFN("_FSMatchAliasNoUI", b_FSMatchAlias),
    BFN("_FSMatchAliasBulk", b_FSMatchAliasBulk),
    BFN("_FollowFinderAlias", b_FollowFinderAlias),
    BFN("_IsAliasFile", b_IsAliasFile),
    BFN("_NewAliasFilterUPP", bridge_upp_new),
    BFN("_DisposeAliasFilterUPP", bridge_upp_dispose),
    BFN("_InvokeAliasFilterUPP", bridge_upp_invoke3),
    BFN("_GetAliasSize", b_GetAliasSize),
    BFN("_GetAliasUserType", b_GetAliasUserType),
    BFN("_SetAliasUserType", b_SetAliasUserType),
    BFN("_GetAliasSizeFromPtr", b_GetAliasSizeFromPtr),
    BFN("_GetAliasUserTypeFromPtr", b_GetAliasUserTypeFromPtr),
    BFN("_SetAliasUserTypeWithPtr", b_SetAliasUserTypeWithPtr),
};

void bridge_carbon_aliases_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
