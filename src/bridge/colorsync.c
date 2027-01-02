#include "colorsync.h"
#include "carbon_files.h"
#include "cf.h"
#include "handles.h"
#include "cgdisplay.h"
#include "../log.h"

#include <ColorSync/ColorSync.h>
#include <CommonCrypto/CommonDigest.h>
#include <CoreGraphics/CoreGraphics.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

enum {
    cmNoProfileBase = 0, cmFileBasedProfile = 1, cmHandleBasedProfile = 2, cmPtrBasedProfile = 3,
    cmProcedureBasedProfile = 4, cmPathBasedProfile = 5, cmBufferBasedProfile = 6,
    LOC_SIZE = 258, LOC_ORIGINAL = 72, PIECE = 32768,
    cmOpenReadSpool = 1, cmOpenWriteSpool = 2, cmReadSpool = 3, cmWriteSpool = 4, cmCloseSpool = 5,
    cmOpenReadAccess = 1, cmOpenWriteAccess = 2, cmReadAccess = 3, cmWriteAccess = 4, cmCloseAccess = 5,
    cmAbortWriteAccess = 7, cmBeginAccess = 8, cmEndAccess = 9,
    kSystemDomain_ = -32766, kLocalDomain_ = -32765, kNetworkDomain_ = -32764, kUserDomain_ = -32763,
    kOnSystemDisk_ = -32768, SEARCH_MAGIC = 0x63737263, IDENT_HEADER = 144,
    cmDisplayDeviceClass_ = 'mntr',
};

struct tag {
    uint32_t sig;
    uint8_t *data;
    uint32_t size;
    int alias;
};

struct icc {
    uint8_t header[128];
    struct tag *tags;
    uint32_t count;
};

struct cs_profile {
    CFTypeRef host;
    uint32_t guest;
    struct icc icc;
    CFDataRef original;
    int modified, count, fresh;
    uint8_t loc[LOC_SIZE];
    struct cs_profile *next;
};

static pthread_mutex_t lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;
static struct cs_profile *profiles;

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint16_t be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }

static void put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24), p[1] = (uint8_t)(v >> 16), p[2] = (uint8_t)(v >> 8), p[3] = (uint8_t)v;
}

uint32_t cs_version(void) { return 0x04600000; }

static void icc_free(struct icc *icc)
{
    for (uint32_t k = 0; k < icc->count; ++k) free(icc->tags[k].data);
    free(icc->tags);
    icc->tags = NULL;
    icc->count = 0;
}

static int icc_parse(const uint8_t *b, uint32_t n, struct icc *out)
{
    memset(out, 0, sizeof(*out));
    if (n < 132) return 0;
    memcpy(out->header, b, 128);
    uint32_t count = be32(b + 128);
    if (count > 4096 || 132 + 12ull * count > n) return 0;
    out->tags = calloc(count ? count : 1, sizeof(*out->tags));
    if (!out->tags) return 0;
    for (uint32_t k = 0; k < count; ++k) {
        const uint8_t *e = b + 132 + 12 * k;
        uint32_t sig = be32(e), offset = be32(e + 4), size = be32(e + 8);
        if ((uint64_t)offset + size > n) {
            icc_free(out);
            return 0;
        }
        struct tag *t = &out->tags[out->count];
        t->sig = sig;
        t->size = size;
        t->alias = -1;
        for (uint32_t j = 0; j < out->count; ++j) {
            const uint8_t *o = b + 132 + 12 * j;
            if (be32(o + 4) == offset && be32(o + 8) == size && size) t->alias = (int)j;
        }
        t->data = malloc(size ? size : 1);
        if (!t->data) {
            icc_free(out);
            return 0;
        }
        memcpy(t->data, b + offset, size);
        ++out->count;
    }
    return 1;
}

static CFDataRef icc_serialize(const struct icc *icc)
{
    uint64_t total = 132 + 12ull * icc->count;
    for (uint32_t k = 0; k < icc->count; ++k)
        if (icc->tags[k].alias < 0) total = ((total + 3) & ~3ull) + icc->tags[k].size;
    if (total > 0x7fffffff) return NULL;
    CFMutableDataRef data = CFDataCreateMutable(NULL, 0);
    CFDataSetLength(data, (CFIndex)total);
    uint8_t *b = CFDataGetMutableBytePtr(data);
    memcpy(b, icc->header, 128);
    put_be32(b, (uint32_t)total);
    put_be32(b + 128, icc->count);
    uint32_t at = 132 + 12 * icc->count, *offsets = calloc(icc->count ? icc->count : 1, sizeof(uint32_t));
    for (uint32_t k = 0; k < icc->count; ++k) {
        const struct tag *t = &icc->tags[k];
        uint32_t offset;
        if (t->alias >= 0) {
            offset = offsets[t->alias];
        } else {
            at = (at + 3) & ~3u;
            offset = at;
            memcpy(b + at, t->data, t->size);
            at += t->size;
        }
        offsets[k] = offset;
        put_be32(b + 132 + 12 * k, t->sig);
        put_be32(b + 136 + 12 * k, offset);
        put_be32(b + 140 + 12 * k, t->size);
    }
    free(offsets);
    return data;
}

static int find_tag(const struct icc *icc, uint32_t sig)
{
    for (uint32_t k = 0; k < icc->count; ++k)
        if (icc->tags[k].sig == sig) return (int)k;
    return -1;
}

static void unalias(struct icc *icc, int index)
{
    for (uint32_t k = 0; k < icc->count; ++k)
        if (icc->tags[k].alias == index) icc->tags[k].alias = -1;
    icc->tags[index].alias = -1;
}

static int set_tag(struct icc *icc, uint32_t sig, const void *bytes, uint32_t size)
{
    int k = find_tag(icc, sig);
    uint8_t *copy = malloc(size ? size : 1);
    if (!copy) return 0;
    if (bytes) memcpy(copy, bytes, size);
    else memset(copy, 0, size);
    if (k < 0) {
        struct tag *grown = realloc(icc->tags, (icc->count + 1) * sizeof(*grown));
        if (!grown) {
            free(copy);
            return 0;
        }
        icc->tags = grown;
        k = (int)icc->count++;
        icc->tags[k] = (struct tag){sig, NULL, 0, -1};
    }
    unalias(icc, k);
    free(icc->tags[k].data);
    icc->tags[k].data = copy;
    icc->tags[k].size = size;
    return 1;
}

static void remove_tag(struct icc *icc, int index)
{
    unalias(icc, index);
    free(icc->tags[index].data);
    for (uint32_t k = (uint32_t)index + 1; k < icc->count; ++k) icc->tags[k - 1] = icc->tags[k];
    --icc->count;
    for (uint32_t k = 0; k < icc->count; ++k)
        if (icc->tags[k].alias > index) --icc->tags[k].alias;
}

static int valid_profile(const uint8_t *b, uint32_t n)
{
    return n >= 132 && !memcmp(b + 36, "acsp", 4) && b[8] >= 2;
}

void cs_write_header_native(uint32_t out, const uint8_t be[128])
{
    for (int k = 0; k < 24; k += 4) gw32(out + (uint32_t)k, be32(be + k));
    for (int k = 24; k < 36; k += 2) gw16(out + (uint32_t)k, be16(be + k));
    for (int k = 36; k < 84; k += 4) gw32(out + (uint32_t)k, be32(be + k));
    memcpy(g2h(out + 84), be + 84, 44);
}

static void header_from_native(const uint8_t *native, uint8_t be[128])
{
    for (int k = 0; k < 84; k += k < 24 || k >= 36 ? 4 : 2) {
        if (k >= 24 && k < 36) {
            uint16_t v;
            memcpy(&v, native + k, 2);
            be[k] = (uint8_t)(v >> 8), be[k + 1] = (uint8_t)v;
        } else {
            uint32_t v;
            memcpy(&v, native + k, 4);
            put_be32(be + k, v);
        }
    }
    memcpy(be + 84, native + 84, 44);
}

static void read_header_native(uint32_t in, uint8_t be[128])
{
    header_from_native(g2h(in), be);
}

static struct cs_profile *profile_new(const uint8_t *bytes, uint32_t size, const uint8_t *loc, CFDataRef original)
{
    struct cs_profile *p = calloc(1, sizeof(*p));
    if (!p) return NULL;
    if (bytes && !icc_parse(bytes, size, &p->icc)) {
        free(p);
        return NULL;
    }
    if (!bytes) {
        put_be32(p->icc.header, 132);
        put_be32(p->icc.header + 8, 0x02000000);
        memcpy(p->icc.header + 36, "acsp", 4);
    }
    p->host = ColorSyncProfileCreateMutable();
    if (!p->host) {
        icc_free(&p->icc);
        free(p);
        return NULL;
    }
    if (original) p->original = CFRetain(original);
    else if (bytes) p->original = CFDataCreate(NULL, bytes, size);
    if (loc) memcpy(p->loc, loc, LOC_SIZE);
    p->count = 1;
    p->guest = s32_cf_to_guest(p->host);
    pthread_mutex_lock(&lock);
    p->next = profiles;
    profiles = p;
    pthread_mutex_unlock(&lock);
    return p;
}

struct cs_profile *cs_profile_of(uint32_t guest)
{
    const void *host = guest ? s32_cf_from_guest(guest) : NULL;
    if (!host) return NULL;
    pthread_mutex_lock(&lock);
    struct cs_profile *p = profiles;
    while (p && p->host != host) p = p->next;
    pthread_mutex_unlock(&lock);
    return p;
}

CFDataRef cs_profile_copy_data(struct cs_profile *p)
{
    if (!p->modified && p->original) return CFRetain(p->original);
    return icc_serialize(&p->icc);
}

uint32_t cs_profile_space(struct cs_profile *p) { return be32(p->icc.header + 16); }
uint32_t cs_profile_intent(struct cs_profile *p) { return be32(p->icc.header + 64); }

static void touch(struct cs_profile *p)
{
    p->modified = 1;
}

static int16_t read_file(const char *path, uint8_t **bytes, uint32_t *size)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) return errno == ENOENT ? cmProfileNotFound_ : s32_errno_oserr(errno);
    struct stat st;
    if (fstat(fd, &st) || st.st_size > 0x7fffffff) {
        close(fd);
        return cmProfileError_;
    }
    *size = (uint32_t)st.st_size;
    *bytes = malloc(*size ? *size : 1);
    ssize_t got = *bytes ? pread(fd, *bytes, *size, 0) : -1;
    close(fd);
    if (got != (ssize_t)*size) {
        free(*bytes);
        *bytes = NULL;
        return cs_memFullErr;
    }
    return cs_noErr;
}

static int16_t write_file(const char *path, CFDataRef data)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return s32_errno_oserr(errno);
    CFIndex n = CFDataGetLength(data);
    ssize_t wrote = write(fd, CFDataGetBytePtr(data), (size_t)n);
    close(fd);
    return wrote == n ? cs_noErr : s32_errno_oserr(errno);
}

static int16_t spec_path(const uint8_t *spec, char *out, size_t size)
{
    uint32_t g = gmemdup(spec, 70);
    if (!g) return cs_memFullErr;
    int16_t err = s32_spec_path(g, out, size);
    gfree(g);
    return err;
}

static int32_t access_call(uint32_t proc, int32_t command, int32_t offset, uint32_t cell, uint32_t data, uint32_t refcon)
{
    uint32_t args[5] = {(uint32_t)command, (uint32_t)offset, cell, data, refcon};
    return (int16_t)cpu_call(proc, args, 5);
}

static int16_t procedure_read(uint32_t proc, uint32_t refcon, uint8_t **bytes, uint32_t *size)
{
    uint32_t cell = gcalloc(1, 4), buffer = gmalloc(PIECE);
    int16_t err = cell && buffer ? (int16_t)access_call(proc, cmBeginAccess, 0, cell, 0, refcon) : cs_memFullErr;
    int begun = !err;
    if (!err) err = (int16_t)access_call(proc, cmOpenReadAccess, 0, cell, 0, refcon);
    int opened = !err;
    uint8_t *b = NULL;
    uint32_t total = 0;
    if (!err) {
        gw32(cell, 128);
        err = (int16_t)access_call(proc, cmReadAccess, 0, cell, buffer, refcon);
        if (!err && gr32(cell) < 128) err = cmProfileError_;
        if (!err) {
            total = be32(g2h(buffer));
            if (total < 128 || total > 0x4000000) err = cmProfileError_;
        }
        if (!err && !(b = malloc(total))) err = cs_memFullErr;
        if (!err) memcpy(b, g2h(buffer), 128);
        for (uint32_t at = 128; !err && at < total;) {
            uint32_t want = total - at < PIECE ? total - at : PIECE;
            gw32(cell, want);
            err = (int16_t)access_call(proc, cmReadAccess, (int32_t)at, cell, buffer, refcon);
            uint32_t got = gr32(cell);
            if (!err && (!got || got > want)) err = cmProfileError_;
            if (!err) memcpy(b + at, g2h(buffer), got), at += got;
        }
    }
    if (opened) {
        int16_t e = (int16_t)access_call(proc, cmCloseAccess, 0, cell, 0, refcon);
        if (!err) err = e;
    }
    if (begun) access_call(proc, cmEndAccess, 0, cell, 0, refcon);
    if (cell) gfree(cell);
    if (buffer) gfree(buffer);
    if (err) {
        free(b);
        return err;
    }
    *bytes = b;
    *size = total;
    return cs_noErr;
}

static int16_t procedure_write(uint32_t proc, uint32_t refcon, CFDataRef data)
{
    uint32_t total = (uint32_t)CFDataGetLength(data), cell = gcalloc(1, 4), buffer = gmalloc(PIECE);
    int16_t err = cell && buffer ? (int16_t)access_call(proc, cmBeginAccess, 0, cell, 0, refcon) : cs_memFullErr;
    int begun = !err;
    if (!err) {
        gw32(cell, total);
        err = (int16_t)access_call(proc, cmOpenWriteAccess, 0, cell, 0, refcon);
    }
    int opened = !err;
    for (uint32_t at = 0; !err && at < total;) {
        uint32_t n = total - at < PIECE ? total - at : PIECE;
        memcpy(g2h(buffer), CFDataGetBytePtr(data) + at, n);
        gw32(cell, n);
        err = (int16_t)access_call(proc, cmWriteAccess, (int32_t)at, cell, buffer, refcon);
        at += n;
    }
    if (opened) {
        int16_t e = (int16_t)access_call(proc, err ? cmAbortWriteAccess : cmCloseAccess, 0, cell, 0, refcon);
        if (!err) err = e;
    }
    if (begun) access_call(proc, cmEndAccess, 0, cell, 0, refcon);
    if (cell) gfree(cell);
    if (buffer) gfree(buffer);
    return err;
}

static int16_t read_location(const uint8_t *loc, uint8_t **bytes, uint32_t *size)
{
    int16_t type = (int16_t)(loc[0] | loc[1] << 8);
    const uint8_t *u = loc + 2;
    uint32_t a, b;
    memcpy(&a, u, 4);
    memcpy(&b, u + 4, 4);
    *bytes = NULL;
    switch (type) {
    case cmFileBasedProfile: {
        char path[PATH_MAX];
        int16_t err = spec_path(u, path, sizeof(path));
        if (err) return err == cs_fnfErr ? cmProfileNotFound_ : err;
        return read_file(path, bytes, size);
    }
    case cmPathBasedProfile: {
        char path[257];
        memcpy(path, u, 256);
        path[256] = 0;
        return read_file(path, bytes, size);
    }
    case cmHandleBasedProfile:
        if (!a || !gr32(a)) return cs_paramErr;
        *size = gr32(a + 4);
        *bytes = malloc(*size ? *size : 1);
        if (!*bytes) return cs_memFullErr;
        memcpy(*bytes, g2h(gr32(a)), *size);
        return cs_noErr;
    case cmPtrBasedProfile:
        if (!a || !gmem_is_mapped(a, 128)) return cs_paramErr;
        *size = be32(g2h(a));
        if (*size < 128 || *size > 0x4000000 || !gmem_is_mapped(a, *size)) return cmProfileError_;
        *bytes = malloc(*size);
        if (!*bytes) return cs_memFullErr;
        memcpy(*bytes, g2h(a), *size);
        return cs_noErr;
    case cmBufferBasedProfile:
        if (!a || !b || !gmem_is_mapped(a, b)) return cs_paramErr;
        *size = b;
        *bytes = malloc(b);
        if (!*bytes) return cs_memFullErr;
        memcpy(*bytes, g2h(a), b);
        return cs_noErr;
    case cmProcedureBasedProfile:
        return a ? procedure_read(a, b, bytes, size) : cs_paramErr;
    case cmNoProfileBase:
        return cs_paramErr;
    }
    return cmInvalidProfileLocation_;
}

static int16_t write_location(const uint8_t *loc, CFDataRef data)
{
    int16_t type = (int16_t)(loc[0] | loc[1] << 8);
    const uint8_t *u = loc + 2;
    uint32_t a, b;
    memcpy(&a, u, 4);
    memcpy(&b, u + 4, 4);
    switch (type) {
    case cmNoProfileBase: return cs_noErr;
    case cmFileBasedProfile: {
        char path[PATH_MAX];
        int16_t err = spec_path(u, path, sizeof(path));
        if (err && err != cs_fnfErr) return err;
        return write_file(path, data);
    }
    case cmPathBasedProfile: {
        char path[257];
        memcpy(path, u, 256);
        path[256] = 0;
        return write_file(path, data);
    }
    case cmHandleBasedProfile: {
        uint32_t n = (uint32_t)CFDataGetLength(data);
        if (!a) return cs_paramErr;
        if (s32_handle_resize(a, n)) return cs_memFullErr;
        memcpy(g2h(gr32(a)), CFDataGetBytePtr(data), n);
        return cs_noErr;
    }
    case cmProcedureBasedProfile: return a ? procedure_write(a, b, data) : cs_paramErr;
    }
    return cmInvalidProfileLocation_;
}

static uint32_t location_size(int16_t type)
{
    switch (type) {
    case cmFileBasedProfile: return LOC_ORIGINAL;
    case cmHandleBasedProfile: case cmPtrBasedProfile: return 6;
    case cmProcedureBasedProfile: case cmBufferBasedProfile: return 10;
    case cmPathBasedProfile: return LOC_SIZE;
    }
    return 2;
}

static void copy_location(uint32_t guest, uint8_t loc[LOC_SIZE])
{
    memset(loc, 0, LOC_SIZE);
    if (guest) memcpy(loc, g2h(guest), location_size((int16_t)gr16(guest)));
}

static int16_t open_location(const uint8_t *loc, struct cs_profile **out)
{
    uint8_t *bytes = NULL;
    uint32_t size = 0;
    int16_t err = read_location(loc, &bytes, &size);
    if (err) return err;
    if (!valid_profile(bytes, size)) {
        free(bytes);
        return cmProfileError_;
    }
    struct cs_profile *p = profile_new(bytes, size, loc, NULL);
    free(bytes);
    if (!p) return cmProfileError_;
    *out = p;
    return cs_noErr;
}

static void path_location(const char *path, uint8_t loc[LOC_SIZE])
{
    memset(loc, 0, LOC_SIZE);
    loc[0] = cmPathBasedProfile;
    strlcpy((char *)loc + 2, path, 256);
}

static int16_t open_path(const char *path, struct cs_profile **out)
{
    uint8_t loc[LOC_SIZE];
    path_location(path, loc);
    return open_location(loc, out);
}

int16_t cs_open_bytes(const uint8_t *bytes, uint32_t size, uint32_t *guest)
{
    if (!valid_profile(bytes, size)) return cmProfileError_;
    uint8_t loc[LOC_SIZE] = {0};
    struct cs_profile *p = profile_new(bytes, size, loc, NULL);
    if (!p) return cmProfileError_;
    *guest = p->guest;
    return cs_noErr;
}

static int16_t open_host(ColorSyncProfileRef host, struct cs_profile **out)
{
    if (!host) return cmProfileNotFound_;
    CFDataRef data = ColorSyncProfileCopyData(host, NULL);
    CFURLRef url = ColorSyncProfileGetURL(host, NULL);
    uint8_t loc[LOC_SIZE] = {0};
    char path[PATH_MAX];
    if (url && CFURLGetFileSystemRepresentation(url, true, (UInt8 *)path, sizeof(path)) && strlen(path) < 256)
        path_location(path, loc);
    struct cs_profile *p = data ? profile_new(CFDataGetBytePtr(data), (uint32_t)CFDataGetLength(data), loc, data) : NULL;
    if (data) CFRelease(data);
    if (!p) return cmProfileError_;
    *out = p;
    return cs_noErr;
}

static void release_profile(struct cs_profile *p)
{
    pthread_mutex_lock(&lock);
    for (struct cs_profile **at = &profiles; *at; at = &(*at)->next) {
        if (*at == p) {
            *at = p->next;
            break;
        }
    }
    pthread_mutex_unlock(&lock);
    icc_free(&p->icc);
    if (p->original) CFRelease(p->original);
    CFRelease(p->host);
    free(p);
}

static int16_t close_profile(struct cs_profile *p)
{
    int16_t err = cs_noErr;
    if (--p->count > 0) {
        CFRelease(p->host);
        return cs_noErr;
    }
    if (p->fresh) {
        CFDataRef data = cs_profile_copy_data(p);
        err = data ? write_location(p->loc, data) : cs_memFullErr;
        if (data) CFRelease(data);
    }
    release_profile(p);
    return err;
}

void cs_profile_close(uint32_t guest)
{
    struct cs_profile *p = cs_profile_of(guest);
    if (p) close_profile(p);
}

static void clone_profile(struct cs_profile *p)
{
    ++p->count;
    CFRetain(p->host);
}

#define PROFILE(i)                                       \
    struct cs_profile *p = cs_profile_of(A(c, i));       \
    if (!p) {                                            \
        R32(c, (uint32_t)(int32_t)cs_paramErr);          \
        return;                                          \
    }

BRIDGE(b_CMOpenProfile)
{
    uint32_t out = A(c, 0), loc = A(c, 1);
    if (out) gw32(out, 0);
    if (!out || !loc) {
        R32(c, (uint32_t)(int32_t)cs_paramErr);
        return;
    }
    uint8_t copy[LOC_SIZE];
    copy_location(loc, copy);
    struct cs_profile *p = NULL;
    int16_t err = open_location(copy, &p);
    if (!err) gw32(out, p->guest);
    R32(c, (uint32_t)(int32_t)err);
}

BRIDGE(b_CMNewProfile)
{
    uint32_t out = A(c, 0), loc = A(c, 1);
    uint8_t copy[LOC_SIZE];
    copy_location(loc, copy);
    int16_t type = (int16_t)(copy[0] | copy[1] << 8);
    if (!out) {
        R32(c, (uint32_t)(int32_t)cs_paramErr);
        return;
    }
    gw32(out, 0);
    if (type == cmPtrBasedProfile || type == cmBufferBasedProfile || type < 0 || type > cmBufferBasedProfile) {
        R32(c, (uint32_t)(int32_t)cmInvalidProfileLocation_);
        return;
    }
    struct cs_profile *p = profile_new(NULL, 0, copy, NULL);
    if (!p) {
        R32(c, (uint32_t)(int32_t)cs_memFullErr);
        return;
    }
    p->fresh = type != cmNoProfileBase;
    p->modified = 1;
    gw32(out, p->guest);
    R32(c, 0);
}

static int16_t copy_to(CFDataRef data, uint32_t loc, uint32_t out)
{
    uint8_t copy[LOC_SIZE];
    copy_location(loc, copy);
    int16_t type = (int16_t)(copy[0] | copy[1] << 8);
    if (type == cmPtrBasedProfile || type == cmBufferBasedProfile || type < 0 || type > cmBufferBasedProfile)
        return cmInvalidProfileLocation_;
    char path[PATH_MAX];
    if (type == cmPathBasedProfile) snprintf(path, sizeof(path), "%.256s", (const char *)copy + 2);
    if ((type == cmPathBasedProfile || (type == cmFileBasedProfile && !spec_path(copy + 2, path, sizeof(path)))) &&
        !access(path, F_OK))
        return cs_dupFNErr;
    int16_t err = write_location(copy, data);
    if (err) return err;
    struct cs_profile *p = profile_new(CFDataGetBytePtr(data), (uint32_t)CFDataGetLength(data), copy, data);
    if (!p) return cmProfileError_;
    if (out) gw32(out, p->guest);
    return cs_noErr;
}

BRIDGE(b_CMCopyProfile)
{
    struct cs_profile *src = cs_profile_of(A(c, 2));
    if (!src || !A(c, 0)) {
        R32(c, (uint32_t)(int32_t)cs_paramErr);
        return;
    }
    gw32(A(c, 0), 0);
    CFDataRef data = cs_profile_copy_data(src);
    int16_t err = data ? copy_to(data, A(c, 1), A(c, 0)) : cs_memFullErr;
    if (data) CFRelease(data);
    R32(c, (uint32_t)(int32_t)err);
}

int16_t cs_store_at_location(uint32_t loc, CFDataRef data, uint32_t *guest)
{
    uint32_t cell = gcalloc(1, 4);
    int16_t err = copy_to(data, loc, cell);
    if (guest) *guest = gr32(cell);
    gfree(cell);
    return err;
}

BRIDGE(b_CMUpdateProfile)
{
    PROFILE(0)
    CFDataRef data = cs_profile_copy_data(p);
    int16_t err = data ? write_location(p->loc, data) : cs_memFullErr;
    if (!err && data && p->modified) {
        struct icc reread;
        if (icc_parse(CFDataGetBytePtr(data), (uint32_t)CFDataGetLength(data), &reread)) {
            icc_free(&p->icc);
            p->icc = reread;
            if (p->original) CFRelease(p->original);
            p->original = CFRetain(data);
        }
    }
    if (!err) p->modified = p->fresh = 0;
    if (data) CFRelease(data);
    R32(c, (uint32_t)(int32_t)err);
}

BRIDGE(b_CMCloseProfile)
{
    PROFILE(0)
    R32(c, (uint32_t)(int32_t)close_profile(p));
}

BRIDGE(b_CMCloneProfileRef)
{
    PROFILE(0)
    clone_profile(p);
    R32(c, 0);
}

BRIDGE(b_CMGetProfileRefCount)
{
    PROFILE(0)
    if (A(c, 1)) gw32(A(c, 1), (uint32_t)p->count);
    R32(c, 0);
}

BRIDGE(b_CMProfileModified)
{
    PROFILE(0)
    if (A(c, 1)) gw8(A(c, 1), (uint8_t)(p->modified != 0));
    R32(c, 0);
}

BRIDGE(b_NCMGetProfileLocation)
{
    PROFILE(0)
    uint32_t loc = A(c, 1), size = A(c, 2);
    if (!size) {
        R32(c, (uint32_t)(int32_t)cs_paramErr);
        return;
    }
    int16_t type = (int16_t)(p->loc[0] | p->loc[1] << 8);
    uint32_t need = location_size(type), n = gr32(size);
    if (!loc) {
        gw32(size, need);
        R32(c, 0);
        return;
    }
    if (n < 2) {
        R32(c, (uint32_t)(int32_t)cs_paramErr);
        return;
    }
    if (type == cmPathBasedProfile) {
        memcpy(g2h(loc), p->loc, n < need ? n : need);
        R32(c, 0);
        return;
    }
    if (n < need) {
        gw16(loc, cmNoProfileBase);
        R32(c, (uint32_t)(int32_t)cmInvalidProfileLocation_);
        return;
    }
    memcpy(g2h(loc), p->loc, need);
    gw32(size, need);
    R32(c, 0);
}

BRIDGE(b_CMGetProfileLocation)
{
    PROFILE(0)
    if (!A(c, 1)) {
        R32(c, (uint32_t)(int32_t)cs_paramErr);
        return;
    }
    memcpy(g2h(A(c, 1)), p->loc, LOC_ORIGINAL);
    R32(c, 0);
}

BRIDGE(b_CMGetProfileHeader)
{
    PROFILE(0)
    if (!A(c, 1)) {
        R32(c, (uint32_t)(int32_t)cs_paramErr);
        return;
    }
    uint8_t h[128];
    memcpy(h, p->icc.header, 128);
    CFDataRef data = p->modified ? icc_serialize(&p->icc) : NULL;
    if (data) {
        memcpy(h, CFDataGetBytePtr(data), 4);
        CFRelease(data);
    }
    cs_write_header_native(A(c, 1), h);
    R32(c, 0);
}

BRIDGE(b_CMSetProfileHeader)
{
    PROFILE(0)
    if (!A(c, 1)) {
        R32(c, (uint32_t)(int32_t)cs_paramErr);
        return;
    }
    read_header_native(A(c, 1), p->icc.header);
    touch(p);
    R32(c, 0);
}

static void profile_md5(struct cs_profile *p, uint8_t digest[16])
{
    CFDataRef data = cs_profile_copy_data(p);
    memset(digest, 0, 16);
    if (!data) return;
    CFMutableDataRef copy = CFDataCreateMutableCopy(NULL, 0, data);
    uint8_t *b = CFDataGetMutableBytePtr(copy);
    if (CFDataGetLength(copy) >= 128) {
        memset(b + 44, 0, 4);
        memset(b + 64, 0, 4);
        memset(b + 84, 0, 16);
    }
    CC_MD5(b, (CC_LONG)CFDataGetLength(copy), digest);
    CFRelease(copy);
    CFRelease(data);
}

BRIDGE(b_CMGetProfileMD5)
{
    PROFILE(0)
    uint8_t digest[16];
    profile_md5(p, digest);
    if (A(c, 1)) memcpy(g2h(A(c, 1)), digest, 16);
    R32(c, A(c, 1) ? 0 : (uint32_t)(int32_t)cs_paramErr);
}

BRIDGE(b_CMProfileCopyICCData)
{
    struct cs_profile *p = cs_profile_of(A(c, 1));
    CFDataRef data = p ? cs_profile_copy_data(p) : NULL;
    R32(c, data ? cf_give(data) : 0);
}

BRIDGE(b_CMCountProfileElements)
{
    PROFILE(0)
    if (A(c, 1)) gw32(A(c, 1), p->icc.count);
    R32(c, 0);
}

BRIDGE(b_CMProfileElementExists)
{
    PROFILE(0)
    if (A(c, 2)) gw8(A(c, 2), (uint8_t)(find_tag(&p->icc, A(c, 1)) >= 0));
    R32(c, 0);
}

static const struct tag *resolved(const struct icc *icc, int k)
{
    const struct tag *t = &icc->tags[k];
    return t->alias >= 0 ? &icc->tags[t->alias] : t;
}

static void give_bytes(const struct tag *t, uint32_t offset, uint32_t size_cell, uint32_t out)
{
    uint32_t have = t->size > offset ? t->size - offset : 0;
    if (!out) {
        gw32(size_cell, have);
        return;
    }
    uint32_t n = gr32(size_cell) < have ? gr32(size_cell) : have;
    memcpy(g2h(out), t->data + offset, n);
    gw32(size_cell, n);
}

BRIDGE(b_CMGetProfileElement)
{
    PROFILE(0)
    int k = find_tag(&p->icc, A(c, 1));
    if (k < 0 || !A(c, 2)) {
        R32(c, (uint32_t)(int32_t)(k < 0 ? cmElementTagNotFound_ : cs_paramErr));
        return;
    }
    give_bytes(resolved(&p->icc, k), 0, A(c, 2), A(c, 3));
    R32(c, 0);
}

BRIDGE(b_CMGetPartialProfileElement)
{
    PROFILE(0)
    int k = find_tag(&p->icc, A(c, 1));
    if (k < 0 || !A(c, 3)) {
        R32(c, (uint32_t)(int32_t)(k < 0 ? cmElementTagNotFound_ : cs_paramErr));
        return;
    }
    give_bytes(resolved(&p->icc, k), A(c, 2), A(c, 3), A(c, 4));
    R32(c, 0);
}

BRIDGE(b_CMSetProfileElement)
{
    PROFILE(0)
    uint32_t size = A(c, 2), data = A(c, 3);
    if (size && (!data || !gmem_is_mapped(data, size))) {
        R32(c, (uint32_t)(int32_t)cs_paramErr);
        return;
    }
    int ok = set_tag(&p->icc, A(c, 1), size ? g2h(data) : NULL, size);
    if (ok) touch(p);
    R32(c, ok ? 0 : (uint32_t)(int32_t)cs_memFullErr);
}

BRIDGE(b_CMSetProfileElementSize)
{
    PROFILE(0)
    uint32_t sig = A(c, 1), size = A(c, 2);
    int k = find_tag(&p->icc, sig);
    uint8_t *keep = calloc(1, size ? size : 1);
    if (!keep) {
        R32(c, (uint32_t)(int32_t)cs_memFullErr);
        return;
    }
    if (k >= 0) {
        const struct tag *t = resolved(&p->icc, k);
        memcpy(keep, t->data, t->size < size ? t->size : size);
    }
    int ok = set_tag(&p->icc, sig, keep, size);
    free(keep);
    if (ok) touch(p);
    R32(c, ok ? 0 : (uint32_t)(int32_t)cs_memFullErr);
}

BRIDGE(b_CMSetPartialProfileElement)
{
    PROFILE(0)
    uint32_t sig = A(c, 1), offset = A(c, 2), count = A(c, 3), data = A(c, 4);
    int k = find_tag(&p->icc, sig);
    if (k < 0 || (count && (!data || !gmem_is_mapped(data, count)))) {
        R32(c, (uint32_t)(int32_t)(k < 0 ? cmElementTagNotFound_ : cs_paramErr));
        return;
    }
    const struct tag *t = resolved(&p->icc, k);
    uint32_t size = offset + count > t->size ? offset + count : t->size;
    uint8_t *bytes = calloc(1, size ? size : 1);
    if (!bytes) {
        R32(c, (uint32_t)(int32_t)cs_memFullErr);
        return;
    }
    memcpy(bytes, t->data, t->size);
    if (count) memcpy(bytes + offset, g2h(data), count);
    int ok = set_tag(&p->icc, sig, bytes, size);
    free(bytes);
    if (ok) touch(p);
    R32(c, ok ? 0 : (uint32_t)(int32_t)cs_memFullErr);
}

BRIDGE(b_CMSetProfileElementReference)
{
    PROFILE(0)
    uint32_t element = A(c, 1), reference = A(c, 2);
    int k = find_tag(&p->icc, element);
    if (k < 0) {
        R32(c, (uint32_t)(int32_t)cmElementTagNotFound_);
        return;
    }
    int r = find_tag(&p->icc, reference);
    if (r >= 0) remove_tag(&p->icc, r), k = find_tag(&p->icc, element);
    int base = p->icc.tags[k].alias >= 0 ? p->icc.tags[k].alias : k;
    struct tag *grown = realloc(p->icc.tags, (p->icc.count + 1) * sizeof(*grown));
    if (!grown) {
        R32(c, (uint32_t)(int32_t)cs_memFullErr);
        return;
    }
    p->icc.tags = grown;
    struct tag *t = &p->icc.tags[p->icc.count++];
    t->sig = reference;
    t->size = p->icc.tags[base].size;
    t->data = malloc(t->size ? t->size : 1);
    if (t->data) memcpy(t->data, p->icc.tags[base].data, t->size);
    t->alias = base;
    touch(p);
    R32(c, 0);
}

BRIDGE(b_CMGetIndProfileElementInfo)
{
    PROFILE(0)
    uint32_t index = A(c, 1);
    if (!index || index > p->icc.count) {
        R32(c, (uint32_t)(int32_t)cmIndexRangeErr_);
        return;
    }
    const struct tag *t = &p->icc.tags[index - 1];
    if (A(c, 2)) gw32(A(c, 2), t->sig);
    if (A(c, 3)) gw32(A(c, 3), resolved(&p->icc, (int)index - 1)->size);
    int refs = t->alias >= 0;
    for (uint32_t k = 0; k < p->icc.count && !refs; ++k) refs = p->icc.tags[k].alias == (int)index - 1;
    if (A(c, 4)) gw8(A(c, 4), (uint8_t)refs);
    R32(c, 0);
}

BRIDGE(b_CMGetIndProfileElement)
{
    PROFILE(0)
    uint32_t index = A(c, 1);
    if (!index || index > p->icc.count || !A(c, 2)) {
        R32(c, (uint32_t)(int32_t)(A(c, 2) ? cmIndexRangeErr_ : cs_paramErr));
        return;
    }
    give_bytes(resolved(&p->icc, (int)index - 1), 0, A(c, 2), A(c, 3));
    R32(c, 0);
}

BRIDGE(b_CMRemoveProfileElement)
{
    PROFILE(0)
    int k = find_tag(&p->icc, A(c, 1));
    if (k < 0) {
        R32(c, (uint32_t)(int32_t)cmElementTagNotFound_);
        return;
    }
    remove_tag(&p->icc, k);
    touch(p);
    R32(c, 0);
}

BRIDGE(b_CMValidateProfile)
{
    PROFILE(0)
    CFDataRef data = cs_profile_copy_data(p);
    ColorSyncProfileRef host = data ? ColorSyncProfileCreate(data, NULL) : NULL;
    int valid = host && ColorSyncProfileVerify(host, NULL, NULL);
    if (host) CFRelease(host);
    if (data) CFRelease(data);
    if (A(c, 1)) gw8(A(c, 1), (uint8_t)valid);
    if (A(c, 2)) gw8(A(c, 2), 0);
    R32(c, 0);
}

struct description {
    char ascii[256];
    uint8_t mac[256];
    int16_t script;
    UniChar unicode[256];
    uint32_t unicode_count;
    int ok;
};

static void describe(const struct icc *icc, uint32_t sig, struct description *d)
{
    memset(d, 0, sizeof(*d));
    int k = find_tag(icc, sig);
    if (k < 0) return;
    const struct tag *t = resolved(icc, k);
    const uint8_t *b = t->data;
    uint32_t n = t->size;
    if (n >= 12 && !memcmp(b, "desc", 4)) {
        uint32_t count = be32(b + 8);
        if (12ull + count > n) return;
        uint32_t take = count && count <= 256 ? count : 0;
        if (take) memcpy(d->ascii, b + 12, take);
        d->ascii[255] = 0;
        uint32_t at = 12 + count;
        if (at + 8 <= n) {
            uint32_t uc = be32(b + at + 4);
            if (at + 8 + 2ull * uc <= n) {
                for (uint32_t i = 0; i < uc && i < 256; ++i) d->unicode[i] = be16(b + at + 8 + 2 * i);
                d->unicode_count = uc < 256 ? uc : 256;
                at += 8 + 2 * uc;
                if (at + 3 <= n) {
                    d->script = (int16_t)be16(b + at);
                    uint8_t mc = b[at + 2];
                    if (mc && at + 3 + mc <= n && b[at + 3]) {
                        memcpy(d->mac + 1, b + at + 3, mc);
                        d->mac[0] = mc;
                    }
                }
            }
        }
        d->ok = d->ascii[0] || d->mac[0] || d->unicode_count;
        return;
    }
    if (n >= 16 && !memcmp(b, "mluc", 4)) {
        uint32_t records = be32(b + 8), record_size = be32(b + 12);
        if (!records || record_size < 12 || 16ull + records * record_size > n) return;
        uint32_t length = be32(b + 20), offset = be32(b + 24);
        if ((uint64_t)offset + length > n) return;
        uint32_t count = length / 2 < 255 ? length / 2 : 255;
        for (uint32_t i = 0; i < count; ++i) d->unicode[i] = be16(b + offset + 2 * i);
        d->unicode_count = count;
        CFStringRef s = CFStringCreateWithCharacters(NULL, d->unicode, (CFIndex)count);
        if (s) {
            CFIndex used = 0;
            CFStringGetBytes(s, CFRangeMake(0, CFStringGetLength(s)), kCFStringEncodingMacRoman, '?', false,
                             d->mac + 1, 255, &used);
            d->mac[0] = (uint8_t)used;
            CFStringGetBytes(s, CFRangeMake(0, CFStringGetLength(s)), kCFStringEncodingASCII, '?', false,
                             (UInt8 *)d->ascii, 255, &used);
            d->ascii[used] = 0;
            CFRelease(s);
        }
        d->ok = count > 0;
    }
}

BRIDGE(b_CMGetScriptProfileDescription)
{
    PROFILE(0)
    struct description d;
    describe(&p->icc, 'desc', &d);
    if (!d.ok) {
        R32(c, (uint32_t)(int32_t)cmProfileError_);
        return;
    }
    if (!d.mac[0]) {
        d.mac[0] = (uint8_t)strlen(d.ascii);
        memcpy(d.mac + 1, d.ascii, d.mac[0]);
        d.script = -1;
    }
    if (A(c, 1)) memcpy(g2h(A(c, 1)), d.mac, (size_t)d.mac[0] + 1);
    if (A(c, 2)) gw16(A(c, 2), (uint16_t)d.script);
    R32(c, 0);
}

BRIDGE(b_CMGetProfileDescriptions)
{
    PROFILE(0)
    struct description d;
    describe(&p->icc, 'desc', &d);
    if (!d.ok) {
        R32(c, (uint32_t)(int32_t)cmProfileError_);
        return;
    }
    uint32_t a = A(c, 1), acount = A(c, 2), m = A(c, 3), mcode = A(c, 4), u = A(c, 5), ucount = A(c, 6);
    uint32_t alen = (uint32_t)strlen(d.ascii) + 1;
    if (acount) {
        if (a) {
            uint32_t n = gr32(acount) < alen ? gr32(acount) : alen;
            memcpy(g2h(a), d.ascii, n);
        }
        gw32(acount, alen);
    }
    if (m) memcpy(g2h(m), d.mac, (size_t)d.mac[0] + 1);
    if (mcode) gw16(mcode, (uint16_t)d.script);
    if (ucount) {
        if (u) {
            uint32_t n = gr32(ucount) < d.unicode_count ? gr32(ucount) : d.unicode_count;
            for (uint32_t i = 0; i < n; ++i) gw16(u + 2 * i, d.unicode[i]);
        }
        gw32(ucount, d.unicode_count);
    }
    R32(c, 0);
}

static void put_be16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8), p[1] = (uint8_t)v;
}

BRIDGE(b_CMSetProfileDescriptions)
{
    PROFILE(0)
    uint32_t a = A(c, 1), acount = A(c, 2), m = A(c, 3), u = A(c, 5), ucount = A(c, 6);
    int16_t mcode = (int16_t)A(c, 4);
    uint8_t mlen = m ? gr8(m) : 0;
    if (mlen > 67) mlen = 67;
    size_t size = 12 + acount + 8 + 2 * (size_t)ucount + 3 + 67;
    uint8_t *b = calloc(1, size);
    if (!b) {
        R32(c, (uint32_t)(int32_t)cs_memFullErr);
        return;
    }
    memcpy(b, "desc", 4);
    put_be32(b + 8, acount);
    if (a && acount) memcpy(b + 12, g2h(a), acount);
    size_t at = 12 + acount;
    put_be32(b + at + 4, ucount);
    for (uint32_t i = 0; u && i < ucount; ++i) put_be16(b + at + 8 + 2 * i, gr16(u + 2 * i));
    at += 8 + 2 * (size_t)ucount;
    put_be16(b + at, (uint16_t)mcode);
    b[at + 2] = mlen;
    if (mlen) memcpy(b + at + 3, g2h(m + 1), mlen);
    int ok = set_tag(&p->icc, 'desc', b, (uint32_t)size);
    free(b);
    if (ok) touch(p);
    R32(c, ok ? 0 : (uint32_t)(int32_t)cs_memFullErr);
}

static CFDictionaryRef localized(const struct icc *icc, uint32_t sig)
{
    int k = find_tag(icc, sig);
    if (k < 0) return NULL;
    const struct tag *t = resolved(icc, k);
    const uint8_t *b = t->data;
    uint32_t n = t->size;
    CFMutableDictionaryRef dict =
        CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    if (n >= 16 && !memcmp(b, "mluc", 4)) {
        uint32_t records = be32(b + 8), record_size = be32(b + 12);
        for (uint32_t r = 0; record_size >= 12 && r < records && 16ull + (r + 1) * record_size <= n; ++r) {
            const uint8_t *e = b + 16 + r * record_size;
            uint32_t length = be32(e + 4), offset = be32(e + 8);
            if ((uint64_t)offset + length > n) continue;
            UniChar *chars = malloc(length + 2);
            for (uint32_t i = 0; i < length / 2; ++i) chars[i] = be16(b + offset + 2 * i);
            char key[6] = {(char)e[0], (char)e[1], '_', (char)e[2], (char)e[3], 0};
            CFStringRef locale = CFStringCreateWithCString(NULL, key, kCFStringEncodingASCII);
            CFStringRef value = CFStringCreateWithCharacters(NULL, chars, (CFIndex)(length / 2));
            if (locale && value) CFDictionarySetValue(dict, locale, value);
            if (locale) CFRelease(locale);
            if (value) CFRelease(value);
            free(chars);
        }
    } else {
        struct description d;
        describe(icc, sig, &d);
        CFStringRef value = d.unicode_count ? CFStringCreateWithCharacters(NULL, d.unicode, (CFIndex)d.unicode_count)
                                            : CFStringCreateWithCString(NULL, d.ascii, kCFStringEncodingASCII);
        if (value && d.ok) CFDictionarySetValue(dict, CFSTR("en_US"), value);
        if (value) CFRelease(value);
    }
    if (!CFDictionaryGetCount(dict)) {
        CFRelease(dict);
        return NULL;
    }
    return dict;
}

BRIDGE(b_CMCopyProfileLocalizedStringDictionary)
{
    PROFILE(0)
    CFDictionaryRef dict = localized(&p->icc, A(c, 1));
    if (A(c, 2)) gw32(A(c, 2), dict ? cf_give(dict) : 0);
    R32(c, dict ? 0 : (uint32_t)(int32_t)cmElementTagNotFound_);
}

struct mluc_entry {
    char key[5];
    CFStringRef value;
};

static void collect(const void *key, const void *value, void *context)
{
    struct mluc_entry **at = context;
    char k[16] = "";
    if (CFGetTypeID(key) != CFStringGetTypeID() || CFGetTypeID(value) != CFStringGetTypeID()) return;
    CFStringGetCString(key, k, sizeof(k), kCFStringEncodingASCII);
    memcpy((*at)->key, k, 2);
    memcpy((*at)->key + 2, k + (k[2] == '_' || k[2] == '-' ? 3 : 2), 2);
    (*at)->value = value;
    ++*at;
}

BRIDGE(b_CMSetProfileLocalizedStringDictionary)
{
    PROFILE(0)
    CFDictionaryRef dict = (CFDictionaryRef)CFA(c, 2);
    if (!dict || CFGetTypeID(dict) != CFDictionaryGetTypeID()) {
        R32(c, (uint32_t)(int32_t)cs_paramErr);
        return;
    }
    CFIndex count = CFDictionaryGetCount(dict);
    struct mluc_entry *entries = calloc((size_t)count + 1, sizeof(*entries)), *at = entries;
    CFDictionaryApplyFunction(dict, collect, &at);
    size_t records = (size_t)(at - entries), size = 16 + 12 * records;
    for (size_t r = 0; r < records; ++r) size += 2 * (size_t)CFStringGetLength(entries[r].value);
    uint8_t *b = calloc(1, size);
    memcpy(b, "mluc", 4);
    put_be32(b + 8, (uint32_t)records);
    put_be32(b + 12, 12);
    size_t data = 16 + 12 * records;
    for (size_t r = 0; r < records; ++r) {
        uint8_t *e = b + 16 + 12 * r;
        memcpy(e, entries[r].key, 4);
        CFIndex n = CFStringGetLength(entries[r].value);
        put_be32(e + 4, (uint32_t)(2 * n));
        put_be32(e + 8, (uint32_t)data);
        for (CFIndex i = 0; i < n; ++i) put_be16(b + data + 2 * i, CFStringGetCharacterAtIndex(entries[r].value, i));
        data += 2 * (size_t)n;
    }
    int ok = set_tag(&p->icc, A(c, 1), b, (uint32_t)size);
    free(b);
    free(entries);
    if (ok) touch(p);
    R32(c, ok ? 0 : (uint32_t)(int32_t)cs_memFullErr);
}

BRIDGE(b_CMCopyProfileLocalizedString)
{
    PROFILE(0)
    CFDictionaryRef dict = localized(&p->icc, A(c, 1));
    CFStringRef wanted = (CFStringRef)CFA(c, 2), key = NULL, value = NULL;
    CFMutableStringRef spelled = wanted ? CFStringCreateMutableCopy(NULL, 0, wanted) : NULL;
    if (spelled && CFStringGetLength(spelled) == 4) CFStringInsert(spelled, 2, CFSTR("_"));
    wanted = spelled;
    if (dict) {
        if (wanted && CFDictionaryGetValue(dict, wanted)) key = wanted;
        else if (CFDictionaryGetValue(dict, CFSTR("en_US"))) key = CFSTR("en_US");
        else {
            const void *keys[1], *values[1];
            if (CFDictionaryGetCount(dict) == 1) {
                CFDictionaryGetKeysAndValues(dict, keys, values);
                key = keys[0];
            } else {
                const void **all = calloc((size_t)CFDictionaryGetCount(dict), sizeof(void *));
                CFDictionaryGetKeysAndValues(dict, all, NULL);
                key = all[0];
                free(all);
            }
        }
        value = CFDictionaryGetValue(dict, key);
    }
    if (A(c, 3)) gw32(A(c, 3), key ? cf_give(CFRetain(key)) : 0);
    if (A(c, 4)) gw32(A(c, 4), value ? cf_give(CFRetain(value)) : 0);
    if (dict) CFRelease(dict);
    if (spelled) CFRelease(spelled);
    R32(c, value ? 0 : (uint32_t)(int32_t)cmElementTagNotFound_);
}

BRIDGE(b_CMCopyProfileDescriptionString)
{
    PROFILE(0)
    struct description d;
    describe(&p->icc, 'desc', &d);
    CFStringRef s = NULL;
    if (d.ok)
        s = d.unicode_count ? CFStringCreateWithCharacters(NULL, d.unicode, (CFIndex)d.unicode_count)
            : d.mac[0]        ? CFStringCreateWithPascalString(NULL, d.mac, kCFStringEncodingMacRoman)
                              : CFStringCreateWithCString(NULL, d.ascii, kCFStringEncodingASCII);
    if (A(c, 1)) gw32(A(c, 1), s ? cf_give(s) : 0);
    R32(c, s ? 0 : (uint32_t)(int32_t)cmProfileError_);
}

static int16_t spool(uint32_t proc, int32_t command, uint32_t cell, uint32_t data, uint32_t refcon)
{
    uint32_t args[4] = {(uint32_t)command, cell, data, refcon};
    return (int16_t)cpu_call(proc, args, 4);
}

BRIDGE(b_CMFlattenProfile)
{
    PROFILE(0)
    uint32_t proc = A(c, 2), refcon = A(c, 3);
    if (A(c, 4)) gw8(A(c, 4), 0);
    if (!proc) {
        R32(c, (uint32_t)(int32_t)cs_paramErr);
        return;
    }
    CFDataRef data = cs_profile_copy_data(p);
    uint32_t cell = gcalloc(1, 4), buffer = gmalloc(PIECE), total = data ? (uint32_t)CFDataGetLength(data) : 0;
    int16_t err = data && cell && buffer ? spool(proc, cmOpenWriteSpool, cell, 0, refcon) : cs_memFullErr;
    int opened = !err;
    for (uint32_t at = 0; !err && at < total;) {
        uint32_t n = total - at < PIECE ? total - at : PIECE;
        memcpy(g2h(buffer), CFDataGetBytePtr(data) + at, n);
        gw32(cell, n);
        err = spool(proc, cmWriteSpool, cell, buffer, refcon);
        at += n;
    }
    if (opened) {
        gw32(cell, 0);
        int16_t e = spool(proc, cmCloseSpool, cell, 0, refcon);
        if (!err) err = e;
    }
    if (data) CFRelease(data);
    if (cell) gfree(cell);
    if (buffer) gfree(buffer);
    R32(c, (uint32_t)(int32_t)err);
}

static int16_t temporary_spec(uint32_t loc, CFDataRef data)
{
    static unsigned serial;
    const char *tmp = getenv("TMPDIR");
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s%sColorSync-%d-%u.icc", tmp && tmp[0] ? tmp : "/tmp",
             tmp && tmp[0] && tmp[strlen(tmp) - 1] == '/' ? "" : "/", getpid(), ++serial);
    int16_t err = write_file(path, data);
    if (err) return err;
    gw16(loc, cmFileBasedProfile);
    return s32_spec_store(loc + 2, path) ? cs_noErr : cs_fnfErr;
}

BRIDGE(b_NCMUnflattenProfile)
{
    uint32_t loc = A(c, 0), proc = A(c, 1), refcon = A(c, 2);
    if (A(c, 3)) gw8(A(c, 3), 0);
    if (!loc || !proc) {
        R32(c, (uint32_t)(int32_t)cs_paramErr);
        return;
    }
    uint32_t cell = gcalloc(1, 4), buffer = gmalloc(PIECE);
    CFMutableDataRef data = CFDataCreateMutable(NULL, 0);
    int16_t err = cell && buffer ? spool(proc, cmOpenReadSpool, cell, 0, refcon) : cs_memFullErr;
    int opened = !err;
    uint32_t want = 128, have = 0;
    while (!err && have < want) {
        uint32_t ask = want - have < PIECE ? want - have : PIECE;
        gw32(cell, ask);
        err = spool(proc, cmReadSpool, cell, buffer, refcon);
        uint32_t got = gr32(cell) > ask ? ask : gr32(cell);
        if (!err && !got) err = cs_eofErr;
        if (err) break;
        CFDataAppendBytes(data, g2h(buffer), (CFIndex)got);
        have += got;
        if (have == 128 && want == 128) want = be32(CFDataGetBytePtr(data));
    }
    if (opened) {
        gw32(cell, 0);
        int16_t e = spool(proc, cmCloseSpool, cell, 0, refcon);
        if (!err) err = e;
    }
    if (!err && !valid_profile(CFDataGetBytePtr(data), (uint32_t)CFDataGetLength(data))) err = cmProfileError_;
    if (!err) {
        int16_t type = (int16_t)gr16(loc);
        if (type == cmNoProfileBase) {
            err = temporary_spec(loc, data);
        } else {
            uint8_t copy[LOC_SIZE];
            copy_location(loc, copy);
            err = type == cmPtrBasedProfile || type == cmBufferBasedProfile ? cmInvalidProfileLocation_
                                                                             : write_location(copy, data);
        }
    }
    CFRelease(data);
    if (cell) gfree(cell);
    if (buffer) gfree(buffer);
    R32(c, (uint32_t)(int32_t)err);
}

struct setting {
    int set;
    uint8_t loc[LOC_SIZE];
    CFDataRef bytes;
};

static struct setting system_setting;
static struct {
    uint32_t space;
    struct setting s;
} space_settings[5] = {{CS4('R', 'G', 'B', ' '), {0}}, {CS4('C', 'M', 'Y', 'K'), {0}}, {CS4('L', 'a', 'b', ' '), {0}},
                       {CS4('X', 'Y', 'Z', ' '), {0}}, {CS4('G', 'R', 'A', 'Y'), {0}}};
static struct {
    uint32_t use;
    struct cs_profile *p;
} use_settings[4] = {{CS4('i', 'n', 'p', 't'), NULL}, {CS4('o', 'u', 't', 'p'), NULL}, {CS4('d', 'p', 'l', 'y'), NULL},
                     {CS4('p', 'r', 'u', 'f'), NULL}};
static uint32_t preferred_cmm = CS4('a', 'p', 'p', 'l');

static int16_t open_setting(const struct setting *s, struct cs_profile **out)
{
    int16_t type = (int16_t)(s->loc[0] | s->loc[1] << 8);
    if (type == cmFileBasedProfile || type == cmPathBasedProfile || !s->bytes) return open_location(s->loc, out);
    struct cs_profile *p = profile_new(CFDataGetBytePtr(s->bytes), (uint32_t)CFDataGetLength(s->bytes), s->loc, s->bytes);
    if (!p) return cmProfileError_;
    *out = p;
    return cs_noErr;
}

static int16_t open_system(struct cs_profile **out)
{
    pthread_mutex_lock(&lock);
    struct setting s = system_setting;
    if (s.bytes) CFRetain(s.bytes);
    pthread_mutex_unlock(&lock);
    if (s.set) {
        int16_t err = open_setting(&s, out);
        if (s.bytes) CFRelease(s.bytes);
        return err;
    }
    ColorSyncProfileRef host = ColorSyncProfileCreateWithDisplayID(CGMainDisplayID());
    if (!host) host = ColorSyncProfileCreateWithName(kColorSyncSRGBProfile);
    int16_t err = open_host(host, out);
    if (host) CFRelease(host);
    return err;
}

int16_t cs_system_profile(uint32_t *guest)
{
    struct cs_profile *p = NULL;
    int16_t err = open_system(&p);
    *guest = err ? 0 : p->guest;
    return err;
}

BRIDGE(b_CMGetSystemProfile)
{
    if (!A(c, 0)) {
        R32(c, (uint32_t)(int32_t)cs_paramErr);
        return;
    }
    uint32_t guest = 0;
    int16_t err = cs_system_profile(&guest);
    gw32(A(c, 0), guest);
    R32(c, (uint32_t)(int32_t)err);
}

static int16_t set_system(const uint8_t *loc)
{
    struct cs_profile *p = NULL;
    int16_t err = open_location(loc, &p);
    if (err) return err;
    if (be32(p->icc.header + 12) != cmDisplayDeviceClass_) {
        close_profile(p);
        return cmProfileError_;
    }
    CFDataRef bytes = cs_profile_copy_data(p);
    close_profile(p);
    pthread_mutex_lock(&lock);
    if (system_setting.bytes) CFRelease(system_setting.bytes);
    system_setting.set = 1;
    memcpy(system_setting.loc, loc, LOC_SIZE);
    system_setting.bytes = bytes;
    pthread_mutex_unlock(&lock);
    CFNotificationCenterPostNotification(CFNotificationCenterGetLocalCenter(), CFSTR("AppleColorSyncPreferencesChangedNotification"),
                                         NULL, NULL, true);
    return cs_noErr;
}

BRIDGE(b_NCMSetSystemProfile)
{
    if (!A(c, 0)) {
        R32(c, (uint32_t)(int32_t)cs_paramErr);
        return;
    }
    uint8_t loc[LOC_SIZE];
    copy_location(A(c, 0), loc);
    int16_t type = (int16_t)(loc[0] | loc[1] << 8);
    R32(c, (uint32_t)(int32_t)(type == cmProcedureBasedProfile || type == cmNoProfileBase ? cmInvalidProfileLocation_
                                                                                          : set_system(loc)));
}

BRIDGE(b_CMSetSystemProfile)
{
    if (!A(c, 0)) {
        R32(c, (uint32_t)(int32_t)cs_paramErr);
        return;
    }
    uint8_t loc[LOC_SIZE] = {cmFileBasedProfile};
    memcpy(loc + 2, g2h(A(c, 0)), 70);
    R32(c, (uint32_t)(int32_t)set_system(loc));
}

static int space_index(uint32_t space)
{
    for (int k = 0; k < 5; ++k)
        if (space_settings[k].space == space) return k;
    return -1;
}

static int use_index(uint32_t use)
{
    for (int k = 0; k < 4; ++k)
        if (use_settings[k].use == use) return k;
    return -1;
}

BRIDGE(b_CMGetDefaultProfileBySpace)
{
    int k = space_index(A(c, 0));
    if (k < 0 || !A(c, 1)) {
        R32(c, (uint32_t)(int32_t)cs_paramErr);
        return;
    }
    gw32(A(c, 1), 0);
    pthread_mutex_lock(&lock);
    struct setting s = space_settings[k].s;
    pthread_mutex_unlock(&lock);
    struct cs_profile *p = NULL;
    int16_t err;
    if (s.set) {
        err = open_setting(&s, &p);
    } else {
        static const CFStringRef *names[5] = {&kColorSyncGenericRGBProfile, &kColorSyncGenericCMYKProfile,
                                              &kColorSyncGenericLabProfile, &kColorSyncGenericXYZProfile,
                                              &kColorSyncGenericGrayProfile};
        ColorSyncProfileRef host = ColorSyncProfileCreateWithName(*names[k]);
        err = open_host(host, &p);
        if (host) CFRelease(host);
    }
    if (!err) gw32(A(c, 1), p->guest);
    R32(c, (uint32_t)(int32_t)err);
}

BRIDGE(b_CMSetDefaultProfileBySpace)
{
    int k = space_index(A(c, 0));
    struct cs_profile *p = cs_profile_of(A(c, 1));
    if (k < 0 || !p) {
        R32(c, (uint32_t)(int32_t)cs_paramErr);
        return;
    }
    int16_t type = (int16_t)(p->loc[0] | p->loc[1] << 8);
    if (type != cmFileBasedProfile && type != cmPathBasedProfile) {
        R32(c, (uint32_t)(int32_t)cmInvalidProfileLocation_);
        return;
    }
    pthread_mutex_lock(&lock);
    space_settings[k].s.set = 1;
    memcpy(space_settings[k].s.loc, p->loc, LOC_SIZE);
    pthread_mutex_unlock(&lock);
    R32(c, 0);
}

BRIDGE(b_CMGetDefaultProfileByUse)
{
    int k = use_index(A(c, 0));
    if (k < 0 || !A(c, 1)) {
        R32(c, (uint32_t)(int32_t)cs_paramErr);
        return;
    }
    gw32(A(c, 1), 0);
    pthread_mutex_lock(&lock);
    struct cs_profile *set = use_settings[k].p;
    if (set) clone_profile(set);
    pthread_mutex_unlock(&lock);
    if (set) {
        gw32(A(c, 1), set->guest);
        R32(c, 0);
        return;
    }
    struct cs_profile *p = NULL;
    int16_t err;
    if (use_settings[k].use == CS4('d', 'p', 'l', 'y')) {
        err = open_system(&p);
    } else {
        ColorSyncProfileRef host = ColorSyncProfileCreateWithName(use_settings[k].use == CS4('o', 'u', 't', 'p')
                                                                      ? kColorSyncGenericCMYKProfile
                                                                      : kColorSyncSRGBProfile);
        err = open_host(host, &p);
        if (host) CFRelease(host);
    }
    if (!err) gw32(A(c, 1), p->guest);
    R32(c, (uint32_t)(int32_t)err);
}

BRIDGE(b_CMSetDefaultProfileByUse)
{
    int k = use_index(A(c, 0));
    struct cs_profile *p = cs_profile_of(A(c, 1));
    if (k < 0 || !p) {
        R32(c, (uint32_t)(int32_t)cs_paramErr);
        return;
    }
    clone_profile(p);
    pthread_mutex_lock(&lock);
    struct cs_profile *old = use_settings[k].p;
    use_settings[k].p = p;
    pthread_mutex_unlock(&lock);
    if (old) close_profile(old);
    R32(c, 0);
}

BRIDGE(b_CMGetPreferredCMM)
{
    if (A(c, 0)) gw32(A(c, 0), preferred_cmm);
    if (A(c, 1)) gw8(A(c, 1), 0);
    R32(c, 0);
}

BRIDGE(b_CMSetPreferredCMM)
{
    if (A(c, 0) && A(c, 0) != CS4('a', 'p', 'p', 'l')) {
        R32(c, (uint32_t)(int32_t)cmCantFindCMM_);
        return;
    }
    preferred_cmm = A(c, 0);
    R32(c, 0);
}

BRIDGE(b_CMGetColorSyncVersion)
{
    if (A(c, 0)) gw32(A(c, 0), 0x450);
    R32(c, A(c, 0) ? 0 : (uint32_t)(int32_t)cs_paramErr);
}

BRIDGE(b_CWGetCMMSignature) { R32(c, CS4('a', 'p', 'p', 'l')); }

static int domain_folder(int16_t domain, char *out, size_t size)
{
    const char *home = s32_home();
    switch (domain) {
    case kUserDomain_: snprintf(out, size, "%s/Library/ColorSync/Profiles", home && home[0] ? home : "/tmp"); return 1;
    case kLocalDomain_: snprintf(out, size, "/Library/ColorSync/Profiles"); return 1;
    case kNetworkDomain_: snprintf(out, size, "/Network/Library/ColorSync/Profiles"); return 1;
    case kSystemDomain_: case kOnSystemDisk_: snprintf(out, size, "/System/Library/ColorSync/Profiles"); return 1;
    }
    return 0;
}

static int mkdirs(const char *path)
{
    char buffer[PATH_MAX];
    strlcpy(buffer, path, sizeof(buffer));
    for (char *p = buffer + 1; *p; ++p) {
        if (*p != '/') continue;
        *p = 0;
        mkdir(buffer, 0755);
        *p = '/';
    }
    return mkdir(buffer, 0755) == 0 || errno == EEXIST;
}

BRIDGE(b_CMGetColorSyncFolderSpec)
{
    char path[PATH_MAX];
    int16_t domain = (int16_t)A(c, 0);
    if (!domain_folder(domain, path, sizeof(path))) {
        R32(c, (uint32_t)(int32_t)cs_paramErr);
        return;
    }
    struct stat st;
    if (stat(path, &st) && (uint8_t)A(c, 1) && domain == kUserDomain_) mkdirs(path);
    if (stat(path, &st) || !S_ISDIR(st.st_mode)) {
        R32(c, (uint32_t)(int32_t)cs_fnfErr);
        return;
    }
    char canonical[PATH_MAX];
    s32_canonical(path, canonical, sizeof(canonical));
    if (A(c, 2)) gw16(A(c, 2), (uint16_t)s32_volume_of(canonical));
    if (A(c, 3)) gw32(A(c, 3), s32_path_node(canonical));
    R32(c, 0);
}

struct found {
    char path[PATH_MAX];
    uint8_t header[128];
};

struct list {
    struct found *items;
    size_t count, room;
};

static int by_name(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

static void consider(struct list *l, const char *path)
{
    uint8_t head[132];
    int fd = open(path, O_RDONLY);
    if (fd < 0) return;
    ssize_t got = pread(fd, head, sizeof(head), 0);
    close(fd);
    if (got != (ssize_t)sizeof(head) || !valid_profile(head, sizeof(head))) return;
    uint8_t *bytes = NULL;
    uint32_t size = 0;
    struct icc icc;
    if (read_file(path, &bytes, &size)) return;
    int ok = icc_parse(bytes, size, &icc);
    free(bytes);
    if (!ok) return;
    struct description d;
    describe(&icc, 'desc', &d);
    icc_free(&icc);
    if (!d.ok) return;
    if (l->count == l->room) {
        l->room = l->room ? l->room * 2 : 32;
        l->items = realloc(l->items, l->room * sizeof(*l->items));
    }
    strlcpy(l->items[l->count].path, path, PATH_MAX);
    memcpy(l->items[l->count].header, head, 128);
    ++l->count;
}

static void scan_folder(struct list *l, const char *folder, int depth)
{
    DIR *dir = opendir(folder);
    if (!dir) return;
    char **names = NULL;
    size_t count = 0, room = 0;
    struct dirent *e;
    while ((e = readdir(dir))) {
        if (e->d_name[0] == '.') continue;
        if (count == room) {
            room = room ? room * 2 : 32;
            names = realloc(names, room * sizeof(*names));
        }
        names[count++] = strdup(e->d_name);
    }
    closedir(dir);
    qsort(names, count, sizeof(*names), by_name);
    for (size_t k = 0; k < count; ++k) {
        char path[PATH_MAX], target[PATH_MAX];
        snprintf(path, sizeof(path), "%s/%s", folder, names[k]);
        struct stat st;
        int is_directory = 0;
        if (!s32_alias_file_target(path, target, sizeof(target), &is_directory)) strlcpy(path, target, sizeof(path));
        if (stat(path, &st) == 0) {
            if (S_ISDIR(st.st_mode)) {
                if (depth == 0) scan_folder(l, path, 1);
            } else if (S_ISREG(st.st_mode)) {
                consider(l, path);
            }
        }
        free(names[k]);
    }
    free(names);
}

static struct list scan_all(void)
{
    static const int16_t domains[4] = {kUserDomain_, kLocalDomain_, kNetworkDomain_, kSystemDomain_};
    struct list l = {0};
    for (int k = 0; k < 4; ++k) {
        char folder[PATH_MAX];
        domain_folder(domains[k], folder, sizeof(folder));
        scan_folder(&l, folder, 0);
    }
    return l;
}

static void write_iterate_data(uint32_t at, const struct found *f, const struct icc *icc, const uint8_t digest[16],
                               uint32_t extras)
{
    struct description d;
    describe(icc, 'desc', &d);
    memset(g2h(at), 0, 668);
    gw32(at, 0x00040000);
    cs_write_header_native(at + 4, f->header);
    gw16(at + 132, (uint16_t)d.script);
    memcpy(g2h(at + 134), d.mac, (size_t)d.mac[0] + 1);
    uint8_t loc[LOC_SIZE];
    path_location(f->path, loc);
    gw16(at + 390, cmPathBasedProfile);
    memcpy(g2h(at + 392), loc + 2, 256);
    uint32_t unicode = extras, ascii = extras + 512, make = extras + 768, md5 = extras + 800;
    gw32(at + 648, d.unicode_count);
    for (uint32_t i = 0; i < d.unicode_count; ++i) gw16(unicode + 2 * i, d.unicode[i]);
    gw32(at + 652, unicode);
    memcpy(g2h(ascii), d.ascii, strlen(d.ascii) + 1);
    gw32(at + 656, ascii);
    memset(g2h(make), 0, 32);
    gw32(make, be32(f->header + 48));
    gw32(make + 4, be32(f->header + 52));
    gw32(at + 660, make);
    memcpy(g2h(md5), digest, 16);
    gw32(at + 664, md5);
}

static uint32_t list_seed(const struct list *l)
{
    uint32_t seed = 2166136261u;
    for (size_t k = 0; k < l->count; ++k) {
        struct stat st;
        stat(l->items[k].path, &st);
        for (const char *p = l->items[k].path; *p; ++p) seed = (seed ^ (uint8_t)*p) * 16777619u;
        seed = (seed ^ (uint32_t)st.st_mtime) * 16777619u;
    }
    return seed ? seed : 1;
}

BRIDGE(b_CMIterateColorSyncFolder)
{
    uint32_t proc = A(c, 0), seed = A(c, 1), count = A(c, 2), refcon = A(c, 3);
    struct list l = scan_all();
    uint32_t now = list_seed(&l);
    int unchanged = seed && gr32(seed) == now;
    if (seed) gw32(seed, now);
    if (count) gw32(count, (uint32_t)l.count);
    int16_t err = cs_noErr;
    uint32_t data = proc && !unchanged ? gcalloc(1, 668 + 816) : 0;
    for (size_t k = 0; data && k < l.count && !err; ++k) {
        uint8_t *bytes = NULL;
        uint32_t size = 0;
        struct icc icc;
        if (read_file(l.items[k].path, &bytes, &size) || !icc_parse(bytes, size, &icc)) {
            free(bytes);
            continue;
        }
        struct cs_profile temp = {0};
        temp.icc = icc;
        temp.original = CFDataCreate(NULL, bytes, size);
        uint8_t digest[16];
        profile_md5(&temp, digest);
        CFRelease(temp.original);
        write_iterate_data(data, &l.items[k], &icc, digest, data + 668);
        icc_free(&icc);
        free(bytes);
        uint32_t args[2] = {data, refcon};
        err = (int16_t)cpu_call(proc, args, 2);
    }
    if (data) gfree(data);
    free(l.items);
    R32(c, (uint32_t)(int32_t)err);
}

struct search {
    uint32_t magic, handle;
    struct list list;
    uint8_t record[44];
    int identifier;
    uint8_t *ident;
    uint32_t ident_size;
};

static int field_match(const uint8_t *header, const uint8_t *rec)
{
    uint32_t mask;
    memcpy(&mask, rec + 36, 4);
    static const struct {
        uint32_t bit;
        int at, rec, words;
    } fields[] = {{0x01, 4, 0, 1}, {0x02, 12, 4, 1}, {0x04, 16, 8, 1}, {0x08, 20, 12, 1},
                  {0x10, 48, 16, 1}, {0x20, 52, 20, 1}, {0x40, 56, 24, 2}, {0x80, 44, 32, 1}};
    for (unsigned k = 0; k < sizeof(fields) / sizeof(fields[0]); ++k) {
        if (!(mask & fields[k].bit)) continue;
        for (int w = 0; w < fields[k].words; ++w) {
            uint32_t want;
            memcpy(&want, rec + fields[k].rec + 4 * w, 4);
            if (be32(header + fields[k].at + 4 * w) != want) return 0;
        }
    }
    return 1;
}

static int read_icc(const char *path, struct icc *icc)
{
    uint8_t *bytes = NULL;
    uint32_t size = 0;
    if (read_file(path, &bytes, &size)) return 0;
    int ok = icc_parse(bytes, size, icc);
    free(bytes);
    return ok;
}

static void calibration(const struct icc *icc, uint16_t date[6])
{
    memset(date, 0, 12);
    int k = find_tag(icc, 'calt');
    if (k < 0) return;
    const struct tag *t = resolved(icc, k);
    if (t->size < 20 || memcmp(t->data, "dtim", 4)) return;
    for (int i = 0; i < 6; ++i) date[i] = be16(t->data + 8 + 2 * i);
}

static int ident_match(const uint8_t *ident, const struct icc *icc)
{
    uint8_t be[128];
    header_from_native(ident, be);
    for (int k = 0; k < 128; ++k) {
        if ((k >= 40 && k < 48) || (k >= 64 && k < 68)) continue;
        if (be[k] != icc->header[k]) return 0;
    }
    struct description d;
    describe(icc, 'desc', &d);
    uint32_t length;
    memcpy(&length, ident + 140, 4);
    if (!length || strncmp((const char *)ident + 144, d.ascii, length) || strlen(d.ascii) + 1 != length) return 0;
    uint16_t date[6], want[6];
    memcpy(want, ident + 128, 12);
    static const uint16_t zero[6];
    if (!memcmp(want, zero, 12)) return 1;
    calibration(icc, date);
    return !memcmp(want, date, 12);
}

static void run_search(struct search *s, uint32_t refcon)
{
    struct list all = scan_all();
    free(s->list.items);
    memset(&s->list, 0, sizeof(s->list));
    uint32_t filter = s->identifier ? 0 : *(uint32_t *)(s->record + 40);
    for (size_t k = 0; k < all.count; ++k) {
        int keep;
        if (s->identifier) {
            struct icc icc = {0};
            keep = read_icc(all.items[k].path, &icc) && ident_match(s->ident, &icc);
            icc_free(&icc);
        } else {
            keep = field_match(all.items[k].header, s->record);
        }
        if (keep && filter) {
            struct cs_profile *p = NULL;
            if (!open_path(all.items[k].path, &p)) {
                uint32_t args[2] = {p->guest, refcon};
                if ((uint8_t)cpu_call(filter, args, 2)) keep = 0;
                close_profile(p);
            }
        }
        if (!keep) continue;
        if (s->list.count == s->list.room) {
            s->list.room = s->list.room ? s->list.room * 2 : 8;
            s->list.items = realloc(s->list.items, s->list.room * sizeof(*s->list.items));
        }
        s->list.items[s->list.count++] = all.items[k];
    }
    free(all.items);
}

static struct search *search_of(uint32_t handle)
{
    if (!handle || !handle_is(handle)) return NULL;
    struct search *s = handle_host(handle);
    return s && s->magic == SEARCH_MAGIC ? s : NULL;
}

static struct search *search_new(void)
{
    struct search *s = calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->magic = SEARCH_MAGIC;
    s->handle = handle_for_opaque(s);
    return s;
}

BRIDGE(b_CMNewProfileSearch)
{
    uint32_t rec = A(c, 0), refcon = A(c, 1), count = A(c, 2), out = A(c, 3);
    if (!rec || !out) {
        R32(c, (uint32_t)(int32_t)cs_paramErr);
        return;
    }
    struct search *s = search_new();
    if (!s) {
        R32(c, (uint32_t)(int32_t)cs_memFullErr);
        return;
    }
    memcpy(s->record, g2h(rec), 44);
    run_search(s, refcon);
    if (count) gw32(count, (uint32_t)s->list.count);
    gw32(out, s->handle);
    R32(c, 0);
}

BRIDGE(b_CMUpdateProfileSearch)
{
    struct search *s = search_of(A(c, 0));
    if (!s) {
        R32(c, (uint32_t)(int32_t)cmInvalidSearch_);
        return;
    }
    run_search(s, A(c, 1));
    if (A(c, 2)) gw32(A(c, 2), (uint32_t)s->list.count);
    R32(c, 0);
}

BRIDGE(b_CMDisposeProfileSearch)
{
    struct search *s = search_of(A(c, 0));
    if (!s) return;
    s->magic = 0;
    handle_drop(s->handle);
    free(s->list.items);
    free(s->ident);
    free(s);
}

BRIDGE(b_CMSearchGetIndProfile)
{
    struct search *s = search_of(A(c, 0));
    uint32_t index = A(c, 1);
    if (!s) {
        R32(c, (uint32_t)(int32_t)cmInvalidSearch_);
        return;
    }
    if (!index || index > s->list.count) {
        R32(c, (uint32_t)(int32_t)cmIndexRangeErr_);
        return;
    }
    struct cs_profile *p = NULL;
    int16_t err = open_path(s->list.items[index - 1].path, &p);
    if (A(c, 2)) gw32(A(c, 2), err ? 0 : p->guest);
    R32(c, (uint32_t)(int32_t)err);
}

BRIDGE(b_CMSearchGetIndProfileFileSpec)
{
    struct search *s = search_of(A(c, 0));
    uint32_t index = A(c, 1);
    if (!s) {
        R32(c, (uint32_t)(int32_t)cmInvalidSearch_);
        return;
    }
    if (!index || index > s->list.count) {
        R32(c, (uint32_t)(int32_t)cmIndexRangeErr_);
        return;
    }
    int ok = A(c, 2) && s32_spec_store(A(c, 2), s->list.items[index - 1].path);
    R32(c, ok ? 0 : (uint32_t)(int32_t)cs_fnfErr);
}

BRIDGE(b_CMCreateProfileIdentifier)
{
    PROFILE(0)
    uint32_t ident = A(c, 1), size = A(c, 2);
    struct description d;
    describe(&p->icc, 'desc', &d);
    uint32_t length = (uint32_t)strlen(d.ascii) + 1, need = IDENT_HEADER + length;
    if (!size) {
        R32(c, (uint32_t)(int32_t)cs_paramErr);
        return;
    }
    if (ident) {
        if (gr32(size) < need) {
            gw32(size, need);
            R32(c, (uint32_t)(int32_t)cs_paramErr);
            return;
        }
        CFDataRef data = cs_profile_copy_data(p);
        uint8_t h[128];
        memcpy(h, data ? CFDataGetBytePtr(data) : p->icc.header, 128);
        if (data) CFRelease(data);
        cs_write_header_native(ident, h);
        uint16_t date[6];
        calibration(&p->icc, date);
        for (int k = 0; k < 6; ++k) gw16(ident + 128 + 2 * (uint32_t)k, date[k]);
        gw32(ident + 140, length);
        memcpy(g2h(ident + 144), d.ascii, length);
    }
    gw32(size, need);
    R32(c, 0);
}

static uint8_t *ident_copy(uint32_t ident, uint32_t *size)
{
    uint32_t length = gr32(ident + 140);
    if (length > 4096) return NULL;
    *size = IDENT_HEADER + length;
    uint8_t *copy = malloc(*size);
    if (copy) memcpy(copy, g2h(ident), *size);
    return copy;
}

BRIDGE(b_CMProfileIdentifierFolderSearch)
{
    uint32_t ident = A(c, 0), count = A(c, 1), out = A(c, 2);
    if (!ident || !out) {
        R32(c, (uint32_t)(int32_t)cs_paramErr);
        return;
    }
    struct search *s = search_new();
    if (!s || !(s->ident = ident_copy(ident, &s->ident_size))) {
        free(s);
        R32(c, (uint32_t)(int32_t)cs_memFullErr);
        return;
    }
    s->identifier = 1;
    run_search(s, 0);
    if (count) gw32(count, (uint32_t)s->list.count);
    gw32(out, s->handle);
    R32(c, 0);
}

BRIDGE(b_CMProfileIdentifierListSearch)
{
    uint32_t ident = A(c, 0), list = A(c, 1), n = A(c, 2), count = A(c, 3), matched = A(c, 4);
    if (!ident || (n && !list) || !count) {
        R32(c, (uint32_t)(int32_t)cs_paramErr);
        return;
    }
    uint32_t room = matched ? gr32(count) : 0, found = 0;
    for (uint32_t k = 0; k < n; ++k) {
        struct cs_profile *p = cs_profile_of(gr32(list + 4 * k));
        CFDataRef data = p ? cs_profile_copy_data(p) : NULL;
        struct icc icc;
        int ok = data && icc_parse(CFDataGetBytePtr(data), (uint32_t)CFDataGetLength(data), &icc);
        if (data) CFRelease(data);
        if (!ok) continue;
        if (ident_match(g2h(ident), &icc)) {
            if (matched && found < room) gw32(matched + 4 * found, gr32(list + 4 * k));
            if (!matched || found < room) ++found;
        }
        icc_free(&icc);
    }
    gw32(count, found);
    R32(c, 0);
}

static int named(const struct icc *icc, const uint8_t **table, uint32_t *count, uint32_t *coords)
{
    int k = find_tag(icc, 'ncl2');
    if (k < 0) return 0;
    const struct tag *t = resolved(icc, k);
    if (t->size < 84 || memcmp(t->data, "ncl2", 4)) return 0;
    *count = be32(t->data + 12);
    *coords = be32(t->data + 16);
    if (*coords > 15 || 84ull + (uint64_t)*count * (38 + 2 * *coords) > t->size) return 0;
    *table = t->data;
    return 1;
}

static void pascal_from(const uint8_t *c32, uint32_t out)
{
    size_t n = strnlen((const char *)c32, 32);
    gw8(out, (uint8_t)n);
    memcpy(g2h(out + 1), c32, n);
}

BRIDGE(b_CMGetNamedColorInfo)
{
    PROFILE(0)
    const uint8_t *t;
    uint32_t count, coords;
    if (!named(&p->icc, &t, &count, &coords)) {
        R32(c, (uint32_t)(int32_t)cmNamedColorNotFound_);
        return;
    }
    if (A(c, 1)) gw32(A(c, 1), coords);
    if (A(c, 2)) gw32(A(c, 2), be32(p->icc.header + 16));
    if (A(c, 3)) gw32(A(c, 3), be32(p->icc.header + 20));
    if (A(c, 4)) gw32(A(c, 4), count);
    if (A(c, 5)) pascal_from(t + 20, A(c, 5));
    if (A(c, 6)) pascal_from(t + 52, A(c, 6));
    R32(c, 0);
}

static void named_values(const uint8_t *t, uint32_t coords, uint32_t index, uint32_t device, uint32_t pcs)
{
    const uint8_t *e = t + 84 + (index - 1) * (38 + 2 * coords);
    if (pcs) {
        memset(g2h(pcs), 0, 8);
        for (int k = 0; k < 3; ++k) gw16(pcs + 2 * (uint32_t)k, be16(e + 32 + 2 * k));
    }
    if (device) {
        memset(g2h(device), 0, 8);
        for (uint32_t k = 0; k < coords && k < 4; ++k) gw16(device + 2 * k, be16(e + 38 + 2 * k));
    }
}

static uint32_t named_index(const uint8_t *t, uint32_t count, uint32_t coords, uint32_t name)
{
    uint8_t n = gr8(name);
    for (uint32_t k = 0; k < count; ++k) {
        const uint8_t *root = t + 84 + k * (38 + 2 * coords);
        if (strnlen((const char *)root, 32) == n && !memcmp(root, g2h(name + 1), n)) return k + 1;
    }
    return 0;
}

BRIDGE(b_CMGetNamedColorValue)
{
    PROFILE(0)
    const uint8_t *t;
    uint32_t count, coords, index;
    if (!A(c, 1) || !named(&p->icc, &t, &count, &coords) || !(index = named_index(t, count, coords, A(c, 1)))) {
        R32(c, (uint32_t)(int32_t)cmNamedColorNotFound_);
        return;
    }
    named_values(t, coords, index, A(c, 2), A(c, 3));
    R32(c, 0);
}

BRIDGE(b_CMGetIndNamedColorValue)
{
    PROFILE(0)
    const uint8_t *t;
    uint32_t count, coords, index = A(c, 1);
    if (!named(&p->icc, &t, &count, &coords) || !index || index > count) {
        R32(c, (uint32_t)(int32_t)cmNamedColorNotFound_);
        return;
    }
    named_values(t, coords, index, A(c, 2), A(c, 3));
    R32(c, 0);
}

BRIDGE(b_CMGetNamedColorIndex)
{
    PROFILE(0)
    const uint8_t *t;
    uint32_t count, coords, index;
    if (!A(c, 1) || !named(&p->icc, &t, &count, &coords) || !(index = named_index(t, count, coords, A(c, 1)))) {
        R32(c, (uint32_t)(int32_t)cmNamedColorNotFound_);
        return;
    }
    if (A(c, 2)) gw32(A(c, 2), index);
    R32(c, 0);
}

BRIDGE(b_CMGetNamedColorName)
{
    PROFILE(0)
    const uint8_t *t;
    uint32_t count, coords, index = A(c, 1);
    if (!named(&p->icc, &t, &count, &coords) || !index || index > count) {
        R32(c, (uint32_t)(int32_t)cmNamedColorNotFound_);
        return;
    }
    if (A(c, 2)) pascal_from(t + 84 + (index - 1) * (38 + 2 * coords), A(c, 2));
    R32(c, 0);
}

static void put_ascii(uint32_t at, const char *text, size_t room)
{
    memset(g2h(at), 0, room);
    memcpy(g2h(at), text, strlen(text) < room ? strlen(text) : room - 1);
}

BRIDGE(b_CMIterateCMMInfo)
{
    uint32_t proc = A(c, 0), count = A(c, 1), refcon = A(c, 2);
    if (count) gw32(count, 1);
    int16_t err = cs_noErr;
    if (proc) {
        uint32_t info = gcalloc(1, 888);
        gw32(info, 888);
        gw32(info + 4, CS4('a', 'p', 'p', 'l'));
        gw32(info + 8, CS4('a', 'p', 'p', 'l'));
        gw32(info + 12, cs_version());
        put_ascii(info + 16, "Apple CMM", 32);
        put_ascii(info + 48, "Default ColorSync Color Matching Method", 256);
        static const char name[] = "Apple CMM", desc[] = "Default ColorSync Color Matching Method";
        gw32(info + 304, sizeof(name) - 1);
        for (size_t k = 0; k + 1 < sizeof(name); ++k) gw16(info + 308 + 2 * (uint32_t)k, (uint8_t)name[k]);
        gw32(info + 372, sizeof(desc) - 1);
        for (size_t k = 0; k + 1 < sizeof(desc); ++k) gw16(info + 376 + 2 * (uint32_t)k, (uint8_t)desc[k]);
        uint32_t args[2] = {info, refcon};
        err = (int16_t)cpu_call(proc, args, 2);
        gfree(info);
    }
    R32(c, (uint32_t)(int32_t)err);
}

static double dict_number(CFDictionaryRef spec, CFStringRef key, double fallback)
{
    CFTypeRef v = CFDictionaryGetValue(spec, key);
    double d = fallback;
    if (v && CFGetTypeID(v) == CFNumberGetTypeID()) CFNumberGetValue(v, kCFNumberDoubleType, &d);
    return d;
}

static uint32_t s15(double v)
{
    return (uint32_t)(int32_t)lround(v * 65536.0);
}

static void xyz_tag(struct icc *icc, uint32_t sig, double x, double y, double z)
{
    uint8_t b[20] = {'X', 'Y', 'Z', ' '};
    put_be32(b + 8, s15(x));
    put_be32(b + 12, s15(y));
    put_be32(b + 16, s15(z));
    set_tag(icc, sig, b, 20);
}

static void text_desc(struct icc *icc, CFStringRef text, const char *fallback)
{
    char ascii[256] = "";
    if (!text || !CFStringGetCString(text, ascii, sizeof(ascii), kCFStringEncodingASCII)) strlcpy(ascii, fallback, sizeof(ascii));
    size_t n = strlen(ascii) + 1, size = 12 + n + 8 + 3 + 67;
    uint8_t *b = calloc(1, size);
    memcpy(b, "desc", 4);
    put_be32(b + 8, (uint32_t)n);
    memcpy(b + 12, ascii, n);
    set_tag(icc, 'desc', b, (uint32_t)size);
    free(b);
}

static int make_display_rgb(struct icc *icc, CFDictionaryRef spec)
{
    static const struct {
        const char *name;
        double x[6];
    } sets[] = {{"sRGB", {0.64, 0.33, 0.30, 0.60, 0.15, 0.06}},     {"CCIR709", {0.64, 0.33, 0.30, 0.60, 0.15, 0.06}},
                {"HDTV", {0.64, 0.33, 0.30, 0.60, 0.15, 0.06}},     {"P22-EBU", {0.64, 0.33, 0.29, 0.60, 0.15, 0.06}},
                {"AdobeRGB98", {0.64, 0.33, 0.21, 0.71, 0.15, 0.06}}, {"WideRGB", {0.735, 0.265, 0.115, 0.826, 0.157, 0.018}},
                {"700/525/450nm", {0.7347, 0.2653, 0.1142, 0.8262, 0.1566, 0.0177}},
                {"Trinitron", {0.625, 0.34, 0.28, 0.595, 0.155, 0.07}}};
    double xy[6] = {0.64, 0.33, 0.30, 0.60, 0.15, 0.06};
    CFTypeRef set = CFDictionaryGetValue(spec, CFSTR("phosphorSet"));
    char name[64] = "";
    if (set && CFGetTypeID(set) == CFStringGetTypeID()) {
        CFStringGetCString(set, name, sizeof(name), kCFStringEncodingASCII);
        for (unsigned k = 0; k < sizeof(sets) / sizeof(sets[0]); ++k)
            if (!strcmp(sets[k].name, name)) memcpy(xy, sets[k].x, sizeof(xy));
    } else {
        static const char *keys[6] = {"phosphorRx", "phosphorRy", "phosphorGx", "phosphorGy", "phosphorBx", "phosphorBy"};
        for (int k = 0; k < 6; ++k) {
            CFStringRef key = CFStringCreateWithCString(NULL, keys[k], kCFStringEncodingASCII);
            xy[k] = dict_number(spec, key, xy[k]);
            CFRelease(key);
        }
    }
    double white_temp = dict_number(spec, CFSTR("targetWhite"), 6500);
    double t = white_temp > 0 ? white_temp : 6500, wx;
    if (t <= 7000) wx = -4.6070e9 / (t * t * t) + 2.9678e6 / (t * t) + 0.09911e3 / t + 0.244063;
    else wx = -2.0064e9 / (t * t * t) + 1.9018e6 / (t * t) + 0.24748e3 / t + 0.237040;
    double wy = -3.0 * wx * wx + 2.870 * wx - 0.275;
    double W[3] = {wx / wy, 1.0, (1 - wx - wy) / wy};
    double P[3][3];
    for (int k = 0; k < 3; ++k) {
        double x = xy[2 * k], y = xy[2 * k + 1];
        P[0][k] = x / y, P[1][k] = 1.0, P[2][k] = (1 - x - y) / y;
    }
    double det = P[0][0] * (P[1][1] * P[2][2] - P[1][2] * P[2][1]) - P[0][1] * (P[1][0] * P[2][2] - P[1][2] * P[2][0]) +
                 P[0][2] * (P[1][0] * P[2][1] - P[1][1] * P[2][0]);
    if (fabs(det) < 1e-12) return 0;
    double inv[3][3] = {{(P[1][1] * P[2][2] - P[1][2] * P[2][1]) / det, (P[0][2] * P[2][1] - P[0][1] * P[2][2]) / det,
                         (P[0][1] * P[1][2] - P[0][2] * P[1][1]) / det},
                        {(P[1][2] * P[2][0] - P[1][0] * P[2][2]) / det, (P[0][0] * P[2][2] - P[0][2] * P[2][0]) / det,
                         (P[0][2] * P[1][0] - P[0][0] * P[1][2]) / det},
                        {(P[1][0] * P[2][1] - P[1][1] * P[2][0]) / det, (P[0][1] * P[2][0] - P[0][0] * P[2][1]) / det,
                         (P[0][0] * P[1][1] - P[0][1] * P[1][0]) / det}};
    double S[3];
    for (int r = 0; r < 3; ++r) S[r] = inv[r][0] * W[0] + inv[r][1] * W[1] + inv[r][2] * W[2];
    static const double bradford[3][3] = {{0.8951, 0.2664, -0.1614}, {-0.7502, 1.7135, 0.0367}, {0.0389, -0.0685, 1.0296}};
    static const double bradford_inv[3][3] = {{0.9869929, -0.1470543, 0.1599627}, {0.4323053, 0.5183603, 0.0492912},
                                              {-0.0085287, 0.0400428, 0.9684867}};
    double D50[3] = {0.9642, 1.0, 0.8249}, cw[3], cd[3];
    for (int r = 0; r < 3; ++r) {
        cw[r] = bradford[r][0] * W[0] + bradford[r][1] * W[1] + bradford[r][2] * W[2];
        cd[r] = bradford[r][0] * D50[0] + bradford[r][1] * D50[1] + bradford[r][2] * D50[2];
    }
    static const uint32_t tags[3] = {'rXYZ', 'gXYZ', 'bXYZ'}, curves[3] = {'rTRC', 'gTRC', 'bTRC'};
    static const char *gammas[3] = {"gammaR", "gammaG", "gammaB"};
    double target = dict_number(spec, CFSTR("targetGamma"), 0);
    for (int k = 0; k < 3; ++k) {
        double v[3] = {P[0][k] * S[k], P[1][k] * S[k], P[2][k] * S[k]}, cone[3], adapted[3];
        for (int r = 0; r < 3; ++r) cone[r] = (bradford[r][0] * v[0] + bradford[r][1] * v[1] + bradford[r][2] * v[2]) * cd[r] / cw[r];
        for (int r = 0; r < 3; ++r) adapted[r] = bradford_inv[r][0] * cone[0] + bradford_inv[r][1] * cone[1] + bradford_inv[r][2] * cone[2];
        xyz_tag(icc, tags[k], adapted[0], adapted[1], adapted[2]);
        CFStringRef key = CFStringCreateWithCString(NULL, gammas[k], kCFStringEncodingASCII);
        double g = target > 0 ? target : dict_number(spec, key, 2.2);
        CFRelease(key);
        uint8_t curve[14] = {'c', 'u', 'r', 'v', 0, 0, 0, 0, 0, 0, 0, 1};
        uint16_t u8f8 = (uint16_t)lround(g * 256.0);
        curve[12] = (uint8_t)(u8f8 >> 8), curve[13] = (uint8_t)u8f8;
        set_tag(icc, curves[k], curve, 14);
    }
    xyz_tag(icc, 'wtpt', W[0], W[1], W[2]);
    memcpy(icc->header + 12, "mntr", 4);
    memcpy(icc->header + 16, "RGB ", 4);
    memcpy(icc->header + 20, "XYZ ", 4);
    memcpy(icc->header + 36, "acsp", 4);
    put_be32(icc->header + 8, 0x02100000);
    put_be32(icc->header + 68, s15(0.9642));
    put_be32(icc->header + 72, s15(1.0));
    put_be32(icc->header + 76, s15(0.8249));
    return 1;
}

BRIDGE(b_CMMakeProfile)
{
    PROFILE(0)
    CFDictionaryRef spec = (CFDictionaryRef)CFA(c, 1);
    CFTypeRef type = spec && CFGetTypeID(spec) == CFDictionaryGetTypeID() ? CFDictionaryGetValue(spec, CFSTR("profileType")) : NULL;
    if (!type || CFGetTypeID(type) != CFStringGetTypeID()) {
        R32(c, (uint32_t)(int32_t)cs_paramErr);
        return;
    }
    int16_t err = cs_noErr;
    if (CFEqual(type, CFSTR("displayRGB"))) {
        if (!make_display_rgb(&p->icc, spec)) err = cs_paramErr;
        else text_desc(&p->icc, CFDictionaryGetValue(spec, CFSTR("description")), "Display RGB");
    } else if (CFEqual(type, CFSTR("displayID"))) {
        int32_t id = 0;
        CFTypeRef v = CFDictionaryGetValue(spec, CFSTR("displayID"));
        if (v && CFGetTypeID(v) == CFNumberGetTypeID()) CFNumberGetValue(v, kCFNumberSInt32Type, &id);
        ColorSyncProfileRef host = ColorSyncProfileCreateWithDisplayID(id ? s32_host_display((uint32_t)id) : CGMainDisplayID());
        CFDataRef data = host ? ColorSyncProfileCopyData(host, NULL) : NULL;
        struct icc icc;
        if (data && icc_parse(CFDataGetBytePtr(data), (uint32_t)CFDataGetLength(data), &icc)) {
            icc_free(&p->icc);
            p->icc = icc;
        } else {
            err = cmProfileError_;
        }
        if (data) CFRelease(data);
        if (host) CFRelease(host);
    } else {
        err = cs_paramErr;
    }
    if (!err) touch(p);
    R32(c, (uint32_t)(int32_t)err);
}

struct device {
    uint32_t cls, id, state, default_profile;
    int registered, has_profiles, has_factory, factory_default;
    uint32_t factory_count, count;
    uint8_t *factory, *profiles;
    CFDictionaryRef name;
    struct device *next;
};

static struct device *devices;
static uint32_t default_devices[5][2];

static int host_display(uint32_t id)
{
    uint32_t list[32], n = 0;
    if (CGGetActiveDisplayList(32, list, &n)) return 0;
    for (uint32_t k = 0; k < n; ++k)
        if (list[k] == s32_host_display(id) || (!id && k == 0)) return 1;
    return 0;
}

static struct device *device_find(uint32_t cls, uint32_t id, int create)
{
    if (cls == cmDisplayDeviceClass_) id = id ? s32_shown_display(id) : s32_shown_main_display();
    for (struct device *d = devices; d; d = d->next)
        if (d->cls == cls && d->id == id) return d;
    if (!create && !(cls == cmDisplayDeviceClass_ && host_display(id))) return NULL;
    struct device *d = calloc(1, sizeof(*d));
    if (!d) return NULL;
    d->cls = cls;
    d->id = id;
    d->registered = create;
    d->default_profile = 1;
    d->next = devices;
    devices = d;
    return d;
}

static int device_known(const struct device *d)
{
    return d && (d->registered || (d->cls == cmDisplayDeviceClass_ && host_display(d->id)));
}

static void notify(CFStringRef name)
{
    CFNotificationCenterPostNotification(CFNotificationCenterGetLocalCenter(), name, NULL, NULL, true);
}

BRIDGE(b_CMRegisterColorDevice)
{
    pthread_mutex_lock(&lock);
    struct device *d = device_find(A(c, 0), A(c, 1), 0);
    int16_t err = cs_noErr;
    if (device_known(d)) {
        err = cmDeviceAlreadyRegistered_;
    } else {
        if (!d) d = device_find(A(c, 0), A(c, 1), 1);
        if (!d) err = cs_memFullErr;
        else {
            d->registered = 1;
            CFTypeRef name = CFA(c, 2);
            if (name) d->name = CFRetain(name);
        }
    }
    pthread_mutex_unlock(&lock);
    if (!err) notify(CFSTR("CMDeviceRegisteredNotification"));
    R32(c, (uint32_t)(int32_t)err);
}

BRIDGE(b_CMUnregisterColorDevice)
{
    pthread_mutex_lock(&lock);
    int16_t err = cmDeviceNotRegistered_;
    for (struct device **at = &devices; *at; at = &(*at)->next) {
        struct device *d = *at;
        if (d->cls != A(c, 0) || d->id != A(c, 1) || !d->registered) continue;
        *at = d->next;
        if (d->name) CFRelease(d->name);
        free(d->factory);
        free(d->profiles);
        free(d);
        err = cs_noErr;
        break;
    }
    pthread_mutex_unlock(&lock);
    if (!err) notify(CFSTR("CMDeviceUnregisteredNotification"));
    R32(c, (uint32_t)(int32_t)err);
}

static int class_index(uint32_t cls)
{
    static const uint32_t classes[5] = {'scnr', 'cmra', 'mntr', 'prtr', 'pruf'};
    for (int k = 0; k < 5; ++k)
        if (classes[k] == cls) return k;
    return -1;
}

BRIDGE(b_CMSetDefaultDevice)
{
    int k = class_index(A(c, 0));
    pthread_mutex_lock(&lock);
    struct device *d = device_find(A(c, 0), A(c, 1), 0);
    int known = device_known(d);
    if (k >= 0 && known) default_devices[k][0] = 1, default_devices[k][1] = d->id;
    pthread_mutex_unlock(&lock);
    if (k >= 0 && known) notify(CFSTR("CMDefaultDeviceNotification"));
    R32(c, (uint32_t)(int32_t)(k < 0 ? cs_paramErr : known ? cs_noErr : cmDeviceNotRegistered_));
}

BRIDGE(b_CMGetDefaultDevice)
{
    int k = class_index(A(c, 0));
    if (k < 0 || !A(c, 1)) {
        R32(c, (uint32_t)(int32_t)cs_paramErr);
        return;
    }
    pthread_mutex_lock(&lock);
    uint32_t id = default_devices[k][0] ? default_devices[k][1] : 0;
    int found = default_devices[k][0];
    if (!found && A(c, 0) == cmDisplayDeviceClass_) id = s32_shown_main_display(), found = 1;
    for (struct device *d = devices; d && !found; d = d->next)
        if (d->cls == A(c, 0) && d->registered) id = d->id, found = 1;
    pthread_mutex_unlock(&lock);
    gw32(A(c, 1), found ? id : 0);
    R32(c, (uint32_t)(int32_t)(found ? cs_noErr : cmDeviceNotRegistered_));
}

enum { PROFILE_INFO = 274 };

static uint8_t *copy_array(uint32_t array, uint32_t *count)
{
    *count = array ? gr32(array) : 0;
    if (*count > 1024) *count = 0;
    uint8_t *copy = malloc((size_t)*count * PROFILE_INFO + 1);
    if (copy && *count) memcpy(copy, g2h(array + 4), (size_t)*count * PROFILE_INFO);
    return copy;
}

static void display_entry(uint32_t id, uint8_t *entry)
{
    memset(entry, 0, PROFILE_INFO);
    uint32_t one = 0x00010000, pid = 1;
    memcpy(entry, &one, 4);
    memcpy(entry + 4, &pid, 4);
    ColorSyncProfileRef host = ColorSyncProfileCreateWithDisplayID(s32_host_display(id));
    CFURLRef url = host ? ColorSyncProfileGetURL(host, NULL) : NULL;
    char path[PATH_MAX];
    if (url && CFURLGetFileSystemRepresentation(url, true, (UInt8 *)path, sizeof(path))) {
        entry[8] = cmPathBasedProfile;
        strlcpy((char *)entry + 10, path, 256);
    }
    if (host) CFRelease(host);
}

static uint8_t *current_profiles(struct device *d, uint32_t *count)
{
    if (d->has_profiles) {
        *count = d->count;
        uint8_t *copy = malloc((size_t)d->count * PROFILE_INFO + 1);
        if (copy) memcpy(copy, d->profiles, (size_t)d->count * PROFILE_INFO);
        return copy;
    }
    if (d->has_factory) {
        *count = d->factory_count;
        uint8_t *copy = malloc((size_t)d->factory_count * PROFILE_INFO + 1);
        if (copy) memcpy(copy, d->factory, (size_t)d->factory_count * PROFILE_INFO);
        return copy;
    }
    if (d->cls == cmDisplayDeviceClass_ && host_display(d->id)) {
        *count = 1;
        uint8_t *one = malloc(PROFILE_INFO);
        display_entry(d->id, one);
        return one;
    }
    *count = 0;
    return malloc(1);
}

static void put_array(uint32_t size_cell, uint32_t array, const uint8_t *items, uint32_t count)
{
    uint32_t need = 4 + count * PROFILE_INFO;
    if (!array) {
        gw32(size_cell, need);
        return;
    }
    uint32_t room = gr32(size_cell), fit = room >= 4 ? (room - 4) / PROFILE_INFO : 0;
    if (fit > count) fit = count;
    gw32(array, fit);
    if (fit) memcpy(g2h(array + 4), items, (size_t)fit * PROFILE_INFO);
    gw32(size_cell, 4 + fit * PROFILE_INFO);
}

BRIDGE(b_CMSetDeviceFactoryProfiles)
{
    pthread_mutex_lock(&lock);
    struct device *d = device_find(A(c, 0), A(c, 1), 0);
    int16_t err = device_known(d) ? cs_noErr : cmDeviceNotRegistered_;
    if (!err) {
        free(d->factory);
        d->factory = copy_array(A(c, 3), &d->factory_count);
        d->has_factory = 1;
        d->factory_default = 1;
        d->default_profile = A(c, 2);
    }
    pthread_mutex_unlock(&lock);
    if (!err) notify(CFSTR("CMDeviceProfilesNotification"));
    R32(c, (uint32_t)(int32_t)err);
}

BRIDGE(b_CMGetDeviceFactoryProfiles)
{
    pthread_mutex_lock(&lock);
    struct device *d = device_find(A(c, 0), A(c, 1), 0);
    int16_t err = device_known(d) ? cs_noErr : cmDeviceNotRegistered_;
    if (!err && !A(c, 3)) err = cs_paramErr;
    if (!err) {
        if (A(c, 2)) gw32(A(c, 2), d->default_profile);
        if (d->has_factory) {
            put_array(A(c, 3), A(c, 4), d->factory, d->factory_count);
        } else {
            uint32_t count;
            uint8_t *items = current_profiles(d, &count);
            put_array(A(c, 3), A(c, 4), items, count);
            free(items);
        }
    }
    pthread_mutex_unlock(&lock);
    R32(c, (uint32_t)(int32_t)err);
}

BRIDGE(b_CMSetDeviceProfiles)
{
    pthread_mutex_lock(&lock);
    struct device *d = device_find(A(c, 0), A(c, 1), 0);
    int16_t err = device_known(d) ? cs_noErr : cmDeviceNotRegistered_;
    if (!err && !A(c, 2) && !A(c, 3)) {
        free(d->profiles);
        d->profiles = NULL;
        d->count = 0;
        d->has_profiles = 0;
    } else if (!err) {
        uint32_t count;
        uint8_t *add = copy_array(A(c, 3), &count);
        if (!d->has_profiles) {
            free(d->profiles);
            d->profiles = current_profiles(d, &d->count);
            d->has_profiles = 1;
        }
        for (uint32_t k = 0; add && k < count; ++k) {
            uint32_t id;
            memcpy(&id, add + k * PROFILE_INFO + 4, 4);
            uint32_t j = 0;
            while (j < d->count && memcmp(d->profiles + j * PROFILE_INFO + 4, &id, 4)) ++j;
            if (j == d->count) {
                d->profiles = realloc(d->profiles, (size_t)(d->count + 1) * PROFILE_INFO);
                ++d->count;
            }
            memcpy(d->profiles + j * PROFILE_INFO, add + k * PROFILE_INFO, PROFILE_INFO);
        }
        free(add);
    }
    pthread_mutex_unlock(&lock);
    if (!err) notify(CFSTR("CMDeviceProfilesNotification"));
    R32(c, (uint32_t)(int32_t)err);
}

BRIDGE(b_CMGetDeviceProfiles)
{
    pthread_mutex_lock(&lock);
    struct device *d = device_find(A(c, 0), A(c, 1), 0);
    int16_t err = device_known(d) ? cs_noErr : cmDeviceNotRegistered_;
    if (!err && !A(c, 2)) err = cs_paramErr;
    if (!err) {
        uint32_t count;
        uint8_t *items = current_profiles(d, &count);
        put_array(A(c, 2), A(c, 3), items, count);
        free(items);
    }
    pthread_mutex_unlock(&lock);
    R32(c, (uint32_t)(int32_t)err);
}

BRIDGE(b_CMSetDeviceDefaultProfileID)
{
    pthread_mutex_lock(&lock);
    struct device *d = device_find(A(c, 0), A(c, 1), 0);
    int16_t err = device_known(d) ? cs_noErr : cmDeviceNotRegistered_;
    if (!err) d->default_profile = A(c, 2);
    pthread_mutex_unlock(&lock);
    if (!err) notify(CFSTR("CMDefaultDeviceProfileNotification"));
    R32(c, (uint32_t)(int32_t)err);
}

BRIDGE(b_CMGetDeviceDefaultProfileID)
{
    pthread_mutex_lock(&lock);
    struct device *d = device_find(A(c, 0), A(c, 1), 0);
    int16_t err = device_known(d) ? cs_noErr : cmDeviceNotRegistered_;
    if (!err && A(c, 2)) gw32(A(c, 2), d->default_profile);
    pthread_mutex_unlock(&lock);
    R32(c, (uint32_t)(int32_t)err);
}

BRIDGE(b_CMSetDeviceProfile)
{
    uint32_t loc = A(c, 4);
    if (!loc) {
        R32(c, (uint32_t)(int32_t)cs_paramErr);
        return;
    }
    pthread_mutex_lock(&lock);
    struct device *d = device_find(A(c, 0), A(c, 1), 0);
    int16_t err = device_known(d) ? cs_noErr : cmDeviceNotRegistered_;
    if (!err) {
        if (!d->has_profiles) {
            free(d->profiles);
            d->profiles = current_profiles(d, &d->count);
            d->has_profiles = 1;
        }
        uint32_t id = A(c, 3) ? A(c, 3) : d->default_profile, j = 0;
        while (j < d->count && memcmp(d->profiles + j * PROFILE_INFO + 4, &id, 4)) ++j;
        if (j == d->count) {
            d->profiles = realloc(d->profiles, (size_t)(d->count + 1) * PROFILE_INFO);
            memset(d->profiles + j * PROFILE_INFO, 0, PROFILE_INFO);
            uint32_t one = 0x00010000;
            memcpy(d->profiles + j * PROFILE_INFO, &one, 4);
            memcpy(d->profiles + j * PROFILE_INFO + 4, &id, 4);
            ++d->count;
        }
        memcpy(d->profiles + j * PROFILE_INFO + 8, g2h(loc), LOC_SIZE);
    }
    pthread_mutex_unlock(&lock);
    if (!err) notify(CFSTR("CMDeviceProfilesNotification"));
    R32(c, (uint32_t)(int32_t)err);
}

BRIDGE(b_CMGetDeviceProfile)
{
    pthread_mutex_lock(&lock);
    struct device *d = device_find(A(c, 0), A(c, 1), 0);
    int16_t err = device_known(d) ? cs_noErr : cmDeviceNotRegistered_;
    if (!err && !A(c, 3)) err = cs_paramErr;
    if (!err) {
        uint32_t count, id = A(c, 2) ? A(c, 2) : d->default_profile, j = 0;
        uint8_t *items = current_profiles(d, &count);
        while (j < count && memcmp(items + j * PROFILE_INFO + 4, &id, 4)) ++j;
        if (j == count && !A(c, 2) && count) j = 0;
        if (j < count) memcpy(g2h(A(c, 3)), items + j * PROFILE_INFO + 8, LOC_SIZE);
        else err = cmDeviceProfilesNotFound_;
        free(items);
    }
    pthread_mutex_unlock(&lock);
    R32(c, (uint32_t)(int32_t)err);
}

BRIDGE(b_CMSetDeviceState)
{
    pthread_mutex_lock(&lock);
    struct device *d = device_find(A(c, 0), A(c, 1), 0);
    int16_t err = device_known(d) ? cs_noErr : cmDeviceNotRegistered_;
    if (!err) d->state = A(c, 2);
    pthread_mutex_unlock(&lock);
    if (!err) notify(CFSTR("CMDeviceStateNotification"));
    R32(c, (uint32_t)(int32_t)err);
}

BRIDGE(b_CMGetDeviceState)
{
    pthread_mutex_lock(&lock);
    struct device *d = device_find(A(c, 0), A(c, 1), 0);
    int16_t err = device_known(d) ? cs_noErr : cmDeviceNotRegistered_;
    if (!err && A(c, 2)) gw32(A(c, 2), d->state);
    pthread_mutex_unlock(&lock);
    R32(c, (uint32_t)(int32_t)err);
}

static void write_device_info(uint32_t at, struct device *d)
{
    uint32_t count;
    uint8_t *items = current_profiles(d, &count);
    free(items);
    gw32(at, 0x00010000);
    gw32(at + 4, d->cls);
    gw32(at + 8, d->id);
    gw32(at + 12, s32_cf_to_guest(kCFPreferencesCurrentUser));
    gw32(at + 16, s32_cf_to_guest(kCFPreferencesAnyHost));
    gw32(at + 20, d->state);
    gw32(at + 24, d->default_profile);
    uint32_t name = gr32(at + 28);
    if (name) gw32(name, d->name ? s32_cf_to_guest(d->name) : 0);
    gw32(at + 32, count);
    gw32(at + 36, 0);
}

BRIDGE(b_CMGetDeviceInfo)
{
    pthread_mutex_lock(&lock);
    struct device *d = device_find(A(c, 0), A(c, 1), 0);
    int16_t err = device_known(d) ? cs_noErr : cmDeviceNotRegistered_;
    if (!err && !A(c, 2)) err = cs_paramErr;
    if (!err) write_device_info(A(c, 2), d);
    pthread_mutex_unlock(&lock);
    R32(c, (uint32_t)(int32_t)err);
}

static void ensure_displays(void)
{
    uint32_t list[32], n = 0;
    if (CGGetActiveDisplayList(32, list, &n)) return;
    for (uint32_t k = 0; k < n; ++k) device_find(cmDisplayDeviceClass_, list[k], 0);
}

BRIDGE(b_CMIterateColorDevices)
{
    uint32_t proc = A(c, 0), count = A(c, 2), refcon = A(c, 3);
    pthread_mutex_lock(&lock);
    ensure_displays();
    uint32_t n = 0;
    for (struct device *d = devices; d; d = d->next) n += device_known(d);
    if (A(c, 1)) gw32(A(c, 1), n);
    if (count) gw32(count, n);
    int16_t err = cs_noErr;
    uint32_t info = proc ? gcalloc(1, 48) : 0;
    for (struct device *d = devices; info && d && !err; d = d->next) {
        if (!device_known(d)) continue;
        gw32(info + 28, info + 40);
        write_device_info(info, d);
        uint32_t args[2] = {info, refcon};
        err = (int16_t)cpu_call(proc, args, 2);
    }
    if (info) gfree(info);
    pthread_mutex_unlock(&lock);
    R32(c, (uint32_t)(int32_t)err);
}

BRIDGE(b_CMIterateDeviceProfiles)
{
    uint32_t proc = A(c, 0), count = A(c, 2), flags = A(c, 3) & 0xf, refcon = A(c, 4);
    pthread_mutex_lock(&lock);
    ensure_displays();
    uint32_t info = gcalloc(1, 48), entry = gcalloc(1, 282), n = 0;
    int16_t err = cs_noErr;
    for (struct device *d = devices; d && !err; d = d->next) {
        if (!device_known(d)) continue;
        uint32_t items_count = 0;
        uint8_t *items = NULL;
        if (flags == 1 && d->has_factory) items = malloc((size_t)d->factory_count * PROFILE_INFO + 1), items_count = d->factory_count,
                                         memcpy(items, d->factory, (size_t)d->factory_count * PROFILE_INFO);
        else if (flags == 2 && d->has_profiles) items = malloc((size_t)d->count * PROFILE_INFO + 1), items_count = d->count,
                                               memcpy(items, d->profiles, (size_t)d->count * PROFILE_INFO);
        else if (flags != 1 && flags != 2) items = current_profiles(d, &items_count);
        if (!items) items = current_profiles(d, &items_count), items_count = flags == 2 ? 0 : items_count;
        gw32(info + 28, 0);
        write_device_info(info, d);
        for (uint32_t k = 0; k < items_count && !err; ++k) {
            ++n;
            if (!proc) continue;
            memset(g2h(entry), 0, 282);
            memcpy(g2h(entry), items + k * PROFILE_INFO, PROFILE_INFO - 4);
            gw32(entry, 0x00020000);
            gw32(entry + 270, s32_cf_to_guest(kCFPreferencesCurrentUser));
            gw32(entry + 274, s32_cf_to_guest(kCFPreferencesAnyHost));
            uint32_t args[3] = {info, entry, refcon};
            err = (int16_t)cpu_call(proc, args, 3);
        }
        free(items);
    }
    gfree(info);
    gfree(entry);
    if (A(c, 1)) gw32(A(c, 1), n);
    if (count) gw32(count, n);
    pthread_mutex_unlock(&lock);
    R32(c, (uint32_t)(int32_t)err);
}

struct display_setting {
    uint32_t id;
    struct cs_profile *profile;
    uint8_t *gamma;
    uint32_t gamma_size;
    struct display_setting *next;
};

static struct display_setting *display_settings;

static struct display_setting *display_setting(uint32_t id, int create)
{
    for (struct display_setting *s = display_settings; s; s = s->next)
        if (s->id == id) return s;
    if (!create) return NULL;
    struct display_setting *s = calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->id = id;
    s->next = display_settings;
    display_settings = s;
    return s;
}

BRIDGE(b_CMGetProfileByAVID)
{
    uint32_t id = A(c, 0) ? s32_host_display(A(c, 0)) : CGMainDisplayID(), out = A(c, 1);
    if (!out) {
        R32(c, (uint32_t)(int32_t)cs_paramErr);
        return;
    }
    gw32(out, 0);
    pthread_mutex_lock(&lock);
    struct display_setting *s = display_setting(id, 0);
    struct cs_profile *p = s ? s->profile : NULL;
    if (p) clone_profile(p);
    pthread_mutex_unlock(&lock);
    int16_t err = cs_noErr;
    if (!p) {
        ColorSyncProfileRef host = ColorSyncProfileCreateWithDisplayID(id);
        err = open_host(host, &p);
        if (host) CFRelease(host);
    }
    if (!err) gw32(out, p->guest);
    R32(c, (uint32_t)(int32_t)err);
}

BRIDGE(b_CMSetProfileByAVID)
{
    uint32_t id = A(c, 0) ? s32_host_display(A(c, 0)) : CGMainDisplayID();
    struct cs_profile *p = cs_profile_of(A(c, 1));
    if (!p) {
        R32(c, (uint32_t)(int32_t)cs_paramErr);
        return;
    }
    clone_profile(p);
    pthread_mutex_lock(&lock);
    struct display_setting *s = display_setting(id, 1);
    struct cs_profile *old = s ? s->profile : NULL;
    if (s) s->profile = p;
    if (id == CGMainDisplayID()) {
        CFDataRef bytes = cs_profile_copy_data(p);
        if (system_setting.bytes) CFRelease(system_setting.bytes);
        system_setting.set = 1;
        memcpy(system_setting.loc, p->loc, LOC_SIZE);
        system_setting.loc[0] = system_setting.loc[0] == cmFileBasedProfile || system_setting.loc[0] == cmPathBasedProfile
                                    ? system_setting.loc[0]
                                    : cmNoProfileBase;
        system_setting.bytes = bytes;
    }
    pthread_mutex_unlock(&lock);
    if (old) close_profile(old);
    notify(CFSTR("CMDisplayDeviceProfilesNotification"));
    R32(c, s ? 0 : (uint32_t)(int32_t)cs_memFullErr);
}

static uint32_t gamma_size(uint32_t gamma)
{
    if (gr32(gamma) == 1) return 40;
    uint32_t channels = gr16(gamma + 4), entries = gr16(gamma + 6), size = gr16(gamma + 8);
    return 10 + channels * entries * size;
}

BRIDGE(b_CMSetGammaByAVID)
{
    uint32_t id = A(c, 0) ? s32_host_display(A(c, 0)) : CGMainDisplayID(), gamma = A(c, 1);
    if (!gamma || gr32(gamma) > 1) {
        R32(c, (uint32_t)(int32_t)cs_paramErr);
        return;
    }
    uint32_t size = gamma_size(gamma);
    if (size > (1u << 20) || !gmem_is_mapped(gamma, size)) {
        R32(c, (uint32_t)(int32_t)cs_paramErr);
        return;
    }
    pthread_mutex_lock(&lock);
    struct display_setting *s = display_setting(id, 1);
    if (s) {
        free(s->gamma);
        s->gamma = malloc(size);
        memcpy(s->gamma, g2h(gamma), size);
        s->gamma_size = size;
    }
    pthread_mutex_unlock(&lock);
    R32(c, s ? 0 : (uint32_t)(int32_t)cs_memFullErr);
}

BRIDGE(b_CMGetGammaByAVID)
{
    uint32_t id = A(c, 0) ? s32_host_display(A(c, 0)) : CGMainDisplayID(), gamma = A(c, 1), size_cell = A(c, 2);
    if (!size_cell) {
        R32(c, (uint32_t)(int32_t)cs_paramErr);
        return;
    }
    pthread_mutex_lock(&lock);
    struct display_setting *s = display_setting(id, 0);
    uint8_t *bytes = NULL;
    uint32_t size = 0;
    if (s && s->gamma) {
        size = s->gamma_size;
        bytes = malloc(size);
        memcpy(bytes, s->gamma, size);
    }
    pthread_mutex_unlock(&lock);
    if (!bytes) {
        enum { ENTRIES = 256 };
        CGGammaValue r[ENTRIES], g[ENTRIES], b[ENTRIES];
        uint32_t got = 0;
        if (CGGetDisplayTransferByTable(id, ENTRIES, r, g, b, &got) || !got) {
            got = ENTRIES;
            for (uint32_t k = 0; k < ENTRIES; ++k) r[k] = g[k] = b[k] = k / (float)(ENTRIES - 1);
        }
        size = 10 + 3 * got * 2;
        bytes = calloc(1, size);
        uint16_t channels = 3, entries = (uint16_t)got, entry = 2;
        memcpy(bytes + 4, &channels, 2);
        memcpy(bytes + 6, &entries, 2);
        memcpy(bytes + 8, &entry, 2);
        CGGammaValue *tables[3] = {r, g, b};
        for (int t = 0; t < 3; ++t)
            for (uint32_t k = 0; k < got; ++k) {
                uint16_t v = (uint16_t)lrintf(tables[t][k] * 65535.0f);
                memcpy(bytes + 10 + 2 * (t * got + k), &v, 2);
            }
    }
    if (gamma) {
        uint32_t room = gr32(size_cell) < size ? gr32(size_cell) : size;
        memcpy(g2h(gamma), bytes, room);
    }
    gw32(size_cell, size);
    free(bytes);
    R32(c, 0);
}

BRIDGE(b_image_failure) { R32(c, (uint32_t)(int32_t)cmspInvalidImageFile_); }
BRIDGE(b_unimp_failure) { R32(c, (uint32_t)(int32_t)cs_unimpErr); }
BRIDGE(b_null_failure) { R32(c, 0); }
static void ps_failure(struct gcall *c, unsigned not_found)
{
    if (A(c, not_found)) gw8(A(c, not_found), 0);
    R32(c, (uint32_t)(int32_t)-175);
}

BRIDGE(b_ps_space) { ps_failure(c, 4); }
BRIDGE(b_ps_rendering) { ps_failure(c, 5); }
BRIDGE(b_ps_size) { ps_failure(c, 3); }

static const struct bridge_def defs[] = {
    BFN("_CMOpenProfile", b_CMOpenProfile),
    BFN("_CMNewProfile", b_CMNewProfile),
    BFN("_CMCopyProfile", b_CMCopyProfile),
    BFN("_CMUpdateProfile", b_CMUpdateProfile),
    BFN("_CMCloseProfile", b_CMCloseProfile),
    BFN("_CMCloneProfileRef", b_CMCloneProfileRef),
    BFN("_CMGetProfileRefCount", b_CMGetProfileRefCount),
    BFN("_CMProfileModified", b_CMProfileModified),
    BFN("_NCMGetProfileLocation", b_NCMGetProfileLocation),
    BFN("_CMGetProfileLocation", b_CMGetProfileLocation),
    BFN("_CMGetProfileHeader", b_CMGetProfileHeader),
    BFN("_CMSetProfileHeader", b_CMSetProfileHeader),
    BFN("_CMGetProfileMD5", b_CMGetProfileMD5),
    BFN("_CMProfileCopyICCData", b_CMProfileCopyICCData),
    BFN("_CMCountProfileElements", b_CMCountProfileElements),
    BFN("_CMProfileElementExists", b_CMProfileElementExists),
    BFN("_CMGetProfileElement", b_CMGetProfileElement),
    BFN("_CMGetPartialProfileElement", b_CMGetPartialProfileElement),
    BFN("_CMSetProfileElement", b_CMSetProfileElement),
    BFN("_CMSetProfileElementSize", b_CMSetProfileElementSize),
    BFN("_CMSetPartialProfileElement", b_CMSetPartialProfileElement),
    BFN("_CMSetProfileElementReference", b_CMSetProfileElementReference),
    BFN("_CMGetIndProfileElementInfo", b_CMGetIndProfileElementInfo),
    BFN("_CMGetIndProfileElement", b_CMGetIndProfileElement),
    BFN("_CMRemoveProfileElement", b_CMRemoveProfileElement),
    BFN("_CMValidateProfile", b_CMValidateProfile),
    BFN("_CMGetScriptProfileDescription", b_CMGetScriptProfileDescription),
    BFN("_CMGetProfileDescriptions", b_CMGetProfileDescriptions),
    BFN("_CMSetProfileDescriptions", b_CMSetProfileDescriptions),
    BFN("_CMCopyProfileLocalizedStringDictionary", b_CMCopyProfileLocalizedStringDictionary),
    BFN("_CMSetProfileLocalizedStringDictionary", b_CMSetProfileLocalizedStringDictionary),
    BFN("_CMCopyProfileLocalizedString", b_CMCopyProfileLocalizedString),
    BFN("_CMCopyProfileDescriptionString", b_CMCopyProfileDescriptionString),
    BFN("_CMFlattenProfile", b_CMFlattenProfile),
    BFN("_NCMUnflattenProfile", b_NCMUnflattenProfile),
    BFN("_CMGetSystemProfile", b_CMGetSystemProfile),
    BFN("_CMSetSystemProfile", b_CMSetSystemProfile),
    BFN("_NCMSetSystemProfile", b_NCMSetSystemProfile),
    BFN("_CMGetDefaultProfileBySpace", b_CMGetDefaultProfileBySpace),
    BFN("_CMSetDefaultProfileBySpace", b_CMSetDefaultProfileBySpace),
    BFN("_CMGetDefaultProfileByUse", b_CMGetDefaultProfileByUse),
    BFN("_CMSetDefaultProfileByUse", b_CMSetDefaultProfileByUse),
    BFN("_CMGetPreferredCMM", b_CMGetPreferredCMM),
    BFN("_CMSetPreferredCMM", b_CMSetPreferredCMM),
    BFN("_CMGetColorSyncVersion", b_CMGetColorSyncVersion),
    BFN("_CWGetCMMSignature", b_CWGetCMMSignature),
    BFN("_CMGetColorSyncFolderSpec", b_CMGetColorSyncFolderSpec),
    BFN("_CMIterateColorSyncFolder", b_CMIterateColorSyncFolder),
    BFN("_CMNewProfileSearch", b_CMNewProfileSearch),
    BFN("_CMUpdateProfileSearch", b_CMUpdateProfileSearch),
    BFN("_CMDisposeProfileSearch", b_CMDisposeProfileSearch),
    BFN("_CMSearchGetIndProfile", b_CMSearchGetIndProfile),
    BFN("_CMSearchGetIndProfileFileSpec", b_CMSearchGetIndProfileFileSpec),
    BFN("_CMCreateProfileIdentifier", b_CMCreateProfileIdentifier),
    BFN("_CMProfileIdentifierFolderSearch", b_CMProfileIdentifierFolderSearch),
    BFN("_CMProfileIdentifierListSearch", b_CMProfileIdentifierListSearch),
    BFN("_CMGetNamedColorInfo", b_CMGetNamedColorInfo),
    BFN("_CMGetNamedColorValue", b_CMGetNamedColorValue),
    BFN("_CMGetIndNamedColorValue", b_CMGetIndNamedColorValue),
    BFN("_CMGetNamedColorIndex", b_CMGetNamedColorIndex),
    BFN("_CMGetNamedColorName", b_CMGetNamedColorName),
    BFN("_CMIterateCMMInfo", b_CMIterateCMMInfo),
    BFN("_CMMakeProfile", b_CMMakeProfile),
    BFN("_CMRegisterColorDevice", b_CMRegisterColorDevice),
    BFN("_CMUnregisterColorDevice", b_CMUnregisterColorDevice),
    BFN("_CMSetDefaultDevice", b_CMSetDefaultDevice),
    BFN("_CMGetDefaultDevice", b_CMGetDefaultDevice),
    BFN("_CMSetDeviceFactoryProfiles", b_CMSetDeviceFactoryProfiles),
    BFN("_CMGetDeviceFactoryProfiles", b_CMGetDeviceFactoryProfiles),
    BFN("_CMSetDeviceProfiles", b_CMSetDeviceProfiles),
    BFN("_CMGetDeviceProfiles", b_CMGetDeviceProfiles),
    BFN("_CMSetDeviceDefaultProfileID", b_CMSetDeviceDefaultProfileID),
    BFN("_CMGetDeviceDefaultProfileID", b_CMGetDeviceDefaultProfileID),
    BFN("_CMSetDeviceProfile", b_CMSetDeviceProfile),
    BFN("_CMGetDeviceProfile", b_CMGetDeviceProfile),
    BFN("_CMSetDeviceState", b_CMSetDeviceState),
    BFN("_CMGetDeviceState", b_CMGetDeviceState),
    BFN("_CMGetDeviceInfo", b_CMGetDeviceInfo),
    BFN("_CMIterateColorDevices", b_CMIterateColorDevices),
    BFN("_CMIterateDeviceProfiles", b_CMIterateDeviceProfiles),
    BFN("_CMGetProfileByAVID", b_CMGetProfileByAVID),
    BFN("_CMSetProfileByAVID", b_CMSetProfileByAVID),
    BFN("_CMGetGammaByAVID", b_CMGetGammaByAVID),
    BFN("_CMSetGammaByAVID", b_CMSetGammaByAVID),
    BFN("_CMValidImage", b_image_failure),
    BFN("_CMGetImageSpace", b_image_failure),
    BFN("_CMEmbedImage", b_image_failure),
    BFN("_CMUnembedImage", b_image_failure),
    BFN("_CMMatchImage", b_image_failure),
    BFN("_CMProofImage", b_image_failure),
    BFN("_CMLinkImage", b_image_failure),
    BFN("_CMCountImageProfiles", b_image_failure),
    BFN("_CMGetIndImageProfile", b_image_failure),
    BFN("_CMSetIndImageProfile", b_image_failure),
    BFN("_CMM_ConcatColorWorld", b_unimp_failure),
    BFN("_CMM_MatchColors", b_unimp_failure),
    BFN("_CMM_CheckColors", b_unimp_failure),
    BFN("_CMM_ValidateProfile", b_unimp_failure),
    BFN("_CMM_MatchBitmap", b_unimp_failure),
    BFN("_CMM_CheckBitmap", b_unimp_failure),
    BFN("_CMM_MatchFloatBitmap", b_unimp_failure),
    BFN("_CMM_CreateLinkProfile", b_unimp_failure),
    BFN("_CMM_GetProperty", b_null_failure),
    BFN("_CMLaunchControlPanel", b_unimp_failure),
    BFN("_CMGetPS2ColorSpace", b_ps_space),
    BFN("_CMGetPS2ColorRenderingIntent", b_ps_space),
    BFN("_CMGetPS2ColorRendering", b_ps_rendering),
    BFN("_CMGetPS2ColorRenderingVMSize", b_ps_size),
};

void bridge_colorsync_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
    bridge_colorsync_match_register();
}
