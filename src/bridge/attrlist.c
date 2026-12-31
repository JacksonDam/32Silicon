#include "bridge.h"
#include "directories.h"
#include "gabi.h"
#include "shown_folder.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/attr.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/vnode.h>
#include <unistd.h>

enum { K_U32 = 1, K_U64, K_TIME, K_REF, K_BYTES };

struct attr {
    uint32_t bit;
    uint8_t kind;
    uint8_t size;
};

/* in the order of the values: an error comes before all others */
static const struct attr common_attrs[] = {
    {0x20000000, K_U32, 4},
    {0x00000001, K_REF, 8},  {0x00000002, K_U32, 4},   {0x00000004, K_BYTES, 8}, {0x00000008, K_U32, 4},
    {0x00000010, K_U32, 4},  {0x00000020, K_BYTES, 8}, {0x00000040, K_BYTES, 8}, {0x00000080, K_BYTES, 8},
    {0x00000100, K_U32, 4},  {0x00000200, K_TIME, 0},  {0x00000400, K_TIME, 0},  {0x00000800, K_TIME, 0},
    {0x00001000, K_TIME, 0}, {0x00002000, K_TIME, 0},  {0x00004000, K_BYTES, 32}, {0x00008000, K_U32, 4},
    {0x00010000, K_U32, 4},  {0x00020000, K_U32, 4},   {0x00040000, K_U32, 4},   {0x00080000, K_U32, 4},
    {0x00100000, K_U32, 4},  {0x00200000, K_U32, 4},   {0x00400000, K_REF, 8},   {0x00800000, K_BYTES, 16},
    {0x01000000, K_BYTES, 16}, {0x02000000, K_U64, 8}, {0x04000000, K_U64, 8},   {0x08000000, K_REF, 8},
    {0x10000000, K_TIME, 0}, {0x40000000, K_U32, 4},
};

static const struct attr volume_attrs[] = {
    {0x00000001, K_U32, 4},  {0x00000002, K_U32, 4},  {0x00000004, K_U64, 8},   {0x00000008, K_U64, 8},
    {0x00000010, K_U64, 8},  {0x00000020, K_U64, 8},  {0x00000040, K_U64, 8},   {0x00000080, K_U32, 4},
    {0x00000100, K_U32, 4},  {0x00000200, K_U32, 4},  {0x00000400, K_U32, 4},   {0x00000800, K_U32, 4},
    {0x00001000, K_REF, 8},  {0x00002000, K_REF, 8},  {0x00004000, K_U32, 4},   {0x00008000, K_REF, 8},
    {0x00010000, K_U64, 8},  {0x00020000, K_BYTES, 32}, {0x00040000, K_BYTES, 16}, {0x40000000, K_BYTES, 40},
};

static const struct attr dir_attrs[] = {
    {0x00000001, K_U32, 4}, {0x00000002, K_U32, 4}, {0x00000004, K_U32, 4},
    {0x00000008, K_U64, 8}, {0x00000010, K_U32, 4}, {0x00000020, K_U64, 8},
};

static const struct attr file_attrs[] = {
    {0x00000001, K_U32, 4}, {0x00000002, K_U64, 8},  {0x00000004, K_U64, 8},  {0x00000008, K_U32, 4},
    {0x00000010, K_U32, 4}, {0x00000020, K_U32, 4},  {0x00000040, K_U32, 4},  {0x00000080, K_U32, 4},
    {0x00000100, K_REF, 8}, {0x00000200, K_U64, 8},  {0x00000400, K_U64, 8},  {0x00000800, K_BYTES, 64},
    {0x00001000, K_U64, 8}, {0x00002000, K_U64, 8},  {0x00004000, K_U32, 4},
};

/* the last three with FSOPT_ATTR_CMN_EXTENDED */
static const struct attr fork_attrs[] = {
    {0x00000001, K_U64, 8}, {0x00000002, K_U64, 8}, {0x00000004, K_REF, 8}, {0x00000008, K_U64, 8}, {0x00000010, K_U64, 8},
};

struct group {
    const struct attr *attrs;
    size_t count;
    uint32_t valid;
};

static const struct group groups[5] = {
    {common_attrs, sizeof(common_attrs) / sizeof(common_attrs[0]), 0x7fffffffu},
    {volume_attrs, sizeof(volume_attrs) / sizeof(volume_attrs[0]), 0x4007ffffu},
    {dir_attrs, sizeof(dir_attrs) / sizeof(dir_attrs[0]), 0x3fu},
    {file_attrs, sizeof(file_attrs) / sizeof(file_attrs[0]), 0x77ffu},
    {fork_attrs, sizeof(fork_attrs) / sizeof(fork_attrs[0]), 0x1fu},
};

static uint32_t align4(uint32_t n) { return (n + 3) & ~3u; }

static int host_list(uint32_t guest, struct attrlist *list, uint32_t *wanted)
{
    if (!guest) return -1;
    memset(list, 0, sizeof(*list));
    list->bitmapcount = gr16(guest);
    list->reserved = gr16(guest + 2);
    uint32_t *masks = &list->commonattr;
    for (int k = 0; k < 5; ++k) masks[k] = gr32(guest + 4 + 4 * (uint32_t)k);
    if (list->bitmapcount != ATTR_BIT_MAP_COUNT) return -1;
    for (int k = 0; k < 5; ++k) {
        uint32_t extra = k == 0 ? ATTR_CMN_RETURNED_ATTRS : k == 1 ? ATTR_VOL_INFO : 0;
        if (masks[k] & ~(groups[k].valid | extra)) return -1;
        wanted[k] = masks[k];
    }
    return 0;
}

struct packer {
    const uint8_t *in;
    uint32_t in_length;
    uint8_t *out;
    uint32_t out_capacity;
    uint32_t fixed;
    uint32_t variable;
    int to_guest;
};

static void put(struct packer *p, uint32_t at, const void *bytes, uint32_t n)
{
    if (at + n <= p->out_capacity) memcpy(p->out + at, bytes, n);
    else if (at < p->out_capacity) memcpy(p->out + at, bytes, p->out_capacity - at);
}

static uint32_t value_size(const struct attr *a, int guest)
{
    if (a->kind == K_TIME) return guest ? 8 : 16;
    return a->size;
}

static int repack_one(struct packer *p, uint32_t *cursor, const struct attr *a)
{
    uint32_t in_size = value_size(a, !p->to_guest), out_size = value_size(a, p->to_guest);
    if (*cursor + in_size > p->in_length) return -1;
    const uint8_t *v = p->in + *cursor;
    if (a->kind == K_TIME) {
        int64_t sec, nsec;
        if (p->to_guest) {
            memcpy(&sec, v, 8);
            memcpy(&nsec, v + 8, 8);
            int32_t g[2] = {(int32_t)sec, (int32_t)nsec};
            put(p, p->fixed, g, 8);
        } else {
            int32_t g[2];
            memcpy(g, v, 8);
            sec = g[0];
            nsec = g[1];
            put(p, p->fixed, &sec, 8);
            put(p, p->fixed + 8, &nsec, 8);
        }
    } else if (a->kind == K_REF) {
        int32_t offset;
        uint32_t length;
        memcpy(&offset, v, 4);
        memcpy(&length, v + 4, 4);
        int64_t data = (int64_t)*cursor + offset;
        if (data < 0 || data + length > p->in_length) length = 0;
        const uint8_t *value = p->in + data;
        char path[PATH_MAX];
        if (p->to_guest && a->bit == ATTR_CMN_FULLPATH && length && strnlen((const char *)value, length) < length) {
            strlcpy(path, (const char *)value, sizeof(path));
            s32_show_folder(path, sizeof(path));
            value = (const uint8_t *)path;
            length = (uint32_t)strlen(path) + 1;
        }
        int32_t new_offset = (int32_t)(p->variable - p->fixed);
        put(p, p->fixed, &new_offset, 4);
        put(p, p->fixed + 4, &length, 4);
        if (length) put(p, p->variable, value, length);
        p->variable += align4(length);
    } else {
        put(p, p->fixed, v, out_size);
    }
    *cursor += in_size;
    p->fixed += out_size;
    return 0;
}

static uint32_t fixed_size(const uint32_t *masks, int guest)
{
    uint32_t n = 0;
    for (int k = 0; k < 5; ++k)
        for (size_t j = 0; j < groups[k].count; ++j)
            if (masks[k] & groups[k].attrs[j].bit) n += value_size(&groups[k].attrs[j], guest);
    return n;
}

static int repack(struct packer *p, uint32_t cursor, const uint32_t *in, const uint32_t *out)
{
    p->variable = p->fixed + fixed_size(out, p->to_guest);
    for (int k = 0; k < 5; ++k) {
        for (size_t j = 0; j < groups[k].count; ++j) {
            const struct attr *a = &groups[k].attrs[j];
            if (!(in[k] & a->bit)) continue;
            if (out[k] & a->bit) {
                if (repack_one(p, &cursor, a) != 0) return -1;
            } else {
                cursor += value_size(a, !p->to_guest);
            }
        }
    }
    return 0;
}

/* where the host puts a common attribute, from the first value on */
static uint32_t place_of(uint32_t bit, uint32_t common)
{
    uint32_t at = 0;
    for (const struct attr *a = common_attrs; a->bit != bit; ++a)
        if (common & a->bit) at += value_size(a, 0);
    return at;
}

/* asked: what the host was asked for, wanted: what the program asked for */
struct request {
    struct attrlist asked;
    uint32_t wanted[5];
    int returned, packed, pack;
};

static int request(uint32_t list_guest, uint64_t options, int packed, struct request *q)
{
    if (host_list(list_guest, &q->asked, q->wanted) != 0) return -1;
    q->returned = (q->wanted[0] & ATTR_CMN_RETURNED_ATTRS) != 0;
    q->wanted[0] &= ~ATTR_CMN_RETURNED_ATTRS;
    q->pack = (options & FSOPT_PACK_INVAL_ATTRS) != 0;
    q->packed = q->pack || packed;
    if (packed) q->asked.commonattr |= ATTR_CMN_RETURNED_ATTRS;
    if ((q->packed || !q->returned) && (q->wanted[2] | q->wanted[3])) q->asked.commonattr |= ATTR_CMN_OBJTYPE;
    /* no volume has sizes of forks, and the host refuses to pack them */
    if (!(options & FSOPT_ATTR_CMN_EXTENDED)) q->asked.forkattr = q->wanted[4] &= ~3u;
    return 0;
}

static uint32_t to_guest_entry(const uint8_t *host, uint32_t host_length, uint8_t *out, uint32_t capacity, const struct request *q)
{
    struct packer p = {host, host_length, out, capacity, 4, 0, 1};
    uint32_t in[5], valid[5], give[5], at = 4, error = 0;
    const int set = (q->asked.commonattr & ATTR_CMN_RETURNED_ATTRS) != 0;
    memcpy(in, &q->asked.commonattr, sizeof(in));
    memcpy(valid, in, sizeof(valid));
    if (set) {
        if (host_length < at + sizeof(valid)) return 0;
        memcpy(valid, host + at, sizeof(valid));
        at += sizeof(valid);
        if (q->packed && (in[0] & ATTR_CMN_ERROR) && at + 4 <= host_length) memcpy(&error, host + at, 4);
    }
    if (set && (error || !q->packed)) {
        memcpy(in, valid, sizeof(in));
    } else if (in[2] | in[3]) {
        /* a folder has no values of files, and a file none of folders */
        uint32_t type = 0, place = at + place_of(ATTR_CMN_OBJTYPE, in[0]);
        if (place + 4 > host_length) return 0;
        memcpy(&type, host + place, 4);
        in[type == VDIR ? 3 : 2] = 0;
    }
    /* it is there without an error only for who gets no set of what is there, or wants all values */
    if (!error && q->returned && !q->pack) valid[0] &= ~ATTR_CMN_ERROR;
    for (int k = 0; k < 5; ++k) {
        valid[k] &= q->wanted[k];
        give[k] = in[k] & (q->pack ? q->wanted[k] : valid[k]);
    }
    if (q->returned) {
        valid[0] |= ATTR_CMN_RETURNED_ATTRS;
        put(&p, p.fixed, valid, sizeof(valid));
        p.fixed += sizeof(valid);
    }
    if (repack(&p, at, in, give) != 0) return 0;
    const uint32_t total = p.variable;
    put(&p, 0, &total, 4);
    return total;
}

static uint32_t show_name(uint8_t *host, uint32_t length, const char *path, uint32_t common)
{
    const char *name = strrchr(path, '/') + 1;
    uint32_t at = 4 + sizeof(attribute_set_t) + place_of(ATTR_CMN_NAME, common), data = align4(length), size = (uint32_t)strlen(name) + 1;
    attrreference_t ref = {(int32_t)(data - at), size};
    memcpy(host + at, &ref, sizeof(ref));
    memcpy(host + data, name, size);
    return data + size;
}

static void get_common(struct gcall *c, int fd, int at, const char *path, uint32_t list_guest, uint32_t buffer, uint32_t size,
                       uint32_t options)
{
    struct request q;
    if (request(list_guest, options, 1, &q) != 0) {
        guest_set_errno(EINVAL);
        R32(c, (uint32_t)-1);
        return;
    }
    size_t host_size = (size_t)size * 2 + 4096;
    uint8_t *host = calloc(1, host_size + PATH_MAX);
    const char *file = at == AT_FDCWD ? s32_program_file(path) : path;
    int shown = at == AT_FDCWD && s32_is_shown_folder(path);
    if (shown) options &= ~(uint32_t)FSOPT_NOFOLLOW;
    int r = path ? getattrlistat(at, file, &q.asked, host, host_size, options | FSOPT_PACK_INVAL_ATTRS)
                 : fgetattrlist(fd, &q.asked, host, host_size, options | FSOPT_PACK_INVAL_ATTRS);
    if (r != 0) {
        guest_set_errno(errno);
        free(host);
        R32(c, (uint32_t)-1);
        return;
    }
    uint32_t host_length;
    memcpy(&host_length, host, 4);
    if (host_length > host_size) host_length = (uint32_t)host_size;
    if ((shown || file != path) && (q.wanted[0] & ATTR_CMN_NAME)) host_length = show_name(host, host_length, path, q.asked.commonattr);
    uint32_t total = to_guest_entry(host, host_length, buffer ? g2h(buffer) : NULL, buffer ? size : 0, &q);
    if (buffer && size >= 4 && !(options & FSOPT_REPORT_FULLSIZE) && total > size) gw32(buffer, size);
    free(host);
    R32(c, 0);
}

static int folder_at(struct gcall *c, unsigned folder, unsigned path) { return A(c, path) && *AS(c, path) == '/' ? AT_FDCWD : (int)A(c, folder); }
static const char *file_at(struct gcall *c, unsigned folder, unsigned path)
{
    return folder_at(c, folder, path) == AT_FDCWD ? s32_system_file(AS(c, path)) : AS(c, path);
}

BRIDGE(b_getattrlist) { get_common(c, -1, AT_FDCWD, s32_system_file(AS(c, 0)), A(c, 1), A(c, 2), A(c, 3), A(c, 4)); }
BRIDGE(b_fgetattrlist) { get_common(c, (int)A(c, 0), AT_FDCWD, NULL, A(c, 1), A(c, 2), A(c, 3), A(c, 4)); }
BRIDGE(b_getattrlistat) { get_common(c, -1, folder_at(c, 0, 1), file_at(c, 0, 1), A(c, 2), A(c, 3), A(c, 4), A(c, 5)); }

static uint8_t *to_host_values(uint32_t list_guest, struct attrlist *list, uint32_t buffer, uint32_t size,
                               uint32_t *host_length, int leading_length)
{
    uint32_t masks[5];
    if (host_list(list_guest, list, masks) != 0) return NULL;
    uint32_t start = leading_length ? 4 : 0;
    uint32_t capacity = size * 2 + 64;
    uint8_t *host = calloc(1, capacity);
    struct packer p = {buffer ? g2h(buffer) : NULL, size, host, capacity, start, 0, 0};
    if (repack(&p, start, masks, masks) != 0) {
        free(host);
        return NULL;
    }
    *host_length = p.variable;
    if (leading_length) memcpy(host, host_length, 4);
    return host;
}

static void set_common(struct gcall *c, int fd, int at, const char *path, uint32_t list_guest, uint32_t buffer, uint32_t size,
                       uint32_t options)
{
    struct attrlist list;
    uint32_t length = 0;
    uint8_t *host = to_host_values(list_guest, &list, buffer, size, &length, 0);
    if (!host) {
        guest_set_errno(EINVAL);
        R32(c, (uint32_t)-1);
        return;
    }
    int r = path ? setattrlistat(at, path, &list, host, length, options) : fsetattrlist(fd, &list, host, length, options);
    if (r) guest_set_errno(errno);
    free(host);
    R32(c, (uint32_t)r);
}

BRIDGE(b_setattrlist) { set_common(c, -1, AT_FDCWD, s32_system_file(AS(c, 0)), A(c, 1), A(c, 2), A(c, 3), A(c, 4)); }
BRIDGE(b_fsetattrlist) { set_common(c, (int)A(c, 0), AT_FDCWD, NULL, A(c, 1), A(c, 2), A(c, 3), A(c, 4)); }
BRIDGE(b_setattrlistat) { set_common(c, -1, folder_at(c, 0, 1), file_at(c, 0, 1), A(c, 2), A(c, 3), A(c, 4), A(c, 5)); }

static uint32_t convert_entries(const uint8_t *host, uint32_t host_length, uint32_t count, uint32_t buffer, uint32_t size,
                                const struct request *q)
{
    uint32_t in = 0, out = 0;
    for (uint32_t k = 0; k < count && in + 4 <= host_length; ++k) {
        uint32_t entry;
        memcpy(&entry, host + in, 4);
        if (!entry || in + entry > host_length) break;
        uint8_t scratch[8192];
        uint32_t n = to_guest_entry(host + in, entry, scratch, sizeof(scratch), q);
        if (!n || out + n > size) break;
        memcpy(g2h(buffer + out), scratch, n);
        out += align4(n);
        in += entry;
    }
    return out;
}

static int32_t directory_entries(struct gcall *c)
{
    struct request q;
    int fd = (int)A(c, 0);
    uint32_t buffer = A(c, 2), size = A(c, 3), wanted = A(c, 4) ? gr32(A(c, 4)) : 0;
    off_t at = lseek(fd, 0, SEEK_CUR);
    if (at < 0) return -1;
    int copy = openat(fd, ".", O_RDONLY | O_DIRECTORY);
    struct s32_dir *dir = copy >= 0 ? s32_fdopendir(copy) : NULL;
    if (!dir || !wanted || request(A(c, 1), FSOPT_PACK_INVAL_ATTRS, 1, &q) != 0 || q.returned) {
        if (dir) s32_closedir(dir);
        else if (copy >= 0) close(copy);
        errno = EINVAL;
        return -1;
    }
    uint32_t count = 0, used = 0;
    int full = 0;
    s32_seekdir(dir, (long)at + 2);
    const struct dirent *e;
    while (!full && (e = s32_readdir(dir))) {
        uint8_t host[4096] = {0}, entry[4096];
        ++at;
        if (getattrlistat(fd, e->d_name, &q.asked, host, sizeof(host), FSOPT_NOFOLLOW | FSOPT_PACK_INVAL_ATTRS) != 0) {
            if (errno != EINVAL) continue;
            s32_closedir(dir);
            return -1;
        }
        uint32_t n = to_guest_entry(host, sizeof(host), entry, sizeof(entry), &q);
        full = count == wanted || used + n > size;
        if (full) {
            --at;
            break;
        }
        memcpy(g2h(buffer + used), entry, n);
        used += n;
        ++count;
    }
    s32_closedir(dir);
    lseek(fd, at, SEEK_SET);
    if (full && !count) {
        errno = EINVAL;
        return -1;
    }
    gw32(A(c, 4), count);
    if (A(c, 5)) gw32(A(c, 5), (uint32_t)at);
    if (A(c, 6)) {
        struct stat st;
        gw32(A(c, 6), fstat(fd, &st) == 0 ? (uint32_t)st.st_mtimespec.tv_sec ^ (uint32_t)st.st_mtimespec.tv_nsec : 0);
    }
    return !full;
}

/* An entry of the host is never shorter than the program's, so what the host puts into the same room fits. */
BRIDGE(b_getattrlistbulk)
{
    struct request q;
    int count = -1;
    const uint32_t buffer = A(c, 2), size = A(c, 3);
    const uint64_t options = (uint64_t)AQ(c, 4);
    uint8_t *host = calloc(1, (size_t)size + 8);
    if (!buffer || !host || request(A(c, 1), options, 0, &q) != 0) errno = EINVAL;
    else count = getattrlistbulk((int)A(c, 0), &q.asked, host, size, options);
    if (count < 0) guest_set_errno(errno);
    uint32_t in = 0, out = 0;
    int k = 0;
    for (; k < count; ++k) {
        uint32_t entry;
        memcpy(&entry, host + in, 4);
        if (!entry || in + entry > size) break;
        const uint32_t n = to_guest_entry(host + in, entry, g2h(buffer + out), size - out, &q);
        const uint32_t whole = (n + 7) & ~7u;
        if (!n || out + whole > size) break;
        memset(g2h(buffer + out + n), 0, whole - n);
        gw32(buffer + out, whole);
        out += whole;
        in += entry;
    }
    free(host);
    R32(c, (uint32_t)(count < 0 ? count : k));
}

BRIDGE(b_getdirentriesattr)
{
    int32_t r = directory_entries(c);
    if (r < 0) guest_set_errno(errno);
    R32(c, (uint32_t)r);
}

BRIDGE(b_searchfs)
{
    uint32_t block = A(c, 1);
    if (!block) {
        guest_set_errno(EINVAL);
        R32(c, (uint32_t)-1);
        return;
    }
    struct attrlist searched;
    struct request q;
    uint32_t search_masks[5];
    if (request(gr32(block), 0, 0, &q) != 0 ||
        host_list(block + 40, &searched, search_masks) != 0) {
        guest_set_errno(EINVAL);
        R32(c, (uint32_t)-1);
        return;
    }
    uint32_t length1 = 0, length2 = 0;
    struct attrlist scratch;
    uint8_t *params1 = to_host_values(block + 40, &scratch, gr32(block + 24), gr32(block + 28), &length1, 1);
    uint8_t *params2 = to_host_values(block + 40, &scratch, gr32(block + 32), gr32(block + 36), &length2, 1);
    uint32_t size = gr32(block + 8);
    size_t host_size = (size_t)size * 2 + 4096;
    uint8_t *host = calloc(1, host_size);
    struct fssearchblock fs;
    memset(&fs, 0, sizeof(fs));
    fs.returnattrs = &q.asked;
    fs.returnbuffer = host;
    fs.returnbuffersize = host_size;
    fs.maxmatches = gr32(block + 12);
    fs.timelimit.tv_sec = (int32_t)gr32(block + 16);
    fs.timelimit.tv_usec = (int32_t)gr32(block + 20);
    fs.searchparams1 = params1;
    fs.sizeofsearchparams1 = length1;
    fs.searchparams2 = params2;
    fs.sizeofsearchparams2 = length2;
    fs.searchattrs = searched;
    unsigned long matches = 0;
    int r = (params1 && params2) ? searchfs(AS(c, 0), &fs, &matches, A(c, 3), A(c, 4), AP(c, 5)) : -1;
    if (!params1 || !params2) errno = EINVAL;
    int saved = errno;
    if (r == 0 || (r < 0 && saved == EAGAIN)) convert_entries(host, (uint32_t)host_size, (uint32_t)matches, gr32(block + 4), size, &q);
    if (A(c, 2)) gw32(A(c, 2), (uint32_t)matches);
    free(host);
    free(params1);
    free(params2);
    if (r) guest_set_errno(saved);
    R32(c, (uint32_t)r);
}

static const struct bridge_def defs[] = {
    BFN("_getattrlist", b_getattrlist),
    BFN("_getattrlistat", b_getattrlistat),
    BFN("_setattrlistat", b_setattrlistat),
    BFN("_getattrlistbulk", b_getattrlistbulk),
    BFN("_fgetattrlist", b_fgetattrlist),
    BFN("_setattrlist", b_setattrlist),
    BFN("_fsetattrlist", b_fsetattrlist),
    BFN("_getdirentriesattr", b_getdirentriesattr),
    BFN("_searchfs", b_searchfs),
};

void bridge_attrlist_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
