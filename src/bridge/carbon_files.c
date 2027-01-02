#include "bridge.h"
#include "carbon_files.h"
#include "shown_folder.h"
#include "cf.h"
#include "directories.h"
#include "handles.h"
#include "../loader/loader.h"
#include "../log.h"

#include <CoreFoundation/CoreFoundation.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/attr.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/xattr.h>
#include <unistd.h>

enum {
    ioErr = -36,
    bdNamErr = -37,
    fnOpnErr = -38,
    eofErr = -39,
    posErr = -40,
    tmfoErr = -42,
    fnfErr = -43,
    fLckdErr = -45,
    fBsyErr = -47,
    dupFNErr = -48,
    opWrErr = -49,
    paramErr = -50,
    rfNumErr = -51,
    permErr = -54,
    wrPermErr = -61,
    nsvErr = -35,
    dirNFErr = -120,
    diffVolErr = -1303,
    errFSBadFSRef = -1401,
    errFSBadForkName = -1402,
    errFSNotAFolder = -1407,
    errFSNameTooLong = -1410,
    errFSMissingName = -1411,
    errFSForkNotFound = -1409,
    errFSNoMoreItems = -1417,
    errFSIteratorNotSupported = -1422,
    pathTooLongErr = -2110,
    pathNotFound = -2111,
    afpAccessDenied = -5000,
    invalidFolderTypeErr = -4273,
    FSREF_MAGIC = 0x53333246,
    kFSNodeLockedMask = 0x0001,
    kFSNodeResOpenMask = 0x0004,
    kFSNodeDataOpenMask = 0x0008,
    kFSNodeIsDirectoryMask = 0x0010,
    kFSNodeForkOpenMask = 0x0080,
    kFSIterateSubtree = 1,
    fsCurPerm = 0,
    fsRdPerm = 1,
    fsRdWrShPerm = 4,
};

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static char **paths;
static uint32_t *chain, *heads;
static uint32_t path_count, path_capacity, head_count;

uint32_t s32_path_hash(const char *s)
{
    uint32_t h = 2166136261u;
    for (; *s; ++s) h = (h ^ (uint8_t)*s) * 16777619u;
    return h;
}

static void chain_insert(uint32_t index)
{
    uint32_t slot = s32_path_hash(paths[index]) & (head_count - 1);
    chain[index] = heads[slot];
    heads[slot] = index + 1;
}

static void chain_remove(uint32_t index)
{
    uint32_t *link = &heads[s32_path_hash(paths[index]) & (head_count - 1)];
    while (*link && *link != index + 1) link = &chain[*link - 1];
    if (*link) *link = chain[index];
}

static void rehash(void)
{
    free(heads);
    head_count = head_count ? head_count * 2 : 512;
    heads = calloc(head_count, sizeof(*heads));
    for (uint32_t k = 0; k < path_count; ++k) {
        if (paths[k][0]) chain_insert(k);
    }
}

static uint32_t lookup_locked(const char *path)
{
    if (!head_count) return 0;
    for (uint32_t i = heads[s32_path_hash(path) & (head_count - 1)]; i; i = chain[i - 1]) {
        if (!strcmp(paths[i - 1], path)) return i;
    }
    return 0;
}

uint32_t s32_node_id(const char *path)
{
    if (!path[0] || !strcmp(path, "/")) return S32_ROOT_ID;
    pthread_mutex_lock(&lock);
    uint32_t found = lookup_locked(path);
    if (!found) {
        if (path_count == path_capacity) {
            path_capacity = path_capacity ? path_capacity * 2 : 256;
            paths = realloc(paths, path_capacity * sizeof(*paths));
            chain = realloc(chain, path_capacity * sizeof(*chain));
        }
        paths[path_count] = strdup(path);
        found = ++path_count;
        if (path_count > head_count) rehash();
        else chain_insert(found - 1);
    }
    pthread_mutex_unlock(&lock);
    return found - 1 + S32_FIRST_NODE_ID;
}

const char *s32_node_path(uint32_t id)
{
    if (id == S32_ROOT_ID) return "/";
    if (id < S32_FIRST_NODE_ID) return NULL;
    pthread_mutex_lock(&lock);
    uint32_t k = id - S32_FIRST_NODE_ID;
    const char *p = k < path_count && paths[k][0] ? paths[k] : NULL;
    pthread_mutex_unlock(&lock);
    return p;
}

void s32_node_moved(const char *from, const char *to)
{
    size_t from_length = strlen(from), to_length = strlen(to);
    if (!strcmp(from, to)) return;
    pthread_mutex_lock(&lock);
    for (uint32_t k = 0; k < path_count; ++k) {
        const char *p = paths[k];
        if (strncmp(p, to, to_length) || (p[to_length] && p[to_length] != '/')) continue;
        if (!strncmp(p, from, from_length) && (!p[from_length] || p[from_length] == '/')) continue;
        chain_remove(k);
        paths[k] = "";
    }
    for (uint32_t k = 0; k < path_count; ++k) {
        const char *p = paths[k];
        if (strncmp(p, from, from_length) || (p[from_length] && p[from_length] != '/')) continue;
        size_t size = to_length + strlen(p + from_length) + 1;
        char *moved = malloc(size);
        snprintf(moved, size, "%s%s", to, p + from_length);
        chain_remove(k);
        paths[k] = moved;
        chain_insert(k);
    }
    pthread_mutex_unlock(&lock);
}

/* realpath looks at every folder on the way, and some programs ask for the same few files each time they draw. */
static int resolved_path(const char *in, char resolved[PATH_MAX])
{
    enum { KNOWN = 128 };
    static pthread_mutex_t known_lock = PTHREAD_MUTEX_INITIALIZER;
    static struct { char *in, *out; uint64_t until; ino_t inode; dev_t device; struct timespec changed; } known[KNOWN];
    struct stat st;
    if (*in != '/' || lstat(in, &st) != 0 || !S_ISREG(st.st_mode)) return realpath(in, resolved) != NULL;
    uint32_t hash = 2166136261u;
    for (const char *p = in; *p; ++p) hash = (hash ^ (uint8_t)*p) * 16777619u;
    unsigned k = hash % KNOWN;
    uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    pthread_mutex_lock(&known_lock);
    int found = known[k].in && now < known[k].until && known[k].inode == st.st_ino && known[k].device == st.st_dev &&
                !memcmp(&known[k].changed, &st.st_ctimespec, sizeof(st.st_ctimespec)) && !strcmp(known[k].in, in);
    if (found) strlcpy(resolved, known[k].out, PATH_MAX);
    pthread_mutex_unlock(&known_lock);
    if (found) return 1;
    if (!realpath(in, resolved)) return 0;
    char *name = strdup(in), *path = strdup(resolved);
    pthread_mutex_lock(&known_lock);
    free(known[k].in);
    free(known[k].out);
    known[k].in = name;
    known[k].out = path;
    known[k].until = name && path ? now + NSEC_PER_SEC : 0;
    known[k].inode = st.st_ino;
    known[k].device = st.st_dev;
    known[k].changed = st.st_ctimespec;
    pthread_mutex_unlock(&known_lock);
    return 1;
}

void s32_canonical(const char *in, char *out, size_t size)
{
    char resolved[PATH_MAX];
    if (resolved_path(in, resolved)) {
        strlcpy(out, resolved, size);
    } else {
        char parent[PATH_MAX];
        strlcpy(parent, in, sizeof(parent));
        size_t length = strlen(parent);
        while (length > 1 && parent[length - 1] == '/') parent[--length] = '\0';
        char *slash = strrchr(parent, '/');
        if (slash && slash != parent && realpath((*slash = '\0', parent), resolved)) {
            s32_join(out, size, resolved, slash + 1);
        } else {
            strlcpy(out, in, size);
        }
    }
    size_t length = strlen(out);
    while (length > 1 && out[length - 1] == '/') out[--length] = '\0';
    s32_show_folder(out, size);
}

void s32_parent_path(const char *path, char *out, size_t size)
{
    strlcpy(out, path, size);
    char *slash = strrchr(out, '/');
    if (!slash) strlcpy(out, "/", size);
    else if (slash == out) out[1] = '\0';
    else *slash = '\0';
    const char *known = s32_library_folder(out);
    if (known != out) memmove(out, known, strlen(known) + 1);
}

const char *s32_base_name(const char *path)
{
    const char *slash = strrchr(path, '/');
    return slash && slash[1] ? slash + 1 : path;
}

void s32_join(char *out, size_t size, const char *directory, const char *name)
{
    size_t n = strlen(directory);
    char file[PATH_MAX];
    snprintf(out, size, "%s%s%s", directory, n && directory[n - 1] == '/' ? "" : "/", name);
    if (s32_library_file(out, file, sizeof(file)) == file) strlcpy(out, file, size);
}

uint32_t s32_path_node(const char *path)
{
    char clean[PATH_MAX];
    s32_canonical(path, clean, sizeof(clean));
    return s32_node_id(clean);
}

uint32_t s32_parent_node(const char *path)
{
    if (!strcmp(path, "/")) return S32_ROOT_PARENT_ID;
    char parent[PATH_MAX];
    s32_parent_path(path, parent, sizeof(parent));
    return s32_node_id(parent);
}

static const char *volumes[256];
static uint32_t volume_count;
static pthread_mutex_t volumes_lock = PTHREAD_MUTEX_INITIALIZER;

/* Where macOS mounts other disks. Folders of a test take their place there, because a test cannot mount a disk. */
static char volumes_folder[PATH_MAX] = "/Volumes/";
static int volumes_are_folders;
static pthread_once_t volumes_folder_once = PTHREAD_ONCE_INIT;

static void volumes_folder_init(void)
{
    const char *test = getenv("S32_TEST_VOLUMES"), *home = getenv("HOME");
    char path[PATH_MAX];
    if (!test || !*test || !home || !realpath(home, path)) return;
    snprintf(volumes_folder, sizeof(volumes_folder), "%s/%s/", path, test);
    volumes_are_folders = 1;
}

const char *s32_volumes_folder(void)
{
    pthread_once(&volumes_folder_once, volumes_folder_init);
    return volumes_folder;
}

/* what follows the folder of other disks in the path, or NULL */
static const char *below_volumes(const char *path)
{
    size_t n = strlen(s32_volumes_folder());
    return !strncmp(path, volumes_folder, n) && path[n] ? path + n : NULL;
}

/* Disks that this user, or a program, has mounted outside that folder or hidden: a game attaches an image with its data so. macOS
   has them in its list of volumes. What it mounts for itself belongs to root and did not exist in the time of these programs. */
struct disk {
    char path[PATH_MAX], name[NAME_MAX + 1];
    size_t length;
};

static struct {
    pthread_mutex_t lock;
    uint64_t looked;
    uint32_t count;
    struct disk disks[16];
} elsewhere = {.lock = PTHREAD_MUTEX_INITIALIZER};

static int is_user_disk(const struct statfs *fs)
{
    const char *disk = strstr(fs->f_mntfromname, "disk");
    return fs->f_owner && fs->f_owner == getuid() && disk && disk[4] >= '0' && disk[4] <= '9';
}

static void name_of_disk(struct disk *d)
{
    struct {
        uint32_t length;
        attrreference_t name;
        char text[NAME_MAX * 3 + 1];
    } __attribute__((packed)) reply;
    struct attrlist wanted = {.bitmapcount = ATTR_BIT_MAP_COUNT, .volattr = ATTR_VOL_INFO | ATTR_VOL_NAME};
    const char *name = s32_base_name(d->path);
    if (!getattrlist(d->path, &wanted, &reply, sizeof(reply), 0) && reply.name.attr_length > 1) name = (char *)&reply.name + reply.name.attr_dataoffset;
    strlcpy(d->name, name, sizeof(d->name));
}

/* With the lock. */
static void look_for_disks(void)
{
    static struct disk *test;
    static int asked;
    const uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    if (elsewhere.looked && now - elsewhere.looked < 10 * NSEC_PER_MSEC) return;
    elsewhere.looked = now;
    if (!asked) {
        asked = 1;
        char home[PATH_MAX], text[PATH_MAX];
        const char *at = getenv("HOME");
        char *name = strlcpy(text, getenv("S32_TEST_DISK") ?: "", sizeof(text)) < sizeof(text) ? strrchr(text, '=') : NULL;
        if (name && at && realpath(at, home) && (test = calloc(1, sizeof(*test)))) {
            *name++ = 0;
            test->length = (size_t)snprintf(test->path, sizeof(test->path), "%s/%s", home, text);
            strlcpy(test->name, name, sizeof(test->name));
        }
    }
    elsewhere.count = 0;
    struct stat st;
    if (test && !stat(test->path, &st)) elsewhere.disks[elsewhere.count++] = *test;
    int count = getfsstat(NULL, 0, MNT_NOWAIT) + 2;
    struct statfs *all = count > 2 ? calloc((size_t)count, sizeof(*all)) : NULL;
    if (all) count = getfsstat(all, count * (int)sizeof(*all), MNT_NOWAIT);
    for (int k = 0; all && k < count && elsewhere.count < sizeof(elsewhere.disks) / sizeof(elsewhere.disks[0]); ++k) {
        const char *path = all[k].f_mntonname, *name = below_volumes(path);
        if (!is_user_disk(&all[k]) || (name && !strchr(name, '/') && !(all[k].f_flags & MNT_DONTBROWSE))) continue;
        struct disk *d = &elsewhere.disks[elsewhere.count++];
        d->length = strlcpy(d->path, path, sizeof(d->path));
        name_of_disk(d);
    }
    free(all);
}

/* How much of the path leads to the disk that it is on, or 0 for none of those */
static size_t disk_elsewhere(const char *path, char *name, size_t size)
{
    size_t found = 0;
    s32_volumes_folder();
    pthread_mutex_lock(&elsewhere.lock);
    look_for_disks();
    for (uint32_t k = 0; k < elsewhere.count; ++k) {
        const struct disk *d = &elsewhere.disks[k];
        if (d->length <= found || strncmp(path, d->path, d->length) || (path[d->length] && path[d->length] != '/')) continue;
        found = d->length;
        if (name) strlcpy(name, d->name, size);
    }
    pthread_mutex_unlock(&elsewhere.lock);
    return found;
}

const char *s32_disk_name(const char *root, char *name, size_t size)
{
    size_t length = disk_elsewhere(root, name, size);
    return length && !root[length] ? name : s32_base_name(root);
}

/* How much of the path leads to the disk that it is on, or 0 for the startup disk */
static size_t length_of_root(const char *path)
{
    size_t length = disk_elsewhere(path, NULL, 0);
    const char *name = length ? NULL : below_volumes(path);
    return name ? (size_t)(name - path) + strcspn(name, "/") : length;
}

static int is_mounted(const char *path)
{
    struct statfs fs;
    struct stat st;
    size_t length = disk_elsewhere(path, NULL, 0);
    if (length && !path[length]) return 1;
    if (volumes_are_folders) return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
    return statfs(path, &fs) == 0 && !strcmp(fs.f_mntonname, path);
}

/* A volume keeps its number while the program runs. */
static int16_t volume_number(const char *root, size_t length)
{
    int16_t found = 0;
    pthread_mutex_lock(&volumes_lock);
    for (uint32_t k = 0; k < volume_count && !found; ++k) {
        if (!strncmp(volumes[k], root, length) && !volumes[k][length]) found = (int16_t)(S32_VOLUME_REFNUM - 1 - (int)k);
    }
    pthread_mutex_unlock(&volumes_lock);
    if (found) return found;
    char path[PATH_MAX];
    if (length >= sizeof(path)) return S32_VOLUME_REFNUM;
    memcpy(path, root, length);
    path[length] = 0;
    if (!is_mounted(path)) return S32_VOLUME_REFNUM;
    pthread_mutex_lock(&volumes_lock);
    for (uint32_t k = 0; k < volume_count && !found; ++k) {
        if (!strcmp(volumes[k], path)) found = (int16_t)(S32_VOLUME_REFNUM - 1 - (int)k);
    }
    if (!found && volume_count < sizeof(volumes) / sizeof(volumes[0])) {
        volumes[volume_count] = strdup(path);
        found = (int16_t)(S32_VOLUME_REFNUM - 1 - (int)volume_count++);
    }
    pthread_mutex_unlock(&volumes_lock);
    return found ? found : S32_VOLUME_REFNUM;
}

int16_t s32_volume_of(const char *path)
{
    size_t length = length_of_root(path);
    return length ? volume_number(path, length) : S32_VOLUME_REFNUM;
}

const char *s32_volume_path(int16_t vref)
{
    if (!vref) vref = s32_default_volume();
    if (vref == S32_VOLUME_REFNUM) return "/";
    int k = S32_VOLUME_REFNUM - 1 - vref;
    pthread_mutex_lock(&volumes_lock);
    const char *path = k >= 0 && k < (int)volume_count ? volumes[k] : NULL;
    pthread_mutex_unlock(&volumes_lock);
    return path && is_mounted(path) ? path : NULL;
}

static int16_t test_volume(uint32_t index)
{
    DIR *d = opendir(s32_volumes_folder());
    int16_t found = 0;
    for (struct dirent *e; d && !found && (e = readdir(d));) {
        char path[PATH_MAX];
        if (e->d_name[0] == '.' || e->d_type != DT_DIR || --index) continue;
        snprintf(path, sizeof(path), "%s%s", volumes_folder, e->d_name);
        found = s32_volume_of(path);
    }
    if (d) closedir(d);
    return found;
}

static int16_t disk_number(uint32_t index)
{
    char path[PATH_MAX] = "";
    pthread_mutex_lock(&elsewhere.lock);
    look_for_disks();
    if (index && index <= elsewhere.count) strcpy(path, elsewhere.disks[index - 1].path);
    pthread_mutex_unlock(&elsewhere.lock);
    return path[0] ? s32_volume_of(path) : 0;
}

int16_t s32_other_volume(uint32_t index, int hidden)
{
    s32_volumes_folder();
    if (volumes_are_folders) return test_volume(index);
    int count = getfsstat(NULL, 0, MNT_NOWAIT);
    struct statfs *all = count > 0 ? calloc((size_t)count, sizeof(*all)) : NULL;
    if (!all) return 0;
    count = getfsstat(all, count * (int)sizeof(*all), MNT_NOWAIT);
    int16_t found = 0;
    for (int k = 0; k < count && !found; ++k) {
        const char *path = all[k].f_mntonname, *name = below_volumes(path);
        size_t length = disk_elsewhere(path, NULL, 0);
        if ((length && !path[length]) || !name || strchr(name, '/') || (!hidden && (all[k].f_flags & MNT_DONTBROWSE))) continue;
        if (--index == 0) found = s32_volume_of(path);
    }
    free(all);
    if (!found) found = disk_number(index);
    return found == S32_VOLUME_REFNUM ? 0 : found;
}

int16_t s32_volume_at(uint32_t index)
{
    if (index <= 1) return index ? S32_VOLUME_REFNUM : 0;
    return s32_other_volume(index - 1, 0);
}

int s32_is_volume_root(const char *path)
{
    size_t length = length_of_root(path);
    return !strcmp(path, "/") || (length && !path[length] && s32_volume_of(path) != S32_VOLUME_REFNUM);
}

uint32_t s32_dir_id(const char *path) { return s32_is_volume_root(path) ? S32_ROOT_ID : s32_node_id(path); }

uint32_t s32_parent_dir_id(const char *path)
{
    if (s32_is_volume_root(path)) return S32_ROOT_PARENT_ID;
    char parent[PATH_MAX];
    s32_parent_path(path, parent, sizeof(parent));
    return s32_dir_id(parent);
}

uint32_t s32_dir_id_on(int16_t vref, const char *path) { return s32_volume_of(path) == vref ? s32_dir_id(path) : s32_node_id(path); }

uint32_t s32_parent_dir_id_on(int16_t vref, const char *path)
{
    return s32_volume_of(path) == vref ? s32_parent_dir_id(path) : s32_parent_node(path);
}

static void store_ref(uint32_t ref, const char *path)
{
    if (!ref) return;
    char clean[PATH_MAX];
    s32_canonical(path, clean, sizeof(clean));
    s32_fsref_store_exact(ref, clean);
}

static int path_of_inode(uint32_t device, uint64_t inode, char *path, size_t size)
{
    struct {
        uint32_t length;
        attrreference_t path;
        char text[PATH_MAX];
    } __attribute__((packed)) reply;
    struct attrlist wanted = {.bitmapcount = ATTR_BIT_MAP_COUNT, .commonattr = ATTR_CMN_FULLPATH};
    char by_id[64];
    snprintf(by_id, sizeof(by_id), "/.vol/%u/%llu", device, (unsigned long long)inode);
    if (getattrlist(by_id, &wanted, &reply, sizeof(reply), FSOPT_NOFOLLOW) != 0) return 0;
    return strlcpy(path, (char *)&reply.path + reply.path.attr_dataoffset, size) < size;
}

static const char *ref_path(uint32_t ref)
{
    if (!ref || gr32(ref) != FSREF_MAGIC) return NULL;
    const char *path = s32_node_path(gr32(ref + 4));
    uint64_t inode = gr64(ref + 12);
    struct stat st;
    char now[PATH_MAX], clean[PATH_MAX];
    if (!path || !inode || s32_lstat(path, &st) == 0 || errno != ENOENT) return path;
    if (!path_of_inode(gr32(ref + 8), inode, now, sizeof(now))) return path;
    s32_canonical(now, clean, sizeof(clean));
    s32_node_moved(path, clean);
    path = s32_node_path(gr32(ref + 4));
    return path;
}

uint32_t s32_bad_fsref(uint32_t ref) { return (uint32_t)(ref ? nsvErr : errFSBadFSRef); }

const char *s32_fsref_path(uint32_t ref)
{
    return ref_path(ref);
}

void s32_fsref_store(uint32_t ref, const char *path)
{
    store_ref(ref, path);
}

void s32_fsref_store_exact(uint32_t ref, const char *path)
{
    if (!ref) return;
    struct stat st;
    memset(g2h(ref), 0, 80);
    gw32(ref, FSREF_MAGIC);
    gw32(ref + 4, s32_node_id(path));
    if (s32_lstat(path, &st) != 0) return;
    gw32(ref + 8, (uint32_t)st.st_dev);
    gw64(ref + 12, st.st_ino);
}

int16_t s32_errno_oserr(int e)
{
    switch (e) {
    case ENOENT: return fnfErr;
    case EEXIST: return dupFNErr;
    case EACCES: return afpAccessDenied;
    case EPERM: return permErr;
    case ENOTEMPTY: return fBsyErr;
    case ENOTDIR: return dirNFErr;
    case EMFILE:
    case ENFILE: return tmfoErr;
    case EROFS: return -44;
    case ENOSPC: return -34;
    default: return ioErr;
    }
}

static int32_t errno_to_oserr(int e)
{
    return s32_errno_oserr(e);
}

static int unicode_name(uint32_t length, uint32_t characters, char *out, size_t size)
{
    if (!characters && length) return 0;
    UniChar *buffer = malloc((length ? length : 1) * sizeof(UniChar));
    for (uint32_t k = 0; k < length; ++k) buffer[k] = gr16(characters + 2 * k);
    CFStringRef s = CFStringCreateWithCharacters(NULL, buffer, (CFIndex)length);
    free(buffer);
    int ok = s && CFStringGetFileSystemRepresentation(s, out, (CFIndex)size);
    if (s) CFRelease(s);
    for (char *p = out; ok && *p; ++p) {
        if (*p == '/') *p = ':';
    }
    return ok;
}

static void join(char *out, size_t size, const char *directory, const char *name)
{
    s32_join(out, size, directory, name);
}

BRIDGE(b_FSFindFolder)
{
    char path[PATH_MAX];
    int err = s32_folder_path((int16_t)A(c, 0), A(c, 1), (uint8_t)A(c, 2) != 0, path, sizeof(path));
    if (err) {
        R32(c, (uint32_t)err);
        return;
    }
    store_ref(A(c, 3), path);
    R32(c, noErr);
}

BRIDGE(b_FSRefMakePath)
{
    const char *path = ref_path(A(c, 0));
    struct stat st;
    if (!path) {
        R32(c, s32_bad_fsref(A(c, 0)));
        return;
    }
    if (s32_lstat(path, &st) != 0) {
        R32(c, (uint32_t)errno_to_oserr(errno));
        return;
    }
    size_t needed = strlen(path) + 1;
    if (needed > A(c, 2)) {
        R32(c, (uint32_t)pathTooLongErr);
        return;
    }
    memcpy(AP(c, 1), path, needed);
    R32(c, noErr);
}

BRIDGE(b_FSPathMakeRef)
{
    const char *path = s32_system_file(AS(c, 0));
    struct stat st;
    if (!path || stat(path, &st) != 0) {
        R32(c, (uint32_t)(!path ? pathNotFound : errno == EACCES ? dirNFErr : fnfErr));
        if (path) s32_debug("FSPathMakeRef: no file at %s", path);
        if (path) s32_note_missing(path), s32_note_closed(path);
        return;
    }
    store_ref(A(c, 1), path);
    if (A(c, 2)) gw8(A(c, 2), S_ISDIR(st.st_mode) ? 1 : 0);
    R32(c, noErr);
}

static int32_t child_path(uint32_t ref, uint32_t length, uint32_t characters, int create, char *out, size_t size)
{
    const char *parent = ref_path(ref);
    char name[PATH_MAX];
    struct stat st;
    if (!parent) return (int32_t)s32_bad_fsref(ref);
    if (create && (!length || !characters)) return errFSMissingName;
    if (length > 255) return create ? errFSNameTooLong : bdNamErr;
    if (!unicode_name(length, characters, name, sizeof(name))) return paramErr;
    if (stat(parent, &st) != 0) return errno_to_oserr(errno);
    if (!S_ISDIR(st.st_mode)) return errFSNotAFolder;
    join(out, size, parent, name);
    return noErr;
}

BRIDGE(b_FSMakeFSRefUnicode)
{
    char path[PATH_MAX];
    struct stat st;
    int32_t err = child_path(A(c, 0), A(c, 1), A(c, 2), 0, path, sizeof(path));
    if (!err && stat(path, &st) != 0) {
        err = errno_to_oserr(errno);
        s32_note_missing(path);
        s32_note_closed(path);
    }
    if (err) {
        R32(c, (uint32_t)err);
        return;
    }
    store_ref(A(c, 4), path);
    R32(c, noErr);
}

static void apply_catalog(const char *path, uint32_t which, uint32_t info);

BRIDGE(b_FSCreateFileUnicode)
{
    char path[PATH_MAX];
    int32_t err = child_path(A(c, 0), A(c, 1), A(c, 2), 1, path, sizeof(path));
    if (err) {
        R32(c, (uint32_t)err);
        return;
    }
    s32_library_ready(path);
    int fd = open(path, O_CREAT | O_EXCL | O_WRONLY, 0644);
    if (fd < 0) {
        s32_note_refused(path);
        R32(c, (uint32_t)errno_to_oserr(errno));
        return;
    }
    close(fd);
    if (A(c, 4)) apply_catalog(path, A(c, 3), A(c, 4));
    store_ref(A(c, 5), path);
    s32_spec_store(A(c, 6), path);
    R32(c, noErr);
}

BRIDGE(b_FSCreateDirectoryUnicode)
{
    char path[PATH_MAX];
    int32_t err = child_path(A(c, 0), A(c, 1), A(c, 2), 1, path, sizeof(path));
    if (err) {
        R32(c, (uint32_t)err);
        return;
    }
    s32_library_ready(path);
    if (mkdir(path, 0755) != 0) {
        s32_note_refused(path);
        R32(c, (uint32_t)errno_to_oserr(errno));
        return;
    }
    if (A(c, 4)) apply_catalog(path, A(c, 3), A(c, 4));
    store_ref(A(c, 5), path);
    s32_spec_store(A(c, 6), path);
    if (A(c, 7)) gw32(A(c, 7), s32_path_node(path));
    R32(c, noErr);
}

int16_t s32_delete_path(const char *path, int busy_check)
{
    struct stat st;
    if (s32_lstat(path, &st) != 0) return fnfErr;
    if (busy_check && !S_ISDIR(st.st_mode) && s32_node_open_forks(s32_node_id(path))) return fBsyErr;
    int r = S_ISDIR(st.st_mode) ? rmdir(path) : unlink(path);
    if (r && errno == EPERM && s32_is_locked(&st)) return fLckdErr;
    return r ? s32_errno_oserr(errno) : noErr;
}

BRIDGE(b_FSDeleteObject)
{
    const char *path = ref_path(A(c, 0));
    R32(c, path ? (uint32_t)(int32_t)s32_delete_path(path, 1) : s32_bad_fsref(A(c, 0)));
}

BRIDGE(b_FSCompareFSRefs)
{
    const char *a = ref_path(A(c, 0)), *b = ref_path(A(c, 1));
    if (!a || !b) {
        R32(c, (uint32_t)(A(c, 0) && A(c, 1) ? diffVolErr : errFSBadFSRef));
        return;
    }
    R32(c, strcmp(a, b) ? (uint32_t)-1420 : noErr);
}

uint32_t s32_mac_seconds(time_t t)
{
    struct tm local;
    localtime_r(&t, &local);
    return (uint32_t)((int64_t)t + 2082844800 + local.tm_gmtoff);
}

static int64_t zone_offset(int64_t t)
{
    time_t at = (time_t)t;
    struct tm local;
    return localtime_r(&at, &local) ? local.tm_gmtoff : 0;
}

int64_t s32_local_from_unix(int64_t t) { return t + 2082844800 + zone_offset(t); }

int64_t s32_unix_from_local(int64_t local)
{
    int64_t naive = local - 2082844800, best = 0;
    int found = 0;
    for (int side = -1; side <= 1; side += 2) {
        int64_t offset = zone_offset(naive + side * 86400), t = naive - offset;
        if (zone_offset(t) == offset && (!found || t < best)) {
            best = t;
            found = 1;
        }
    }
    return found ? best : naive - zone_offset(naive - 86400);
}

time_t s32_unix_seconds(uint32_t mac) { return (time_t)s32_unix_from_local(mac); }

struct __attribute__((packed)) utc_date {
    uint16_t high;
    uint32_t low;
    uint16_t fraction;
};

void s32_utc_store(uint8_t *at, struct timespec t)
{
    uint64_t seconds = (uint64_t)t.tv_sec + 2082844800u;
    struct utc_date d = {(uint16_t)(seconds >> 32), (uint32_t)seconds, (uint16_t)((uint64_t)t.tv_nsec * 65536 / 1000000000u)};
    memcpy(at, &d, sizeof(d));
}

struct timespec s32_utc_load(const uint8_t *at)
{
    struct utc_date d;
    memcpy(&d, at, sizeof(d));
    uint64_t seconds = (uint64_t)d.high << 32 | d.low;
    struct timespec t = {(time_t)((int64_t)seconds - 2082844800), (long)((uint64_t)d.fraction * 1000000000u / 65536)};
    return t;
}

int s32_finder_info_read(const char *path, uint8_t info[32])
{
    memset(info, 0, 32);
    return getxattr(path, XATTR_FINDERINFO_NAME, info, 32, 0, 0) == 32;
}

int s32_finder_info_write(const char *path, const uint8_t info[32])
{
    static const uint8_t zero[32];
    if (!memcmp(info, zero, 32)) {
        if (removexattr(path, XATTR_FINDERINFO_NAME, 0) != 0 && errno != ENOATTR) return errno_to_oserr(errno);
        return noErr;
    }
    return setxattr(path, XATTR_FINDERINFO_NAME, info, 32, 0, 0) == 0 ? noErr : errno_to_oserr(errno);
}

void s32_swap_fields(uint8_t *out, const uint8_t *in, const char *sizes)
{
    uint8_t copy[32];
    size_t total = 0;
    for (const char *s = sizes; *s; ++s) total += (size_t)(*s - '0');
    memcpy(copy, in, total);
    for (size_t at = 0; *sizes; at += (size_t)(*sizes++ - '0')) {
        int n = *sizes - '0';
        for (int k = 0; k < n; ++k) out[at + (size_t)k] = copy[at + (size_t)(n - 1 - k)];
    }
}

uint64_t s32_resource_fork_size(const char *path)
{
    ssize_t n = getxattr(path, XATTR_RESOURCEFORK_NAME, NULL, 0, 0, 0);
    return n > 0 ? (uint64_t)n : 0;
}

int s32_is_locked(const struct stat *st)
{
    return (st->st_flags & (UF_IMMUTABLE | SF_IMMUTABLE)) != 0;
}

static const char *const FILE_INFO = "442222", *const FILE_XINFO = "2222224";
static const char *const FOLDER_INFO = "22222222", *const FOLDER_XINFO = "224224";

enum {
    kFSCatInfoPermissions = 0x400,
    kFSCatInfoUserPrivs = 0x20000,
    kFSCatInfoUserAccess = 0x80000,
    kioACUserNoSeeFolderMask = 1,
    kioACUserNoSeeFilesMask = 2,
    kioACUserNoMakeChangesMask = 4,
    kioACUserNotOwnerMask = 0x80,
};

static void fill_catalog(uint32_t info, uint32_t which, const char *path, const struct stat *st)
{
    if (!info) return;
    uint8_t *p = g2h(info);
    memset(p, 0, 144);
    int directory = S_ISDIR(st->st_mode);
    uint32_t node_id = s32_node_id(path);
    int open_forks = directory ? 0 : s32_node_open_forks(node_id);
    uint16_t flags = (uint16_t)((directory ? kFSNodeIsDirectoryMask : 0) | (s32_is_locked(st) ? kFSNodeLockedMask : 0) |
                                (open_forks & 1 ? kFSNodeDataOpenMask : 0) | (open_forks & 2 ? kFSNodeResOpenMask : 0) |
                                (open_forks ? kFSNodeForkOpenMask : 0));
    memcpy(p + 0, &flags, 2);
    int16_t volume = s32_volume_of(path);
    memcpy(p + 2, &volume, 2);
    uint32_t parent_id = s32_parent_dir_id(path);
    if (directory) node_id = s32_dir_id(path);
    memcpy(p + 4, &parent_id, 4);
    memcpy(p + 8, &node_id, 4);
    s32_utc_store(p + 16, st->st_birthtimespec);
    s32_utc_store(p + 24, st->st_mtimespec);
    s32_utc_store(p + 32, st->st_ctimespec);
    s32_utc_store(p + 40, st->st_atimespec);
    uint32_t ids[2] = {st->st_uid, st->st_gid};
    memcpy(p + 56, ids, 8);
    uint16_t mode = (uint16_t)st->st_mode;
    memcpy(p + 66, &mode, 2);
    if (which & (kFSCatInfoUserPrivs | kFSCatInfoUserAccess)) {
        int can = (access(path, R_OK) ? 0 : 4) | (s32_access(path, W_OK) ? 0 : 2) | (access(path, X_OK) ? 0 : 1);
        if (which & kFSCatInfoUserPrivs)
            p[13] = (uint8_t)((can & 4 ? 0 : kioACUserNoSeeFolderMask | kioACUserNoSeeFilesMask) |
                              (can & 2 ? 0 : kioACUserNoMakeChangesMask) | (st->st_uid == geteuid() ? 0 : kioACUserNotOwnerMask));
        if (which & kFSCatInfoUserAccess) p[65] = (uint8_t)can;
    }
    if (which & 0x1800) {
        uint8_t finder[32];
        s32_finder_info_read(path, finder);
        s32_swap_fields(p + 72, finder, directory ? FOLDER_INFO : FILE_INFO);
        s32_swap_fields(p + 88, finder + 16, directory ? FOLDER_XINFO : FILE_XINFO);
    }
    uint64_t logical = directory ? 0 : (uint64_t)s32_file_size(path, st->st_size);
    uint64_t physical = directory ? 0 : (uint64_t)st->st_blocks * 512;
    memcpy(p + 104, &logical, 8);
    memcpy(p + 112, &physical, 8);
    if (!directory && (which & 0x8000)) {
        uint64_t rsrc = s32_resource_fork_size(path), rsrc_physical = (rsrc + 4095) & ~(uint64_t)4095;
        memcpy(p + 120, &rsrc, 8);
        memcpy(p + 128, &rsrc_physical, 8);
    }
    uint32_t valence = directory && (which & 0x00012000) ? s32_count_entries(path) : 0;
    memcpy(p + 136, &valence, 4);
    uint32_t encoding = 0;
    memcpy(p + 140, &encoding, 4);
}

void s32_set_dates(const char *path, int which, struct timespec created, struct timespec modified)
{
    if (which & 1) {
        struct attrlist list = {.bitmapcount = ATTR_BIT_MAP_COUNT, .commonattr = ATTR_CMN_CRTIME};
        setattrlist(path, &list, &created, sizeof(created), 0);
    }
    if (which & 2) {
        struct stat st;
        if (stat(path, &st) == 0) {
            struct timeval times[2] = {{st.st_atimespec.tv_sec, (int)(st.st_atimespec.tv_nsec / 1000)},
                                       {modified.tv_sec, (int)(modified.tv_nsec / 1000)}};
            utimes(path, times);
        }
    }
}

void s32_set_lock(const char *path, int locked)
{
    struct stat st;
    if (stat(path, &st) != 0) return;
    uint32_t flags = locked ? st.st_flags | UF_IMMUTABLE : st.st_flags & ~(uint32_t)UF_IMMUTABLE;
    if (flags != st.st_flags) chflags(path, flags);
}

static void apply_catalog(const char *path, uint32_t which, uint32_t info)
{
    struct stat st;
    if (!info || stat(path, &st) != 0) return;
    const uint8_t *p = g2h(info);
    int directory = S_ISDIR(st.st_mode);
    if (which & 0x1800) {
        uint8_t finder[32];
        s32_finder_info_read(path, finder);
        if (which & 0x0800) s32_swap_fields(finder, p + 72, directory ? FOLDER_INFO : FILE_INFO);
        if (which & 0x1000) s32_swap_fields(finder + 16, p + 88, directory ? FOLDER_XINFO : FILE_XINFO);
        s32_finder_info_write(path, finder);
    }
    if (which & kFSCatInfoPermissions) {
        uint16_t mode;
        memcpy(&mode, p + 66, 2);
        chmod(path, mode & ALLPERMS);
    }
    s32_set_dates(path, (which & 0x20 ? 1 : 0) | (which & 0x40 ? 2 : 0), s32_utc_load(p + 16), s32_utc_load(p + 24));
    if (which & 0x0002) {
        uint16_t flags;
        memcpy(&flags, p, 2);
        s32_set_lock(path, flags & kFSNodeLockedMask);
    }
}

void s32_unicode_name_store(uint32_t out, const char *path)
{
    if (!out) return;
    char name[NAME_MAX + 1];
    const char *base = strcmp(path, "/") ? s32_disk_name(path, name, sizeof(name)) : NULL;
    CFStringRef s = NULL;
    if (base) {
        s = CFStringCreateWithFileSystemRepresentation(NULL, base);
    } else {
        struct s32_volume v;
        s32_volume_get(S32_VOLUME_REFNUM, &v);
        s = CFStringCreateWithPascalString(NULL, v.mac_name, kCFStringEncodingMacRoman);
    }
    CFIndex length = s ? CFStringGetLength(s) : 0;
    if (length > 255) length = 255;
    UniChar buffer[255];
    if (s) CFStringGetCharacters(s, CFRangeMake(0, length), buffer);
    gw16(out, (uint16_t)length);
    for (CFIndex k = 0; k < length; ++k) gw16(out + 2 + 2 * (uint32_t)k, buffer[k] == ':' && base ? '/' : buffer[k]);
    if (s) CFRelease(s);
}

static void store_name(uint32_t out, const char *path)
{
    s32_unicode_name_store(out, path);
}

BRIDGE(b_FSGetCatalogInfo)
{
    const char *path = ref_path(A(c, 0));
    struct stat st;
    if (!path) {
        R32(c, s32_bad_fsref(A(c, 0)));
        return;
    }
    if (stat(path, &st) != 0) {
        R32(c, (uint32_t)errno_to_oserr(errno));
        return;
    }
    fill_catalog(A(c, 2), A(c, 1), path, &st);
    store_name(A(c, 3), path);
    s32_spec_store(A(c, 4), path);
    if (A(c, 5)) {
        char parent[PATH_MAX];
        s32_parent_path(path, parent, sizeof(parent));
        if (!s32_is_volume_root(path)) store_ref(A(c, 5), parent);
        else memset(g2h(A(c, 5)), 0, 80);
    }
    R32(c, noErr);
}

BRIDGE(b_FSSetCatalogInfo)
{
    const char *path = ref_path(A(c, 0));
    if (!path) {
        R32(c, s32_bad_fsref(A(c, 0)));
        return;
    }
    struct stat st;
    if (stat(path, &st) != 0) {
        R32(c, (uint32_t)errno_to_oserr(errno));
        return;
    }
    apply_catalog(path, A(c, 1), A(c, 2));
    R32(c, noErr);
}

struct iterator {
    struct s32_dir *dir;
    char *path;
};

const char *s32_iterator_path(uint32_t handle)
{
    struct iterator *it = handle && handle_is(handle) ? handle_host(handle) : NULL;
    return it ? it->path : NULL;
}

void s32_fill_catalog(uint32_t info, uint32_t which, const char *path, const struct stat *st)
{
    fill_catalog(info, which, path, st);
}

BRIDGE(b_FSOpenIterator)
{
    const char *path = ref_path(A(c, 0));
    if (!path) {
        R32(c, s32_bad_fsref(A(c, 0)));
        return;
    }
    if (A(c, 1) == kFSIterateSubtree && strcmp(path, "/")) {
        R32(c, (uint32_t)errFSIteratorNotSupported);
        return;
    }
    struct s32_dir *dir = s32_opendir(path);
    if (!dir) {
        R32(c, (uint32_t)(errno == ENOTDIR ? errFSNotAFolder : errno_to_oserr(errno)));
        return;
    }
    struct iterator *it = calloc(1, sizeof(*it));
    it->dir = dir;
    it->path = strdup(path);
    gw32(A(c, 2), handle_for_opaque(it));
    R32(c, noErr);
}

BRIDGE(b_FSCloseIterator)
{
    struct iterator *it = handle_host(A(c, 0));
    if (!it) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    handle_drop(A(c, 0));
    s32_closedir(it->dir);
    free(it->path);
    free(it);
    R32(c, noErr);
}

BRIDGE(b_FSGetCatalogInfoBulk)
{
    struct iterator *it = handle_host(A(c, 0));
    uint32_t maximum = A(c, 1), which = A(c, 4);
    uint32_t infos = A(c, 5), refs = A(c, 6), specs = A(c, 7), names = A(c, 8);
    if (!it) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    uint32_t count = 0;
    const struct dirent *e;
    while (count < maximum && (e = s32_readdir(it->dir))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char path[PATH_MAX];
        join(path, sizeof(path), it->path, e->d_name);
        struct stat st;
        if (stat(path, &st) != 0) continue;
        if (infos) fill_catalog(infos + 144 * count, which, path, &st);
        if (refs) store_ref(refs + 80 * count, path);
        if (specs) s32_spec_store(specs + 70 * count, path);
        if (names) store_name(names + 512 * count, path);
        ++count;
    }
    if (A(c, 2)) gw32(A(c, 2), count);
    if (A(c, 3)) gw8(A(c, 3), 0);
    R32(c, count < maximum ? (uint32_t)errFSNoMoreItems : noErr);
}

BRIDGE(b_FSGetDataForkName)
{
    if (A(c, 0)) gw16(A(c, 0), 0);
    R32(c, noErr);
}

static const char RESOURCE_FORK_NAME[] = "RESOURCE_FORK";

BRIDGE(b_FSGetResourceForkName)
{
    uint32_t out = A(c, 0);
    if (out) {
        gw16(out, (uint16_t)strlen(RESOURCE_FORK_NAME));
        for (uint32_t k = 0; RESOURCE_FORK_NAME[k]; ++k) gw16(out + 2 + 2 * k, (uint16_t)RESOURCE_FORK_NAME[k]);
    }
    R32(c, noErr);
}

static int fork_kind(uint32_t length, uint32_t name)
{
    if (!length) return 0;
    if (!name || length != strlen(RESOURCE_FORK_NAME)) return -1;
    for (uint32_t k = 0; k < length; ++k) {
        if (gr16(name + 2 * k) != (uint16_t)RESOURCE_FORK_NAME[k]) return -1;
    }
    return 1;
}

enum { MAX_FORKS = 1024, FORK_BASE = 1000 };
static struct s32_fork forks[MAX_FORKS];
static int forks_initialized;

static void forks_init(void)
{
    if (forks_initialized) return;
    for (int k = 0; k < MAX_FORKS; ++k) forks[k].fd = -1;
    forks_initialized = 1;
}

int s32_fd_writable(int fd)
{
    int flags = fcntl(fd, F_GETFL);
    return flags >= 0 && (flags & O_ACCMODE) != O_RDONLY;
}

int16_t s32_fork_open(int fd, uint32_t node, int resource, int8_t permission)
{
    uint8_t writable = (uint8_t)s32_fd_writable(fd);
    pthread_mutex_lock(&lock);
    forks_init();
    for (int k = 1; k < MAX_FORKS; ++k) {
        if (forks[k].fd < 0) {
            forks[k] = (struct s32_fork){fd, node, (uint8_t)(resource != 0), permission, writable};
            pthread_mutex_unlock(&lock);
            return (int16_t)(k + FORK_BASE);
        }
    }
    pthread_mutex_unlock(&lock);
    return 0;
}

static int fork_slot(int16_t refnum)
{
    int k = refnum - FORK_BASE;
    return k >= 1 && k < MAX_FORKS && forks_initialized ? k : -1;
}

int s32_fork_info(int16_t refnum, struct s32_fork *out)
{
    pthread_mutex_lock(&lock);
    int k = fork_slot(refnum);
    int ok = k >= 0 && forks[k].fd >= 0;
    if (ok && out) *out = forks[k];
    pthread_mutex_unlock(&lock);
    return ok;
}

int s32_fork_fd(int16_t refnum)
{
    struct s32_fork f;
    return s32_fork_info(refnum, &f) ? f.fd : -1;
}

static int fork_fd(uint32_t refnum)
{
    return s32_fork_fd((int16_t)refnum);
}

int16_t s32_fork_close(int16_t refnum)
{
    pthread_mutex_lock(&lock);
    int k = fork_slot(refnum);
    if (k < 0 || forks[k].fd < 0) {
        pthread_mutex_unlock(&lock);
        return fnOpnErr;
    }
    int fd = forks[k].fd;
    forks[k].fd = -1;
    pthread_mutex_unlock(&lock);
    close(fd);
    return noErr;
}

int16_t s32_fork_at_index(int index)
{
    pthread_mutex_lock(&lock);
    forks_init();
    int16_t found = 0;
    for (int k = 1; k < MAX_FORKS && !found; ++k) {
        if (forks[k].fd >= 0 && --index == 0) found = (int16_t)(k + FORK_BASE);
    }
    pthread_mutex_unlock(&lock);
    return found;
}

int s32_node_open_forks(uint32_t node)
{
    int mask = 0;
    pthread_mutex_lock(&lock);
    for (int k = 1; forks_initialized && k < MAX_FORKS; ++k) {
        if (forks[k].fd >= 0 && forks[k].node == node) mask |= forks[k].resource ? 2 : 1;
    }
    pthread_mutex_unlock(&lock);
    return mask;
}

int s32_open_fork_path(const char *path, int resource, int8_t permission, int *fd)
{
    struct stat st;
    if (stat(path, &st) != 0) return errno_to_oserr(errno);
    if (S_ISDIR(st.st_mode)) return fnfErr;
    s32_note_settings(path);
    char fork[PATH_MAX + 32];
    snprintf(fork, sizeof(fork), resource ? "%s/..namedfork/rsrc" : "%s", s32_program_file(path));
    int access = permission >= fsCurPerm && permission < fsRdWrShPerm ? permission : 3;
    if (access && access != 1 && s32_is_locked(&st)) return permErr;
    int flags = access == 1 ? O_RDONLY : access == 2 ? O_WRONLY : O_RDWR;
    int handle = access == 2 ? open(fork, O_RDWR) : -1;
    if (handle < 0) handle = open(fork, flags);
    if (handle < 0 && access == 0 && errno != ENOENT) handle = open(fork, O_RDONLY);
    if (handle < 0 && resource && errno == ENOENT) {
        handle = open(fork, (access == 1 ? O_RDONLY : flags) | O_CREAT, 0644);
        if (handle < 0 && access == 0) handle = open(fork, O_RDONLY | O_CREAT, 0644);
        if (handle < 0 && access == 1) handle = open("/dev/null", O_RDONLY);
    }
    if (handle < 0) {
        if (access > 1) s32_note_refused(path);
        return errno_to_oserr(errno);
    }
    *fd = handle;
    return noErr;
}

static int16_t fork_writer(uint32_t node, int resource, int8_t *permission)
{
    int16_t found = 0;
    pthread_mutex_lock(&lock);
    for (int k = 1; forks_initialized && k < MAX_FORKS && !found; ++k) {
        if (forks[k].fd < 0 || forks[k].node != node || !forks[k].writable || forks[k].resource != (resource != 0)) continue;
        *permission = forks[k].permission;
        found = (int16_t)(k + FORK_BASE);
    }
    pthread_mutex_unlock(&lock);
    return found;
}

int16_t s32_open_fork(const char *path, int resource, int8_t permission, int16_t *refnum)
{
    int fd = -1;
    uint32_t node = s32_node_id(path);
    int8_t other = 0;
    *refnum = 0;
    int16_t writer = permission == fsRdPerm ? 0 : fork_writer(node, resource, &other);
    if (writer && permission != fsCurPerm && !(permission == fsRdWrShPerm && other == fsRdWrShPerm)) {
        *refnum = writer;
        return opWrErr;
    }
    int16_t err = (int16_t)s32_open_fork_path(path, resource, writer && permission == fsCurPerm ? fsRdPerm : permission, &fd);
    if (err) {
        if (err == permErr) *refnum = -1;
        return err;
    }
    *refnum = s32_fork_open(fd, node, resource, permission);
    if (*refnum) return noErr;
    close(fd);
    return tmfoErr;
}

BRIDGE(b_FSOpenFork)
{
    const char *path = ref_path(A(c, 0));
    int resource = fork_kind(A(c, 1), A(c, 2));
    int16_t refnum = 0;
    int32_t err;
    struct stat st;
    if (!path) err = (int32_t)s32_bad_fsref(A(c, 0));
    else if (resource < 0) err = errFSBadForkName;
    else if (stat(path, &st) == 0 && S_ISDIR(st.st_mode)) err = errFSForkNotFound;
    else err = s32_open_fork(path, resource, (int8_t)A(c, 3), &refnum);
    if (A(c, 4)) gw16(A(c, 4), (uint16_t)refnum);
    R32(c, (uint32_t)err);
}

int32_t s32_resize_fork(int fd, off_t size)
{
    if (!s32_fd_writable(fd)) return wrPermErr;
    if (size < 0) return posErr;
    if (ftruncate(fd, size)) return errno_to_oserr(errno);
    if (lseek(fd, 0, SEEK_CUR) > size) lseek(fd, size, SEEK_SET);
    return noErr;
}

BRIDGE(b_FSReadFork)
{
    int fd = fork_fd(A(c, 0));
    if (fd < 0) {
        R32(c, (uint32_t)fnOpnErr);
        return;
    }
    int16_t err = s32_set_position(fd, (uint16_t)A(c, 1), AQ(c, 2));
    if (err) {
        if (A(c, 6)) gw32(A(c, 6), 0);
        R32(c, (uint32_t)(int32_t)err);
        return;
    }
    uint32_t want = A(c, 4);
    ssize_t got = want ? read(fd, AP(c, 5), want) : 0;
    if (got < 0) {
        R32(c, (uint32_t)ioErr);
        return;
    }
    if (A(c, 6)) gw32(A(c, 6), (uint32_t)got);
    R32(c, (uint32_t)got < want ? (uint32_t)eofErr : noErr);
}

BRIDGE(b_FSWriteFork)
{
    int fd = fork_fd(A(c, 0));
    if (fd < 0) {
        R32(c, (uint32_t)fnOpnErr);
        return;
    }
    int16_t err = s32_position_write(fd, (uint16_t)A(c, 1), AQ(c, 2));
    if (err) {
        if (A(c, 6)) gw32(A(c, 6), 0);
        R32(c, (uint32_t)(int32_t)err);
        return;
    }
    ssize_t wrote = A(c, 4) ? write(fd, AP(c, 5), A(c, 4)) : 0;
    if (wrote < 0) {
        R32(c, (uint32_t)(errno == EBADF ? wrPermErr : ioErr));
        return;
    }
    if (A(c, 6)) gw32(A(c, 6), (uint32_t)wrote);
    R32(c, noErr);
}

BRIDGE(b_FSCloseFork) { R32(c, (uint32_t)(int32_t)s32_fork_close((int16_t)A(c, 0))); }

BRIDGE(b_FSGetForkSize)
{
    int fd = fork_fd(A(c, 0));
    struct stat st;
    if (fd < 0 || fstat(fd, &st) != 0) {
        R32(c, (uint32_t)rfNumErr);
        return;
    }
    gw64(A(c, 1), (uint64_t)st.st_size);
    R32(c, noErr);
}

BRIDGE(b_FSSetForkSize)
{
    int fd = fork_fd(A(c, 0));
    if (fd < 0) {
        R32(c, (uint32_t)rfNumErr);
        return;
    }
    off_t size;
    switch (A(c, 1) & 3) {
    case 1: size = (off_t)AQ(c, 2); break;
    case 2: {
        struct stat st;
        fstat(fd, &st);
        size = st.st_size + (off_t)AQ(c, 2);
        if (size < 0) {
            R32(c, (uint32_t)paramErr);
            return;
        }
        break;
    }
    default: size = lseek(fd, 0, SEEK_CUR) + (off_t)AQ(c, 2); break;
    }
    R32(c, (uint32_t)s32_resize_fork(fd, size));
}

BRIDGE(b_FSGetForkPosition)
{
    int fd = fork_fd(A(c, 0));
    if (fd < 0) {
        R32(c, (uint32_t)fnOpnErr);
        return;
    }
    gw64(A(c, 1), (uint64_t)lseek(fd, 0, SEEK_CUR));
    R32(c, noErr);
}

BRIDGE(b_FSSetForkPosition)
{
    int fd = fork_fd(A(c, 0));
    if (fd < 0) {
        R32(c, (uint32_t)fnOpnErr);
        return;
    }
    R32(c, (uint32_t)(int32_t)s32_move_mark(fd, (uint16_t)A(c, 1), AQ(c, 2)));
}

BRIDGE(b_FSFlushFork)
{
    int fd = fork_fd(A(c, 0));
    R32(c, fd < 0 ? (uint32_t)rfNumErr : (fsync(fd), noErr));
}

int s32_rename(const char *from, const char *to)
{
    struct stat a, b;
    if (s32_lstat(to, &b) == 0 && (s32_lstat(from, &a) != 0 || a.st_ino != b.st_ino || a.st_dev != b.st_dev)) {
        errno = EEXIST;
        return -1;
    }
    s32_library_ready(to);
    if (rename(from, to) != 0) return -1;
    char moved[PATH_MAX];
    s32_canonical(to, moved, sizeof(moved));
    s32_node_moved(from, moved);
    return 0;
}

BRIDGE(b_FSRenameUnicode)
{
    const char *path = ref_path(A(c, 0));
    char name[PATH_MAX], target[PATH_MAX], parent[PATH_MAX], old[PATH_MAX];
    struct stat st;
    if (path && (!A(c, 1) || !A(c, 2) || A(c, 1) > 255)) {
        R32(c, (uint32_t)(A(c, 1) > 255 ? errFSNameTooLong : errFSMissingName));
        return;
    }
    if (!path || !unicode_name(A(c, 1), A(c, 2), name, sizeof(name))) {
        R32(c, path ? (uint32_t)paramErr : s32_bad_fsref(A(c, 0)));
        return;
    }
    if (s32_lstat(path, &st) == 0 && s32_is_locked(&st)) {
        R32(c, (uint32_t)fLckdErr);
        return;
    }
    strlcpy(old, path, sizeof(old));
    s32_parent_path(old, parent, sizeof(parent));
    join(target, sizeof(target), parent, name);
    if (s32_rename(old, target) != 0) {
        R32(c, (uint32_t)errno_to_oserr(errno));
        return;
    }
    store_ref(A(c, 4), target);
    R32(c, noErr);
}

static pthread_once_t volume_once = PTHREAD_ONCE_INIT;
static uint8_t volume_name[32];

static void volume_name_init(void)
{
    CFURLRef root = CFURLCreateWithFileSystemPath(NULL, CFSTR("/"), kCFURLPOSIXPathStyle, true);
    CFStringRef name = NULL;
    if (root) CFURLCopyResourcePropertyForKey(root, kCFURLVolumeNameKey, &name, NULL);
    char text[32] = "Macintosh HD";
    if (name) {
        CFIndex used = 0;
        CFIndex length = CFStringGetLength(name);
        CFStringGetBytes(name, CFRangeMake(0, length), kCFStringEncodingMacRoman, '?', false, (UInt8 *)text, 27, &used);
        text[used] = 0;
        for (char *p = text; *p; ++p) {
            if (*p == ':') *p = '/';
        }
        if (!used) strlcpy(text, "Macintosh HD", sizeof(text));
        CFRelease(name);
    }
    if (root) CFRelease(root);
    volume_name[0] = (uint8_t)strlen(text);
    memcpy(volume_name + 1, text, volume_name[0]);
}

int s32_volume_get(int16_t vref, struct s32_volume *v)
{
    const char *root = s32_volume_path(vref);
    if (!root) return 0;
    memset(v, 0, sizeof(*v));
    if (!strcmp(root, "/")) {
        pthread_once(&volume_once, volume_name_init);
        memcpy(v->mac_name, volume_name, sizeof(volume_name));
    } else {
        s32_volume_name(root, v->mac_name);
    }
    struct statfs fs;
    if (statfs(root, &fs) == 0) {
        v->locked = strcmp(root, "/") && (fs.f_flags & MNT_RDONLY);
        v->hfs = !strcmp(fs.f_fstypename, "hfs") || !strcmp(fs.f_fstypename, "apfs");
        v->total_bytes = (uint64_t)fs.f_blocks * fs.f_bsize;
        v->free_bytes = (uint64_t)fs.f_bavail * fs.f_bsize;
        v->block_size = fs.f_bsize;
        v->files = fs.f_files - fs.f_ffree;
    }
    struct stat st;
    if (stat(root, &st) == 0) {
        v->created = st.st_birthtimespec.tv_sec;
        v->modified = st.st_mtimespec.tv_sec;
    }
    return 1;
}

int s32_volume_ok(int16_t vref)
{
    return s32_volume_path(vref) != NULL;
}

static void fill_volume_info(uint32_t info, int16_t vref, const struct s32_volume *v)
{
    if (!info) return;
    uint8_t *p = g2h(info);
    memset(p, 0, 126);
    struct timespec created = {v->created, 0}, modified = {v->modified, 0};
    s32_utc_store(p + 0, created);
    s32_utc_store(p + 8, modified);
    uint32_t files = (uint32_t)(v->files > 0xffffffffu ? 0xffffffffu : v->files);
    memcpy(p + 32, &files, 4);
    memcpy(p + 40, &v->total_bytes, 8);
    memcpy(p + 48, &v->free_bytes, 8);
    uint32_t block = v->block_size ? v->block_size : 4096;
    uint64_t total_blocks = v->total_bytes / block, free_blocks = v->free_bytes / block;
    uint32_t values[3] = {block, (uint32_t)(total_blocks > 0xffffffffu ? 0xffffffffu : total_blocks),
                          (uint32_t)(free_blocks > 0xffffffffu ? 0xffffffffu : free_blocks)};
    memcpy(p + 56, values, 12);
    uint32_t folders = (uint32_t)(v->folders > 0xffffffffu ? 0xffffffffu : v->folders), clump = 4096;
    memcpy(p + 36, &folders, 4);
    memcpy(p + 72, &clump, 4);
    memcpy(p + 76, &clump, 4);
    uint16_t flags = (uint16_t)((v->hfs ? 0x4000 : 0) | (vref == S32_VOLUME_REFNUM ? 0x20 : 0) | (v->locked ? 0x8000 : 0));
    uint16_t signature = v->hfs ? 0x482B : 0, drive = (uint16_t)(S32_VOLUME_REFNUM + 1 - vref);
    memcpy(p + 116, &flags, 2);
    memcpy(p + 120, &signature, 2);
    memcpy(p + 122, &drive, 2);
}

static int16_t volume_info(int16_t volume, uint32_t index, uint32_t actual, uint32_t info, uint32_t name, uint32_t root)
{
    if (index) volume = s32_volume_at(index);
    struct s32_volume v;
    if (!volume || !s32_volume_get(volume, &v)) return nsvErr;
    const char *path = s32_volume_path(volume);
    if (!path) return nsvErr;
    if (actual) gw16(actual, (uint16_t)volume);
    fill_volume_info(info, volume, &v);
    store_name(name, path);
    store_ref(root, path);
    return noErr;
}

BRIDGE(b_FSGetVolumeInfo)
{
    R32(c, (uint32_t)(int32_t)volume_info((int16_t)A(c, 0), A(c, 1), A(c, 2), A(c, 4), A(c, 5), A(c, 6)));
}

BRIDGE(b_PBGetVolumeInfoSync)
{
    uint32_t pb = A(c, 0);
    uint32_t actual = pb + 22;
    int16_t err = volume_info((int16_t)gr16(pb + 22), gr32(pb + 24), actual, gr32(pb + 32), gr32(pb + 36), gr32(pb + 40));
    gw16(pb + 16, (uint16_t)err);
    R32(c, (uint32_t)(int32_t)err);
}

BRIDGE(b_CFURLGetFSRef)
{
    CFURLRef url = (CFURLRef)s32_cf_from_guest(A(c, 0));
    char path[PATH_MAX];
    struct stat st;
    if (!url || CFGetTypeID(url) != CFURLGetTypeID() ||
        !CFURLGetFileSystemRepresentation(url, true, (UInt8 *)path, sizeof(path)) || stat(s32_system_file(path), &st) != 0) {
        R32(c, 0);
        return;
    }
    store_ref(A(c, 1), s32_system_file(path));
    R32(c, 1);
}

BRIDGE(b_CFURLCreateFromFSRef)
{
    const char *path = ref_path(A(c, 1));
    if (!path) {
        R32(c, 0);
        return;
    }
    struct stat st;
    int directory = stat(path, &st) == 0 && S_ISDIR(st.st_mode);
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, (CFIndex)strlen(path), directory);
    R32(c, s32_cf_to_guest(cf_path_url(url)));
}

BRIDGE(b_FSClose) { R32(c, (uint32_t)(int32_t)s32_fork_close((int16_t)A(c, 0))); }

static int16_t classic_transfer(uint32_t refnum, uint32_t count_address, uint32_t buffer, int write_op)
{
    int fd = fork_fd(refnum);
    if (fd < 0) {
        if (count_address) gw32(count_address, 0);
        return fnOpnErr;
    }
    uint32_t want = count_address ? gr32(count_address) : 0;
    if ((int32_t)want < 0) {
        gw32(count_address, 0);
        return paramErr;
    }
    ssize_t n = want ? (write_op ? write(fd, g2h(buffer), want) : read(fd, g2h(buffer), want)) : 0;
    if (n < 0) {
        if (count_address) gw32(count_address, 0);
        return write_op && errno == EBADF ? wrPermErr : ioErr;
    }
    if (count_address) gw32(count_address, (uint32_t)n);
    return !write_op && (uint32_t)n < want ? eofErr : noErr;
}

BRIDGE(b_FSRead) { R32(c, (uint32_t)(int32_t)classic_transfer(A(c, 0), A(c, 1), A(c, 2), 0)); }
BRIDGE(b_FSWrite) { R32(c, (uint32_t)(int32_t)classic_transfer(A(c, 0), A(c, 1), A(c, 2), 1)); }

BRIDGE(b_GetEOF)
{
    int fd = fork_fd(A(c, 0));
    struct stat st;
    if (fd < 0 || fstat(fd, &st) != 0) {
        R32(c, (uint32_t)rfNumErr);
        return;
    }
    if (A(c, 1)) gw32(A(c, 1), (uint32_t)(st.st_size > 0x7fffffff ? 0x7fffffff : st.st_size));
    R32(c, noErr);
}

BRIDGE(b_SetEOF)
{
    int fd = fork_fd(A(c, 0));
    if (fd < 0) {
        R32(c, (uint32_t)rfNumErr);
        return;
    }
    R32(c, (uint32_t)s32_resize_fork(fd, (off_t)(int32_t)A(c, 1)));
}

BRIDGE(b_GetFPos)
{
    int fd = fork_fd(A(c, 0));
    if (fd < 0) {
        R32(c, (uint32_t)fnOpnErr);
        return;
    }
    off_t at = lseek(fd, 0, SEEK_CUR);
    if (A(c, 1)) gw32(A(c, 1), (uint32_t)at);
    R32(c, noErr);
}

int16_t s32_position_write(int fd, uint16_t mode, int64_t offset)
{
    off_t mark = lseek(fd, 0, SEEK_CUR);
    struct stat st;
    if (mark < 0 || fstat(fd, &st)) return ioErr;
    off_t at = (mode & 3) == 1 ? offset : (mode & 3) == 2 ? st.st_size + offset : (mode & 3) == 3 ? mark + offset : mark;
    if (at < 0) return posErr;
    if ((mode & 3) == 3 && at > st.st_size) return eofErr;
    lseek(fd, at, SEEK_SET);
    return noErr;
}

int16_t s32_set_position(int fd, uint16_t mode, int64_t offset)
{
    off_t mark = lseek(fd, 0, SEEK_CUR), end = lseek(fd, 0, SEEK_END), at;
    if (mark < 0 || end < 0) return ioErr;
    switch (mode & 3) {
    case 1: at = (off_t)offset; break;
    case 2: at = end + (off_t)offset; break;
    case 3: at = mark + (off_t)offset; break;
    default: at = mark; break;
    }
    int16_t err = noErr;
    if (at < 0) {
        at = 0;
        err = posErr;
    } else if (at > end) {
        at = end;
        err = eofErr;
    }
    lseek(fd, at, SEEK_SET);
    return err;
}

int16_t s32_move_mark(int fd, uint16_t mode, int64_t offset)
{
    if ((mode & 3) != 3 || lseek(fd, 0, SEEK_CUR) + offset >= 0) return s32_set_position(fd, mode, offset);
    return lseek(fd, 0, SEEK_END) < 0 ? ioErr : eofErr;
}

BRIDGE(b_SetFPos)
{
    int fd = fork_fd(A(c, 0));
    if (fd < 0) {
        R32(c, (uint32_t)fnOpnErr);
        return;
    }
    R32(c, (uint32_t)(int32_t)s32_move_mark(fd, (uint16_t)A(c, 1), (int32_t)A(c, 2)));
}

int16_t s32_allocate(int16_t refnum, uint32_t count_at)
{
    int fd = s32_fork_fd(refnum);
    int32_t count = (int32_t)gr32(count_at);
    gw32(count_at, 0);
    if (fd < 0 || !s32_fd_writable(fd)) return rfNumErr;
    if (count < 0) return paramErr;
    fstore_t store = {F_ALLOCATEALL, F_PEOFPOSMODE, 0, ((off_t)count + 4095) & ~(off_t)4095, 0};
    if (count) fcntl(fd, F_PREALLOCATE, &store);
    gw32(count_at, (uint32_t)store.fst_length);
    return noErr;
}

BRIDGE(b_Allocate) { R32(c, (uint32_t)(int32_t)s32_allocate((int16_t)A(c, 0), A(c, 1))); }

enum {
    PB_COMPLETION = 12,
    PB_RESULT = 16,
    PB_FORK_REF = 24,
    PB_BUFFER = 32,
    PB_REQUEST = 36,
    PB_ACTUAL = 40,
    PB_POS_MODE = 44,
    PB_POS_OFFSET = 46,
    ioInProgress = 1,
};

static int16_t fork_param_transfer(uint32_t pb, int write_op)
{
    int fd = fork_fd(gr16(pb + PB_FORK_REF));
    int16_t result = noErr;
    uint32_t want = gr32(pb + PB_REQUEST), done = 0;
    uint16_t mode = gr16(pb + PB_POS_MODE);
    int64_t offset = (int64_t)gr64(pb + PB_POS_OFFSET), mark = fd < 0 ? 0 : lseek(fd, 0, SEEK_CUR);
    if (fd < 0) {
        result = fnOpnErr;
    } else if ((result = write_op ? s32_position_write(fd, mode, offset) : s32_set_position(fd, mode, offset))) {
        if (!write_op && result == posErr) return result;
        gw32(pb + PB_ACTUAL, 0);
        gw64(pb + PB_POS_OFFSET, write_op ? 0 : (uint64_t)((mode & 3) == 3 ? mark + offset : offset));
        return result;
    } else if (want) {
        uint32_t buffer = gr32(pb + PB_BUFFER);
        ssize_t n = write_op ? write(fd, g2h(buffer), want) : read(fd, g2h(buffer), want);
        if (n < 0) result = write_op && errno == EBADF ? wrPermErr : ioErr;
        else done = (uint32_t)n;
        if (!write_op && result == noErr && done < want) result = eofErr;
    }
    gw32(pb + PB_ACTUAL, done);
    off_t at = fd >= 0 ? lseek(fd, 0, SEEK_CUR) : 0;
    gw64(pb + PB_POS_OFFSET, (uint64_t)at);
    return result;
}

static int32_t pb_read_fork(uint32_t pb) { return fork_param_transfer(pb, 0); }
static int32_t pb_write_fork(uint32_t pb) { return fork_param_transfer(pb, 1); }
static int32_t pb_close_fork(uint32_t pb) { return s32_fork_close((int16_t)gr16(pb + PB_FORK_REF)); }

struct pb_job {
    uint32_t pb;
    int32_t (*fn)(uint32_t pb);
    struct pb_job *next;
};

static struct pb_job *pb_jobs, **pb_tail = &pb_jobs;
static pthread_mutex_t pb_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t pb_ready = PTHREAD_COND_INITIALIZER;
static pthread_cond_t pb_done = PTHREAD_COND_INITIALIZER;
static int pb_worker_started;
static uint32_t pb_active;

static void *pb_worker(void *unused)
{
    (void)unused;
    for (;;) {
        pthread_mutex_lock(&pb_lock);
        while (!pb_jobs) pthread_cond_wait(&pb_ready, &pb_lock);
        struct pb_job *job = pb_jobs;
        pb_jobs = job->next;
        if (!pb_jobs) pb_tail = &pb_jobs;
        pb_active = job->pb;
        pthread_mutex_unlock(&pb_lock);
        int32_t result = job->fn(job->pb);
        __atomic_store_n((uint16_t *)g2h(job->pb + PB_RESULT), (uint16_t)result, __ATOMIC_RELEASE);
        uint32_t completion = gr32(job->pb + PB_COMPLETION);
        if (completion) cpu_call(completion, &job->pb, 1);
        pthread_mutex_lock(&pb_lock);
        pb_active = 0;
        pthread_cond_broadcast(&pb_done);
        pthread_mutex_unlock(&pb_lock);
        free(job);
    }
    return NULL;
}

void s32_pb_async(uint32_t pb, int32_t (*fn)(uint32_t pb))
{
    if (gmem_share_hook) gmem_share_hook();
    gw16(pb + PB_RESULT, ioInProgress);
    struct pb_job *job = calloc(1, sizeof(*job));
    job->pb = pb;
    job->fn = fn;
    pthread_mutex_lock(&pb_lock);
    if (!pb_worker_started) {
        pthread_t thread;
        pthread_create(&thread, NULL, pb_worker, NULL);
        pthread_detach(thread);
        pb_worker_started = 1;
    }
    *pb_tail = job;
    pb_tail = &job->next;
    pthread_cond_signal(&pb_ready);
    pthread_mutex_unlock(&pb_lock);
}

void s32_pb_call(struct gcall *c, int32_t (*fn)(uint32_t pb), int async)
{
    uint32_t pb = A(c, 0);
    if (async) {
        s32_pb_async(pb, fn);
        R32(c, noErr);
        return;
    }
    int32_t result = fn(pb);
    gw16(pb + PB_RESULT, (uint16_t)result);
    R32(c, (uint32_t)result);
}

static int pb_pending(uint32_t pb)
{
    if (pb_active == pb) return 1;
    for (struct pb_job *job = pb_jobs; job; job = job->next) {
        if (job->pb == pb) return 1;
    }
    return 0;
}

BRIDGE(b_PBWaitIOComplete)
{
    uint32_t pb = A(c, 0);
    int32_t duration = (int32_t)A(c, 1);
    if (!pb) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    uint64_t wait = duration >= 0 ? (uint64_t)duration * 1000000u : (uint64_t)(-(int64_t)duration) * 1000u;
    uint64_t deadline = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) + wait;
    int timed_out = 0;
    pthread_mutex_lock(&pb_lock);
    while ((int16_t)__atomic_load_n((uint16_t *)g2h(pb + PB_RESULT), __ATOMIC_ACQUIRE) > 0 && pb_pending(pb)) {
        if (duration == 0x7fffffff) {
            pthread_cond_wait(&pb_done, &pb_lock);
            continue;
        }
        uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        if (now >= deadline) {
            timed_out = 1;
            break;
        }
        struct timespec rest = {(time_t)((deadline - now) / 1000000000u), (long)((deadline - now) % 1000000000u)};
        pthread_cond_timedwait_relative_np(&pb_done, &pb_lock, &rest);
    }
    pthread_mutex_unlock(&pb_lock);
    R32(c, timed_out ? (uint32_t)-29296 : noErr);
}

BRIDGE(b_PBReadForkSync) { s32_pb_call(c, pb_read_fork, 0); }
BRIDGE(b_PBWriteForkSync) { s32_pb_call(c, pb_write_fork, 0); }
BRIDGE(b_PBCloseForkSync) { s32_pb_call(c, pb_close_fork, 0); }
BRIDGE(b_PBReadForkAsync) { s32_pb_call(c, pb_read_fork, 1); }
BRIDGE(b_PBWriteForkAsync) { s32_pb_call(c, pb_write_fork, 1); }
BRIDGE(b_PBCloseForkAsync) { s32_pb_call(c, pb_close_fork, 1); }

uint32_t s32_handle_from_bytes(const void *bytes, uint32_t size)
{
    uint32_t master = s32_handle_new(size, 0);
    if (master && bytes && size) memcpy(g2h(gr32(master)), bytes, size);
    return master;
}

static const struct bridge_def defs[] = {
    BFN("_FSFindFolder", b_FSFindFolder),
    BFN("_FSRefMakePath", b_FSRefMakePath),
    BFN("_FSPathMakeRef", b_FSPathMakeRef),
    BFN("_FSMakeFSRefUnicode", b_FSMakeFSRefUnicode),
    BFN("_FSCreateFileUnicode", b_FSCreateFileUnicode),
    BFN("_FSCreateDirectoryUnicode", b_FSCreateDirectoryUnicode),
    BFN("_FSDeleteObject", b_FSDeleteObject),
    BFN("_FSCompareFSRefs", b_FSCompareFSRefs),
    BFN("_FSGetCatalogInfo", b_FSGetCatalogInfo),
    BFN("_FSSetCatalogInfo", b_FSSetCatalogInfo),
    BFN("_FSOpenIterator", b_FSOpenIterator),
    BFN("_FSCloseIterator", b_FSCloseIterator),
    BFN("_FSGetCatalogInfoBulk", b_FSGetCatalogInfoBulk),
    BFN("_FSGetDataForkName", b_FSGetDataForkName),
    BFN("_FSGetResourceForkName", b_FSGetResourceForkName),
    BFN("_FSOpenFork", b_FSOpenFork),
    BFN("_FSReadFork", b_FSReadFork),
    BFN("_FSWriteFork", b_FSWriteFork),
    BFN("_FSCloseFork", b_FSCloseFork),
    BFN("_FSGetForkSize", b_FSGetForkSize),
    BFN("_FSSetForkSize", b_FSSetForkSize),
    BFN("_FSGetForkPosition", b_FSGetForkPosition),
    BFN("_FSSetForkPosition", b_FSSetForkPosition),
    BFN("_FSFlushFork", b_FSFlushFork),
    BFN("_FSClose", b_FSClose),
    BFN("_FSRead", b_FSRead),
    BFN("_FSWrite", b_FSWrite),
    BFN("_GetEOF", b_GetEOF),
    BFN("_SetEOF", b_SetEOF),
    BFN("_GetFPos", b_GetFPos),
    BFN("_SetFPos", b_SetFPos),
    BFN("_Allocate", b_Allocate),
    BFN("_PBReadForkSync", b_PBReadForkSync),
    BFN("_PBWriteForkSync", b_PBWriteForkSync),
    BFN("_PBReadForkAsync", b_PBReadForkAsync),
    BFN("_PBWriteForkAsync", b_PBWriteForkAsync),
    BFN("_PBCloseForkSync", b_PBCloseForkSync),
    BFN("_PBCloseForkAsync", b_PBCloseForkAsync),
    BFN("_PBWaitIOComplete", b_PBWaitIOComplete),
    BFN("_FSRenameUnicode", b_FSRenameUnicode),
    BFN("_FSGetVolumeInfo", b_FSGetVolumeInfo),
    BFN("_PBGetVolumeInfoSync", b_PBGetVolumeInfoSync),
    BFN("_CFURLGetFSRef", b_CFURLGetFSRef),
    BFN("_CFURLCreateFromFSRef", b_CFURLCreateFromFSRef),
};

void bridge_carbon_files_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
