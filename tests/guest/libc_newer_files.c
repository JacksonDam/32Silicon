// target: 10.13
// Attributes by folder and in bulk, extended attribute flags, clocks, and what else libSystem gained up to 10.13.
#include <CommonCrypto/CommonRandom.h>
#include <errno.h>
#include <fcntl.h>
#include <libgen.h>
#include <malloc/malloc.h>
#include <os/activity.h>
#include <pthread.h>
#include <pthread/spawn.h>
#include <regex.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/acl.h>
#include <sys/attr.h>
#include <sys/fsgetpath.h>
#include <sys/kdebug_signpost.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>
#include <xattr_flags.h>
#include <xlocale.h>
#include <zlib.h>

int pthread_create_from_mach_thread(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *);

static char folder[] = "/tmp/s32_attributes.XXXXXX";

static void make(int in, const char *name, int size)
{
    int fd = openat(in, name, O_CREAT | O_WRONLY, 0644);
    for (int k = 0; k < size; ++k) write(fd, "x", 1);
    close(fd);
}

static int by_size(const void *a, const void *b) { return (int)(*(long long *)a - *(long long *)b); }

static void attributes(int fd)
{
    struct attrlist list = {.bitmapcount = ATTR_BIT_MAP_COUNT, .commonattr = ATTR_CMN_OBJTYPE | ATTR_CMN_MODTIME, .fileattr = ATTR_FILE_DATALENGTH};
    struct __attribute__((packed, aligned(4))) {
        uint32_t length;
        fsobj_type_t type;
        struct timespec modified;
        off_t size;
    } one;
    int r = getattrlistat(fd, "seven", &list, &one, sizeof(one), 0);
    printf("getattrlistat %d %d type %d size %lld\n", r, (int)(one.length == sizeof(one)), one.type, (long long)one.size);
    errno = 0;
    r = getattrlistat(fd, "nothing", &list, &one, sizeof(one), 0);
    printf("missing %d %d\n", r, errno);
    char path[200];
    snprintf(path, sizeof(path), "%s/three", folder);
    r = getattrlistat(AT_FDCWD, path, &list, &one, sizeof(one), 0);
    printf("whole path %d size %lld\n", r, (long long)one.size);

    struct attrlist when = {.bitmapcount = ATTR_BIT_MAP_COUNT, .commonattr = ATTR_CMN_MODTIME};
    struct timespec past = {1000000000, 0};
    r = setattrlistat(fd, "seven", &when, &past, sizeof(past), 0);
    struct stat s;
    fstatat(fd, "seven", &s, 0);
    printf("setattrlistat %d %ld\n", r, (long)s.st_mtime);

    struct attrlist each = {.bitmapcount = ATTR_BIT_MAP_COUNT, .commonattr = ATTR_CMN_RETURNED_ATTRS | ATTR_CMN_NAME | ATTR_CMN_OBJTYPE, .fileattr = ATTR_FILE_DATALENGTH};
    char room[600];
    int entries = 0, calls = 0, named = 0, aligned = 1;
    long long sizes[64];
    for (;;) {
        const int n = getattrlistbulk(fd, &each, room, sizeof(room), 0);
        if (n <= 0) {
            printf("the end %d\n", n);
            break;
        }
        ++calls;
        char *at = room;
        for (int k = 0; k < n; ++k) {
            const uint32_t length = *(uint32_t *)at;
            const attribute_set_t *given = (attribute_set_t *)(at + 4);
            char *field = at + 4 + sizeof(*given);
            const attrreference_t *name = (attrreference_t *)field;
            const char *text = field + name->attr_dataoffset;
            field += sizeof(*name);
            const fsobj_type_t type = *(fsobj_type_t *)field;
            field += sizeof(type);
            if (type == 1 && (given->fileattr & ATTR_FILE_DATALENGTH)) sizes[entries] = *(long long *)field;
            else sizes[entries] = -1;
            named += strlen(text) + 1 == name->attr_length && !faccessat(fd, text, F_OK, 0);
            aligned &= length % 8 == 0;
            ++entries;
            at += length;
        }
    }
    qsort(sizes, entries, sizeof(sizes[0]), by_size);
    printf("in bulk %d named %d several calls %d aligned %d first %lld second %lld last %lld\n", entries, named, calls > 1, aligned, sizes[0], sizes[1], sizes[entries - 1]);
    errno = 0;
    each.commonattr = ATTR_CMN_NAME;
    printf("without returned attributes %d %d\n", getattrlistbulk(fd, &each, room, sizeof(room), 0), errno);

    struct statfs fs;
    fstatfs(fd, &fs);
    fstat(fd, &s);
    char back[200] = "", real[200];
    fcntl(fd, F_GETPATH, real);
    const ssize_t length = fsgetpath(back, sizeof(back), &fs.f_fsid, s.st_ino);
    printf("fsgetpath %d %d\n", length == (ssize_t)strlen(real) + 1, !strcmp(back, real));
}

static void flags(void)
{
    char *name = xattr_name_with_flags("com.example.kept", XATTR_FLAG_NO_EXPORT | XATTR_FLAG_SYNCABLE);
    printf("%s %llu", name, (unsigned long long)xattr_flags_from_name(name));
    char *bare = xattr_name_without_flags(name);
    printf(" %s\n", bare);
    printf("kept in copies %d %d safe saves %d\n", xattr_preserve_for_intent(name, XATTR_OPERATION_INTENT_SHARE), xattr_preserve_for_intent(name, XATTR_OPERATION_INTENT_COPY),
           xattr_intent_with_flags(XATTR_OPERATION_INTENT_SAVE, XATTR_FLAG_CONTENT_DEPENDENT));
    free(name);
    free(bare);
}

static void *thread(void *arg) { return (char *)arg + 1; }

int main(void)
{
    mkdtemp(folder);
    int fd = open(folder, O_RDONLY);
    make(fd, "three", 3);
    make(fd, "seven", 7);
    mkdirat(fd, "folder", 0755);
    for (int k = 0; k < 20; ++k) {
        char name[40];
        snprintf(name, sizeof(name), "file number %d", k);
        make(fd, name, 100 + k);
    }
    attributes(fd);
    flags();

    const uint64_t before = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    struct timespec now;
    clock_gettime(CLOCK_UPTIME_RAW, &now);
    const uint64_t middle = (uint64_t)now.tv_sec * 1000000000 + (uint64_t)now.tv_nsec;
    printf("clock %d", before <= middle && middle <= clock_gettime_nsec_np(CLOCK_UPTIME_RAW));
    errno = 0;
    printf(" %llu %d\n", (unsigned long long)clock_gettime_nsec_np(77), errno);

    char in[64], text[1024];
    printf("dirname %s %s\n", dirname_r("/one/two/three", text), dirname_r("name", in));
    unsigned char bytes[16] = {0}, zero[16] = {0};
    printf("random %d %d\n", CCRandomGenerateBytes(bytes, sizeof(bytes)), !!memcmp(bytes, zero, 16));

    snprintf(text, sizeof(text), "%s/acl", folder);
    make(fd, "acl", 1);
    acl_t acl = acl_init(1);
    acl_entry_t entry;
    acl_permset_mask_t mask = 0;
    acl_create_entry(&acl, &entry);
    printf("masks %d", acl_set_permset_mask_np(entry, ACL_READ_DATA | ACL_DELETE));
    printf(" %d %llx", acl_get_permset_mask_np(entry, &mask), (unsigned long long)mask);
    acl_permset_t set;
    acl_get_permset(entry, &set);
    printf(" %d %d\n", acl_get_perm_np(set, ACL_DELETE), acl_get_perm_np(set, ACL_WRITE_DATA));
    acl_free(acl);

    posix_spawnattr_t attr;
    qos_class_t class = 0;
    posix_spawnattr_init(&attr);
    int r = posix_spawnattr_set_qos_class_np(&attr, QOS_CLASS_BACKGROUND);
    posix_spawnattr_get_qos_class_np(&attr, &class);
    printf("spawn at %d %#x", r, class);
    printf(" %d\n", posix_spawnattr_set_qos_class_np(&attr, QOS_CLASS_USER_INTERACTIVE));
    posix_spawnattr_destroy(&attr);

    struct statfs *mounted = NULL;
    const int count = getmntinfo_r_np(&mounted, MNT_NOWAIT);
    int root = 0;
    for (int k = 0; k < count; ++k) root += !strcmp(mounted[k].f_mntonname, "/");
    printf("mounted %d %d\n", count > 1, root);
    free(mounted);

    pthread_t id;
    void *result;
    printf("thread %d", pthread_create_from_mach_thread(&id, NULL, thread, folder));
    pthread_join(id, &result);
    printf(" %d\n", (char *)result == folder + 1);

    regex_t expression;
    regmatch_t match = {2, 7};
    regwcomp(&expression, L"b+", REG_EXTENDED);
    r = regwnexec_l(&expression, L"aabbbcc", 7, 1, &match, 0, NULL);
    printf("regular %d %d %d\n", r, (int)match.rm_so, (int)match.rm_eo);
    regfree(&expression);

    snprintf(text, sizeof(text), "%s/packed", folder);
    gzFile z = gzopen(text, "wb");
    printf("gzprintf %d\n", gzprintf(z, "%s %d", "numbers", 42));
    gzclose(z);

    malloc_zone_t *zone = malloc_default_zone();
    printf("discharge %d\n", malloc_zone_enable_discharge_checking(zone));
    malloc_zone_disable_discharge_checking(zone);
    malloc_zone_discharge(zone, NULL);
    malloc_zone_enumerate_discharged_pointers(zone, NULL);
    unsigned int activities = 0;
    os_activity_id_t active[4];
    printf("activities %u\n", os_activity_get_active(active, &activities));
    printf("signposts %d %d %d\n", kdebug_signpost(1, 0, 0, 0, 0), kdebug_signpost_start(2, 0, 0, 0, 0), kdebug_signpost_end(2, 0, 0, 0, 0));

    unlinkat(fd, "three", 0);
    unlinkat(fd, "seven", 0);
    unlinkat(fd, "acl", 0);
    unlinkat(fd, "packed", 0);
    unlinkat(fd, "folder", AT_REMOVEDIR);
    for (int k = 0; k < 20; ++k) {
        snprintf(in, sizeof(in), "file number %d", k);
        unlinkat(fd, in, 0);
    }
    printf("removed %d\n", rmdir(folder));
    return 0;
}
