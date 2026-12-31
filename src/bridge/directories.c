#include "directories.h"

#include "bridge.h"
#include "shown_folder.h"
#include "../host.h"

#include <errno.h>
#include <fcntl.h>
#include <fts.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>

enum { KEY_MAX = 1024 };

static size_t name_key(const char *name, size_t length, uint16_t *key)
{
    size_t n = 0;
    while (n < length && n < KEY_MAX && !(name[n] & 0x80)) {
        char ch = name[n];
        key[n++] = (uint16_t)(ch >= 'A' && ch <= 'Z' ? ch + 32 : ch);
    }
    if (n == length || n == KEY_MAX) return n;
    const struct s32_host *host = s32_host_try();
    if (host) return host->fold_name(name, length, key, KEY_MAX);
    for (; n < length && n < KEY_MAX; ++n) key[n] = (uint8_t)name[n];
    return n;
}

static int key_order(const uint16_t *a, size_t na, const uint16_t *b, size_t nb)
{
    for (size_t k = 0; k < na && k < nb; ++k)
        if (a[k] != b[k]) return a[k] < b[k] ? -1 : 1;
    return na == nb ? 0 : na < nb ? -1 : 1;
}

static int part_order(const char *a, size_t na, const char *b, size_t nb)
{
    uint16_t x[KEY_MAX], y[KEY_MAX];
    size_t nx = name_key(a, na, x), ny = name_key(b, nb, y);
    int r = key_order(x, nx, y, ny);
    if (r) return r;
    r = memcmp(a, b, na < nb ? na : nb);
    return r ? r : na == nb ? 0 : na < nb ? -1 : 1;
}

int s32_name_order(const char *a, const char *b) { return part_order(a, strlen(a), b, strlen(b)); }

int s32_path_order(const char *a, const char *b)
{
    for (;;) {
        size_t na = strcspn(a, "/"), nb = strcspn(b, "/");
        int r = part_order(a, na, b, nb);
        if (r) return r;
        a += na;
        b += nb;
        if (!*a || !*b) return *a ? 1 : *b ? -1 : 0;
        ++a;
        ++b;
    }
}

/* ends its buffer with a word of flags, so that one call can read a whole directory */
extern ssize_t __getdirentries64(int fd, void *buffer, size_t size, off_t *base) __attribute__((weak_import));
enum { FLAG_END = 1, CHUNK = 8192, LARGE_CHUNK = 128 * 1024 };

struct chunk {
    struct chunk *next;
    _Alignas(8) char bytes[];
};

struct listed {
    const struct dirent *entry;
    uint16_t *key; /* NULL: the name is ASCII */
    size_t length;
    int dots;
};

struct s32_dir {
    DIR *host; /* NULL: read from fd */
    int fd;
    struct listed *list;
    size_t count, at, room;
    struct chunk *chunks;
    int loaded;
    char *shown; /* its path, when s32_library_behind knows another folder for it */
};

static int dots(const char *name) { return !strcmp(name, ".") ? 1 : !strcmp(name, "..") ? 2 : 0; }

static int listed_order(const void *a, const void *b)
{
    const struct listed *x = a, *y = b;
    int r;
    if (x->dots || y->dots) return (x->dots ? x->dots : 3) - (y->dots ? y->dots : 3);
    if (x->key && y->key) {
        r = key_order(x->key, x->length, y->key, y->length);
    } else if (x->key || y->key) {
        uint16_t plain[KEY_MAX];
        const struct listed *z = x->key ? y : x;
        name_key(z->entry->d_name, z->length, plain);
        r = x->key ? key_order(x->key, x->length, plain, z->length) : key_order(plain, z->length, y->key, y->length);
    } else {
        r = 0;
        const char *p = x->entry->d_name, *q = y->entry->d_name;
        for (size_t k = 0; !r && k < x->length && k < y->length; ++k) {
            int c = p[k] >= 'A' && p[k] <= 'Z' ? p[k] + 32 : p[k], d = q[k] >= 'A' && q[k] <= 'Z' ? q[k] + 32 : q[k];
            r = c - d;
        }
        if (!r) r = x->length < y->length ? -1 : x->length > y->length;
    }
    return r ? r : strcmp(x->entry->d_name, y->entry->d_name);
}

static void forget(struct s32_dir *d)
{
    for (size_t k = 0; k < d->count; ++k) free(d->list[k].key);
    free(d->list);
    for (struct chunk *c = d->chunks, *next; c; c = next) {
        next = c->next;
        free(c);
    }
    d->chunks = NULL;
    d->list = NULL;
    d->count = d->at = d->room = 0;
    d->loaded = 0;
}

static struct chunk *new_chunk(struct s32_dir *d, size_t size)
{
    struct chunk *c = malloc(sizeof(*c) + size);
    if (!c) return NULL;
    c->next = d->chunks;
    return d->chunks = c;
}

static void add(struct s32_dir *d, const struct dirent *e)
{
    if (d->count == d->room) {
        d->room = d->room ? d->room * 2 : 16;
        d->list = realloc(d->list, d->room * sizeof(*d->list));
    }
    struct listed *l = &d->list[d->count++];
    *l = (struct listed){.entry = e, .length = e->d_namlen, .dots = dots(e->d_name)};
    for (size_t k = 0; k < l->length; ++k) {
        if (!(e->d_name[k] & 0x80)) continue;
        uint16_t key[KEY_MAX];
        l->length = name_key(e->d_name, l->length, key);
        l->key = malloc(l->length * sizeof(*key) + 1);
        memcpy(l->key, key, l->length * sizeof(*key));
        break;
    }
}

static int is_in(const char *folder, const char *name)
{
    char path[PATH_MAX];
    struct stat st;
    return (size_t)snprintf(path, sizeof(path), "%s/%s", folder, name) >= sizeof(path) || lstat(path, &st) == 0;
}

/* names that are in one of the folders before are left out */
static void load_host(struct s32_dir *d, DIR *host, char *const *before, int count)
{
    struct dirent *e;
    while ((e = readdir(host))) {
        int known = count && dots(e->d_name);
        for (int k = 0; k < count && !known; ++k) known = is_in(before[k], e->d_name);
        if (known) continue;
        size_t size = offsetof(struct dirent, d_name) + e->d_namlen + 1u;
        struct chunk *c = new_chunk(d, size);
        if (!c) break;
        memcpy(c->bytes, e, size);
        add(d, (const struct dirent *)(const void *)c->bytes);
    }
}

static void load(struct s32_dir *d)
{
    d->loaded = 1;
    if (d->host) {
        load_host(d, d->host, NULL, 0);
    } else {
        uint32_t flags = 0;
        for (size_t size = CHUNK; !(flags & FLAG_END); size = LARGE_CHUNK) {
            struct chunk *c = new_chunk(d, size);
            if (!c) break;
            off_t base;
            memset(c->bytes + size - sizeof(flags), 0, sizeof(flags));
            ssize_t got = __getdirentries64(d->fd, c->bytes, size, &base);
            if (got <= 0) break;
            memcpy(&flags, c->bytes + size - sizeof(flags), sizeof(flags));
            if ((size_t)got > size - sizeof(flags)) flags = 0;
            for (ssize_t at = 0; at < got;) {
                const struct dirent *e = (const struct dirent *)(const void *)(c->bytes + at);
                if (!e->d_reclen) break;
                at += e->d_reclen;
                if (e->d_ino && e->d_type != DT_WHT) add(d, e);
            }
        }
    }
    char *before[3] = {d->shown}, behind[PATH_MAX];
    int count = d->shown ? 1 : 0;
    while (count && count < 3 && s32_library_behind(before[count - 1], behind, sizeof(behind))) {
        DIR *more = opendir(behind);
        if (more) load_host(d, more, before, count);
        if (more) closedir(more);
        before[count++] = strdup(behind);
    }
    for (int k = 1; k < count; ++k) free(before[k]);
    if (d->count > 1) qsort(d->list, d->count, sizeof(*d->list), listed_order);
}

static struct s32_dir *wrap(DIR *host, int fd)
{
    if (!host && fd < 0) return NULL;
    struct s32_dir *d = calloc(1, sizeof(*d));
    d->host = host;
    d->fd = fd;
    return d;
}

static struct s32_dir *open_folder(const char *path)
{
    if (!__getdirentries64) return wrap(opendir(path), -1);
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return NULL;
    struct statfs fs; /* a union mount also shows the names below it: that is left to the host's readdir */
    if (!fstatfs(fd, &fs) && !(fs.f_flags & MNT_UNION)) return wrap(NULL, fd);
    close(fd);
    return wrap(opendir(path), -1);
}

struct s32_dir *s32_opendir(const char *path)
{
    char behind[PATH_MAX];
    struct s32_dir *d = open_folder(path);
    if (d && s32_library_behind(path, behind, sizeof(behind))) d->shown = strdup(path);
    return d;
}

struct s32_dir *s32_fdopendir(int fd) { return wrap(fdopendir(fd), -1); }

const struct dirent *s32_readdir(struct s32_dir *d)
{
    if (!d->loaded) load(d);
    return d->at < d->count ? d->list[d->at++].entry : NULL;
}

void s32_rewinddir(struct s32_dir *d)
{
    forget(d);
    if (d->host) rewinddir(d->host);
    else lseek(d->fd, 0, SEEK_SET);
}

long s32_telldir(struct s32_dir *d) { return (long)d->at; }

void s32_seekdir(struct s32_dir *d, long position)
{
    if (!d->loaded) load(d);
    if (position >= 0 && (size_t)position <= d->count) d->at = (size_t)position;
}

int s32_dirfd(struct s32_dir *d) { return d->host ? dirfd(d->host) : d->fd; }

int s32_closedir(struct s32_dir *d)
{
    forget(d);
    free(d->shown);
    int r = d->host ? closedir(d->host) : close(d->fd);
    free(d);
    return r;
}

uint32_t s32_count_entries(const char *path)
{
    uint32_t count = 0;
    struct s32_dir *d = s32_opendir(path);
    for (const struct dirent *e; d && (e = s32_readdir(d));) count += !dots(e->d_name);
    if (d) s32_closedir(d);
    return count;
}

enum { G_FTS_OPTIONS = 0x4ff, FTS_HIDDEN = 8, FTS_NAME_ROOM = 256 };

struct walk {
    uint32_t guest;
    FTS *host;
    uint32_t compare;
    int block, wide;
    uint32_t last;
    int last_info;
    char **roots;
    struct walk *next;
};

static struct walk *walks;
static pthread_mutex_t walk_lock = PTHREAD_MUTEX_INITIALIZER;
static __thread struct walk *sorting;

static struct walk *walk_for(uint32_t guest)
{
    pthread_mutex_lock(&walk_lock);
    struct walk *w = walks;
    while (w && w->guest != guest) w = w->next;
    pthread_mutex_unlock(&walk_lock);
    return w;
}

static void replace_string(uint32_t field, const char *s)
{
    uint32_t old = gr32(field);
    if (old && !strcmp(g2h(old), s)) return;
    gw32(field, gstrdup(s));
    if (old) gfree(old);
}

static void mirror_free(uint32_t g)
{
    if (gr32(g + 20)) gfree(gr32(g + 20));
    if (gr32(g + 24)) gfree(gr32(g + 24));
    gfree(g - FTS_HIDDEN);
}

static uint32_t mirror(struct walk *w, FTSENT *e)
{
    if (!e) return 0;
    uint32_t wide = w->wide ? 4 : 0, name = 64 + wide, stat_at = (name + e->fts_namelen + 1u + 3) & ~3u;
    uint32_t g = (uint32_t)(uintptr_t)e->fts_pointer;
    if (!g) {
        g = gcalloc(1, FTS_HIDDEN + stat_at + 112) + FTS_HIDDEN;
        gw64(g - FTS_HIDDEN, (uint64_t)(uintptr_t)e);
        e->fts_pointer = (void *)(uintptr_t)g;
        gw32(g + 4, mirror(w, e->fts_level >= 0 ? e->fts_parent : NULL));
        memcpy(g2h(g + name), e->fts_name, e->fts_namelen + 1u);
    }
    gw32(g, e->fts_info == FTS_DC && e->fts_cycle ? mirror(w, e->fts_cycle) : 0);
    int placed = e->fts_level >= 0 && e->fts_path;
    char path[PATH_MAX * 2] = "";
    if (placed) {
        size_t n = strnlen(e->fts_path, sizeof(path) - 1);
        if (n > e->fts_pathlen) n = e->fts_pathlen;
        memcpy(path, e->fts_path, n);
        path[n] = '\0';
    }
    replace_string(g + 24, path);
    replace_string(g + 20, placed && e->fts_accpath && e->fts_accpath != e->fts_path ? e->fts_accpath : path);
    gw32(g + 28, (uint32_t)e->fts_errno);
    gw32(g + 32, (uint32_t)e->fts_symfd);
    gw16(g + 36, (uint16_t)e->fts_pathlen);
    gw16(g + 38, (uint16_t)e->fts_namelen);
    gw32(g + 40, (uint32_t)e->fts_ino);
    if (wide) gw32(g + 44, (uint32_t)((uint64_t)e->fts_ino >> 32));
    gw32(g + 44 + wide, (uint32_t)e->fts_dev);
    gw16(g + 48 + wide, (uint16_t)e->fts_nlink);
    gw16(g + 50 + wide, (uint16_t)e->fts_level);
    gw16(g + 52 + wide, e->fts_info);
    gw16(g + 54 + wide, e->fts_flags);
    gw16(g + 56 + wide, e->fts_instr);
    if (placed && e->fts_statp) {
        s32_stat_out(g + stat_at, e->fts_statp, w->wide);
        gw32(g + 60 + wide, g + stat_at);
    }
    return g;
}

static uint32_t mirror_list(struct walk *w, FTSENT *first)
{
    for (FTSENT *e = first; e; e = e->fts_link) gw32(mirror(w, e) + 8, mirror(w, e->fts_link));
    return mirror(w, first);
}

static int root_position(const struct walk *w, const char *name)
{
    int k = 0;
    while (w->roots[k] && strcmp(w->roots[k], name)) ++k;
    return k;
}

static int walk_order(const FTSENT **a, const FTSENT **b)
{
    struct walk *w = sorting;
    if (!w->compare) {
        if ((*a)->fts_level == 0) return root_position(w, (*a)->fts_accpath) - root_position(w, (*b)->fts_accpath);
        int x = dots((*a)->fts_name), y = dots((*b)->fts_name);
        return x || y ? (x ? x : 3) - (y ? y : 3) : s32_name_order((*a)->fts_name, (*b)->fts_name);
    }
    uint32_t cells = gmalloc(8);
    gw32(cells, mirror(w, (FTSENT *)(uintptr_t)*a));
    gw32(cells + 4, mirror(w, (FTSENT *)(uintptr_t)*b));
    int r;
    if (w->block) {
        uint32_t args[3] = {w->compare, cells, cells + 4};
        r = (int)(uint32_t)cpu_call(gr32(w->compare + 12), args, 3);
    } else {
        uint32_t args[2] = {cells, cells + 4};
        r = (int)(uint32_t)cpu_call(w->compare, args, 2);
    }
    gfree(cells);
    return r;
}

static void walk_free(struct walk *w)
{
    for (int k = 0; w->roots[k]; ++k) free(w->roots[k]);
    free(w->roots);
    if (w->guest) gfree(w->guest);
    free(w);
}

static void open_walk(struct gcall *c, int wide, int block)
{
    int options = (int)A(c, 1);
    if (options & ~G_FTS_OPTIONS || !A(c, 0)) {
        guest_set_errno(EINVAL);
        R32(c, 0);
        return;
    }
    size_t count = 0;
    while (gr32(A(c, 0) + 4 * (uint32_t)count)) ++count;
    struct walk *w = calloc(1, sizeof(*w));
    w->roots = calloc(count + 1, sizeof(*w->roots));
    int empty = 0, follow = 0;
    for (size_t k = 0; k < count; ++k) {
        w->roots[k] = strdup(s32_system_file(g2h(gr32(A(c, 0) + 4 * (uint32_t)k))));
        empty |= !*w->roots[k];
        if (s32_is_shown_folder(w->roots[k])) follow = FTS_COMFOLLOW;
    }
    w->compare = A(c, 2);
    w->block = block;
    w->wide = wide;
    struct walk *outer = sorting;
    sorting = w;
    w->host = empty ? (errno = ENOENT, NULL) : fts_open(w->roots, options | follow, walk_order);
    sorting = outer;
    if (!w->host) {
        guest_set_errno(errno);
        walk_free(w);
        R32(c, 0);
        return;
    }
    w->guest = gcalloc(1, 64);
    gw32(w->guest + 40, (uint32_t)options);
    pthread_mutex_lock(&walk_lock);
    w->next = walks;
    walks = w;
    pthread_mutex_unlock(&walk_lock);
    R32(c, w->guest);
}

BRIDGE(b_fts_open) { open_walk(c, 0, 0); }
BRIDGE(b_fts_open64) { open_walk(c, 1, 0); }
BRIDGE(b_fts_open_b) { open_walk(c, 0, 1); }
BRIDGE(b_fts_open_b64) { open_walk(c, 1, 1); }

BRIDGE(b_fts_read)
{
    struct walk *w = walk_for(A(c, 0));
    if (!w) {
        guest_set_errno(EINVAL);
        R32(c, 0);
        return;
    }
    struct walk *outer = sorting;
    sorting = w;
    errno = 0;
    FTSENT *e = fts_read(w->host);
    int saved = errno;
    sorting = outer;
    if (w->last && w->last_info != FTS_D && !(e && (uint32_t)(uintptr_t)e->fts_pointer == w->last)) mirror_free(w->last);
    w->last = mirror(w, e);
    w->last_info = e ? e->fts_info : 0;
    guest_set_errno(saved);
    R32(c, w->last);
}

BRIDGE(b_fts_children)
{
    struct walk *w = walk_for(A(c, 0));
    if (!w) {
        guest_set_errno(EINVAL);
        R32(c, 0);
        return;
    }
    struct walk *outer = sorting;
    sorting = w;
    errno = 0;
    FTSENT *e = fts_children(w->host, (int)A(c, 1));
    int saved = errno;
    sorting = outer;
    guest_set_errno(saved);
    R32(c, mirror_list(w, e));
}

BRIDGE(b_fts_set)
{
    struct walk *w = walk_for(A(c, 0));
    FTSENT *e = A(c, 1) ? (FTSENT *)(uintptr_t)gr64(A(c, 1) - FTS_HIDDEN) : NULL;
    int r = w && e ? fts_set(w->host, e, (int)A(c, 2)) : (errno = EINVAL, -1);
    if (r) guest_set_errno(errno);
    R32(c, (uint32_t)r);
}

BRIDGE(b_fts_close)
{
    struct walk *w = walk_for(A(c, 0));
    if (!w) {
        guest_set_errno(EINVAL);
        R32(c, (uint32_t)-1);
        return;
    }
    pthread_mutex_lock(&walk_lock);
    struct walk **at = &walks;
    while (*at != w) at = &(*at)->next;
    *at = w->next;
    pthread_mutex_unlock(&walk_lock);
    int r = fts_close(w->host);
    if (r) guest_set_errno(errno);
    walk_free(w);
    R32(c, (uint32_t)r);
}

static const struct bridge_def defs[] = {
    BFN("_fts_open", b_fts_open),
    BFN("_fts_open$INODE64", b_fts_open64),
    BFN("_fts_open_b", b_fts_open_b),
    BFN("_fts_open_b$INODE64", b_fts_open_b64),
    BFN("_fts_read", b_fts_read),
    BFN("_fts_read$INODE64", b_fts_read),
    BFN("_fts_children", b_fts_children),
    BFN("_fts_children$INODE64", b_fts_children),
    BFN("_fts_set", b_fts_set),
    BFN("_fts_set$INODE64", b_fts_set),
    BFN("_fts_close", b_fts_close),
    BFN("_fts_close$INODE64", b_fts_close),
};

void bridge_directories_register(void) { bridge_register(defs, sizeof(defs) / sizeof(defs[0])); }
