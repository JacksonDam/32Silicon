#include "bridge.h"
#include "directories.h"
#include "gabi.h"
#include "handles.h"
#include "shown_folder.h"
#include "../loader/loader.h"
#include "../log.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <copyfile.h>
#include <removefile.h>
#include <sys/acl.h>
#include <sys/event.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/time.h>
#include <sys/uio.h>
#include <unistd.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

enum { OLD_STATFS_SIZE = 272, G_KEVENT_SIZE = 20, G_DIRENT_NAME = 8, G_DIRENT64_NAME = 21 };

static int fail(struct gcall *c, int result)
{
    if (result < 0) guest_set_errno(errno);
    R32(c, (uint32_t)result);
    return result;
}

static void *H(struct gcall *c, unsigned i) { return handle_host(A(c, i)); }

static uint32_t guest_handle(void *host) { return host ? handle_for_opaque(host) : 0; }

static void handle_or_errno(struct gcall *c, void *host)
{
    if (!host) guest_set_errno(errno);
    R32(c, guest_handle(host));
}

BRIDGE(b_acl_init) { handle_or_errno(c, acl_init((int)A(c, 0))); }
BRIDGE(b_acl_dup) { handle_or_errno(c, acl_dup(H(c, 0))); }
BRIDGE(b_acl_from_text) { handle_or_errno(c, AS(c, 0) ? acl_from_text(AS(c, 0)) : NULL); }
BRIDGE(b_acl_get_fd) { handle_or_errno(c, acl_get_fd((int)A(c, 0))); }
BRIDGE(b_acl_get_fd_np) { handle_or_errno(c, acl_get_fd_np((int)A(c, 0), (acl_type_t)A(c, 1))); }
BRIDGE(b_acl_get_file) { handle_or_errno(c, acl_get_file(AS(c, 0), (acl_type_t)A(c, 1))); }
BRIDGE(b_acl_get_link_np) { handle_or_errno(c, acl_get_link_np(AS(c, 0), (acl_type_t)A(c, 1))); }
BRIDGE(b_acl_copy_int) { handle_or_errno(c, A(c, 0) ? acl_copy_int(AP(c, 0)) : NULL); }
BRIDGE(b_acl_copy_int_native) { handle_or_errno(c, A(c, 0) ? acl_copy_int_native(AP(c, 0)) : NULL); }

BRIDGE(b_acl_free)
{
    uint32_t object = A(c, 0);
    if (handle_is(object)) {
        void *host = handle_host(object);
        handle_drop(object);
        fail(c, acl_free(host));
        return;
    }
    if (object) gfree(object);
    R32(c, 0);
}

BRIDGE(b_acl_to_text)
{
    ssize_t length = 0;
    char *text = acl_to_text(H(c, 0), &length);
    if (!text) {
        guest_set_errno(errno);
        R32(c, 0);
        return;
    }
    if (A(c, 1)) gw32(A(c, 1), (uint32_t)length);
    uint32_t copy = gstrdup(text);
    acl_free(text);
    R32(c, copy);
}

BRIDGE(b_acl_size) { R32(c, (uint32_t)acl_size(H(c, 0))); }
BRIDGE(b_acl_copy_ext) { R32(c, (uint32_t)acl_copy_ext(AP(c, 0), H(c, 1), (ssize_t)(int32_t)A(c, 2))); }
BRIDGE(b_acl_copy_ext_native)
{
    R32(c, (uint32_t)acl_copy_ext_native(AP(c, 0), H(c, 1), (ssize_t)(int32_t)A(c, 2)));
}
BRIDGE(b_acl_valid) { fail(c, acl_valid(H(c, 0))); }
BRIDGE(b_acl_valid_fd_np) { fail(c, acl_valid_fd_np((int)A(c, 0), (acl_type_t)A(c, 1), H(c, 2))); }
BRIDGE(b_acl_valid_file_np) { fail(c, acl_valid_file_np(AS(c, 0), (acl_type_t)A(c, 1), H(c, 2))); }
BRIDGE(b_acl_set_fd) { fail(c, acl_set_fd((int)A(c, 0), H(c, 1))); }
BRIDGE(b_acl_set_fd_np) { fail(c, acl_set_fd_np((int)A(c, 0), H(c, 1), (acl_type_t)A(c, 2))); }
BRIDGE(b_acl_set_file) { fail(c, acl_set_file(AS(c, 0), (acl_type_t)A(c, 1), H(c, 2))); }
BRIDGE(b_acl_set_link_np) { fail(c, acl_set_link_np(AS(c, 0), (acl_type_t)A(c, 1), H(c, 2))); }
BRIDGE(b_acl_delete_def_file) { fail(c, acl_delete_def_file(AS(c, 0))); }
BRIDGE(b_acl_delete_entry) { fail(c, acl_delete_entry(H(c, 0), H(c, 1))); }
BRIDGE(b_acl_copy_entry) { fail(c, acl_copy_entry(H(c, 0), H(c, 1))); }

static void entry_out(struct gcall *c, int r, uint32_t out, void *host)
{
    if (!r && out) gw32(out, guest_handle(host));
    fail(c, r);
}

BRIDGE(b_acl_get_entry)
{
    acl_entry_t entry = NULL;
    int r = acl_get_entry(H(c, 0), (int)A(c, 1), &entry);
    entry_out(c, r, A(c, 2), entry);
}

static void create_entry(struct gcall *c, int indexed)
{
    if (!A(c, 0)) {
        guest_set_errno(EINVAL);
        R32(c, (uint32_t)-1);
        return;
    }
    acl_t acl = handle_host(gr32(A(c, 0)));
    acl_entry_t entry = NULL;
    int r = indexed ? acl_create_entry_np(&acl, &entry, (int)A(c, 2)) : acl_create_entry(&acl, &entry);
    if (!r) gw32(A(c, 0), guest_handle(acl));
    entry_out(c, r, A(c, 1), entry);
}

BRIDGE(b_acl_create_entry) { create_entry(c, 0); }
BRIDGE(b_acl_create_entry_np) { create_entry(c, 1); }

BRIDGE(b_acl_calc_mask)
{
    if (!A(c, 0)) {
        guest_set_errno(EINVAL);
        R32(c, (uint32_t)-1);
        return;
    }
    acl_t acl = handle_host(gr32(A(c, 0)));
    int r = acl_calc_mask(&acl);
    if (!r) gw32(A(c, 0), guest_handle(acl));
    fail(c, r);
}

BRIDGE(b_acl_get_permset)
{
    acl_permset_t set = NULL;
    int r = acl_get_permset(H(c, 0), &set);
    entry_out(c, r, A(c, 1), set);
}

BRIDGE(b_acl_get_permset_mask_np) { fail(c, acl_get_permset_mask_np(H(c, 0), AP(c, 1))); }
BRIDGE(b_acl_set_permset_mask_np) { fail(c, acl_set_permset_mask_np(H(c, 0), (acl_permset_mask_t)AQ(c, 1))); }

BRIDGE(b_acl_get_flagset_np)
{
    acl_flagset_t set = NULL;
    int r = acl_get_flagset_np(H(c, 0), &set);
    entry_out(c, r, A(c, 1), set);
}

BRIDGE(b_acl_set_permset) { fail(c, acl_set_permset(H(c, 0), H(c, 1))); }
BRIDGE(b_acl_set_flagset_np) { fail(c, acl_set_flagset_np(H(c, 0), H(c, 1))); }
BRIDGE(b_acl_add_perm) { fail(c, acl_add_perm(H(c, 0), (acl_perm_t)A(c, 1))); }
BRIDGE(b_acl_clear_perms) { fail(c, acl_clear_perms(H(c, 0))); }
BRIDGE(b_acl_delete_perm) { fail(c, acl_delete_perm(H(c, 0), (acl_perm_t)A(c, 1))); }
BRIDGE(b_acl_get_perm_np) { fail(c, acl_get_perm_np(H(c, 0), (acl_perm_t)A(c, 1))); }
BRIDGE(b_acl_add_flag_np) { fail(c, acl_add_flag_np(H(c, 0), (acl_flag_t)A(c, 1))); }
BRIDGE(b_acl_clear_flags_np) { fail(c, acl_clear_flags_np(H(c, 0))); }
BRIDGE(b_acl_delete_flag_np) { fail(c, acl_delete_flag_np(H(c, 0), (acl_flag_t)A(c, 1))); }
BRIDGE(b_acl_get_flag_np) { fail(c, acl_get_flag_np(H(c, 0), (acl_flag_t)A(c, 1))); }

BRIDGE(b_acl_get_tag_type)
{
    acl_tag_t tag = 0;
    int r = acl_get_tag_type(H(c, 0), &tag);
    if (!r && A(c, 1)) gw32(A(c, 1), (uint32_t)tag);
    fail(c, r);
}

BRIDGE(b_acl_set_tag_type) { fail(c, acl_set_tag_type(H(c, 0), (acl_tag_t)A(c, 1))); }

BRIDGE(b_acl_get_qualifier)
{
    void *q = acl_get_qualifier(H(c, 0));
    if (!q) {
        guest_set_errno(errno);
        R32(c, 0);
        return;
    }
    uint32_t copy = gmemdup(q, sizeof(guid_t));
    acl_free(q);
    R32(c, copy);
}

BRIDGE(b_acl_set_qualifier) { fail(c, acl_set_qualifier(H(c, 0), AP(c, 1))); }

struct raw_copy {
    void *filesec;
    uint32_t copy;
};

static struct raw_copy raw_copies[64];
static pthread_mutex_t raw_lock = PTHREAD_MUTEX_INITIALIZER;

static void forget_raw(void *filesec, uint32_t replacement)
{
    pthread_mutex_lock(&raw_lock);
    int slot = -1;
    for (int k = 0; k < 64; ++k) {
        if (raw_copies[k].filesec == filesec) {
            gfree(raw_copies[k].copy);
            raw_copies[k].filesec = NULL;
            raw_copies[k].copy = 0;
            slot = k;
        }
        if (slot < 0 && !raw_copies[k].filesec) slot = k;
    }
    if (replacement && slot >= 0) raw_copies[slot] = (struct raw_copy){filesec, replacement};
    pthread_mutex_unlock(&raw_lock);
}

BRIDGE(b_filesec_init) { handle_or_errno(c, filesec_init()); }
BRIDGE(b_filesec_dup) { handle_or_errno(c, filesec_dup(H(c, 0))); }

BRIDGE(b_filesec_free)
{
    void *host = H(c, 0);
    if (!host) return;
    forget_raw(host, 0);
    handle_drop(A(c, 0));
    filesec_free(host);
}

BRIDGE(b_filesec_get_property)
{
    filesec_t fs = H(c, 0);
    filesec_property_t property = (filesec_property_t)A(c, 1);
    uint32_t out = A(c, 2);
    int r;
    if (property == FILESEC_ACL) {
        acl_t acl = NULL;
        r = filesec_get_property(fs, property, &acl);
        if (!r && out) gw32(out, guest_handle(acl));
    } else if (property == FILESEC_ACL_ALLOCSIZE) {
        size_t size = 0;
        r = filesec_get_property(fs, property, &size);
        if (!r && out) gw32(out, (uint32_t)size);
    } else if (property == FILESEC_ACL_RAW) {
        void *raw = NULL;
        size_t size = 0;
        r = filesec_get_property(fs, property, &raw);
        if (!r) filesec_get_property(fs, FILESEC_ACL_ALLOCSIZE, &size);
        uint32_t copy = !r && raw && size ? gmemdup(raw, size) : 0;
        forget_raw(fs, copy);
        if (!r && out) gw32(out, copy);
    } else {
        r = filesec_get_property(fs, property, gp(out));
    }
    fail(c, r);
}

BRIDGE(b_filesec_set_property)
{
    filesec_t fs = H(c, 0);
    filesec_property_t property = (filesec_property_t)A(c, 1);
    uint32_t in = A(c, 2);
    int r;
    if (in <= 1) {
        r = filesec_set_property(fs, property, (const void *)(uintptr_t)in);
    } else if (property == FILESEC_ACL) {
        acl_t acl = handle_host(gr32(in));
        r = filesec_set_property(fs, property, &acl);
    } else if (property == FILESEC_ACL_ALLOCSIZE) {
        size_t size = gr32(in);
        r = filesec_set_property(fs, property, &size);
    } else if (property == FILESEC_ACL_RAW) {
        void *raw = gp(gr32(in));
        r = filesec_set_property(fs, property, &raw);
    } else {
        r = filesec_set_property(fs, property, g2h(in));
    }
    fail(c, r);
}

BRIDGE(b_filesec_query_property)
{
    int valid = 0;
    int r = filesec_query_property(H(c, 0), (filesec_property_t)A(c, 1), &valid);
    if (!r && A(c, 2)) gw32(A(c, 2), (uint32_t)valid);
    fail(c, r);
}

BRIDGE(b_filesec_unset_property) { fail(c, filesec_unset_property(H(c, 0), (filesec_property_t)A(c, 1))); }

static int with_filesec(struct gcall *c, unsigned index, filesec_t *out)
{
    *out = A(c, index) ? handle_host(A(c, index)) : NULL;
    if (A(c, index) && !*out) {
        guest_set_errno(EINVAL);
        R32(c, (uint32_t)-1);
        return 0;
    }
    return 1;
}

BRIDGE(b_chmodx_np)
{
    filesec_t fs;
    if (with_filesec(c, 1, &fs)) fail(c, chmodx_np(s32_system_file(AS(c, 0)), fs));
}
BRIDGE(b_fchmodx_np)
{
    filesec_t fs;
    if (with_filesec(c, 1, &fs)) fail(c, fchmodx_np((int)A(c, 0), fs));
}
BRIDGE(b_mkdirx_np)
{
    filesec_t fs;
    if (with_filesec(c, 1, &fs)) fail(c, mkdirx_np(s32_new_file(AS(c, 0)), fs));
}
BRIDGE(b_mkfifox_np)
{
    filesec_t fs;
    if (with_filesec(c, 1, &fs)) fail(c, mkfifox_np(AS(c, 0), fs));
}
BRIDGE(b_openx_np)
{
    filesec_t fs;
    if (with_filesec(c, 2, &fs)) fail(c, openx_np(((int)A(c, 1) & O_CREAT ? s32_new_file : s32_system_file)(AS(c, 0)), (int)A(c, 1), fs));
}
BRIDGE(b_umaskx_np)
{
    filesec_t fs;
    if (with_filesec(c, 0, &fs)) fail(c, umaskx_np(fs));
}

static void statx(struct gcall *c, int kind)
{
    filesec_t fs;
    if (!with_filesec(c, 2, &fs)) return;
    struct stat s;
    int r = !fs ? (kind == 2 ? fstat((int)A(c, 0), &s) : kind == 1 ? s32_lstat(s32_read_file(AS(c, 0)), &s)
                                                                 : stat(s32_read_file(AS(c, 0)), &s))
            : kind == 2 ? fstatx_np((int)A(c, 0), &s, fs)
            : kind == 1 ? lstatx_np(s32_read_file(AS(c, 0)), &s, fs)
                        : statx_np(s32_read_file(AS(c, 0)), &s, fs);
    if (!r) s32_stat_out(A(c, 1), &s, 0);
    fail(c, r);
}

BRIDGE(b_statx_np) { statx(c, 0); }
BRIDGE(b_lstatx_np) { statx(c, 1); }
BRIDGE(b_fstatx_np) { statx(c, 2); }

BRIDGE(b_statfs64) { fail(c, statfs(s32_system_file(AS(c, 0)), AP(c, 1))); }
BRIDGE(b_fstatfs64) { fail(c, fstatfs((int)A(c, 0), AP(c, 1))); }
BRIDGE(b_getfsstat64) { fail(c, getfsstat(AP(c, 0), (int)A(c, 1), (int)A(c, 2))); }

static void old_statfs(uint8_t *out, const struct statfs *s)
{
    memset(out, 0, OLD_STATFS_SIZE);
    uint64_t counts[5] = {s->f_blocks, s->f_bfree, s->f_bavail, s->f_files, s->f_ffree};
    uint64_t bsize = s->f_bsize;
    for (;;) {
        int fits = 1;
        for (int k = 0; k < 3; ++k) fits &= counts[k] <= INT32_MAX;
        if (fits) break;
        bsize *= 2;
        for (int k = 0; k < 3; ++k) counts[k] /= 2;
    }
    for (int k = 3; k < 5; ++k)
        if (counts[k] > INT32_MAX) counts[k] = INT32_MAX;
    uint32_t words[8] = {(uint32_t)bsize, (uint32_t)s->f_iosize, (uint32_t)counts[0], (uint32_t)counts[1],
                         (uint32_t)counts[2], (uint32_t)counts[3], (uint32_t)counts[4], 0};
    memcpy(out + 4, words, 28);
    memcpy(out + 32, &s->f_fsid, 8);
    memcpy(out + 40, &s->f_owner, 4);
    uint16_t type = (uint16_t)s->f_type;
    memcpy(out + 46, &type, 2);
    memcpy(out + 48, &s->f_flags, 4);
    strlcpy((char *)out + 60, s->f_fstypename, 15);
    strlcpy((char *)out + 75, s->f_mntonname, 90);
    strlcpy((char *)out + 165, s->f_mntfromname, 90);
}

BRIDGE(b_statfs)
{
    struct statfs fs;
    int r = fail(c, statfs(s32_system_file(AS(c, 0)), &fs));
    if (!r) old_statfs(AP(c, 1), &fs);
}

BRIDGE(b_fstatfs)
{
    struct statfs fs;
    int r = fail(c, fstatfs((int)A(c, 0), &fs));
    if (!r) old_statfs(AP(c, 1), &fs);
}

BRIDGE(b_getfsstat)
{
    uint32_t out = A(c, 0), capacity = A(c, 1) / OLD_STATFS_SIZE;
    int count = getfsstat(NULL, 0, MNT_NOWAIT);
    if (count < 0 || !out) {
        fail(c, count);
        return;
    }
    struct statfs *list = calloc((size_t)count + 1, sizeof(*list));
    int got = list ? getfsstat(list, (int)((size_t)(count + 1) * sizeof(*list)), (int)A(c, 2)) : -1;
    if (got > (int)capacity) got = (int)capacity;
    for (int k = 0; k < got; ++k) old_statfs(g2h(out + (uint32_t)k * OLD_STATFS_SIZE), &list[k]);
    free(list);
    fail(c, got);
}

static void guest_statvfs(uint32_t out, const struct statvfs *v)
{
    uint32_t words[11] = {(uint32_t)v->f_bsize, (uint32_t)v->f_frsize, v->f_blocks, v->f_bfree, v->f_bavail,
                          v->f_files, v->f_ffree, v->f_favail, (uint32_t)v->f_fsid, (uint32_t)v->f_flag,
                          (uint32_t)v->f_namemax};
    memcpy(g2h(out), words, sizeof(words));
}

BRIDGE(b_statvfs)
{
    struct statvfs v;
    int r = fail(c, statvfs(s32_system_file(AS(c, 0)), &v));
    if (!r) guest_statvfs(A(c, 1), &v);
}

BRIDGE(b_fstatvfs)
{
    struct statvfs v;
    int r = fail(c, fstatvfs((int)A(c, 0), &v));
    if (!r) guest_statvfs(A(c, 1), &v);
}

/* the state of a copy or a removal: the program's functions are asked through the host's */
struct work {
    void *host, *current;
    uint32_t guest, functions[8], text;
};

static struct work *work_at(uint32_t guest) { return guest ? (struct work *)(uintptr_t)gr64(guest) : NULL; }

static void work_begin(struct gcall *c, void *host)
{
    struct work *w = calloc(1, sizeof(*w));
    w->host = w->current = host;
    w->guest = gcalloc(1, 64);
    gw64(w->guest, (uintptr_t)w);
    R32(c, w->guest);
}

static void work_end(struct work *w)
{
    if (w->text) gfree(w->text);
    gfree(w->guest);
    free(w);
}

static int no_such_part(struct gcall *c)
{
    guest_set_errno(EINVAL);
    R32(c, (uint32_t)-1);
    return -1;
}

static int copying(int what, int stage, copyfile_state_t state, const char *from, const char *to, void *context)
{
    struct work *w = context;
    void *before = w->current;
    w->current = state;
    uint32_t args[] = {(uint32_t)what, (uint32_t)stage, w->guest, from ? gstrdup(from) : 0, to ? gstrdup(to) : 0, w->functions[COPYFILE_STATE_STATUS_CTX]};
    int result = (int)cpu_call(w->functions[COPYFILE_STATE_STATUS_CB], args, 6);
    if (args[3]) gfree(args[3]);
    if (args[4]) gfree(args[4]);
    w->current = before;
    return result;
}

BRIDGE(b_copyfile_state_alloc) { work_begin(c, copyfile_state_alloc()); }
BRIDGE(b_copyfile_state_free)
{
    struct work *w = work_at(A(c, 0));
    if (w) {
        copyfile_state_free(w->host);
        work_end(w);
    }
    R32(c, 0);
}
BRIDGE(b_copyfile_state_get)
{
    struct work *w = work_at(A(c, 0));
    uint32_t part = A(c, 1), out = A(c, 2);
    if (!w || !out) {
        no_such_part(c);
        return;
    }
    char *text = NULL;
    switch (part) {
    case COPYFILE_STATE_SRC_FD: case COPYFILE_STATE_DST_FD: case COPYFILE_STATE_COPIED:
        fail(c, copyfile_state_get(w->current, part, g2h(out)));
        return;
    case COPYFILE_STATE_SRC_FILENAME: case COPYFILE_STATE_DST_FILENAME:
        if (fail(c, copyfile_state_get(w->current, part, &text)) < 0) return;
        if (w->text) gfree(w->text);
        w->text = text ? gstrdup(text) : 0;
        gw32(out, w->text);
        return;
    case COPYFILE_STATE_STATUS_CB: case COPYFILE_STATE_STATUS_CTX:
        gw32(out, w->functions[part]);
        R32(c, 0);
        return;
    }
    no_such_part(c);
}
BRIDGE(b_copyfile_state_set)
{
    struct work *w = work_at(A(c, 0));
    uint32_t part = A(c, 1), value = A(c, 2);
    if (w && part >= COPYFILE_STATE_SRC_FD && part <= COPYFILE_STATE_DST_FILENAME) {
        fail(c, copyfile_state_set(w->current, part, gp(value)));
        return;
    }
    if (!w || (part != COPYFILE_STATE_STATUS_CB && part != COPYFILE_STATE_STATUS_CTX)) {
        no_such_part(c);
        return;
    }
    w->functions[part] = value;
    copyfile_state_set(w->host, COPYFILE_STATE_STATUS_CB, w->functions[COPYFILE_STATE_STATUS_CB] ? (const void *)copying : NULL);
    copyfile_state_set(w->host, COPYFILE_STATE_STATUS_CTX, w);
    R32(c, 0);
}
BRIDGE(b_copyfile)
{
    struct work *w = work_at(A(c, 2));
    fail(c, copyfile(s32_read_file(AS(c, 0)), s32_new_file(AS(c, 1)), w ? w->host : NULL, (copyfile_flags_t)A(c, 3)));
}
BRIDGE(b_fcopyfile)
{
    struct work *w = work_at(A(c, 2));
    fail(c, fcopyfile((int)A(c, 0), (int)A(c, 1), w ? w->host : NULL, (copyfile_flags_t)A(c, 3)));
}

static int asked(struct work *w, uint32_t part, const char *path)
{
    uint32_t text = path ? gstrdup(path) : 0;
    int result = (int)cpu_call(w->functions[part], (const uint32_t[]){w->guest, text, w->functions[part + 1]}, 3);
    if (text) gfree(text);
    return result;
}
static int confirming(removefile_state_t state, const char *path, void *w) { (void)state; return asked(w, REMOVEFILE_STATE_CONFIRM_CALLBACK, path); }
static int not_removed(removefile_state_t state, const char *path, void *w) { (void)state; return asked(w, REMOVEFILE_STATE_ERROR_CALLBACK, path); }
static int removed(removefile_state_t state, const char *path, void *w) { (void)state; return asked(w, REMOVEFILE_STATE_STATUS_CALLBACK, path); }

BRIDGE(b_removefile_state_alloc) { work_begin(c, removefile_state_alloc()); }
BRIDGE(b_removefile_state_free)
{
    struct work *w = work_at(A(c, 0));
    if (w) {
        removefile_state_free(w->host);
        work_end(w);
    }
    R32(c, 0);
}
BRIDGE(b_removefile_state_get)
{
    struct work *w = work_at(A(c, 0));
    uint32_t part = A(c, 1), out = A(c, 2);
    if (!w || !out || !part || part > REMOVEFILE_STATE_STATUS_CONTEXT) {
        no_such_part(c);
        return;
    }
    if (part == REMOVEFILE_STATE_ERRNO) {
        fail(c, removefile_state_get(w->host, part, g2h(out)));
        return;
    }
    gw32(out, w->functions[part]);
    R32(c, 0);
}
BRIDGE(b_removefile_state_set)
{
    static const struct { uint32_t part; removefile_callback_t function; } parts[] = {
        {REMOVEFILE_STATE_CONFIRM_CALLBACK, confirming}, {REMOVEFILE_STATE_ERROR_CALLBACK, not_removed}, {REMOVEFILE_STATE_STATUS_CALLBACK, removed}};
    struct work *w = work_at(A(c, 0));
    uint32_t part = A(c, 1);
    if (!w || !part || part == REMOVEFILE_STATE_ERRNO || part > REMOVEFILE_STATE_STATUS_CONTEXT) {
        no_such_part(c);
        return;
    }
    w->functions[part] = A(c, 2);
    for (unsigned k = 0; k < 3; ++k) {
        if (parts[k].part != part) continue;
        removefile_state_set(w->host, part, A(c, 2) ? (const void *)parts[k].function : NULL);
        removefile_state_set(w->host, part + 1, w);
    }
    R32(c, 0);
}
BRIDGE(b_removefile_cancel)
{
    struct work *w = work_at(A(c, 0));
    if (w) fail(c, removefile_cancel(w->host));
    else no_such_part(c);
}
BRIDGE(b_removefile)
{
    struct work *w = work_at(A(c, 1));
    fail(c, removefile(AS(c, 0), w ? w->host : NULL, (removefile_flags_t)A(c, 2)));
}

BRIDGE(b_getmntinfo)
{
    static uint32_t buffer;
    static int capacity;
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&lock);
    struct statfs *list = NULL;
    int count = getmntinfo(&list, (int)A(c, 1));
    if (count < 0) {
        guest_set_errno(errno);
        pthread_mutex_unlock(&lock);
        R32(c, 0);
        return;
    }
    if (count > capacity) {
        if (buffer) gfree(buffer);
        buffer = gmalloc((size_t)count * OLD_STATFS_SIZE);
        capacity = buffer ? count : 0;
    }
    if (count > capacity) count = capacity;
    for (int k = 0; k < count; ++k) old_statfs(g2h(buffer + (uint32_t)k * OLD_STATFS_SIZE), &list[k]);
    if (A(c, 0)) gw32(A(c, 0), buffer);
    pthread_mutex_unlock(&lock);
    R32(c, (uint32_t)count);
}

static struct timeval *times_in(uint32_t address, struct timeval t[2])
{
    if (!address) return NULL;
    for (int k = 0; k < 2; ++k) {
        struct g_timeval g;
        memcpy(&g, g2h(address + 8 * (uint32_t)k), sizeof(g));
        t[k].tv_sec = g.tv_sec;
        t[k].tv_usec = g.tv_usec;
    }
    return t;
}

BRIDGE(b_utimes)
{
    struct timeval t[2];
    fail(c, utimes(s32_system_file(AS(c, 0)), times_in(A(c, 1), t)));
}
static const struct timespec *moments_in(uint32_t address, struct timespec t[2])
{
    if (!address) return NULL;
    for (int k = 0; k < 2; ++k) {
        struct g_timespec g;
        memcpy(&g, g2h(address + 8 * (uint32_t)k), sizeof(g));
        t[k].tv_sec = g.tv_sec;
        t[k].tv_nsec = g.tv_nsec;
    }
    return t;
}

BRIDGE(b_utimensat)
{
    struct timespec t[2];
    fail(c, utimensat((int)A(c, 0), AS(c, 1), moments_in(A(c, 2), t), (int)A(c, 3)));
}
BRIDGE(b_futimens)
{
    struct timespec t[2];
    fail(c, futimens((int)A(c, 0), moments_in(A(c, 1), t)));
}
BRIDGE(b_lutimes)
{
    struct timeval t[2];
    fail(c, lutimes(s32_system_file(AS(c, 0)), times_in(A(c, 1), t)));
}
BRIDGE(b_futimes)
{
    struct timeval t[2];
    fail(c, futimes((int)A(c, 0), times_in(A(c, 1), t)));
}

struct dir_stream {
    int fd;
    struct s32_dir *dir;
    long index;
};

static struct dir_stream streams[64];
static pthread_mutex_t streams_lock = PTHREAD_MUTEX_INITIALIZER;

BRIDGE(b_getdirentries)
{
    int fd = (int)A(c, 0);
    uint32_t buffer = A(c, 1), size = A(c, 2);
    pthread_mutex_lock(&streams_lock);
    struct dir_stream *s = NULL;
    for (int k = 0; k < 64 && !s; ++k)
        if (streams[k].dir && streams[k].fd == fd) s = &streams[k];
    if (s && fcntl(fd, F_GETFD) < 0) {
        s32_closedir(s->dir);
        s->dir = NULL;
        s = NULL;
    }
    if (!s) {
        int copy = dup(fd);
        struct s32_dir *dir = copy >= 0 ? s32_fdopendir(copy) : NULL;
        if (!dir) {
            if (copy >= 0) close(copy);
            pthread_mutex_unlock(&streams_lock);
            guest_set_errno(errno ? errno : EBADF);
            R32(c, (uint32_t)-1);
            return;
        }
        for (int k = 0; k < 64 && !s; ++k)
            if (!streams[k].dir) s = &streams[k];
        if (!s) {
            s32_closedir(dir);
            pthread_mutex_unlock(&streams_lock);
            guest_set_errno(EMFILE);
            R32(c, (uint32_t)-1);
            return;
        }
        *s = (struct dir_stream){fd, dir, 0};
        s32_rewinddir(dir);
    }
    if (A(c, 3)) gw32(A(c, 3), (uint32_t)s->index);
    uint32_t used = 0;
    for (;;) {
        long position = s32_telldir(s->dir);
        const struct dirent *e = s32_readdir(s->dir);
        if (!e) break;
        uint32_t length = (8 + e->d_namlen + 1 + 3) & ~3u;
        if (e->d_namlen > 255 || used + length > size) {
            s32_seekdir(s->dir, position);
            break;
        }
        uint32_t at = buffer + used;
        gw32(at, (uint32_t)e->d_ino);
        gw16(at + 4, (uint16_t)length);
        gw8(at + 6, e->d_type);
        gw8(at + 7, (uint8_t)e->d_namlen);
        memset(g2h(at + 8), 0, length - 8);
        memcpy(g2h(at + 8), e->d_name, e->d_namlen);
        used += length;
        ++s->index;
    }
    pthread_mutex_unlock(&streams_lock);
    R32(c, used);
}

/* Only d_reclen bytes are written: a caller's buffer need not hold more. */
void s32_fill_dirent(uint32_t at, const struct dirent *e, int wide)
{
    if (wide) {
        struct g_dirent64 *g = g2h(at);
        uint32_t head = offsetof(struct g_dirent64, d_name), length = e->d_namlen < 1023 ? e->d_namlen : 1023;
        uint32_t record = (uint32_t)(sizeof(*g) - sizeof(g->d_name) + length + 1 + 3) & ~3u;
        g->d_ino = e->d_ino;
        g->d_seekoff = e->d_seekoff;
        g->d_reclen = (uint16_t)record;
        g->d_namlen = (uint16_t)length;
        g->d_type = e->d_type;
        memcpy(g->d_name, e->d_name, length);
        memset(g->d_name + length, 0, record - head - length);
    } else {
        struct g_dirent *g = g2h(at);
        uint32_t head = offsetof(struct g_dirent, d_name), length = e->d_namlen < 255 ? e->d_namlen : 255;
        uint32_t record = (uint32_t)(sizeof(*g) - sizeof(g->d_name) + length + 1 + 3) & ~3u;
        g->d_ino = (uint32_t)e->d_ino;
        g->d_reclen = (uint16_t)record;
        g->d_type = e->d_type;
        g->d_namlen = (uint8_t)length;
        memcpy(g->d_name, e->d_name, length);
        memset(g->d_name + length, 0, record - head - length);
    }
}

static void readdir_r_common(struct gcall *c, int wide)
{
    struct s32_dir *dir = s32_dir_host(A(c, 0));
    if (!dir) {
        R32(c, EBADF);
        return;
    }
    errno = 0;
    const struct dirent *e = s32_readdir(dir);
    if (!e) {
        if (A(c, 2)) gw32(A(c, 2), 0);
        R32(c, (uint32_t)errno);
        return;
    }
    s32_fill_dirent(A(c, 1), e, wide);
    if (A(c, 2)) gw32(A(c, 2), A(c, 1));
    R32(c, 0);
}

BRIDGE(b_readdir_r) { readdir_r_common(c, 0); }
BRIDGE(b_readdir_r64) { readdir_r_common(c, 1); }

BRIDGE(b_telldir)
{
    struct s32_dir *dir = s32_dir_host(A(c, 0));
    R32(c, dir ? (uint32_t)s32_telldir(dir) : (uint32_t)-1);
}

BRIDGE(b_seekdir)
{
    struct s32_dir *dir = s32_dir_host(A(c, 0));
    if (dir) s32_seekdir(dir, (long)(int32_t)A(c, 1));
}

BRIDGE(b_opendir2)
{
    struct s32_dir *dir = AS(c, 0) ? s32_opendir(s32_system_file(AS(c, 0))) : NULL;
    if (!dir) {
        guest_set_errno(errno ? errno : ENOENT);
        R32(c, 0);
        return;
    }
    uint32_t guest = s32_dir_adopt(dir);
    if (!guest) guest_set_errno(errno);
    R32(c, guest);
}

struct sorter {
    uint32_t function;
    uint32_t block;
};

static int call_compare(const struct sorter *s, uint32_t a, uint32_t b)
{
    if (s->block) {
        uint32_t args[3] = {s->block, a, b};
        return (int)(uint32_t)cpu_call(gr32(s->block + 12), args, 3);
    }
    uint32_t args[2] = {a, b};
    return (int)(uint32_t)cpu_call(s->function, args, 2);
}

static int call_select(const struct sorter *s, uint32_t entry)
{
    if (s->block) {
        uint32_t args[2] = {s->block, entry};
        return (int)(uint32_t)cpu_call(gr32(s->block + 12), args, 2);
    }
    return (int)(uint32_t)cpu_call(s->function, &entry, 1);
}

static void scan(struct gcall *c, int wide, int blocks)
{
    struct s32_dir *dir = AS(c, 0) ? s32_opendir(s32_system_file(AS(c, 0))) : NULL;
    if (!dir) {
        guest_set_errno(errno ? errno : ENOENT);
        R32(c, (uint32_t)-1);
        return;
    }
    struct sorter select = {blocks ? 0 : A(c, 2), blocks ? A(c, 2) : 0};
    struct sorter compare = {blocks ? 0 : A(c, 3), blocks ? A(c, 3) : 0};
    uint32_t record = wide ? sizeof(struct g_dirent64) : sizeof(struct g_dirent);
    uint32_t capacity = 32, count = 0;
    uint32_t list = gmalloc(capacity * 4);
    for (const struct dirent *e; (e = s32_readdir(dir));) {
        uint32_t entry = gmalloc(record);
        s32_fill_dirent(entry, e, wide);
        if ((select.function || select.block) && !call_select(&select, entry)) {
            gfree(entry);
            continue;
        }
        if (count == capacity) {
            capacity *= 2;
            list = grealloc(list, capacity * 4);
        }
        gw32(list + 4 * count++, entry);
    }
    s32_closedir(dir);
    if (compare.function || compare.block) {
        for (uint32_t k = 1; k < count; ++k) {
            uint32_t item = gr32(list + 4 * k), j = k;
            while (j > 0) {
                uint32_t scratch_a = list + 4 * (j - 1), scratch_b = gmalloc(4);
                gw32(scratch_b, item);
                int order = call_compare(&compare, scratch_a, scratch_b);
                gfree(scratch_b);
                if (order <= 0) break;
                gw32(list + 4 * j, gr32(list + 4 * (j - 1)));
                --j;
            }
            gw32(list + 4 * j, item);
        }
    }
    if (A(c, 1)) gw32(A(c, 1), list);
    R32(c, count);
}

BRIDGE(b_scandir) { scan(c, 0, 0); }
BRIDGE(b_scandir64) { scan(c, 1, 0); }
BRIDGE(b_scandir_b) { scan(c, 0, 1); }
BRIDGE(b_scandir_b64) { scan(c, 1, 1); }

static void alpha(struct gcall *c, uint32_t name_offset)
{
    uint32_t a = gr32(A(c, 0)), b = gr32(A(c, 1));
    R32(c, (uint32_t)strcoll(g2h(a + name_offset), g2h(b + name_offset)));
}

BRIDGE(b_alphasort) { alpha(c, G_DIRENT_NAME); }
BRIDGE(b_alphasort64) { alpha(c, G_DIRENT64_NAME); }

BRIDGE(b_mount)
{
    struct stat st;
    guest_set_errno(AS(c, 1) && stat(AS(c, 1), &st) != 0 ? errno : EPERM);
    R32(c, (uint32_t)-1);
}

BRIDGE(b_privileged) { guest_set_errno(EPERM); R32(c, (uint32_t)-1); }

BRIDGE(b_exchangedata) { fail(c, exchangedata(s32_system_file(AS(c, 0)), s32_system_file(AS(c, 1)), A(c, 2))); }
BRIDGE(b_fsctl) { fail(c, fsctl(AS(c, 0), A(c, 1), AP(c, 2), A(c, 3))); }
BRIDGE(b_ffsctl) { fail(c, ffsctl((int)A(c, 0), A(c, 1), AP(c, 2), A(c, 3))); }

static struct iovec *host_iovecs(uint32_t vector, int count)
{
    if (count <= 0 || !vector) return NULL;
    struct iovec *v = calloc((size_t)count, sizeof(*v));
    for (int k = 0; k < count; ++k) {
        v[k].iov_base = gp(gr32(vector + 8 * (uint32_t)k));
        v[k].iov_len = gr32(vector + 8 * (uint32_t)k + 4);
    }
    return v;
}

BRIDGE(b_sendfile)
{
    off_t length = A(c, 4) ? (off_t)gr64(A(c, 4)) : 0;
    struct sf_hdtr hdtr, *ph = NULL;
    uint32_t g = A(c, 5);
    if (g) {
        hdtr.hdr_cnt = (int)gr32(g + 4);
        hdtr.trl_cnt = (int)gr32(g + 12);
        hdtr.headers = host_iovecs(gr32(g), hdtr.hdr_cnt);
        hdtr.trailers = host_iovecs(gr32(g + 8), hdtr.trl_cnt);
        ph = &hdtr;
    }
    int r = sendfile((int)A(c, 0), (int)A(c, 1), (off_t)AQ(c, 2), &length, ph, (int)A(c, 6));
    int saved = errno;
    if (A(c, 4)) gw64(A(c, 4), (uint64_t)length);
    if (ph) {
        free(hdtr.headers);
        free(hdtr.trailers);
    }
    errno = saved;
    fail(c, r);
}

static void *host_pages(uint32_t address, uint32_t size, size_t *length)
{
    size_t page = gmem_host_page();
    uintptr_t start = (uintptr_t)g2h(address) & ~(uintptr_t)(page - 1);
    uintptr_t end = ((uintptr_t)g2h(address) + size + page - 1) & ~(uintptr_t)(page - 1);
    *length = end - start;
    return (void *)start;
}

static int guest_mapped(uint32_t address, uint32_t size)
{
    return (uint64_t)address + size <= UINT64_C(0x100000000) && (!size || gmem_is_mapped(address, size));
}

BRIDGE(b_mlock)
{
    if (!guest_mapped(A(c, 0), A(c, 1))) {
        guest_set_errno(ENOMEM);
        R32(c, (uint32_t)-1);
        return;
    }
    size_t length;
    void *host = host_pages(A(c, 0), A(c, 1), &length);
    fail(c, mlock(host, length));
}

BRIDGE(b_munlock)
{
    if (!guest_mapped(A(c, 0), A(c, 1))) {
        guest_set_errno(ENOMEM);
        R32(c, (uint32_t)-1);
        return;
    }
    size_t length;
    void *host = host_pages(A(c, 0), A(c, 1), &length);
    fail(c, munlock(host, length));
}

BRIDGE(b_mlockall) { guest_set_errno(EAGAIN); R32(c, (uint32_t)-1); }
BRIDGE(b_munlockall) { fail(c, munlockall()); }

BRIDGE(b_minherit)
{
    if (!guest_mapped(A(c, 0), A(c, 1))) {
        guest_set_errno(EINVAL);
        R32(c, (uint32_t)-1);
        return;
    }
    size_t length;
    void *host = host_pages(A(c, 0), A(c, 1), &length);
    if (gmem_share_hook) gmem_share_hook();
    fail(c, minherit(host, length, (int)A(c, 2)));
}

BRIDGE(b_mincore)
{
    uint32_t address = A(c, 0), size = A(c, 1), out = A(c, 2);
    if (address & (GMEM_PAGE - 1)) {
        guest_set_errno(EINVAL);
        R32(c, (uint32_t)-1);
        return;
    }
    if (!guest_mapped(address, size)) {
        guest_set_errno(ENOMEM);
        R32(c, (uint32_t)-1);
        return;
    }
    size_t host_page = gmem_host_page();
    for (uint32_t k = 0; k < (size + GMEM_PAGE - 1) / GMEM_PAGE; ++k) {
        uintptr_t p = (uintptr_t)g2h(address + k * GMEM_PAGE) & ~(uintptr_t)(host_page - 1);
        char v = 0;
        if (mincore((void *)p, host_page, &v) != 0) v = 0;
        gw8(out + k, (uint8_t)v);
    }
    R32(c, 0);
}

enum { BREAK_SIZE = 4 << 20 };

static uint32_t break_base, break_now;
static pthread_mutex_t break_lock = PTHREAD_MUTEX_INITIALIZER;

static int break_ready(void)
{
    if (!break_base) {
        break_base = gmem_map(0, BREAK_SIZE, GPROT_RW, 0);
        break_now = break_base;
    }
    return break_base != 0;
}

BRIDGE(b_sbrk)
{
    pthread_mutex_lock(&break_lock);
    int32_t increment = (int32_t)A(c, 0);
    uint32_t old = 0;
    if (break_ready()) {
        int64_t next = (int64_t)break_now + increment;
        if (next >= break_base && next <= (int64_t)break_base + BREAK_SIZE) {
            old = break_now;
            break_now = (uint32_t)next;
        }
    }
    pthread_mutex_unlock(&break_lock);
    if (!old) {
        guest_set_errno(ENOMEM);
        R32(c, (uint32_t)-1);
        return;
    }
    R32(c, old);
}

BRIDGE(b_brk)
{
    guest_set_errno(ENOMEM);
    R32(c, (uint32_t)-1);
}

static void kevent_in(struct kevent *h, uint32_t g)
{
    h->ident = gr32(g);
    h->filter = (int16_t)gr16(g + 4);
    h->flags = gr16(g + 6);
    h->fflags = gr32(g + 8);
    h->data = (intptr_t)(int32_t)gr32(g + 12);
    h->udata = (void *)(uintptr_t)gr32(g + 16);
}

static void kevent_out(uint32_t g, const struct kevent *h)
{
    gw32(g, (uint32_t)h->ident);
    gw16(g + 4, (uint16_t)h->filter);
    gw16(g + 6, h->flags & EV_ERROR ? EV_ERROR : h->flags);
    gw32(g + 8, h->fflags);
    int64_t data = h->data;
    gw32(g + 12, (uint32_t)(data > INT32_MAX ? INT32_MAX : data < INT32_MIN ? INT32_MIN : data));
    gw32(g + 16, (uint32_t)(uintptr_t)h->udata);
}

static struct timespec *timeout_in(uint32_t g, struct timespec *t)
{
    if (!g) return NULL;
    t->tv_sec = (int32_t)gr32(g);
    t->tv_nsec = (int32_t)gr32(g + 4);
    return t;
}

BRIDGE(b_kqueue) { fail(c, kqueue()); }

BRIDGE(b_kevent)
{
    int changes = (int)A(c, 2), events = (int)A(c, 4);
    if (changes < 0 || events < 0) {
        guest_set_errno(EINVAL);
        R32(c, (uint32_t)-1);
        return;
    }
    struct kevent *in = changes ? calloc((size_t)changes, sizeof(*in)) : NULL;
    struct kevent *out = events ? calloc((size_t)events, sizeof(*out)) : NULL;
    for (int k = 0; k < changes; ++k) kevent_in(&in[k], A(c, 1) + G_KEVENT_SIZE * (uint32_t)k);
    struct timespec t;
    int point = bridge_cancel_point_begin();
    int r = kevent((int)A(c, 0), in, changes, out, events, timeout_in(A(c, 5), &t));
    bridge_cancel_point_end(point);
    int saved = errno;
    for (int k = 0; k < r; ++k) kevent_out(A(c, 3) + G_KEVENT_SIZE * (uint32_t)k, &out[k]);
    free(in);
    free(out);
    errno = saved;
    fail(c, r);
}

_Static_assert(sizeof(struct kevent64_s) == 48, "kevent64_s has the same layout on i386");

BRIDGE(b_kevent64)
{
    struct timespec t;
    int point = bridge_cancel_point_begin();
    int r = kevent64((int)A(c, 0), AP(c, 1), (int)A(c, 2), AP(c, 3), (int)A(c, 4), A(c, 5), timeout_in(A(c, 6), &t));
    bridge_cancel_point_end(point);
    fail(c, r);
}

BRIDGE(b_devname)
{
    static __thread uint32_t buffer;
    if (!buffer) buffer = gcalloc(1, 256);
    const char *name = devname((dev_t)A(c, 0), (mode_t)A(c, 1));
    if (!name) {
        R32(c, 0);
        return;
    }
    strlcpy(g2h(buffer), name, 256);
    R32(c, buffer);
}

BRIDGE(b_devname_r)
{
    char *r = A(c, 2) ? devname_r((dev_t)A(c, 0), (mode_t)A(c, 1), AP(c, 2), (int)A(c, 3)) : NULL;
    R32(c, r ? h2g(r) : 0);
}

BRIDGE(b_fflagstostr)
{
    char *text = fflagstostr(A(c, 0));
    if (!text) {
        guest_set_errno(errno);
        R32(c, 0);
        return;
    }
    uint32_t copy = gstrdup(text);
    free(text);
    R32(c, copy);
}

BRIDGE(b_strtofflags)
{
    if (!A(c, 0)) {
        R32(c, (uint32_t)-1);
        return;
    }
    char *text = gp(gr32(A(c, 0)));
    unsigned long set = 0, clear = 0;
    int r = text ? strtofflags(&text, &set, &clear) : -1;
    gw32(A(c, 0), text ? h2g(text) : 0);
    if (A(c, 1)) gw32(A(c, 1), (uint32_t)set);
    if (A(c, 2)) gw32(A(c, 2), (uint32_t)clear);
    R32(c, (uint32_t)r);
}

BRIDGE(b_getbsize)
{
    static uint32_t buffer;
    if (!buffer) buffer = gcalloc(1, 32);
    int header = 0;
    long size = 0;
    char *text = getbsize(&header, &size);
    strlcpy(g2h(buffer), text ? text : "", 32);
    if (A(c, 0)) gw32(A(c, 0), (uint32_t)header);
    if (A(c, 1)) gw32(A(c, 1), (uint32_t)size);
    R32(c, buffer);
}

BRIDGE(b_setmode)
{
    void *set = AS(c, 0) ? setmode(AS(c, 0)) : NULL;
    if (!set) {
        guest_set_errno(errno ? errno : EINVAL);
        R32(c, 0);
        return;
    }
    const uint8_t *p = set;
    uint32_t n = 0;
    while (p[4 * n]) ++n;
    uint32_t copy = gmemdup(set, 4 * (n + 1));
    free(set);
    R32(c, copy);
}

BRIDGE(b_getmode) { R32(c, A(c, 0) ? getmode(AP(c, 0), (mode_t)A(c, 1)) : (mode_t)A(c, 1)); }

static const struct bridge_def defs[] = {
    BFN("_acl_init", b_acl_init),
    BFN("_acl_dup", b_acl_dup),
    BFN("_acl_free", b_acl_free),
    BFN("_acl_from_text", b_acl_from_text),
    BFN("_acl_to_text", b_acl_to_text),
    BFN("_acl_size", b_acl_size),
    BFN("_acl_copy_ext", b_acl_copy_ext),
    BFN("_acl_copy_ext_native", b_acl_copy_ext_native),
    BFN("_acl_copy_int", b_acl_copy_int),
    BFN("_acl_copy_int_native", b_acl_copy_int_native),
    BFN("_acl_valid", b_acl_valid),
    BFN("_acl_valid_fd_np", b_acl_valid_fd_np),
    BFN("_acl_valid_file_np", b_acl_valid_file_np),
    BFN("_acl_get_fd", b_acl_get_fd),
    BFN("_acl_get_fd_np", b_acl_get_fd_np),
    BFN("_acl_get_file", b_acl_get_file),
    BFN("_acl_get_link_np", b_acl_get_link_np),
    BFN("_acl_set_fd", b_acl_set_fd),
    BFN("_acl_set_fd_np", b_acl_set_fd_np),
    BFN("_acl_set_file", b_acl_set_file),
    BFN("_acl_set_link_np", b_acl_set_link_np),
    BFN("_acl_delete_def_file", b_acl_delete_def_file),
    BFN("_acl_get_entry", b_acl_get_entry),
    BFN("_acl_create_entry", b_acl_create_entry),
    BFN("_acl_create_entry_np", b_acl_create_entry_np),
    BFN("_acl_delete_entry", b_acl_delete_entry),
    BFN("_acl_copy_entry", b_acl_copy_entry),
    BFN("_acl_calc_mask", b_acl_calc_mask),
    BFN("_acl_get_permset", b_acl_get_permset),
    BFN("_acl_get_permset_mask_np", b_acl_get_permset_mask_np),
    BFN("_acl_set_permset_mask_np", b_acl_set_permset_mask_np),
    BFN("_acl_set_permset", b_acl_set_permset),
    BFN("_acl_add_perm", b_acl_add_perm),
    BFN("_acl_clear_perms", b_acl_clear_perms),
    BFN("_acl_delete_perm", b_acl_delete_perm),
    BFN("_acl_get_perm_np", b_acl_get_perm_np),
    BFN("_acl_get_flagset_np", b_acl_get_flagset_np),
    BFN("_acl_set_flagset_np", b_acl_set_flagset_np),
    BFN("_acl_add_flag_np", b_acl_add_flag_np),
    BFN("_acl_clear_flags_np", b_acl_clear_flags_np),
    BFN("_acl_delete_flag_np", b_acl_delete_flag_np),
    BFN("_acl_get_flag_np", b_acl_get_flag_np),
    BFN("_acl_get_tag_type", b_acl_get_tag_type),
    BFN("_acl_set_tag_type", b_acl_set_tag_type),
    BFN("_acl_get_qualifier", b_acl_get_qualifier),
    BFN("_acl_set_qualifier", b_acl_set_qualifier),
    BFN("_filesec_init", b_filesec_init),
    BFN("_filesec_dup", b_filesec_dup),
    BFN("_filesec_free", b_filesec_free),
    BFN("_filesec_get_property", b_filesec_get_property),
    BFN("_filesec_set_property", b_filesec_set_property),
    BFN("_filesec_query_property", b_filesec_query_property),
    BFN("_filesec_unset_property", b_filesec_unset_property),
    BFN("_chmodx_np", b_chmodx_np),
    BFN("_fchmodx_np", b_fchmodx_np),
    BFN("_mkdirx_np", b_mkdirx_np),
    BFN("_mkfifox_np", b_mkfifox_np),
    BFN("_openx_np", b_openx_np),
    BFN("_umaskx_np", b_umaskx_np),
    BFN("_statx_np", b_statx_np),
    BFN("_lstatx_np", b_lstatx_np),
    BFN("_fstatx_np", b_fstatx_np),
    BFN("_statfs64", b_statfs64),
    BFN("_fstatfs64", b_fstatfs64),
    BFN("_getfsstat64", b_getfsstat64),
    BFN("_getmntinfo", b_getmntinfo),
    BFN("_statfs", b_statfs),
    BFN("_fstatfs", b_fstatfs),
    BFN("_getfsstat", b_getfsstat),
    BFN("_statvfs", b_statvfs),
    BFN("_fstatvfs", b_fstatvfs),
    BFN("_copyfile", b_copyfile),
    BFN("_fcopyfile", b_fcopyfile),
    BFN("_copyfile_state_alloc", b_copyfile_state_alloc), BFN("_copyfile_state_free", b_copyfile_state_free),
    BFN("_copyfile_state_get", b_copyfile_state_get), BFN("_copyfile_state_set", b_copyfile_state_set),
    BFN("_removefile", b_removefile), BFN("_removefile_cancel", b_removefile_cancel),
    BFN("_removefile_state_alloc", b_removefile_state_alloc), BFN("_removefile_state_free", b_removefile_state_free),
    BFN("_removefile_state_get", b_removefile_state_get), BFN("_removefile_state_set", b_removefile_state_set),
    BFN("_utimes", b_utimes),
    BFN("_utimensat", b_utimensat),
    BFN("_futimens", b_futimens),
    BFN("_lutimes", b_lutimes),
    BFN("_futimes", b_futimes),
    BFN("_getdirentries", b_getdirentries),
    BFN("_readdir_r", b_readdir_r),
    BFN("_readdir_r$INODE64", b_readdir_r64),
    BFN("_telldir", b_telldir),
    BFN("_telldir$INODE64", b_telldir),
    BFN("_seekdir", b_seekdir),
    BFN("_seekdir$INODE64", b_seekdir),
    BFN("___opendir2", b_opendir2),
    BFN("___opendir2$INODE64", b_opendir2),
    BFN("_scandir", b_scandir),
    BFN("_scandir$INODE64", b_scandir64),
    BFN("_scandir_b", b_scandir_b),
    BFN("_scandir_b$INODE64", b_scandir_b64),
    BFN("_alphasort", b_alphasort),
    BFN("_alphasort$INODE64", b_alphasort64),
    BFN("_mount", b_mount),
    BFN("_nfssvc", b_privileged),
    BFN("_auditon", b_privileged),
    BFN("_exchangedata", b_exchangedata),
    BFN("_fsctl", b_fsctl),
    BFN("_ffsctl", b_ffsctl),
    BFN("_sendfile", b_sendfile),
    BFN("_mlock", b_mlock),
    BFN("_munlock", b_munlock),
    BFN("_mlockall", b_mlockall),
    BFN("_munlockall", b_munlockall),
    BFN("_minherit", b_minherit),
    BFN("_mincore", b_mincore),
    BFN("_sbrk", b_sbrk),
    BFN("_brk", b_brk),
    BFN("_kqueue", b_kqueue),
    BFN("_kevent", b_kevent),
    BFN("_kevent64", b_kevent64),
    BFN("_devname", b_devname),
    BFN("_devname_r", b_devname_r),
    BFN("_fflagstostr", b_fflagstostr),
    BFN("_strtofflags", b_strtofflags),
    BFN("_getbsize", b_getbsize),
    BFN("_setmode", b_setmode),
    BFN("_getmode", b_getmode),
};

void bridge_files_more_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
