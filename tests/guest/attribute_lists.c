// target: 10.13
// The values that getattrlist, getattrlistbulk and getdirentriesattr give, at the places where the manual says they are.
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/attr.h>
#include <sys/stat.h>
#include <sys/vnode.h>
#include <time.h>
#include <unistd.h>

enum { SET = ATTR_CMN_RETURNED_ATTRS, NAME = ATTR_CMN_NAME, TYPE = ATTR_CMN_OBJTYPE };

static int folder;
static time_t began;

#define TAKE(type) (*(type *)((at += sizeof(type)) - sizeof(type)))

/* prints what a list with these attributes and maybe the set of them says; false if something is not where it should be */
static int show(char *entry, const struct attrlist *l, int packed)
{
    char *at = entry, *end = entry + TAKE(uint32_t);
    attribute_set_t given = {l->commonattr, l->volattr, l->dirattr, l->fileattr, l->forkattr};
    if (l->commonattr & SET) given = TAKE(attribute_set_t);
    const uint32_t common = packed ? l->commonattr : given.commonattr;
#define HAS(bit) (common & (bit))
    printf("  %08x %x %x", given.commonattr, given.dirattr, given.fileattr);
    if (HAS(ATTR_CMN_ERROR)) printf(" error %u", TAKE(uint32_t));
    if (HAS(NAME)) {
        char *from = at;
        const attrreference_t name = TAKE(attrreference_t);
        printf(" %s", from + name.attr_dataoffset);
        if (from + name.attr_dataoffset + name.attr_length > end || strlen(from + name.attr_dataoffset) + 1 != name.attr_length) return 0;
    }
    fsobj_type_t type = VREG;
    if (HAS(TYPE)) printf(" type %u", type = TAKE(fsobj_type_t));
    if (HAS(ATTR_CMN_MODTIME)) printf(" modified %d", labs(TAKE(struct timespec).tv_sec - began) < 100);
    if (HAS(ATTR_CMN_ADDEDTIME)) printf(" added %d", labs(TAKE(struct timespec).tv_sec - began) < 100);
    if (HAS(ATTR_CMN_DATA_PROTECT_FLAGS)) printf(" protected %d", TAKE(uint32_t) < 8);
    if (type == VDIR) {
        if (l->dirattr & ATTR_DIR_LINKCOUNT) printf(" links %d", TAKE(uint32_t) > 0);
        if (l->dirattr & ATTR_DIR_ENTRYCOUNT) printf(" entries %u", TAKE(uint32_t));
        if (l->dirattr & ATTR_DIR_ALLOCSIZE) printf(" room %d", TAKE(off_t) >= 0);
        if (l->dirattr & ATTR_DIR_IOBLOCKSIZE) printf(" blocks of %u", TAKE(uint32_t));
        if (l->dirattr & ATTR_DIR_DATALENGTH) printf(" size %d", TAKE(off_t) >= 0);
    } else {
        if (l->fileattr & ATTR_FILE_LINKCOUNT) printf(" links %u", TAKE(uint32_t));
        if (l->fileattr & ATTR_FILE_DATALENGTH) printf(" size %lld", (long long)TAKE(off_t));
        if (l->fileattr & ATTR_FILE_RSRCLENGTH) printf(" resources %lld", (long long)TAKE(off_t));
    }
    if (l->forkattr & ATTR_CMNEXT_LINKID) printf(" number %d", TAKE(uint64_t) != 0);
    printf("\n");
    return at <= end;
}

static void single(const char *what, struct attrlist l, uint32_t options)
{
    l.bitmapcount = ATTR_BIT_MAP_COUNT;
    printf("%s\n", what);
    const char *names[] = {"file", "folder"};
    for (int k = 0; k < 2; ++k) {
        char room[600];
        memset(room, 0x77, sizeof(room));
        if (getattrlistat(folder, names[k], &l, room, sizeof(room), options)) printf("  refused %d\n", errno);
        else if (!show(room, &l, !(l.commonattr & SET) || (options & FSOPT_PACK_INVAL_ATTRS))) printf("  wrong places\n");
    }
}

static void bulk(const char *what, struct attrlist l, uint64_t options)
{
    char room[2000], *entries[8] = {NULL};
    l.bitmapcount = ATTR_BIT_MAP_COUNT;
    printf("%s", what);
    lseek(folder, 0, SEEK_SET);
    const int count = getattrlistbulk(folder, &l, room, sizeof(room), options);
    if (count < 0) printf(" refused %d", errno);
    else printf(" %d, then %d", count, getattrlistbulk(folder, &l, room + sizeof(room) / 2, sizeof(room) / 2, options));
    printf("\n");
    /* files first: the order is the volume's */
    char *at = room;
    for (int k = 0; k < count && k < 8; ++k) entries[k] = at, at += *(uint32_t *)at;
    for (int round = 0; round < 2; ++round)
        for (int k = 0; k < count && k < 8; ++k)
            if ((memmem(entries[k], *(uint32_t *)entries[k], "folder", 6) != NULL) == round && !show(entries[k], &l, (options & FSOPT_PACK_INVAL_ATTRS) != 0)) printf("  wrong places\n");
}

int main(void)
{
    char path[1024];
    snprintf(path, sizeof(path), "%s/attributes.XXXXXX", getenv("TMPDIR"));
    folder = open(mkdtemp(path), O_RDONLY);
    began = time(NULL);
    const int file = openat(folder, "file", O_CREAT | O_WRONLY, 0644);
    write(file, "hello", 5);
    close(file);
    mkdirat(folder, "folder", 0755);
    const int inner = openat(folder, "folder", O_RDONLY);
    mkdirat(inner, "one", 0755);
    mkdirat(inner, "two", 0755);

#define BOTH .dirattr = ATTR_DIR_LINKCOUNT | ATTR_DIR_ENTRYCOUNT, .fileattr = ATTR_FILE_LINKCOUNT | ATTR_FILE_DATALENGTH
    single("of folders and of files", (struct attrlist){.commonattr = NAME | TYPE | ATTR_CMN_MODTIME, BOTH}, 0);
    single("with the set", (struct attrlist){.commonattr = SET | NAME | TYPE, BOTH}, 0);
    single("with the set, all values", (struct attrlist){.commonattr = SET | NAME | TYPE | ATTR_CMN_ADDEDTIME, BOTH}, FSOPT_PACK_INVAL_ATTRS);
    single("newer ones", (struct attrlist){.commonattr = SET | NAME | TYPE | ATTR_CMN_ADDEDTIME | ATTR_CMN_DATA_PROTECT_FLAGS,
                                           .dirattr = ATTR_DIR_ENTRYCOUNT | ATTR_DIR_ALLOCSIZE | ATTR_DIR_IOBLOCKSIZE | ATTR_DIR_DATALENGTH}, 0);
    single("extended", (struct attrlist){.commonattr = SET | NAME | TYPE, BOTH, .forkattr = ATTR_CMNEXT_LINKID}, FSOPT_ATTR_CMN_EXTENDED);
    single("extended without the option", (struct attrlist){.commonattr = SET | NAME | TYPE, .forkattr = ATTR_CMNEXT_LINKID}, 0);
    single("an error", (struct attrlist){.commonattr = NAME | ATTR_CMN_ERROR | TYPE}, 0);
    single("an error with the set", (struct attrlist){.commonattr = SET | NAME | ATTR_CMN_ERROR | TYPE}, 0);
    single("an error with the set, all values", (struct attrlist){.commonattr = SET | NAME | ATTR_CMN_ERROR | TYPE}, FSOPT_PACK_INVAL_ATTRS);

    bulk("the manual's example", (struct attrlist){.commonattr = SET | NAME | ATTR_CMN_ERROR | TYPE}, 0);
    bulk("all values", (struct attrlist){.commonattr = SET | NAME | ATTR_CMN_ERROR | TYPE}, FSOPT_PACK_INVAL_ATTRS);
    bulk("of folders and of files", (struct attrlist){.commonattr = SET | NAME | ATTR_CMN_ERROR | TYPE | ATTR_CMN_MODTIME | ATTR_CMN_ADDEDTIME, BOTH}, 0);
    bulk("all of them", (struct attrlist){.commonattr = SET | NAME | ATTR_CMN_ERROR | TYPE | ATTR_CMN_MODTIME | ATTR_CMN_ADDEDTIME, BOTH}, FSOPT_PACK_INVAL_ATTRS);
    bulk("newer ones", (struct attrlist){.commonattr = SET | NAME | TYPE | ATTR_CMN_DATA_PROTECT_FLAGS,
                                         .dirattr = ATTR_DIR_ALLOCSIZE | ATTR_DIR_IOBLOCKSIZE | ATTR_DIR_DATALENGTH, .fileattr = ATTR_FILE_RSRCLENGTH, .forkattr = ATTR_CMNEXT_LINKID},
         FSOPT_ATTR_CMN_EXTENDED);
    bulk("no name", (struct attrlist){.commonattr = SET}, 0);
    bulk("of the volume", (struct attrlist){.commonattr = SET | NAME, .volattr = ATTR_VOL_INFO | ATTR_VOL_SIZE}, 0);

    unlinkat(inner, "one", AT_REMOVEDIR);
    unlinkat(inner, "two", AT_REMOVEDIR);
    unlinkat(folder, "file", 0);
    unlinkat(folder, "folder", AT_REMOVEDIR);
    rmdir(path);
    return 0;
}
