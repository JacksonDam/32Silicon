#include "bridge.h"
#include "carbon_files.h"
#include "cf.h"
#include "objc.h"
#include "../loader/loader.h"
#include "../log.h"

#include <CoreServices/CoreServices.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <unistd.h>

enum {
    RES_CHANGED = 0x02,
    RES_PROTECTED = 0x08,
    RES_LOCKED = 0x10,
    MAP_CHANGED = 0x20,
    MAP_COMPACT = 0x40,
    MAP_READ_ONLY = 0x80,
    HANDLE_LOCKED = 0x80,
};

struct rentry {
    uint32_t type;
    int16_t id;
    uint8_t attrs;
    uint8_t has_name;
    uint8_t name[256];
    uint32_t offset;
    uint32_t length;
    uint32_t handle;
    int changed;
    int resized;
    uint32_t new_length;
    int localized;
};

struct rmap {
    int16_t refnum;
    uint32_t node;
    int resource;
    int writable;
    uint8_t *bytes;
    size_t size;
    uint16_t attrs;
    int changed;
    struct rentry **entries;
    size_t count, room;
    struct rmap *below;
    int detached;
    struct rmap *next_detached;
    int16_t localized;
};

static pthread_mutex_t lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;
static pthread_once_t once = PTHREAD_ONCE_INIT;
static struct rmap *top, *current, *detached_maps;
static int16_t res_error;
static uint8_t res_load = 1;
static int16_t application_refnum;

static uint16_t be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8), p[1] = (uint8_t)v; }
static void put32(uint8_t *p, uint32_t v) { put16(p, (uint16_t)(v >> 16)), put16(p + 2, (uint16_t)v); }

static uint8_t *read_fd(int fd, size_t *size)
{
    uint8_t *bytes = NULL;
    size_t used = 0, room = 0;
    for (;;) {
        if (used == room) {
            room = room ? room * 2 : 65536;
            uint8_t *grown = realloc(bytes, room);
            if (!grown) break;
            bytes = grown;
        }
        ssize_t n = pread(fd, bytes + used, room - used, (off_t)used);
        if (n <= 0) break;
        used += (size_t)n;
    }
    *size = used;
    return bytes;
}

static int valid_map(const uint8_t *b, size_t size)
{
    if (size < 16) return 0;
    uint32_t data = be32(b), map = be32(b + 4), data_size = be32(b + 8), map_size = be32(b + 12);
    if ((uint64_t)data + data_size > size || (uint64_t)map + map_size > size || map_size < 30) return 0;
    uint16_t types = be16(b + map + 24);
    return types + 2u <= map_size;
}

static void add_entry(struct rmap *m, struct rentry *e)
{
    if (m->count == m->room) {
        m->room = m->room ? m->room * 2 : 16;
        m->entries = realloc(m->entries, m->room * sizeof(*m->entries));
    }
    m->entries[m->count++] = e;
}

static void parse_map(struct rmap *m)
{
    const uint8_t *b = m->bytes;
    uint32_t data_offset = be32(b), map_offset = be32(b + 4), map_size = be32(b + 12);
    const uint8_t *map = b + map_offset;
    m->attrs = be16(map + 22) & ~(MAP_CHANGED | MAP_COMPACT);
    uint32_t type_list = be16(map + 24), name_list = be16(map + 26);
    if (type_list + 2 > map_size) return;
    const uint8_t *types = map + type_list;
    int type_count = (int16_t)be16(types) + 1;
    for (int k = 0; k < type_count; ++k) {
        if (type_list + 2 + 8u * (uint32_t)(k + 1) > map_size) return;
        const uint8_t *entry = types + 2 + 8 * k;
        int items = (int16_t)be16(entry + 4) + 1;
        uint32_t refs = type_list + be16(entry + 6);
        for (int j = 0; j < items; ++j) {
            if (refs + 12u * (uint32_t)(j + 1) > map_size) return;
            const uint8_t *ref = map + refs + 12 * j;
            uint32_t offset = data_offset + (be32(ref + 4) & 0xffffff);
            if ((uint64_t)offset + 4 > m->size) continue;
            uint32_t length = be32(b + offset);
            if ((uint64_t)offset + 4 + length > m->size) continue;
            struct rentry *e = calloc(1, sizeof(*e));
            e->type = be32(entry);
            e->id = (int16_t)be16(ref);
            e->attrs = ref[4];
            e->offset = offset + 4;
            e->length = length;
            int16_t name_offset = (int16_t)be16(ref + 2);
            if (name_offset >= 0 && (size_t)name_list + (size_t)name_offset < map_size) {
                const uint8_t *n = map + name_list + name_offset;
                if ((size_t)name_list + (size_t)name_offset + 1 + n[0] <= map_size) {
                    memcpy(e->name, n, (size_t)n[0] + 1);
                    e->has_name = 1;
                }
            }
            add_entry(m, e);
        }
    }
}

static struct rmap *find_map(int16_t refnum)
{
    struct rmap *m = top;
    while (m && m->refnum != refnum && (!refnum || m->localized != refnum)) m = m->below;
    for (struct rmap *d = detached_maps; !m && d; d = d->next_detached) {
        if (d->refnum == refnum) m = d;
    }
    return m;
}

static struct rmap *map_for_node(uint32_t node, int resource, int writable_only)
{
    for (struct rmap *m = top; m; m = m->below) {
        if (m->node == node && m->resource == resource && m->writable >= writable_only) return m;
    }
    for (struct rmap *m = detached_maps; m; m = m->next_detached) {
        if (m->node == node && m->resource == resource && m->writable >= writable_only) return m;
    }
    return NULL;
}

static void unlink_map(struct rmap *m)
{
    struct rmap **link = m->detached ? &detached_maps : &top;
    while (*link && *link != m) link = m->detached ? &(*link)->next_detached : &(*link)->below;
    if (*link) *link = m->detached ? m->next_detached : m->below;
    m->detached = 0;
    m->next_detached = NULL;
}

static void detach_map(struct rmap *m)
{
    if (current == m) current = m->below ? m->below : NULL;
    unlink_map(m);
    if (!current) current = top;
    m->below = NULL;
    m->detached = 1;
    m->next_detached = detached_maps;
    detached_maps = m;
}

static int16_t open_map(const char *path, int resource, int8_t permission, struct rmap **out)
{
    char clean[PATH_MAX];
    s32_canonical(path, clean, sizeof(clean));
    if (permission != fsCurPerm && permission != fsRdPerm) {
        struct rmap *existing = map_for_node(s32_node_id(clean), resource, 1);
        if (existing) {
            *out = existing;
            return noErr;
        }
    }
    int16_t refnum;
    int16_t err = s32_open_fork(clean, resource, permission, &refnum);
    if (err) return err;
    struct s32_fork fork;
    s32_fork_info(refnum, &fork);
    size_t size = 0;
    uint8_t *bytes = read_fd(fork.fd, &size);
    if (!bytes || !valid_map(bytes, size)) {
        free(bytes);
        s32_fork_close(refnum);
        return size < 16 ? eofErr : mapReadErr;
    }
    struct rmap *m = calloc(1, sizeof(*m));
    m->bytes = bytes;
    m->size = size;
    m->refnum = refnum;
    m->node = fork.node;
    m->resource = resource;
    m->writable = fork.writable;
    parse_map(m);
    m->below = top;
    top = m;
    s32_debug("resources: opened %s%s as %d", clean, resource ? " (resource fork)" : "", refnum);
    *out = m;
    return noErr;
}

static void open_application_maps(void);
static void ensure_open(void) { pthread_once(&once, open_application_maps); }

/* A bundle's localized resources stand before its plain ones and replace those of the same type and ID; the two files count as one. */
static void join_maps(struct rmap *m, struct rmap *localized)
{
    unlink_map(localized);
    m->bytes = realloc(m->bytes, m->size + localized->size);
    memcpy(m->bytes + m->size, localized->bytes, localized->size);
    for (size_t k = 0; k < localized->count; ++k) {
        localized->entries[k]->offset += (uint32_t)m->size;
        localized->entries[k]->localized = 1;
    }
    size_t changed = localized->count;
    for (size_t k = 0; k < m->count; ++k) {
        struct rentry *e = m->entries[k];
        size_t j = 0;
        while (j < changed && (localized->entries[j]->type != e->type || localized->entries[j]->id != e->id)) ++j;
        if (j < changed) free(e);
        else add_entry(localized, e);
    }
    free(m->entries);
    m->entries = localized->entries;
    m->count = localized->count;
    m->room = localized->room;
    m->size += localized->size;
    m->localized = localized->refnum;
    free(localized->bytes);
    free(localized);
}

static struct rmap *open_bundle_map(CFBundleRef bundle, struct rmap **localized)
{
    char path[PATH_MAX], other[PATH_MAX];
    int have = cf_bundle_resource_file(bundle, 0, path, sizeof(path)), have_other = cf_bundle_resource_file(bundle, 1, other, sizeof(other));
    struct rmap *m = NULL, *l = NULL;
    if (have && open_map(path, 0, fsRdPerm, &m) != noErr) m = NULL;
    if (have_other && open_map(other, 0, fsRdPerm, &l) != noErr) l = NULL;
    if (localized) *localized = l;
    else if (m && l) join_maps(m, l);
    else if (l) m = l;
    if (m || l) current = localized && l ? l : m;
    return m;
}

int16_t s32_bundle_resources_open(CFBundleRef bundle, int16_t *localized)
{
    ensure_open();
    pthread_mutex_lock(&lock);
    struct rmap *l = NULL, *m = open_bundle_map(bundle, localized ? &l : NULL);
    if (localized) *localized = l ? l->refnum : -1;
    int16_t refnum = m ? m->refnum : -1;
    pthread_mutex_unlock(&lock);
    return refnum;
}

static void open_application_maps(void)
{
    CFBundleRef bundle = s32_guest_bundle_path() ? cf_main_bundle() : NULL;
    if (!bundle) return;
    pthread_mutex_lock(&lock);
    struct rmap *m = open_bundle_map(bundle, NULL);
    if (m) application_refnum = m->refnum;
    pthread_mutex_unlock(&lock);
}

const char *s32_resource_map_path(int16_t refnum)
{
    pthread_mutex_lock(&lock);
    struct rmap *m = find_map(refnum);
    uint32_t node = m ? m->node : 0;
    pthread_mutex_unlock(&lock);
    return node ? s32_node_path(node) : NULL;
}

int16_t s32_application_resource_file(void)
{
    ensure_open();
    return application_refnum;
}

void s32_res_error_set(int16_t err) { res_error = err; }

static void swap16_at(uint8_t *p, uint32_t at)
{
    uint8_t t = p[at];
    p[at] = p[at + 1];
    p[at + 1] = t;
}

static void swap32_at(uint8_t *p, uint32_t at)
{
    uint8_t a = p[at], b = p[at + 1];
    p[at] = p[at + 3];
    p[at + 1] = p[at + 2];
    p[at + 2] = b;
    p[at + 3] = a;
}

static uint32_t read16_in(const uint8_t *p, uint32_t at, int big)
{
    return big ? (uint32_t)p[at] << 8 | p[at + 1] : (uint32_t)p[at + 1] << 8 | p[at];
}

static void swap_words(uint8_t *p, uint32_t at, int count)
{
    for (int k = 0; k < count; ++k) swap16_at(p, at + 2 * (uint32_t)k);
}

static int flip_color_table(uint8_t *p, uint32_t length, uint32_t at, int big)
{
    if (at + 8 > length) return 0;
    uint32_t n = read16_in(p, at + 6, big) + 1;
    if (at + 8 + 8 * n > length) return 0;
    swap32_at(p, at);
    swap16_at(p, at + 4);
    swap16_at(p, at + 6);
    swap_words(p, at + 8, (int)(4 * n));
    return 1;
}

static int bitmap_bytes(const uint8_t *p, uint32_t at, int big, uint32_t *bytes)
{
    int height = (int16_t)read16_in(p, at + 10, big) - (int16_t)read16_in(p, at + 6, big);
    if (height < 0) return 0;
    *bytes = (read16_in(p, at + 4, big) & 0x3fff) * (uint32_t)height;
    return 1;
}

static void flip_cicn(uint8_t *p, uint32_t length, int big)
{
    enum { MASK = 50, BMAP = 64, DATA = 82 };
    uint32_t mask, bmap;
    if (length < DATA || !bitmap_bytes(p, MASK, big, &mask) || !bitmap_bytes(p, BMAP, big, &bmap)) return;
    if (!flip_color_table(p, length, DATA + mask + bmap, big)) return;
    static const uint8_t longs[] = {0, 18, 22, 26, 38, 42, 46, MASK, BMAP, 78};
    for (size_t k = 0; k < sizeof(longs); ++k) swap32_at(p, longs[k]);
    swap_words(p, 4, 7);
    swap_words(p, 30, 4);
    swap_words(p, MASK + 4, 5);
    swap_words(p, BMAP + 4, 5);
}

static void flip_bndl(uint8_t *p, uint32_t length, int big)
{
    if (length < 8) return;
    uint32_t types = read16_in(p, 6, big) + 1, at = 8;
    for (uint32_t k = 0; k < types; ++k) {
        if (at + 6 > length) return;
        uint32_t ids = read16_in(p, at + 4, big) + 1;
        if (at + 6 + 4 * ids > length) return;
        swap32_at(p, at);
        swap_words(p, at + 4, (int)(1 + 2 * ids));
        at += 6 + 4 * ids;
    }
    swap32_at(p, 0);
    swap_words(p, 4, 2);
}

static uint32_t positioning_at(const uint8_t *p, uint32_t length, uint32_t title)
{
    if (title >= length) return 0;
    uint32_t at = title + 1 + p[title];
    if (at & 1) ++at;
    return at + 2 <= length ? at : 0;
}

static void flip_ditl(uint8_t *p, uint32_t length, int big)
{
    if (length < 2) return;
    int count = (int16_t)read16_in(p, 0, big) + 1;
    uint32_t at = 2;
    for (int k = 0; k < count; ++k) {
        if (at + 14 > length) return;
        uint8_t type = p[at + 12] & 0x7F, size = p[at + 13];
        if (at + 14 + size > length) return;
        if ((type == 7 || type == 32 || type == 64) && size >= 2) swap16_at(p, at + 14);
        if (type == 1 && size >= 4) swap_words(p, at + 14, size / 2 < 3 ? size / 2 : 3);
        swap32_at(p, at);
        swap_words(p, at + 4, 4);
        at += 14 + size + (size & 1);
    }
    swap16_at(p, 0);
}

static void flip_xmnu(uint8_t *p, uint32_t length, int big)
{
    if (length < 4) return;
    uint32_t count = read16_in(p, 2, big), at = 4;
    for (uint32_t k = 0; k < count; ++k) {
        if (at + 2 > length) return;
        uint32_t key = read16_in(p, at, big);
        if (key == 1 && at + 30 > length) return;
        swap16_at(p, at);
        if (key == 1) {
            swap32_at(p, at + 2);
            swap32_at(p, at + 8);
            swap32_at(p, at + 12);
            swap32_at(p, at + 16);
            swap32_at(p, at + 20);
            swap_words(p, at + 24, 3);
            at += 30;
        } else {
            at += 2;
        }
    }
    swap16_at(p, 0);
    swap16_at(p, 2);
}

static void flip_ictb(uint8_t *p, uint32_t length, int big)
{
    uint32_t first = length;
    for (uint32_t at = 0; at + 4 <= length && at < first; at += 4) {
        uint32_t offset = read16_in(p, at + 2, big);
        if (offset && offset < first) first = offset;
    }
    uint32_t entries = first / 4;
    uint32_t *offsets = calloc(entries ? entries : 1, sizeof(*offsets));
    for (uint32_t k = 0; k < entries; ++k) offsets[k] = read16_in(p, 4 * k + 2, big);
    for (uint32_t k = 0; k < entries; ++k) {
        uint32_t at = offsets[k];
        if (!at || at >= length) continue;
        int done = 0;
        for (uint32_t j = 0; j < k; ++j) done |= offsets[j] == at;
        if (done) continue;
        uint32_t end = length;
        for (uint32_t j = 0; j < entries; ++j) {
            if (offsets[j] > at && offsets[j] < end) end = offsets[j];
        }
        if (at + 8 <= end && at + 8 + 8 * (read16_in(p, at + 6, big) + 1) == end) flip_color_table(p, end, at, big);
        else if (at + 20 <= end) swap_words(p, at, 10);
    }
    for (uint32_t k = 0; k < entries; ++k) swap_words(p, 4 * k, 2);
    free(offsets);
}

static void flip_dftb(uint8_t *p, uint32_t length, int big)
{
    if (length < 4 || read16_in(p, 0, big) != 0) return;
    uint32_t count = read16_in(p, 2, big), at = 4;
    for (uint32_t k = 0; k < count; ++k) {
        if (at + 2 > length) return;
        uint32_t kind = read16_in(p, at, big);
        at += 2;
        if (kind != 1) continue;
        if (at + 25 > length || at + 25 + p[at + 24] > length) return;
        at += 25 + p[at + 24];
    }
    at = 4;
    for (uint32_t k = 0; k < count; ++k) {
        uint32_t kind = read16_in(p, at, big);
        swap16_at(p, at);
        at += 2;
        if (kind != 1) continue;
        swap_words(p, at, 12);
        at += 25 + p[at + 24];
    }
    swap16_at(p, 0);
    swap16_at(p, 2);
}

static void flip_styl(uint8_t *p, uint32_t length, int big)
{
    if (length < 2) return;
    uint32_t n = read16_in(p, 0, big);
    if (2 + 20 * n > length) return;
    for (uint32_t k = 0; k < n; ++k) {
        uint32_t e = 2 + 20 * k;
        swap32_at(p, e);
        swap_words(p, e + 4, 3);
        swap_words(p, e + 12, 4);
    }
    swap16_at(p, 0);
}

/* 0 for a type that is not converted here */
static int flip_direction(uint32_t type, uint8_t *p, uint32_t length, int big)
{
    switch (type) {
    case 'CURS':
        if (length >= 68) swap_words(p, 64, 2);
        return 1;
    case 'crsr':
        if (length >= 96) swap_words(p, 84, 2);
        return 1;
    case 'acur': {
        if (length < 4) return 1;
        uint32_t n = read16_in(p, 0, big);
        if (4 + 4 * n > length) return 1;
        swap16_at(p, 0);
        for (uint32_t k = 0; k < n; ++k) swap16_at(p, 4 + 4 * k);
        return 1;
    }
    case 'cicn':
        flip_cicn(p, length, big);
        return 1;
    case 'pltt': {
        if (length < 16) return 1;
        uint32_t n = read16_in(p, 0, big);
        if (16 + 16 * n > length) return 1;
        swap16_at(p, 0);
        swap32_at(p, 2);
        swap16_at(p, 6);
        swap32_at(p, 8);
        swap_words(p, 16, (int)(8 * n));
        return 1;
    }
    case 'mctb': {
        if (length < 2) return 1;
        uint32_t n = read16_in(p, 0, big);
        if (2 + 30 * n > length) return 1;
        swap_words(p, 0, (int)(1 + 15 * n));
        return 1;
    }
    case 'utxt':
        swap_words(p, 0, (int)(length / 2));
        return 1;
    case 'vers':
        if (length < 6) return 1;
        swap32_at(p, 0);
        swap16_at(p, 4);
        return 1;
    case 'FREF':
        if (length < 6) return 1;
        swap32_at(p, 0);
        swap16_at(p, 4);
        return 1;
    case 'BNDL':
        flip_bndl(p, length, big);
        return 1;
    case 'SIZE':
        if (length < 10) return 1;
        swap16_at(p, 0);
        swap32_at(p, 2);
        swap32_at(p, 6);
        return 1;
    case 'RECT':
        if (length >= 8) swap_words(p, 0, 4);
        return 1;
    case 'nrct': {
        if (length < 2) return 1;
        uint32_t n = read16_in(p, 0, big);
        if (2 + 8 * n <= length) swap_words(p, 0, (int)(1 + 4 * n));
        return 1;
    }
    case 'STR#':
        if (length >= 2) swap16_at(p, 0);
        return 1;
    case 'WIND': {
        if (length < 19 || 19 + p[18] > length) return 1;
        uint32_t pos = positioning_at(p, length, 18);
        swap_words(p, 0, 5);
        swap32_at(p, 14);
        if (pos) swap16_at(p, pos);
        return 1;
    }
    case 'clut':
    case 'wctb':
    case 'dctb':
    case 'actb':
    case 'cctb':
        flip_color_table(p, length, 0, big);
        return 1;
    case 'CNTL':
        if (length < 23) return 1;
        swap_words(p, 0, 5);
        swap_words(p, 12, 3);
        swap32_at(p, 18);
        return 1;
    case 'MENU':
        if (length < 15) return 1;
        swap_words(p, 0, 5);
        swap32_at(p, 10);
        return 1;
    case 'MBAR': {
        if (length < 2) return 1;
        uint32_t n = read16_in(p, 0, big);
        if (2 + 2 * n > length) return 1;
        swap_words(p, 0, (int)n + 1);
        return 1;
    }
    case 'xmnu':
        flip_xmnu(p, length, big);
        return 1;
    case 'DLOG': {
        if (length < 21 || 21 + p[20] > length) return 1;
        uint32_t pos = positioning_at(p, length, 20);
        swap_words(p, 0, 5);
        swap32_at(p, 14);
        swap16_at(p, 18);
        if (pos) swap16_at(p, pos);
        return 1;
    }
    case 'ALRT':
        if (length < 12) return 1;
        swap_words(p, 0, 5);
        if (length >= 14) swap16_at(p, 12);
        return 1;
    case 'DITL':
        flip_ditl(p, length, big);
        return 1;
    case 'dlgx':
        if (length < 6) return 1;
        swap16_at(p, 0);
        swap32_at(p, 2);
        return 1;
    case 'alrx':
        if (length < 10) return 1;
        swap16_at(p, 0);
        swap32_at(p, 2);
        swap32_at(p, 6);
        return 1;
    case 'ictb':
        flip_ictb(p, length, big);
        return 1;
    case 'dftb':
        flip_dftb(p, length, big);
        return 1;
    case 'styl':
        flip_styl(p, length, big);
        return 1;
    case 'open': {
        if (length < 8) return 1;
        uint32_t n = read16_in(p, 6, big);
        if (8 + 4 * n > length) return 1;
        swap32_at(p, 0);
        swap_words(p, 4, 2);
        for (uint32_t k = 0; k < n; ++k) swap32_at(p, 8 + 4 * k);
        return 1;
    }
    case 'ldes':
        if (length < 17) return 1;
        swap_words(p, 0, 5);
        swap16_at(p, 14);
        return 1;
    case 'tab#': {
        if (length < 4) return 1;
        uint32_t version = read16_in(p, 0, big), count = read16_in(p, 2, big), at = 4;
        if (version == 0) {
            uint32_t *ids = calloc(count ? count : 1, sizeof(*ids));
            uint32_t n = 0;
            for (uint32_t k = 0; k < count; ++k) {
                if (at + 3 > length || at + 3 + p[at + 2] + 6 > length) break;
                ids[n++] = at;
                at += 3 + p[at + 2] + 6;
            }
            if (n == count)
                for (uint32_t k = 0; k < n; ++k) swap16_at(p, ids[k]);
            free(ids);
            if (n != count) return 1;
        }
        swap16_at(p, 0);
        swap16_at(p, 2);
        return 1;
    }
    default:
        return 0;
    }
}

static uint32_t snd_read(const uint8_t *p, int size, int big)
{
    uint32_t v = 0;
    for (int k = 0; k < size; ++k) v = v << 8 | p[big ? k : size - 1 - k];
    return v;
}

static void snd_swap(uint8_t *p, int size)
{
    for (int k = 0; k < size / 2; ++k) {
        uint8_t t = p[k];
        p[k] = p[size - 1 - k];
        p[size - 1 - k] = t;
    }
}

static uint64_t snd_data_bytes(uint32_t format, uint64_t frames, uint64_t channels, uint32_t bits)
{
    switch (format) {
    case 'MAC3': return frames * 2 * channels;
    case 'MAC6': case 'ulaw': case 'alaw': return frames * channels;
    case 'ima4': return frames * 34 * channels;
    case 'fl32': case 'in32': case '23ni': return frames * 4 * channels;
    case 'fl64': return frames * 8 * channels;
    case 'in24': return frames * 3 * channels;
    default: return frames * ((bits + 7) / 8) * channels;
    }
}

static void flip_snd(uint8_t *p, uint32_t length, int to_native)
{
    static const uint8_t ext_fields[][2] = {{22, 4}, {36, 4}, {40, 4}, {44, 4}, {48, 2}, {50, 2}, {52, 4}, {56, 4}, {60, 4}};
    static const uint8_t cmp_fields[][2] = {{22, 4}, {36, 4}, {40, 4}, {44, 4}, {48, 4},
                                            {52, 4}, {56, 2}, {58, 2}, {60, 2}, {62, 2}};
    int big = to_native;
    if (length < 6) return;
    uint32_t format = snd_read(p, 2, big), mods = 0, at;
    if (format == 1) {
        mods = snd_read(p + 2, 2, big);
        at = 4 + 6 * mods;
    } else if (format == 2) {
        at = 4;
    } else {
        return;
    }
    if ((uint64_t)at + 2 > length) return;
    uint32_t count = snd_read(p + at, 2, big);
    if ((uint64_t)at + 2 + 8 * (uint64_t)count > length) return;
    uint32_t headers[16], found = 0;
    for (uint32_t k = 0; k < count; ++k) {
        const uint8_t *cmd = p + at + 2 + 8 * k;
        uint32_t op = snd_read(cmd, 2, big), offset = snd_read(cmd + 4, 4, big);
        if (!(op & 0x8000) || ((op & 0x7fff) != 80 && (op & 0x7fff) != 81) || offset >= length) continue;
        uint32_t j = 0;
        while (j < found && headers[j] != offset) ++j;
        if (j == found && found < 16) headers[found++] = offset;
    }
    snd_swap(p, 2);
    snd_swap(p + 2, 2);
    for (uint32_t k = 0; format == 1 && k < mods; ++k) {
        snd_swap(p + 4 + 6 * k, 2);
        snd_swap(p + 6 + 6 * k, 4);
    }
    snd_swap(p + at, 2);
    for (uint32_t k = 0; k < count; ++k) {
        uint8_t *cmd = p + at + 2 + 8 * k;
        snd_swap(cmd, 2);
        snd_swap(cmd + 2, 2);
        snd_swap(cmd + 4, 4);
    }
    for (uint32_t k = 0; k < found; ++k) {
        uint8_t *h = p + headers[k];
        uint32_t room = length - headers[k], data = 22, sample_format = 0, bits = 8;
        if (room < 22) continue;
        uint8_t encode = h[20];
        uint32_t pointer = snd_read(h, 4, big), second = snd_read(h + 4, 4, big);
        uint64_t bytes = second;
        int swap = 0;
        if (encode == 0xff || encode == 0xfe) {
            if (room < 64) continue;
            data = 64;
            if (encode == 0xff) {
                bits = snd_read(h + 48, 2, big);
                swap = bits == 16;
            } else {
                int16_t id = (int16_t)snd_read(h + 56, 2, big);
                sample_format = snd_read(h + 40, 4, big);
                bits = snd_read(h + 62, 2, big);
                if (id == 3) sample_format = 'MAC3';
                else if (id == 4) sample_format = 'MAC6';
                swap = bits == 16 && (!sample_format || sample_format == 'NONE') && (id == 0 || id == -1);
            }
            bytes = snd_data_bytes(sample_format, snd_read(h + 22, 4, big), second, bits);
        } else if (encode != 0x00) {
            continue;
        }
        if (!pointer && data + bytes > room) continue;
        for (int f = 0; f < 5; ++f) snd_swap(h + 4 * f, 4);
        if (data == 64) {
            const uint8_t(*fields)[2] = encode == 0xff ? ext_fields : cmp_fields;
            size_t n = encode == 0xff ? sizeof(ext_fields) / 2 : sizeof(cmp_fields) / 2;
            for (size_t f = 0; f < n; ++f) snd_swap(h + fields[f][0], fields[f][1]);
            for (int w = 0; w < 5; ++w) snd_swap(h + 26 + 2 * w, 2);
        }
        if (swap && !pointer)
            for (uint64_t s = 0; s + 1 < bytes; s += 2) snd_swap(h + data + s, 2);
    }
}

/* A flipper of the program goes first; the types that are not converted above are left to macOS. */
static void convert(uint32_t type, int16_t id, uint8_t *p, uint32_t length, int native)
{
    if (s32_flipped_by_program(type, id, p, length, native)) return;
    if (type == 'snd ') flip_snd(p, length, !native);
    else if (!flip_direction(type, p, length, !native)) s32_flip_as_macos(type, id, p, length, native);
}

static void flip(uint32_t type, int16_t id, uint8_t *p, uint32_t length) { convert(type, id, p, length, 0); }
static void unflip(uint32_t type, int16_t id, uint8_t *p, uint32_t length) { convert(type, id, p, length, 1); }

static int fill_handle(struct rmap *m, struct rentry *e, uint32_t master)
{
    uint32_t block = gmalloc(e->length ? e->length : 1);
    if (!block) return 0;
    memcpy(g2h(block), m->bytes + e->offset, e->length);
    flip(e->type, e->id, g2h(block), e->length);
    gw32(master, block);
    gw32(master + 4, e->length);
    if (e->attrs & RES_LOCKED) s32_handle_set_state(master, HANDLE_LOCKED);
    return 1;
}

static uint32_t entry_handle(struct rmap *m, struct rentry *e)
{
    if (e->handle) {
        if (res_load && !gr32(e->handle) && !e->changed) fill_handle(m, e, e->handle);
        return e->handle;
    }
    uint32_t master = s32_handle_new_empty();
    if (!master) return 0;
    if (res_load && !fill_handle(m, e, master)) {
        s32_handle_dispose(master);
        return 0;
    }
    s32_handle_set_resource_bit(master, 1);
    e->handle = master;
    return master;
}

static struct rentry *find_entry(struct rmap *m, uint32_t type, int16_t id)
{
    for (size_t k = 0; k < m->count; ++k) {
        if (m->entries[k]->type == type && m->entries[k]->id == id) return m->entries[k];
    }
    return NULL;
}

static struct rentry *entry_in(struct rmap *m, uint32_t handle, struct rmap **owner)
{
    for (size_t k = 0; k < m->count; ++k) {
        if (m->entries[k]->handle == handle) {
            if (owner) *owner = m;
            return m->entries[k];
        }
    }
    return NULL;
}

static struct rentry *entry_for_handle(uint32_t handle, struct rmap **owner)
{
    if (!handle) return NULL;
    struct rentry *e = NULL;
    for (struct rmap *m = top; m && !e; m = m->below) e = entry_in(m, handle, owner);
    for (struct rmap *m = detached_maps; m && !e; m = m->next_detached) e = entry_in(m, handle, owner);
    return e;
}

static uint32_t load(uint32_t type, int16_t id, int current_only)
{
    ensure_open();
    pthread_mutex_lock(&lock);
    uint32_t handle = 0;
    for (struct rmap *m = current; m && !handle; m = current_only ? NULL : m->below) {
        struct rentry *e = find_entry(m, type, id);
        if (e) handle = entry_handle(m, e);
    }
    res_error = noErr;
    pthread_mutex_unlock(&lock);
    return handle;
}

uint8_t *s32_resource_stored(uint32_t type, int16_t id, uint32_t *size)
{
    ensure_open();
    pthread_mutex_lock(&lock);
    uint8_t *bytes = NULL;
    for (struct rmap *m = current; m && !bytes; m = m->below) {
        struct rentry *e = find_entry(m, type, id);
        if (!e) continue;
        int loaded = e->handle && gr32(e->handle);
        *size = loaded ? gr32(e->handle + 4) : e->length;
        bytes = malloc(*size ? *size : 1);
        memcpy(bytes, loaded ? (uint8_t *)g2h(gr32(e->handle)) : m->bytes + e->offset, *size);
        if (loaded) unflip(type, id, bytes, *size);
    }
    pthread_mutex_unlock(&lock);
    return bytes;
}

void s32_resource_handle_gone(uint32_t handle)
{
    pthread_mutex_lock(&lock);
    struct rentry *e = entry_for_handle(handle, NULL);
    if (e) {
        e->handle = 0;
        e->changed = 0;
    }
    pthread_mutex_unlock(&lock);
}

uint32_t carbon_get_resource(uint32_t type, int16_t id) { return load(type, id, 0); }

uint32_t carbon_get_resource_loaded(uint32_t type, int16_t id)
{
    uint32_t handle = load(type, id, 0);
    pthread_mutex_lock(&lock);
    struct rmap *m = NULL;
    struct rentry *e = handle && !gr32(handle) ? entry_for_handle(handle, &m) : NULL;
    if (e && !e->changed && !fill_handle(m, e, handle)) res_error = memFullErr;
    pthread_mutex_unlock(&lock);
    return handle;
}

static size_t type_list(struct rmap *m, uint32_t *types)
{
    size_t n = 0;
    for (size_t k = 0; k < m->count; ++k) {
        size_t j = 0;
        while (j < n && types[j] != m->entries[k]->type) ++j;
        if (j == n) types[n++] = m->entries[k]->type;
    }
    return n;
}

static uint32_t stored_length(const struct rentry *e)
{
    if (e->changed && e->handle && gr32(e->handle)) return gr32(e->handle + 4);
    return e->resized ? e->new_length : e->length;
}

static int16_t write_map(struct rmap *m)
{
    if (!m->writable || (m->attrs & MAP_READ_ONLY)) return wrPermErr;
    uint32_t *types = calloc(m->count + 1, sizeof(*types));
    size_t type_count = type_list(m, types);
    size_t data_size = 0, name_size = 0;
    for (size_t k = 0; k < m->count; ++k) {
        struct rentry *e = m->entries[k];
        data_size += 4 + stored_length(e);
        if (e->has_name && e->name[0]) name_size += 1 + (size_t)e->name[0];
    }
    size_t refs_size = 12 * m->count, type_size = 2 + 8 * type_count;
    size_t map_size = 28 + type_size + refs_size + name_size;
    if (data_size > 0xffffff || 28 + type_size + refs_size > 0xffff) {
        free(types);
        return addResFailed;
    }
    size_t size = 256 + data_size + map_size;
    uint8_t *image = calloc(1, size);
    put32(image, 256);
    put32(image + 4, (uint32_t)(256 + data_size));
    put32(image + 8, (uint32_t)data_size);
    put32(image + 12, (uint32_t)map_size);
    if (m->size >= 256 && be32(m->bytes) >= 256) memcpy(image + 16, m->bytes + 16, 240);
    uint8_t *map = image + 256 + data_size;
    memcpy(map, image, 16);
    put16(map + 22, (uint16_t)(m->attrs & ~(MAP_CHANGED | MAP_COMPACT | MAP_READ_ONLY)));
    put16(map + 24, 28);
    put16(map + 26, (uint16_t)(28 + type_size + refs_size));
    uint8_t *type_out = map + 28, *ref_out = type_out + type_size, *name_out = ref_out + refs_size;
    put16(type_out, (uint16_t)(type_count - 1));
    uint32_t *new_offsets = calloc(m->count + 1, sizeof(*new_offsets));
    size_t data_at = 0, name_at = 0, ref_index = 0;
    for (size_t t = 0; t < type_count; ++t) {
        size_t in_type = 0;
        uint8_t *entry = type_out + 2 + 8 * t;
        put32(entry, types[t]);
        put16(entry + 6, (uint16_t)(type_size + 12 * ref_index));
        for (size_t k = 0; k < m->count; ++k) {
            struct rentry *e = m->entries[k];
            if (e->type != types[t]) continue;
            uint8_t *ref = ref_out + 12 * ref_index++;
            ++in_type;
            put16(ref, (uint16_t)e->id);
            if (e->has_name && e->name[0]) {
                put16(ref + 2, (uint16_t)name_at);
                memcpy(name_out + name_at, e->name, (size_t)e->name[0] + 1);
                name_at += 1 + (size_t)e->name[0];
            } else {
                put16(ref + 2, 0xffff);
            }
            put32(ref + 4, (uint32_t)data_at);
            ref[4] = (uint8_t)(e->attrs & ~RES_CHANGED);
            uint8_t *data = image + 256 + data_at;
            uint32_t length = stored_length(e);
            if (e->changed && e->handle && gr32(e->handle)) {
                memcpy(data + 4, g2h(gr32(e->handle)), length);
                unflip(e->type, e->id, data + 4, length);
            } else {
                memcpy(data + 4, m->bytes + e->offset, length < e->length ? length : e->length);
            }
            put32(data, length);
            new_offsets[k] = (uint32_t)(256 + data_at + 4);
            data_at += 4 + length;
        }
        put16(entry + 4, (uint16_t)(in_type - 1));
    }
    int fd = s32_fork_fd(m->refnum);
    int16_t err = noErr;
    if (fd < 0) err = rfNumErr;
    else if (pwrite(fd, image, size, 0) != (ssize_t)size || ftruncate(fd, (off_t)size) != 0)
        err = s32_errno_oserr(errno);
    if (err) {
        free(image);
        free(new_offsets);
        free(types);
        return err;
    }
    for (size_t k = 0; k < m->count; ++k) {
        struct rentry *e = m->entries[k];
        e->length = stored_length(e);
        e->offset = new_offsets[k];
        e->changed = 0;
        e->resized = 0;
        e->attrs &= (uint8_t)~RES_CHANGED;
    }
    free(m->bytes);
    m->bytes = image;
    m->size = size;
    m->changed = 0;
    m->attrs &= (uint16_t)~(MAP_CHANGED | MAP_COMPACT);
    free(new_offsets);
    free(types);
    return noErr;
}

static int map_dirty(struct rmap *m)
{
    if (m->changed || (m->attrs & MAP_CHANGED)) return 1;
    for (size_t k = 0; k < m->count; ++k) {
        if (m->entries[k]->changed) return 1;
    }
    return 0;
}

static void map_changed(struct rmap *m, int compact)
{
    m->changed = 1;
    m->attrs |= compact ? MAP_CHANGED | MAP_COMPACT : MAP_CHANGED;
}

static void release_entry_handle(struct rentry *e)
{
    if (!e->handle) return;
    s32_handle_dispose(e->handle);
    e->handle = 0;
}

static int16_t close_map(int16_t refnum)
{
    struct rmap *m = find_map(refnum);
    if (!m) return resFNotFound;
    int16_t err = map_dirty(m) && m->writable && !(m->attrs & MAP_READ_ONLY) ? write_map(m) : noErr;
    struct rmap *below = m->below;
    unlink_map(m);
    if (current == m) current = below ? below : top;
    for (size_t k = 0; k < m->count; ++k) {
        release_entry_handle(m->entries[k]);
        free(m->entries[k]);
    }
    free(m->entries);
    free(m->bytes);
    s32_fork_close(m->refnum);
    if (m->localized) s32_fork_close(m->localized);
    free(m);
    return err;
}

BRIDGE(b_GetResource) { R32(c, load(A(c, 0), (int16_t)A(c, 1), 0)); }
BRIDGE(b_Get1Resource) { R32(c, load(A(c, 0), (int16_t)A(c, 1), 1)); }

BRIDGE(b_ReleaseResource)
{
    pthread_mutex_lock(&lock);
    struct rentry *e = entry_for_handle(A(c, 0), NULL);
    res_error = e ? noErr : resNotFound;
    if (e && !e->changed) release_entry_handle(e);
    pthread_mutex_unlock(&lock);
}

BRIDGE(b_DetachResource)
{
    pthread_mutex_lock(&lock);
    struct rentry *e = entry_for_handle(A(c, 0), NULL);
    if (!e) res_error = resNotFound;
    else if (e->changed) res_error = resAttrErr;
    else {
        s32_handle_set_resource_bit(e->handle, 0);
        e->handle = 0;
        res_error = noErr;
    }
    pthread_mutex_unlock(&lock);
}

BRIDGE(b_LoadResource)
{
    pthread_mutex_lock(&lock);
    struct rmap *m = NULL;
    struct rentry *e = entry_for_handle(A(c, 0), &m);
    if (!e) res_error = resNotFound;
    else if (!gr32(e->handle) && !e->changed) res_error = fill_handle(m, e, e->handle) ? noErr : memFullErr;
    else res_error = noErr;
    pthread_mutex_unlock(&lock);
}

BRIDGE(b_GetResInfo)
{
    pthread_mutex_lock(&lock);
    struct rentry *e = entry_for_handle(A(c, 0), NULL);
    if (e) {
        if (A(c, 1)) gw16(A(c, 1), (uint16_t)e->id);
        if (A(c, 2)) gw32(A(c, 2), e->type);
        if (A(c, 3)) {
            gw8(A(c, 3), 0);
            if (e->has_name) memcpy(g2h(A(c, 3)), e->name, (size_t)e->name[0] + 1);
        }
    } else {
        if (A(c, 1)) gw16(A(c, 1), (uint16_t)-1);
        if (A(c, 2)) gw32(A(c, 2), 0);
        if (A(c, 3)) gw8(A(c, 3), 0);
    }
    res_error = e ? noErr : resNotFound;
    pthread_mutex_unlock(&lock);
}

BRIDGE(b_SetResInfo)
{
    pthread_mutex_lock(&lock);
    struct rmap *m = NULL;
    struct rentry *e = entry_for_handle(A(c, 0), &m);
    if (!e) res_error = resNotFound;
    else if (e->attrs & RES_PROTECTED) res_error = resAttrErr;
    else {
        e->id = (int16_t)A(c, 1);
        if (A(c, 2)) {
            uint8_t length = gr8(A(c, 2));
            e->name[0] = length;
            memcpy(e->name + 1, g2h(A(c, 2) + 1), length);
            e->has_name = length != 0;
        }
        map_changed(m, 0);
        res_error = noErr;
    }
    pthread_mutex_unlock(&lock);
}

BRIDGE(b_GetResAttrs)
{
    pthread_mutex_lock(&lock);
    struct rentry *e = entry_for_handle(A(c, 0), NULL);
    res_error = e ? noErr : resNotFound;
    R32(c, e ? e->attrs : 0);
    pthread_mutex_unlock(&lock);
}

BRIDGE(b_SetResAttrs)
{
    pthread_mutex_lock(&lock);
    struct rmap *m = NULL;
    struct rentry *e = entry_for_handle(A(c, 0), &m);
    if (e) {
        e->attrs = (uint8_t)A(c, 1);
        if (e->attrs & RES_CHANGED) e->changed = 1;
        map_changed(m, 0);
    }
    res_error = e ? noErr : resNotFound;
    pthread_mutex_unlock(&lock);
}

BRIDGE(b_HomeResFile)
{
    pthread_mutex_lock(&lock);
    struct rmap *m = NULL;
    struct rentry *e = entry_for_handle(A(c, 0), &m);
    res_error = e ? noErr : resNotFound;
    R32(c, e ? (uint32_t)(int32_t)(e->localized ? m->localized : m->refnum) : (uint32_t)-1);
    pthread_mutex_unlock(&lock);
}

static uint32_t entry_size(struct rentry *e) { return e->handle && gr32(e->handle) ? gr32(e->handle + 4) : e->length; }

BRIDGE(b_ReadPartialResource)
{
    pthread_mutex_lock(&lock);
    struct rmap *m = NULL;
    struct rentry *e = entry_for_handle(A(c, 0), &m);
    int32_t offset = (int32_t)A(c, 1), count = (int32_t)A(c, 3);
    res_error = !e ? resNotFound : offset < 0 || count < 0 ? paramErr : noErr;
    if (!res_error && count && A(c, 2)) {
        uint32_t room = (uint32_t)offset < e->length ? e->length - (uint32_t)offset : 0;
        uint32_t copied = room < (uint32_t)count ? room : (uint32_t)count;
        memcpy(AP(c, 2), m->bytes + e->offset + offset, copied);
        memset((uint8_t *)AP(c, 2) + copied, 0, (uint32_t)count - copied);
    }
    pthread_mutex_unlock(&lock);
}

BRIDGE(b_WritePartialResource)
{
    pthread_mutex_lock(&lock);
    struct rmap *m = NULL;
    struct rentry *e = entry_for_handle(A(c, 0), &m);
    int32_t offset = (int32_t)A(c, 1), count = (int32_t)A(c, 3);
    if (!e) res_error = resNotFound;
    else if (offset < 0 || count < 0) res_error = paramErr;
    else if (!m->writable || (m->attrs & MAP_READ_ONLY)) res_error = wrPermErr;
    else {
        res_error = noErr;
        if ((uint32_t)offset + (uint32_t)count > e->length) {
            e->resized = 1;
            e->new_length = (uint32_t)offset + (uint32_t)count;
            res_error = write_map(m);
        }
        if (!res_error && count && A(c, 2)) {
            memcpy(m->bytes + e->offset + offset, AP(c, 2), (size_t)count);
            if (pwrite(s32_fork_fd(m->refnum), AP(c, 2), (size_t)count, (off_t)e->offset + offset) != count)
                res_error = s32_errno_oserr(errno);
        }
    }
    pthread_mutex_unlock(&lock);
}

BRIDGE(b_SetResourceSize)
{
    pthread_mutex_lock(&lock);
    struct rmap *m = NULL;
    struct rentry *e = entry_for_handle(A(c, 0), &m);
    res_error = e ? noErr : resNotFound;
    if (e && m->writable && !(m->attrs & MAP_READ_ONLY)) {
        e->resized = 1;
        e->new_length = A(c, 1);
        if (gr32(e->handle)) map_changed(m, 1);
        else res_error = write_map(m);
    }
    pthread_mutex_unlock(&lock);
}

BRIDGE(b_GetResourceSizeOnDisk)
{
    pthread_mutex_lock(&lock);
    struct rentry *e = entry_for_handle(A(c, 0), NULL);
    res_error = e ? noErr : resNotFound;
    R32(c, e ? entry_size(e) : (uint32_t)-1);
    pthread_mutex_unlock(&lock);
}

BRIDGE(b_GetMaxResourceSize)
{
    pthread_mutex_lock(&lock);
    struct rentry *e = entry_for_handle(A(c, 0), NULL);
    res_error = e ? noErr : resNotFound;
    R32(c, e ? entry_size(e) : (uint32_t)-1);
    pthread_mutex_unlock(&lock);
}

BRIDGE(b_AddResource)
{
    ensure_open();
    pthread_mutex_lock(&lock);
    uint32_t handle = A(c, 0);
    struct rmap *m = current;
    if (!handle || !m || entry_for_handle(handle, NULL)) {
        res_error = addResFailed;
    } else if ((m->attrs & MAP_READ_ONLY) || !m->writable) {
        res_error = wrPermErr;
    } else {
        struct rentry *e = calloc(1, sizeof(*e));
        e->type = A(c, 1);
        e->id = (int16_t)A(c, 2);
        e->attrs = RES_CHANGED;
        e->handle = handle;
        e->changed = 1;
        if (A(c, 3) && gr8(A(c, 3))) {
            e->name[0] = gr8(A(c, 3));
            memcpy(e->name + 1, g2h(A(c, 3) + 1), e->name[0]);
            e->has_name = 1;
        }
        add_entry(m, e);
        map_changed(m, 1);
        s32_handle_set_resource_bit(handle, 1);
        res_error = noErr;
    }
    pthread_mutex_unlock(&lock);
}

BRIDGE(b_ChangedResource)
{
    pthread_mutex_lock(&lock);
    struct rmap *m = NULL;
    struct rentry *e = entry_for_handle(A(c, 0), &m);
    if (!e) res_error = resNotFound;
    else if (e->attrs & RES_PROTECTED) res_error = resAttrErr;
    else if (!m->writable || (m->attrs & MAP_READ_ONLY)) res_error = wrPermErr;
    else {
        e->attrs |= RES_CHANGED;
        e->changed = 1;
        map_changed(m, 0);
        res_error = noErr;
    }
    pthread_mutex_unlock(&lock);
}

BRIDGE(b_WriteResource)
{
    pthread_mutex_lock(&lock);
    struct rmap *m = NULL;
    struct rentry *e = entry_for_handle(A(c, 0), &m);
    if (!e) res_error = resNotFound;
    else if (e->attrs & RES_PROTECTED) res_error = noErr;
    else res_error = e->changed ? write_map(m) : noErr;
    pthread_mutex_unlock(&lock);
}

BRIDGE(b_RemoveResource)
{
    pthread_mutex_lock(&lock);
    struct rmap *m = NULL;
    struct rentry *e = entry_for_handle(A(c, 0), &m);
    if (!e || (e->attrs & RES_PROTECTED)) {
        res_error = rmvResFailed;
    } else {
        size_t k = 0;
        while (m->entries[k] != e) ++k;
        memmove(&m->entries[k], &m->entries[k + 1], (m->count - k - 1) * sizeof(*m->entries));
        --m->count;
        s32_handle_set_resource_bit(e->handle, 0);
        free(e);
        map_changed(m, 1);
        res_error = noErr;
    }
    pthread_mutex_unlock(&lock);
}

BRIDGE(b_UpdateResFile)
{
    ensure_open();
    pthread_mutex_lock(&lock);
    struct rmap *m = find_map((int16_t)A(c, 0));
    if (!m) res_error = resFNotFound;
    else res_error = map_dirty(m) ? write_map(m) : noErr;
    pthread_mutex_unlock(&lock);
}

BRIDGE(b_CloseResFile)
{
    ensure_open();
    pthread_mutex_lock(&lock);
    int16_t refnum = (int16_t)A(c, 0);
    res_error = refnum == 0 ? noErr : close_map(refnum);
    pthread_mutex_unlock(&lock);
}

BRIDGE(b_ResError) { R32(c, (uint32_t)(int32_t)res_error); }
BRIDGE(b_LMGetResErr) { R32(c, (uint32_t)(int32_t)res_error); }
BRIDGE(b_LMSetResErr) { res_error = (int16_t)A(c, 0); }
BRIDGE(b_SetResLoad) { res_load = (uint8_t)A(c, 0) != 0; }
BRIDGE(b_LMGetResLoad) { R32(c, res_load); }
BRIDGE(b_LMSetResLoad) { res_load = (uint8_t)A(c, 0) != 0; }
BRIDGE(b_SetResPurge) { (void)c; }

BRIDGE(b_CurResFile)
{
    ensure_open();
    R32(c, current ? (uint32_t)(uint16_t)current->refnum : 0);
}

BRIDGE(b_UseResFile)
{
    ensure_open();
    pthread_mutex_lock(&lock);
    struct rmap *m = find_map((int16_t)A(c, 0));
    if (m) current = m;
    res_error = m || (int16_t)A(c, 0) == 0 ? noErr : resFNotFound;
    pthread_mutex_unlock(&lock);
}

static int count_in(struct rmap *m, uint32_t type)
{
    int n = 0;
    for (size_t k = 0; k < m->count; ++k) n += m->entries[k]->type == type;
    return n;
}

static uint32_t indexed(uint32_t type, int index, int current_only)
{
    ensure_open();
    pthread_mutex_lock(&lock);
    uint32_t handle = 0;
    res_error = resNotFound;
    for (struct rmap *m = current_only ? current : top; m && index > 0; m = current_only ? NULL : m->below) {
        for (size_t k = 0; k < m->count; ++k) {
            if (m->entries[k]->type == type && --index == 0) {
                handle = entry_handle(m, m->entries[k]);
                res_error = handle ? noErr : memFullErr;
                break;
            }
        }
    }
    pthread_mutex_unlock(&lock);
    return handle;
}

static int counted(uint32_t type, int current_only)
{
    ensure_open();
    pthread_mutex_lock(&lock);
    int n = 0;
    for (struct rmap *m = current_only ? current : top; m; m = current_only ? NULL : m->below) n += count_in(m, type);
    res_error = noErr;
    pthread_mutex_unlock(&lock);
    return n;
}

BRIDGE(b_Count1Resources) { R32(c, (uint32_t)counted(A(c, 0), 1)); }
BRIDGE(b_CountResources) { R32(c, (uint32_t)counted(A(c, 0), 0)); }
BRIDGE(b_Get1IndResource) { R32(c, indexed(A(c, 0), (int16_t)A(c, 1), 1)); }
BRIDGE(b_GetIndResource) { R32(c, indexed(A(c, 0), (int16_t)A(c, 1), 0)); }

static size_t chain_types(int current_only, uint32_t **out)
{
    size_t total = 0;
    for (struct rmap *m = current_only ? current : top; m; m = current_only ? NULL : m->below) total += m->count;
    uint32_t *types = calloc(total + 1, sizeof(*types)), *scratch = calloc(total + 1, sizeof(*scratch));
    size_t n = 0;
    for (struct rmap *m = current_only ? current : top; m; m = current_only ? NULL : m->below) {
        size_t here = type_list(m, scratch);
        for (size_t k = 0; k < here; ++k) {
            size_t j = 0;
            while (j < n && types[j] != scratch[k]) ++j;
            if (j == n) types[n++] = scratch[k];
        }
    }
    free(scratch);
    *out = types;
    return n;
}

static void types_count(struct gcall *c, int current_only)
{
    ensure_open();
    pthread_mutex_lock(&lock);
    uint32_t *types;
    size_t n = chain_types(current_only, &types);
    free(types);
    res_error = noErr;
    pthread_mutex_unlock(&lock);
    R32(c, (uint32_t)n);
}

static void type_at(struct gcall *c, int current_only)
{
    ensure_open();
    pthread_mutex_lock(&lock);
    uint32_t *types;
    size_t n = chain_types(current_only, &types);
    int16_t index = (int16_t)A(c, 1);
    if (A(c, 0)) gw32(A(c, 0), index >= 1 && (size_t)index <= n ? types[index - 1] : 0);
    res_error = noErr;
    free(types);
    pthread_mutex_unlock(&lock);
}

BRIDGE(b_Count1Types) { types_count(c, 1); }
BRIDGE(b_CountTypes) { types_count(c, 0); }
BRIDGE(b_Get1IndType) { type_at(c, 1); }
BRIDGE(b_GetIndType) { type_at(c, 0); }

static int same_name(const uint8_t *a, const uint8_t *b)
{
    if (a[0] != b[0]) return 0;
    if (!memcmp(a, b, (size_t)a[0] + 1)) return 1;
    CFStringRef x = CFStringCreateWithPascalString(NULL, a, kCFStringEncodingMacRoman);
    CFStringRef y = CFStringCreateWithPascalString(NULL, b, kCFStringEncodingMacRoman);
    int same = x && y && CFStringCompare(x, y, kCFCompareCaseInsensitive) == kCFCompareEqualTo;
    if (x) CFRelease(x);
    if (y) CFRelease(y);
    return same;
}

static uint32_t named(uint32_t type, uint32_t name_address, int current_only)
{
    ensure_open();
    uint8_t name[256];
    s32_pascal_from_guest(name_address, name);
    pthread_mutex_lock(&lock);
    uint32_t handle = 0;
    res_error = resNotFound;
    for (struct rmap *m = current; m && !handle; m = current_only ? NULL : m->below) {
        for (size_t k = 0; k < m->count; ++k) {
            struct rentry *e = m->entries[k];
            if (e->type == type && e->has_name && same_name(e->name, name)) {
                handle = entry_handle(m, e);
                res_error = handle ? noErr : memFullErr;
                break;
            }
        }
    }
    pthread_mutex_unlock(&lock);
    return handle;
}

BRIDGE(b_Get1NamedResource) { R32(c, named(A(c, 0), A(c, 1), 1)); }
BRIDGE(b_GetNamedResource) { R32(c, named(A(c, 0), A(c, 1), 0)); }

/* Another ID at every call: Inside Macintosh tells programs to call again until they get one in the range they want. */
static int16_t unique_id(uint32_t type, int current_only)
{
    static uint32_t seed = 1;
    ensure_open();
    pthread_mutex_lock(&lock);
    int16_t id = 128;
    for (int tries = 0; tries < 0x20000; ++tries) {
        seed = seed * 1103515245u + 12345;
        id = (int16_t)(seed >> 16 & 0x7fff);
        int used = id < 128;
        for (struct rmap *m = current_only ? current : top; m && !used; m = current_only ? NULL : m->below)
            used = find_entry(m, type, id) != NULL;
        if (!used) break;
    }
    res_error = noErr;
    pthread_mutex_unlock(&lock);
    return id;
}

BRIDGE(b_UniqueID) { R32(c, (uint32_t)(int32_t)unique_id(A(c, 0), 0)); }
BRIDGE(b_Unique1ID) { R32(c, (uint32_t)(int32_t)unique_id(A(c, 0), 1)); }

BRIDGE(b_GetResFileAttrs)
{
    ensure_open();
    pthread_mutex_lock(&lock);
    struct rmap *m = find_map((int16_t)A(c, 0));
    res_error = m ? noErr : resFNotFound;
    R32(c, m ? m->attrs : 0);
    pthread_mutex_unlock(&lock);
}

BRIDGE(b_SetResFileAttrs)
{
    ensure_open();
    pthread_mutex_lock(&lock);
    struct rmap *m = find_map((int16_t)A(c, 0));
    if (m) m->attrs = (uint8_t)A(c, 1);
    res_error = noErr;
    pthread_mutex_unlock(&lock);
}

static int16_t open_path(const char *path, int resource, int8_t permission)
{
    ensure_open();
    pthread_mutex_lock(&lock);
    struct rmap *m = NULL;
    int16_t err = open_map(path, resource, permission, &m);
    if (!err) current = m;
    res_error = err;
    pthread_mutex_unlock(&lock);
    return err ? -1 : m->refnum;
}

static int16_t open_ref_path(const char *path, int resource, int8_t permission)
{
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISDIR(st.st_mode)) return open_path(path, resource, permission);
    res_error = -1409;
    return -1;
}

static int fork_name_kind(uint32_t length, uint32_t name)
{
    static const char resource[] = "RESOURCE_FORK";
    if (!length || !name) return 0;
    if (length != sizeof(resource) - 1) return -1;
    for (uint32_t k = 0; k < length; ++k) {
        if (gr16(name + 2 * k) != (uint16_t)resource[k]) return -1;
    }
    return 1;
}

BRIDGE(b_FSOpenResFile)
{
    const char *path = s32_fsref_path(A(c, 0));
    if (!path) {
        res_error = (int16_t)s32_bad_fsref(A(c, 0));
        R32(c, (uint32_t)-1);
        return;
    }
    R32(c, (uint32_t)(int32_t)open_ref_path(path, 1, (int8_t)A(c, 1)));
}

BRIDGE(b_FSOpenResourceFile)
{
    const char *path = s32_fsref_path(A(c, 0));
    int kind = fork_name_kind(A(c, 1), A(c, 2));
    if (!path || kind < 0) {
        res_error = path ? (int16_t)-1402 : (int16_t)s32_bad_fsref(A(c, 0));
        R32(c, (uint32_t)(int32_t)res_error);
        return;
    }
    int16_t refnum = open_ref_path(path, kind, (int8_t)A(c, 3));
    if (refnum > 0 && A(c, 4)) gw16(A(c, 4), (uint16_t)refnum);
    R32(c, (uint32_t)(int32_t)(refnum > 0 ? noErr : res_error));
}

static void open_resolved(struct gcall *c, int16_t err, const char *path, int8_t permission)
{
    if (err) {
        res_error = err;
        R32(c, (uint32_t)-1);
        return;
    }
    R32(c, (uint32_t)(int32_t)open_path(path, 1, permission));
}

BRIDGE(b_FSpOpenResFile)
{
    char path[PATH_MAX];
    int16_t err = s32_spec_path(A(c, 0), path, sizeof(path));
    open_resolved(c, err, path, (int8_t)A(c, 1));
}

BRIDGE(b_HOpenResFile)
{
    char path[PATH_MAX];
    int16_t err = s32_resolve_guest((int16_t)A(c, 0), (int32_t)A(c, 1), A(c, 2), path, sizeof(path));
    open_resolved(c, err, path, (int8_t)A(c, 3));
}

BRIDGE(b_OpenResFile)
{
    char path[PATH_MAX];
    int16_t err = s32_resolve_guest(0, 0, A(c, 0), path, sizeof(path));
    open_resolved(c, err, path, fsCurPerm);
}

BRIDGE(b_OpenRFPerm)
{
    char path[PATH_MAX];
    int16_t err = s32_resolve_guest((int16_t)A(c, 1), 0, A(c, 0), path, sizeof(path));
    open_resolved(c, err, path, (int8_t)A(c, 2));
}

static const uint8_t *empty_map(size_t *size)
{
    static uint8_t image[286];
    put32(image, 256);
    put32(image + 4, 256);
    put32(image + 8, 0);
    put32(image + 12, 30);
    memcpy(image + 256, image, 16);
    put16(image + 256 + 24, 28);
    put16(image + 256 + 26, 30);
    put16(image + 256 + 28, 0xffff);
    *size = sizeof(image);
    return image;
}

static int16_t initialize_fork(const char *path, int resource, int must_be_empty)
{
    int fd = -1;
    int16_t err = (int16_t)s32_open_fork_path(path, resource, fsRdWrPerm, &fd);
    if (err) return err;
    struct stat st;
    if (fstat(fd, &st) == 0 && st.st_size > 0 && must_be_empty) {
        close(fd);
        return dupFNErr;
    }
    size_t size;
    const uint8_t *image = empty_map(&size);
    if (pwrite(fd, image, size, 0) != (ssize_t)size || ftruncate(fd, (off_t)size) != 0) err = s32_errno_oserr(errno);
    close(fd);
    return err;
}

static int16_t create_resource_file(int16_t err, const char *path, uint32_t creator, uint32_t type, int set_info,
                                    int resource)
{
    if (err != noErr && err != fnfErr) return err;
    if (err == fnfErr) {
        s32_library_ready(path);
        int fd = open(path, O_CREAT | O_EXCL | O_WRONLY, 0644);
        if (fd < 0) return s32_errno_oserr(errno);
        close(fd);
        if (set_info) {
            uint8_t finder[32] = {0};
            for (int k = 0; k < 4; ++k) {
                finder[k] = (uint8_t)(type >> (24 - 8 * k));
                finder[4 + k] = (uint8_t)(creator >> (24 - 8 * k));
            }
            s32_finder_info_write(path, finder);
        }
    }
    return initialize_fork(path, resource, 1);
}

BRIDGE(b_FSpCreateResFile)
{
    char path[PATH_MAX];
    int16_t err = s32_spec_path(A(c, 0), path, sizeof(path));
    res_error = create_resource_file(err, path, A(c, 1), A(c, 2), 1, 1);
}

BRIDGE(b_HCreateResFile)
{
    char path[PATH_MAX];
    int16_t err = s32_resolve_guest((int16_t)A(c, 0), (int32_t)A(c, 1), A(c, 2), path, sizeof(path));
    res_error = create_resource_file(err, path, 0, 0, 0, 1);
}

static int16_t unicode_child(uint32_t parent_ref, uint32_t length, uint32_t characters, char *out, size_t size)
{
    const char *parent = s32_fsref_path(parent_ref);
    if (!parent) return (int16_t)s32_bad_fsref(parent_ref);
    if (!length || !characters) return (int16_t)-1411;
    UniChar *buffer = malloc(length * sizeof(UniChar));
    for (uint32_t k = 0; k < length; ++k) {
        buffer[k] = gr16(characters + 2 * k);
        if (buffer[k] == '/') buffer[k] = ':';
    }
    CFStringRef s = CFStringCreateWithCharacters(NULL, buffer, (CFIndex)length);
    free(buffer);
    char name[PATH_MAX];
    int ok = s && CFStringGetFileSystemRepresentation(s, name, sizeof(name));
    if (s) CFRelease(s);
    if (!ok) return paramErr;
    struct stat st;
    if (stat(parent, &st) == 0 && !S_ISDIR(st.st_mode)) return (int16_t)-1407;
    s32_join(out, size, parent, name);
    return stat(out, &st) == 0 ? noErr : fnfErr;
}

static void finish_created(const char *path, uint32_t which, uint32_t info, uint32_t ref, uint32_t spec)
{
    if (info && (which & 0x1800)) {
        uint8_t finder[32];
        s32_finder_info_read(path, finder);
        if (which & 0x0800) s32_swap_fields(finder, g2h(info + 72), "442222");
        if (which & 0x1000) s32_swap_fields(finder + 16, g2h(info + 88), "2222224");
        s32_finder_info_write(path, finder);
    }
    s32_fsref_store(ref, path);
    char clean[PATH_MAX];
    s32_canonical(path, clean, sizeof(clean));
    s32_spec_store(spec, clean);
}

BRIDGE(b_FSCreateResFile)
{
    char path[PATH_MAX];
    int16_t err = unicode_child(A(c, 0), A(c, 1), A(c, 2), path, sizeof(path));
    res_error = create_resource_file(err, path, 0, 0, 0, 1);
    if (!res_error) finish_created(path, A(c, 3), A(c, 4), A(c, 5), A(c, 6));
}

BRIDGE(b_FSCreateResourceFile)
{
    char path[PATH_MAX];
    int16_t err = unicode_child(A(c, 0), A(c, 1), A(c, 2), path, sizeof(path));
    int kind = fork_name_kind(A(c, 5), A(c, 6));
    res_error = kind < 0 ? (int16_t)-1402 : create_resource_file(err, path, 0, 0, 0, kind);
    if (!res_error) finish_created(path, A(c, 3), A(c, 4), A(c, 7), A(c, 8));
    R32(c, (uint32_t)(int32_t)res_error);
}

BRIDGE(b_FSCreateResourceFork)
{
    const char *path = s32_fsref_path(A(c, 0));
    int kind = fork_name_kind(A(c, 1), A(c, 2));
    int16_t err = !path ? (int16_t)s32_bad_fsref(A(c, 0)) : kind < 0 ? (int16_t)-1402 : initialize_fork(path, kind, 1);
    if (err == dupFNErr) err = (int16_t)-1421;
    R32(c, (uint32_t)(int32_t)err);
}

static int already_open(const char *path, uint32_t in_chain, uint32_t refnum_out)
{
    ensure_open();
    char clean[PATH_MAX];
    s32_canonical(path, clean, sizeof(clean));
    pthread_mutex_lock(&lock);
    uint32_t node = s32_node_id(clean);
    struct rmap *m = map_for_node(node, 1, 0);
    if (!m) m = map_for_node(node, 0, 0);
    if (in_chain) gw8(in_chain, m != NULL && !m->detached);
    if (m && refnum_out) gw16(refnum_out, (uint16_t)m->refnum);
    res_error = noErr;
    pthread_mutex_unlock(&lock);
    return m != NULL;
}

BRIDGE(b_FSResourceFileAlreadyOpen)
{
    const char *path = s32_fsref_path(A(c, 0));
    R32(c, path ? (uint32_t)already_open(path, A(c, 1), A(c, 2)) : 0);
}

BRIDGE(b_FSpResourceFileAlreadyOpen)
{
    char path[PATH_MAX];
    R32(c, s32_spec_path(A(c, 0), path, sizeof(path)) == noErr ? (uint32_t)already_open(path, A(c, 1), A(c, 2)) : 0);
}

static int16_t open_orphan(int16_t err, const char *path, int8_t permission, uint32_t refnum_out)
{
    ensure_open();
    if (err) return res_error = err;
    char clean[PATH_MAX];
    s32_canonical(path, clean, sizeof(clean));
    pthread_mutex_lock(&lock);
    uint32_t node = s32_node_id(clean);
    struct rmap *m = map_for_node(node, 1, 0);
    if (!m) m = map_for_node(node, 0, 0);
    if (m) {
        err = m->detached ? noErr : paramErr;
    } else {
        err = open_map(clean, 1, permission, &m);
        if (!err) detach_map(m);
    }
    if (m && refnum_out) gw16(refnum_out, (uint16_t)m->refnum);
    res_error = err;
    pthread_mutex_unlock(&lock);
    return err;
}

BRIDGE(b_FSpOpenOrphanResFile)
{
    char path[PATH_MAX];
    int16_t err = s32_spec_path(A(c, 0), path, sizeof(path));
    R32(c, (uint32_t)(int32_t)open_orphan(err, path, (int8_t)A(c, 1), A(c, 2)));
}

BRIDGE(b_FSOpenOrphanResFile)
{
    const char *path = s32_fsref_path(A(c, 0));
    R32(c, (uint32_t)(int32_t)open_orphan(path ? noErr : (int16_t)s32_bad_fsref(A(c, 0)), path ? path : "", (int8_t)A(c, 1),
                                          A(c, 2)));
}

BRIDGE(b_DetachResourceFile)
{
    ensure_open();
    pthread_mutex_lock(&lock);
    struct rmap *m = find_map((int16_t)A(c, 0));
    int16_t err = m && !m->detached ? noErr : resFNotFound;
    if (!err) detach_map(m);
    res_error = err;
    pthread_mutex_unlock(&lock);
    R32(c, (uint32_t)(int32_t)err);
}

BRIDGE(b_InsertResourceFile)
{
    ensure_open();
    int16_t where = (int16_t)A(c, 1);
    pthread_mutex_lock(&lock);
    struct rmap *m = find_map((int16_t)A(c, 0));
    int16_t err = !m ? resFNotFound : where == 0 || where == 1 || where == 2 || where == 4 ? noErr : paramErr;
    if (!err) {
        unlink_map(m);
        struct rmap *application = NULL;
        for (struct rmap *t = top; t; t = t->below) {
            if (t->refnum == application_refnum && application_refnum) application = t;
        }
        struct rmap **link = &top;
        if (where == 4 || (where == 2 && !application)) {
        } else if (where == 2) {
            while (*link != application) link = &(*link)->below;
        } else if (where == 1 && application) {
            link = &application->below;
        } else {
            while (*link) link = &(*link)->below;
        }
        m->below = *link;
        *link = m;
        if (!current || where == 4) current = top;
    }
    res_error = err;
    pthread_mutex_unlock(&lock);
    R32(c, (uint32_t)(int32_t)err);
}

BRIDGE(b_GetTopResourceFile)
{
    ensure_open();
    pthread_mutex_lock(&lock);
    if (top && A(c, 0)) gw16(A(c, 0), (uint16_t)top->refnum);
    int16_t err = top ? noErr : resFNotFound;
    pthread_mutex_unlock(&lock);
    R32(c, (uint32_t)(int32_t)err);
}

BRIDGE(b_GetNextResourceFile)
{
    ensure_open();
    pthread_mutex_lock(&lock);
    struct rmap *m = top;
    while (m && m->refnum != (int16_t)A(c, 0)) m = m->below;
    if (m && A(c, 1)) gw16(A(c, 1), (uint16_t)(m->below ? m->below->refnum : 0));
    pthread_mutex_unlock(&lock);
    R32(c, m ? noErr : (uint32_t)(int32_t)resFNotFound);
}

int s32_resource_read(const char *path, int resource_fork, uint32_t type, int16_t id, uint8_t **bytes, uint32_t *size)
{
    *bytes = NULL;
    *size = 0;
    int fd = -1;
    if (s32_open_fork_path(path, resource_fork, fsRdPerm, &fd)) return 0;
    struct rmap m = {0};
    m.bytes = read_fd(fd, &m.size);
    close(fd);
    int found = 0;
    if (m.bytes && valid_map(m.bytes, m.size)) {
        parse_map(&m);
        struct rentry *e = find_entry(&m, type, id);
        if (e) {
            *bytes = malloc(e->length ? e->length : 1);
            memcpy(*bytes, m.bytes + e->offset, e->length);
            *size = e->length;
            found = 1;
        }
    }
    for (size_t k = 0; k < m.count; ++k) free(m.entries[k]);
    free(m.entries);
    free(m.bytes);
    return found;
}

static struct rmap *disk_map(const char *path)
{
    int fd = -1;
    if (s32_resource_fork_size(path) == 0 || s32_open_fork_path(path, 1, fsRdPerm, &fd)) return NULL;
    struct rmap *m = calloc(1, sizeof(*m));
    m->bytes = read_fd(fd, &m->size);
    close(fd);
    if (m->bytes && valid_map(m->bytes, m->size)) {
        parse_map(m);
        return m;
    }
    free(m->bytes);
    free(m);
    return NULL;
}

int s32_resource_fork_read(const char *path, uint32_t type, int16_t *id, uint8_t name[256], uint8_t **bytes,
                           uint32_t *size)
{
    struct rmap *m = disk_map(path);
    if (!m) return -1;
    struct rentry *e = *id ? find_entry(m, type, *id) : NULL;
    for (size_t k = 0; !*id && !e && k < m->count; ++k) {
        if (m->entries[k]->type == type) e = m->entries[k];
    }
    if (e) {
        *id = e->id;
        memcpy(name, e->name, 256);
        *size = e->length;
        *bytes = malloc(e->length ? e->length : 1);
        memcpy(*bytes, m->bytes + e->offset, e->length);
    }
    for (size_t k = 0; k < m->count; ++k) free(m->entries[k]);
    free(m->entries);
    free(m->bytes);
    free(m);
    return e != NULL;
}

int16_t s32_resource_fork_create(const char *path) { return initialize_fork(path, 1, 1); }

int16_t s32_resource_fork_open(const char *path, int8_t permission, int make_current)
{
    ensure_open();
    pthread_mutex_lock(&lock);
    struct rmap *m = NULL;
    int16_t err = s32_resource_fork_size(path) ? open_map(path, 1, permission, &m) : eofErr;
    if (!err && make_current) current = m;
    pthread_mutex_unlock(&lock);
    return err ? 0 : m->refnum;
}

int16_t s32_resource_file_close(int16_t refnum)
{
    pthread_mutex_lock(&lock);
    int16_t err = close_map(refnum);
    pthread_mutex_unlock(&lock);
    return err;
}

int s32_is_resource_file(int16_t refnum)
{
    pthread_mutex_lock(&lock);
    int found = find_map(refnum) != NULL;
    pthread_mutex_unlock(&lock);
    return found;
}

static int16_t unused_id(struct rmap *m, uint32_t type)
{
    int16_t id = 128;
    while (id < 32767 && find_entry(m, type, id)) ++id;
    return id;
}

int16_t s32_resource_file_put(int16_t refnum, uint32_t type, int16_t *id, const uint8_t *name, const void *bytes,
                              uint32_t size, int replace)
{
    int16_t err = noErr;
    pthread_mutex_lock(&lock);
    struct rmap *m = find_map(refnum);
    struct rentry *e = m && replace ? find_entry(m, type, *id) : NULL;
    if (m && !replace && !*id) *id = unused_id(m, type);
    if (!m) {
        err = resFNotFound;
    } else if (!m->writable || (m->attrs & MAP_READ_ONLY)) {
        err = wrPermErr;
    } else if (replace && !e) {
        err = resNotFound;
    } else {
        int loaded = e && e->handle;
        if (!e) {
            e = calloc(1, sizeof(*e));
            e->type = type;
            e->id = *id;
            add_entry(m, e);
        }
        if (!loaded) e->handle = s32_handle_new_empty();
        s32_handle_resize(e->handle, size);
        memcpy(g2h(gr32(e->handle)), bytes, size);
        e->has_name = name && name[0];
        memset(e->name, 0, sizeof(e->name));
        if (e->has_name) memcpy(e->name, name, (size_t)name[0] + 1);
        e->changed = 1;
        err = write_map(m);
        if (!loaded) release_entry_handle(e);
    }
    pthread_mutex_unlock(&lock);
    return err;
}

int16_t s32_resource_file_remove(int16_t refnum, uint32_t type, int16_t id)
{
    int16_t err;
    pthread_mutex_lock(&lock);
    struct rmap *m = find_map(refnum);
    struct rentry *e = m ? find_entry(m, type, id) : NULL;
    if (!m) {
        err = resFNotFound;
    } else if (!m->writable || (m->attrs & MAP_READ_ONLY)) {
        err = permErr;
    } else if (!e) {
        err = resNotFound;
    } else {
        size_t k = 0;
        while (m->entries[k] != e) ++k;
        memmove(&m->entries[k], &m->entries[k + 1], (m->count - k - 1) * sizeof(*m->entries));
        --m->count;
        release_entry_handle(e);
        free(e);
        err = write_map(m);
    }
    pthread_mutex_unlock(&lock);
    return err;
}

BRIDGE(b_GetIndString)
{
    uint32_t out = A(c, 0);
    if (!out) return;
    gw8(out, 0);
    uint32_t h = load('STR#', (int16_t)A(c, 1), 0);
    int16_t index = (int16_t)A(c, 2);
    if (!h || index < 1) return;
    uint32_t block = gr32(h), size = gr32(h + 4);
    if (size < 2 || !block) return;
    const uint8_t *p = g2h(block);
    uint16_t count = (uint16_t)(p[0] | p[1] << 8);
    uint32_t at = 2;
    for (int k = 1; k <= count && at < size; ++k) {
        uint32_t length = p[at];
        if (at + 1 + length > size) return;
        if (k == index) {
            memcpy(g2h(out), p + at, length + 1);
            return;
        }
        at += 1 + length;
    }
}

static const struct bridge_def defs[] = {
    BFN("_GetResource", b_GetResource),
    BFN("_Get1Resource", b_Get1Resource),
    BFN("_ReleaseResource", b_ReleaseResource),
    BFN("_DetachResource", b_DetachResource),
    BFN("_LoadResource", b_LoadResource),
    BFN("_GetResInfo", b_GetResInfo),
    BFN("_SetResInfo", b_SetResInfo),
    BFN("_GetResAttrs", b_GetResAttrs),
    BFN("_SetResAttrs", b_SetResAttrs),
    BFN("_HomeResFile", b_HomeResFile),
    BFN("_GetResourceSizeOnDisk", b_GetResourceSizeOnDisk),
    BFN("_GetMaxResourceSize", b_GetMaxResourceSize),
    BFN("_ReadPartialResource", b_ReadPartialResource),
    BFN("_WritePartialResource", b_WritePartialResource),
    BFN("_SetResourceSize", b_SetResourceSize),
    BFN("_AddResource", b_AddResource),
    BFN("_ChangedResource", b_ChangedResource),
    BFN("_WriteResource", b_WriteResource),
    BFN("_RemoveResource", b_RemoveResource),
    BFN("_UpdateResFile", b_UpdateResFile),
    BFN("_CloseResFile", b_CloseResFile),
    BFN("_ResError", b_ResError),
    BFN("_LMGetResErr", b_LMGetResErr),
    BFN("_LMSetResErr", b_LMSetResErr),
    BFN("_SetResLoad", b_SetResLoad),
    BFN("_LMGetResLoad", b_LMGetResLoad),
    BFN("_LMSetResLoad", b_LMSetResLoad),
    BFN("_SetResPurge", b_SetResPurge),
    BFN("_CurResFile", b_CurResFile),
    BFN("_UseResFile", b_UseResFile),
    BFN("_Count1Resources", b_Count1Resources),
    BFN("_CountResources", b_CountResources),
    BFN("_Get1IndResource", b_Get1IndResource),
    BFN("_GetIndResource", b_GetIndResource),
    BFN("_Count1Types", b_Count1Types),
    BFN("_CountTypes", b_CountTypes),
    BFN("_Get1IndType", b_Get1IndType),
    BFN("_GetIndType", b_GetIndType),
    BFN("_Get1NamedResource", b_Get1NamedResource),
    BFN("_GetNamedResource", b_GetNamedResource),
    BFN("_UniqueID", b_UniqueID),
    BFN("_Unique1ID", b_Unique1ID),
    BFN("_GetResFileAttrs", b_GetResFileAttrs),
    BFN("_SetResFileAttrs", b_SetResFileAttrs),
    BFN("_FSOpenResFile", b_FSOpenResFile),
    BFN("_FSOpenResourceFile", b_FSOpenResourceFile),
    BFN("_FSpOpenResFile", b_FSpOpenResFile),
    BFN("_HOpenResFile", b_HOpenResFile),
    BFN("_FSpOpenOrphanResFile", b_FSpOpenOrphanResFile),
    BFN("_FSOpenOrphanResFile", b_FSOpenOrphanResFile),
    BFN("_DetachResourceFile", b_DetachResourceFile),
    BFN("_InsertResourceFile", b_InsertResourceFile),
    BFN("_GetTopResourceFile", b_GetTopResourceFile),
    BFN("_GetNextResourceFile", b_GetNextResourceFile),
    BFN("_OpenResFile", b_OpenResFile),
    BFN("_OpenRFPerm", b_OpenRFPerm),
    BFN("_FSpCreateResFile", b_FSpCreateResFile),
    BFN("_HCreateResFile", b_HCreateResFile),
    BFN("_FSCreateResFile", b_FSCreateResFile),
    BFN("_FSCreateResourceFile", b_FSCreateResourceFile),
    BFN("_FSCreateResourceFork", b_FSCreateResourceFork),
    BFN("_FSResourceFileAlreadyOpen", b_FSResourceFileAlreadyOpen),
    BFN("_FSpResourceFileAlreadyOpen", b_FSpResourceFileAlreadyOpen),
    BFN("_GetIndString", b_GetIndString),
};

void bridge_carbon_resources_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
