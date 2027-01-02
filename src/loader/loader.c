#include "loader.h"
#include "../bridge/bridge.h"
#include "../bridge/shown_folder.h"
#include "../cpu/cpu.h"
#include "../gmem.h"
#include "../log.h"
#include "../footprint.h"
#include "../record.h"
#include "../fork_locks.h"

#include <CommonCrypto/CommonDigest.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <libgen.h>
#include <pwd.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <mach-o/fat.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <mach-o/reloc.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <mach/machine.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/param.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef EXPORT_SYMBOL_FLAGS_REEXPORT
#define EXPORT_SYMBOL_FLAGS_REEXPORT 0x08
#endif
#ifndef EXPORT_SYMBOL_FLAGS_STUB_AND_RESOLVER
#define EXPORT_SYMBOL_FLAGS_STUB_AND_RESOLVER 0x10
#endif

struct gimage *loader_images;
struct gimage *loader_main;
struct gprocess loader_process;
int loader_check_only;
static struct gimage *binding;

static uint32_t lookup_runtime(const char *name);
static struct gimage *images_tail;
static struct gimage *closed_images;
static int image_count;
static unsigned initialized_count;
unsigned loader_changes;
static pthread_mutex_t images_lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;
void (*loader_closing_hook)(struct gimage *image);

struct term_func {
    uint32_t address;
    struct term_func *next;
};
static struct term_func *terminators;

void loader_lock(void) { s32_lock_for_program(&images_lock); }
void loader_unlock(void) { s32_unlock(&images_lock); }

static int fail(const char *path, const char *message)
{
    s32_error("%s: %s", path, message);
    return -1;
}

/* As the kernel sees it: whatever its name, a segment at 0 with nothing in it that nobody may touch. */
static int keeps_nothing(const struct gsegment *s)
{
    return !s->vmsize || !strcmp(s->name, SEG_PAGEZERO) || (!s->vmaddr && !s->filesize && !s->initprot && !s->maxprot);
}

enum { SPACIOUS = 0x1000000 }; /* an empty segment of this size is there to keep the addresses */

static int holds(const struct gimage *image, uint32_t address);

static int inside(size_t offset, size_t length, size_t size)
{
    return offset <= size && length <= size - offset;
}

static int mapped4(uint32_t address)
{
    return gmem_page_prot(address) >= 0 && gmem_page_prot(address + 3) >= 0;
}

static char *name_arena;
static size_t name_arena_left;

static char *arena_strndup(const char *text, size_t length)
{
    if (length + 1 > name_arena_left) {
        size_t size = length + 1 > 65536 ? length + 1 : 65536;
        name_arena = malloc(size);
        if (!name_arena) s32_fatal("out of memory for export names");
        name_arena_left = size;
    }
    char *out = name_arena;
    memcpy(out, text, length);
    out[length] = '\0';
    name_arena += length + 1;
    name_arena_left -= length + 1;
    return out;
}

static uint64_t uleb(const uint8_t **p, const uint8_t *end)
{
    uint64_t result = 0;
    int shift = 0;
    while (*p < end) {
        uint8_t byte = *(*p)++;
        if (shift < 64) result |= (uint64_t)(byte & 0x7f) << shift;
        shift += 7;
        if (!(byte & 0x80)) break;
    }
    return result;
}

static int64_t sleb(const uint8_t **p, const uint8_t *end)
{
    int64_t result = 0;
    int shift = 0;
    uint8_t byte = 0;
    while (*p < end) {
        byte = *(*p)++;
        if (shift < 64) result |= (int64_t)(byte & 0x7f) << shift;
        shift += 7;
        if (!(byte & 0x80)) break;
    }
    if (shift < 64 && (byte & 0x40)) result |= -((int64_t)1 << shift);
    return result;
}

static const uint8_t *find_slice(const uint8_t *bytes, size_t size, size_t *slice_size)
{
    if (size < 8) return NULL;
    uint32_t magic;
    memcpy(&magic, bytes, 4);
    if (magic == MH_MAGIC) {
        *slice_size = size;
        return bytes;
    }
    if (magic == FAT_CIGAM || magic == FAT_CIGAM_64) {
        int wide = magic == FAT_CIGAM_64;
        uint32_t count = OSSwapBigToHostInt32(((const struct fat_header *)bytes)->nfat_arch);
        if (count > 64) return NULL;
        size_t entry = wide ? sizeof(struct fat_arch_64) : sizeof(struct fat_arch);
        if (!inside(sizeof(struct fat_header), count * entry, size)) return NULL;
        for (uint32_t k = 0; k < count; ++k) {
            const uint8_t *arch = bytes + sizeof(struct fat_header) + k * entry;
            cpu_type_t type;
            uint64_t offset, length;
            if (wide) {
                const struct fat_arch_64 *a = (const void *)arch;
                type = (cpu_type_t)OSSwapBigToHostInt32((uint32_t)a->cputype);
                offset = OSSwapBigToHostInt64(a->offset);
                length = OSSwapBigToHostInt64(a->size);
            } else {
                const struct fat_arch *a = (const void *)arch;
                type = (cpu_type_t)OSSwapBigToHostInt32((uint32_t)a->cputype);
                offset = OSSwapBigToHostInt32(a->offset);
                length = OSSwapBigToHostInt32(a->size);
            }
            if (type == CPU_TYPE_I386 && inside((size_t)offset, (size_t)length, size)) {
                *slice_size = (size_t)length;
                return bytes + offset;
            }
        }
    }
    return NULL;
}

int loader_file_has_i386(const char *path)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 0;
    uint8_t buffer[4096];
    ssize_t n = read(fd, buffer, sizeof(buffer));
    close(fd);
    if (n < 8) return 0;
    uint32_t magic;
    memcpy(&magic, buffer, 4);
    if (magic == MH_MAGIC) return ((const struct mach_header *)buffer)->cputype == CPU_TYPE_I386;
    if (magic == FAT_CIGAM || magic == FAT_CIGAM_64) {
        size_t slice;
        struct stat st;
        if (stat(path, &st) != 0) return 0;
        uint32_t count = OSSwapBigToHostInt32(((const struct fat_header *)buffer)->nfat_arch);
        size_t entry = magic == FAT_CIGAM_64 ? sizeof(struct fat_arch_64) : sizeof(struct fat_arch);
        if (count > 64 || sizeof(struct fat_header) + count * entry > (size_t)n) return 0;
        for (uint32_t k = 0; k < count; ++k) {
            const void *arch = buffer + sizeof(struct fat_header) + k * entry;
            uint32_t type = OSSwapBigToHostInt32(*(const uint32_t *)arch);
            if (type == CPU_TYPE_I386) return 1;
        }
        (void)slice;
    }
    return 0;
}

/* The kind of a program or library that has code, but none for this runtime; NULL for anything else. */
const char *loader_foreign_code(const char *path)
{
    uint8_t start[4096];
    int fd = open(path, O_RDONLY);
    if (fd < 0) return NULL;
    ssize_t n = read(fd, start, sizeof(start));
    close(fd);
    if (n < 12) return NULL;
    if (!memcmp(start, "Joy!peff", 8)) return "PowerPC";
    uint32_t magic, types[16], count = 1;
    memcpy(&magic, start, 4);
    memcpy(types, start + 4, 4);
    if (magic == MH_CIGAM || magic == MH_CIGAM_64) {
        types[0] = OSSwapInt32(types[0]);
    } else if (magic == FAT_CIGAM) {
        count = OSReadBigInt32(start, 4);
        if (!count || count > 16 || sizeof(struct fat_header) + count * sizeof(struct fat_arch) > (size_t)n) return NULL;
        for (uint32_t k = 0; k < count; ++k) types[k] = OSReadBigInt32(start, sizeof(struct fat_header) + k * sizeof(struct fat_arch));
    } else if (magic != MH_MAGIC && magic != MH_MAGIC_64) {
        return NULL;
    }
    const char *kind = NULL;
    for (uint32_t k = 0; k < count; ++k) {
        if (types[k] == CPU_TYPE_I386) return NULL;
        if (types[k] == CPU_TYPE_X86_64 || types[k] == CPU_TYPE_ARM64) kind = "64-bit";
        else if (!kind && (types[k] & ~(uint32_t)CPU_ARCH_ABI64) == CPU_TYPE_POWERPC) kind = "PowerPC";
    }
    return kind;
}

/* Programs try many names for a library, so only a file that is there and cannot be used is worth a message. */
static void note_unusable(const char *path)
{
    static char told[16][256];
    static unsigned count;
    int saved = errno;
    const char *kind = loader_foreign_code(path);
    const char *home = getenv("HOME");
    size_t length = home ? strlen(home) : 0;
    int fallback = !strncmp(path, "/usr/local/lib/", 15) || !strncmp(path, "/lib/", 5) || (length && !strncmp(path, home, length) && !strncmp(path + length, "/lib/", 5));
    if (!kind) {
        if (!fallback && access(path, F_OK) != 0) s32_record_note("looked for the library %s, which is not there", path);
    } else {
        unsigned k = 0;
        while (k < count && strncmp(told[k], path, sizeof(told[k]) - 1)) ++k;
        if (k == count && count < 16) {
            snprintf(told[count++], sizeof(told[0]), "%s", path);
            s32_warn("%s has only %s code, so this program can't use it", path, kind);
        }
    }
    errno = saved;
}

static int parse_commands(struct gimage *image)
{
    const struct mach_header *header = (const void *)image->file;
    if (image->file_size < sizeof(*header) || header->magic != MH_MAGIC ||
        header->cputype != CPU_TYPE_I386) {
        return fail(image->path, "not an i386 Mach-O image");
    }
    if (!inside(sizeof(*header), header->sizeofcmds, image->file_size)) {
        return fail(image->path, "load commands are truncated");
    }
    image->filetype = header->filetype;
    image->flags = header->flags;
    if (image->filetype != MH_EXECUTE && image->filetype != MH_DYLIB &&
        image->filetype != MH_BUNDLE) {
        return fail(image->path, "unsupported Mach-O file type");
    }
    const uint8_t *cursor = image->file + sizeof(*header);
    const uint8_t *end = cursor + header->sizeofcmds;
    unsigned segments = 0, sections = 0, deps = 0, rpaths = 0;
    for (uint32_t k = 0; k < header->ncmds; ++k) {
        if ((size_t)(end - cursor) < sizeof(struct load_command)) return fail(image->path, "bad load command");
        const struct load_command *command = (const void *)cursor;
        if (command->cmdsize < sizeof(*command) || (size_t)(end - cursor) < command->cmdsize) {
            return fail(image->path, "bad load command size");
        }
        uint32_t cmd = command->cmd & ~LC_REQ_DYLD;
        if (command->cmd == LC_SEGMENT) {
            const struct segment_command *s = (const void *)cursor;
            if (command->cmdsize < sizeof(*s) + (size_t)s->nsects * sizeof(struct section)) {
                return fail(image->path, "truncated segment command");
            }
            ++segments;
            sections += s->nsects;
        } else if (cmd == (LC_LOAD_DYLIB & ~LC_REQ_DYLD) || cmd == (LC_LOAD_WEAK_DYLIB & ~LC_REQ_DYLD) ||
                   cmd == (LC_REEXPORT_DYLIB & ~LC_REQ_DYLD) || cmd == (LC_LAZY_LOAD_DYLIB & ~LC_REQ_DYLD) ||
                   cmd == (LC_LOAD_UPWARD_DYLIB & ~LC_REQ_DYLD)) {
            ++deps;
        } else if (cmd == (LC_RPATH & ~LC_REQ_DYLD)) {
            ++rpaths;
        }
        cursor += command->cmdsize;
    }
    image->segments = calloc(segments ? segments : 1, sizeof(*image->segments));
    image->sections = calloc(sections ? sections : 1, sizeof(*image->sections));
    image->deps = calloc(deps ? deps : 1, sizeof(*image->deps));
    image->rpaths = calloc(rpaths ? rpaths : 1, sizeof(*image->rpaths));
    if (!image->segments || !image->sections || !image->deps || !image->rpaths) {
        return fail(image->path, "out of memory");
    }

    cursor = image->file + sizeof(*header);
    image->low = UINT32_MAX;
    for (uint32_t k = 0; k < header->ncmds; ++k) {
        const struct load_command *command = (const void *)cursor;
        uint32_t cmd = command->cmd;
        if (cmd == LC_SEGMENT) {
            const struct segment_command *s = (const void *)cursor;
            struct gsegment *g = &image->segments[image->nsegments++];
            memcpy(g->name, s->segname, 16);
            g->vmaddr = s->vmaddr;
            g->vmsize = s->vmsize;
            g->fileoff = s->fileoff;
            g->filesize = s->filesize;
            g->maxprot = s->maxprot;
            g->initprot = s->initprot;
            if (s->filesize && !inside(s->fileoff, s->filesize, image->file_size)) {
                s32_error("%s: segment %.16s has %u bytes from %u, the file only %zu", image->path, s->segname, s->filesize, s->fileoff,
                          image->file_size);
                return -1;
            }
            if (s->filesize > s->vmsize) return fail(image->path, "segment file size exceeds its memory size");
            if ((uint64_t)s->vmaddr + s->vmsize > UINT64_C(0x100000000)) {
                return fail(image->path, "segment does not fit in 32 bits");
            }
            const struct section *sect = (const void *)(s + 1);
            for (uint32_t n = 0; n < s->nsects; ++n) {
                struct gsection *gs = &image->sections[image->nsections++];
                memcpy(gs->segname, sect[n].segname, 16);
                memcpy(gs->sectname, sect[n].sectname, 16);
                gs->addr = sect[n].addr;
                gs->size = sect[n].size;
                gs->offset = sect[n].offset;
                gs->flags = sect[n].flags;
                gs->reserved1 = sect[n].reserved1;
                gs->reserved2 = sect[n].reserved2;
            }
        } else if (cmd == LC_SYMTAB) {
            image->symtab = (const void *)cursor;
        } else if (cmd == LC_DYSYMTAB) {
            image->dysymtab = (const void *)cursor;
        } else if (cmd == LC_DYLD_INFO || cmd == LC_DYLD_INFO_ONLY) {
            image->dyld_info = (const void *)cursor;
        } else if (cmd == LC_UNIXTHREAD) {
            const uint32_t *words = (const void *)(cursor + sizeof(*command));
            size_t count = (command->cmdsize - sizeof(*command)) / 4;
            if (count >= 2 + 16 && words[0] == 1) image->entry = words[2 + 10];
        } else if (cmd == LC_MAIN) {
            const struct entry_point_command *e = (const void *)cursor;
            image->entry = (uint32_t)e->entryoff;
            image->entry_is_main = 1;
        } else if (cmd == LC_ID_DYLIB) {
            const struct dylib_command *d = (const void *)cursor;
            if (d->dylib.name.offset < command->cmdsize) {
                image->install_name = strndup((const char *)cursor + d->dylib.name.offset,
                                              command->cmdsize - d->dylib.name.offset);
            }
        } else if (cmd == LC_LOAD_DYLIB || cmd == LC_LOAD_WEAK_DYLIB || cmd == LC_REEXPORT_DYLIB ||
                   cmd == LC_LAZY_LOAD_DYLIB || cmd == LC_LOAD_UPWARD_DYLIB) {
            const struct dylib_command *d = (const void *)cursor;
            struct gdep *dep = &image->deps[image->ndeps++];
            if (d->dylib.name.offset < command->cmdsize) {
                dep->name = strndup((const char *)cursor + d->dylib.name.offset,
                                    command->cmdsize - d->dylib.name.offset);
            } else {
                dep->name = strdup("?");
            }
            dep->weak = cmd == LC_LOAD_WEAK_DYLIB;
            dep->reexport = cmd == LC_REEXPORT_DYLIB;
            dep->upward = cmd == LC_LOAD_UPWARD_DYLIB;
        } else if (cmd == LC_RPATH) {
            const struct rpath_command *r = (const void *)cursor;
            if (r->path.offset < command->cmdsize) {
                image->rpaths[image->nrpaths++] = strndup((const char *)cursor + r->path.offset,
                                                          command->cmdsize - r->path.offset);
            }
        } else if (cmd == LC_ROUTINES) {
            const struct routines_command *r = (const void *)cursor;
            image->init_routine = r->init_address;
        }
        cursor += command->cmdsize;
    }
    for (unsigned k = 0; k < image->nsegments; ++k) {
        struct gsegment *s = &image->segments[k];
        if (keeps_nothing(s)) continue;
        if (s->vmaddr < image->low) image->low = s->vmaddr;
        if (s->vmaddr + s->vmsize > image->high) image->high = s->vmaddr + s->vmsize;
    }
    if (image->low == UINT32_MAX) return fail(image->path, "image has no segments");
    if (image->symtab) {
        if (!inside(image->symtab->symoff, (size_t)image->symtab->nsyms * sizeof(struct nlist), image->file_size) ||
            !inside(image->symtab->stroff, image->symtab->strsize, image->file_size)) {
            return fail(image->path, "symbol table is outside the file");
        }
    }
    return 0;
}

static int needs_slide_info(const struct gimage *image)
{
    if (image->dyld_info) return image->dyld_info->rebase_size != 0;
    return image->dysymtab && image->dysymtab->nlocrel != 0;
}

/* An image on the startup disk can use the file's pages, as on a Mac: another disk may go away while the program runs. */
static int file_stays(int fd)
{
    const char *set = getenv("S32_FILE_PAGES");
    struct statfs disk;
    if (gmem_identity() || gmem_host_page() == GMEM_PAGE) return 0;
    if (set) return atoi(set);
    return !fstatfs(fd, &disk) && (disk.f_flags & MNT_ROOTFS || !strcmp(disk.f_mntonname, "/System/Volumes/Data"));
}

static int only_read(const struct gsegment *s) { return s->filesize && !(s->initprot & VM_PROT_WRITE) && !keeps_nothing(s); }

/* how far into a host page the image has to start for its pages to lie as they do in the file */
static uint32_t file_fit(const struct gimage *image, uint32_t low)
{
    for (unsigned k = 0; image->file_pages && k < image->nsegments; ++k) {
        const struct gsegment *s = &image->segments[k];
        if (!only_read(s)) continue;
        uint32_t fit = (uint32_t)((uintptr_t)image->file + s->fileoff - (s->vmaddr - low)) & (uint32_t)(gmem_host_page() - 1);
        return fit & (GMEM_PAGE - 1) ? 0 : fit;
    }
    return 0;
}

static uint32_t find_place(const struct gimage *image, uint32_t low, uint32_t span)
{
    if (!image->file_pages) return gmem_map(0, span, GPROT_RW, 0);
    uint32_t host = (uint32_t)gmem_host_page(), whole = span + 2 * host, place = gmem_map(0, whole, GPROT_RW, 0);
    if (!place) return gmem_map(0, span, GPROT_RW, 0);
    uint32_t base = ((place + host - 1) & ~(host - 1)) + file_fit(image, low), end = base + span;
    if (base > place) gmem_unmap(place, base - place);
    gmem_unmap(end, place + whole - end);
    return base;
}

/* The bytes of a segment. Whole host pages that are only read and lie as they do in the file are the file's, until
   something writes to them, which makes a copy of the page. */
static void fill_segment(struct gimage *image, const struct gsegment *s)
{
    const uint8_t *from = image->file + s->fileoff;
    uint8_t *to = g2h(s->vmaddr + image->slide), *end = to + s->filesize;
    uintptr_t mask = image->file_pages && only_read(s) ? gmem_host_page() - 1 : 0;
    if (mask && !(((uintptr_t)from ^ (uintptr_t)to) & mask)) {
        uint8_t *first = (uint8_t *)(((uintptr_t)to + mask) & ~mask), *last = (uint8_t *)((uintptr_t)end & ~mask);
        mach_vm_address_t at = (uintptr_t)first;
        vm_prot_t now, most;
        if (first < last && mach_vm_remap(mach_task_self(), &at, (mach_vm_size_t)(last - first), 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE,
                                          mach_task_self(), (uintptr_t)from + (uintptr_t)(first - to), TRUE, &now, &most,
                                          VM_INHERIT_COPY) == KERN_SUCCESS) {
            if (mprotect(first, (size_t)(last - first), PROT_READ | PROT_WRITE)) s32_fatal("%s: %s", image->path, strerror(errno));
            memcpy(to, from, (size_t)(first - to));
            memcpy(last, from + (last - to), (size_t)(end - last));
            image->shared += (uint32_t)(last - first);
            return;
        }
    }
    if (s->filesize) memcpy(to, from, s->filesize);
}

static int map_segment(struct gimage *image, const struct gsegment *s)
{
    uint32_t address = s->vmaddr + image->slide, start = address & ~(uint32_t)(GMEM_PAGE - 1);
    uint32_t size = ((address + s->vmsize + GMEM_PAGE - 1) & ~(uint32_t)(GMEM_PAGE - 1)) - start;
    if (image->in_memory) {
        if (!gmem_is_mapped(start, size) || gmem_protect(start, size, GPROT_RW)) return fail(image->path, "a segment is not in memory");
    } else {
        gmem_map(start, size, GPROT_RW, 1);
        if (gmem_page_prot(start) < 0) return fail(image->path, "could not map a segment");
        gmem_retag(start, size, S32_VM_GUEST_IMAGES);
    }
    gmem_note(start, size, !strcmp(s->name, SEG_LINKEDIT) ? GKIND_LINKEDIT : s->initprot & VM_PROT_WRITE ? GKIND_DATA : GKIND_CODE);
    if (!image->in_memory) fill_segment(image, s);
    return 0;
}

static int map_image(struct gimage *image, int fixed)
{
    uint32_t low = image->low & ~(uint32_t)(GMEM_PAGE - 1);
    uint32_t span = ((image->high + GMEM_PAGE - 1) & ~(uint32_t)(GMEM_PAGE - 1)) - low;
    uint32_t slide = 0;
    if (fixed || (low >= GMEM_PAGE && gmem_is_free(low, span))) {
        if (low < GMEM_PAGE && !gmem_open_zero()) return fail(image->path, "programs at address 0 need Apple silicon");
        if (!image->in_memory && !gmem_is_free(low, span)) {
            char taken[120];
            snprintf(taken, sizeof(taken), "it can only load at 0x%08x-0x%08x, and 32Silicon uses part of that itself", low, low + span - 1);
            return fail(image->path, taken);
        }
    } else {
        if (!needs_slide_info(image) && image->filetype != MH_BUNDLE) {
            s32_warn("%s: moved from its preferred address without relocation info", image->path);
        }
        uint32_t base = find_place(image, low, span);
        if (!base) return fail(image->path, "no free guest address range for the image");
        slide = base - low;
    }
    image->slide = slide;
    for (unsigned k = 0; k < image->nsegments; ++k) {
        struct gsegment *s = &image->segments[k];
        if (keeps_nothing(s)) continue;
        if (map_segment(image, s)) return -1;
        if (s->fileoff == 0 && s->filesize) image->header = s->vmaddr + slide;
    }
    if (!image->header) image->header = image->low + slide;
    image->low += slide;
    image->high += slide;
    for (unsigned k = 0; k < image->nsections; ++k) image->sections[k].addr += slide;
    if (image->entry) {
        if (image->entry_is_main) image->entry += image->header;
        else image->entry += slide;
    }
    if (image->init_routine) image->init_routine += slide;
    return 0;
}

/* Whether the main program starts at 0x1000 with nothing but its header and __text up to end. */
int loader_only_code_below(uint32_t end)
{
    const struct gimage *image = loader_main;
    if (!image || image->slide || image->header != GMEM_PAGE) return 0;
    for (unsigned k = 0; k < image->nsegments; ++k) {
        const struct gsegment *s = &image->segments[k];
        if (!keeps_nothing(s) && s->vmaddr < end && strcmp(s->name, SEG_TEXT)) return 0;
    }
    for (unsigned k = 0; k < image->nsections; ++k) {
        const struct gsection *s = &image->sections[k];
        if (s->size && s->addr < end && strcmp(s->sectname, SECT_TEXT)) return 0;
    }
    return 1;
}

static void protect_image(struct gimage *image)
{
    for (unsigned k = 0; k < image->nsegments; ++k) {
        struct gsegment *s = &image->segments[k];
        if (keeps_nothing(s)) continue;
        int prot = 0;
        if (s->initprot & VM_PROT_READ) prot |= GPROT_R;
        if (s->initprot & VM_PROT_WRITE) prot |= GPROT_W;
        if (s->initprot & VM_PROT_EXECUTE) prot |= GPROT_X | GPROT_R;
        gmem_protect(s->vmaddr + image->slide, s->vmsize, prot);
    }
}

static const struct nlist *symbols(const struct gimage *image)
{
    return (const void *)(image->file + image->symtab->symoff);
}

static const char *strings(const struct gimage *image)
{
    return (const char *)(image->file + image->symtab->stroff);
}

static const char *symbol_name(const struct gimage *image, uint32_t index)
{
    if (!image->symtab || index >= image->symtab->nsyms) return NULL;
    uint32_t strx = symbols(image)[index].n_un.n_strx;
    if (strx >= image->symtab->strsize) return NULL;
    return strings(image) + strx;
}

static uint32_t export_hash(const char *name)
{
    uint32_t h = 2166136261u;
    for (; *name; ++name) h = (h ^ (uint8_t)*name) * 16777619u;
    return h;
}

static void export_reserve(struct gimage *image, unsigned count)
{
    if (count * 2 + 2 <= image->export_capacity) return;
    unsigned capacity = image->export_capacity ? image->export_capacity : 256;
    while (count * 2 + 2 > capacity) capacity *= 2;
    struct gexport *table = calloc(capacity, sizeof(*table));
    if (!table) s32_fatal("out of memory for exports");
    for (unsigned k = 0; k < image->export_capacity; ++k) {
        if (!image->exports[k].name) continue;
        uint32_t h = image->exports[k].hash & (capacity - 1);
        while (table[h].name) h = (h + 1) & (capacity - 1);
        table[h] = image->exports[k];
    }
    free(image->exports);
    image->exports = table;
    image->export_capacity = capacity;
}

static void export_add(struct gimage *image, const char *name, uint32_t address, uint32_t flags,
                       struct gdep *from, const char *imported, int weak)
{
    export_reserve(image, image->export_count);
    uint32_t hash = export_hash(name);
    uint32_t h = hash & (image->export_capacity - 1);
    while (image->exports[h].name) {
        if (image->exports[h].hash == hash && !strcmp(image->exports[h].name, name)) return;
        h = (h + 1) & (image->export_capacity - 1);
    }
    image->exports[h].name = name;
    image->exports[h].hash = hash;
    image->exports[h].address = address;
    image->exports[h].flags = flags;
    image->exports[h].reexport_from = from;
    image->exports[h].reexport_name = imported;
    image->exports[h].weak = weak;
    ++image->export_count;
}

static void walk_trie(struct gimage *image, const uint8_t *start, const uint8_t *end,
                      const uint8_t *node, char *prefix, size_t length, int depth)
{
    if (node < start || node >= end || depth > 128) return;
    const uint8_t *p = node;
    uint64_t terminal = uleb(&p, end);
    const uint8_t *children = p + terminal;
    if (terminal && p < end) {
        const uint8_t *q = p;
        uint64_t flags = uleb(&q, end);
        char *name = arena_strndup(prefix, length);
        if (flags & EXPORT_SYMBOL_FLAGS_REEXPORT) {
            uint64_t ordinal = uleb(&q, end);
            const char *imported = (const char *)q;
            struct gdep *dep = ordinal >= 1 && ordinal <= image->ndeps ? &image->deps[ordinal - 1] : NULL;
            export_add(image, name, 0, (uint32_t)flags, dep, imported[0] ? arena_strndup(imported, strlen(imported)) : name, 0);
        } else {
            uint64_t offset = uleb(&q, end);
            uint32_t address = (flags & EXPORT_SYMBOL_FLAGS_KIND_MASK) == EXPORT_SYMBOL_FLAGS_KIND_ABSOLUTE ?
                (uint32_t)offset : image->header + (uint32_t)offset;
            export_add(image, name, address, (uint32_t)flags, NULL, NULL,
                       (flags & EXPORT_SYMBOL_FLAGS_WEAK_DEFINITION) != 0);
        }
    }
    if (children >= end) return;
    p = children;
    uint8_t count = *p++;
    for (uint8_t k = 0; k < count && p < end; ++k) {
        size_t edge = strnlen((const char *)p, (size_t)(end - p));
        if (length + edge >= 4096) return;
        memcpy(prefix + length, p, edge);
        p += edge + 1;
        uint64_t child = uleb(&p, end);
        walk_trie(image, start, end, start + child, prefix, length + edge, depth + 1);
    }
}

static void build_exports(struct gimage *image)
{
    if (image->dyld_info && image->dyld_info->export_size &&
        inside(image->dyld_info->export_off, image->dyld_info->export_size, image->file_size)) {
        const uint8_t *start = image->file + image->dyld_info->export_off;
        char *prefix = malloc(4096);
        walk_trie(image, start, start + image->dyld_info->export_size, start, prefix, 0, 0);
        free(prefix);
    }
    if (!image->symtab) return;
    const struct nlist *syms = symbols(image);
    uint32_t first = 0, count = image->symtab->nsyms;
    if (image->dysymtab && image->dysymtab->nextdefsym) {
        first = image->dysymtab->iextdefsym;
        count = image->dysymtab->nextdefsym;
        if (first > image->symtab->nsyms || count > image->symtab->nsyms - first) {
            first = 0;
            count = image->symtab->nsyms;
        }
    }
    export_reserve(image, image->export_count + count);
    for (uint32_t k = first; k < first + count; ++k) {
        const struct nlist *s = &syms[k];
        if ((s->n_type & N_STAB) || !(s->n_type & N_EXT)) continue;
        const char *name = symbol_name(image, k);
        if (!name || !name[0]) continue;
        uint8_t type = s->n_type & N_TYPE;
        if (type == N_SECT) export_add(image, name, s->n_value + image->slide, s->n_desc, NULL, NULL,
                                       (s->n_desc & N_WEAK_DEF) != 0);
        else if (type == N_ABS) export_add(image, name, s->n_value, s->n_desc, NULL, NULL, 0);
        else if (type == N_INDR) {
            const char *target = s->n_value < image->symtab->strsize ? strings(image) + s->n_value : NULL;
            if (target) export_add(image, name, 0, 0, NULL, target, 0);
        }
    }
}

static uint32_t lookup_depth(struct gimage *image, const char *name, int depth);

static const struct gexport *find_hashed(const struct gimage *image, const char *name, uint32_t hash)
{
    if (!image->export_capacity) return NULL;
    uint32_t h = hash & (image->export_capacity - 1);
    while (image->exports[h].name) {
        if (image->exports[h].hash == hash && !strcmp(image->exports[h].name, name)) return &image->exports[h];
        h = (h + 1) & (image->export_capacity - 1);
    }
    return NULL;
}

static const struct gexport *find_export(const struct gimage *image, const char *name)
{
    return image->export_capacity ? find_hashed(image, name, export_hash(name)) : NULL;
}

static uint32_t coalesced_lookup(const char *name, uint32_t fallback)
{
    uint32_t first_weak = 0, hash = export_hash(name);
    for (struct gimage *image = loader_images; image; image = image->next) {
        const struct gexport *e = find_hashed(image, name, hash);
        if (!e || e->reexport_from || e->reexport_name) continue;
        if (!e->weak) return e->address;
        if (!first_weak) first_weak = e->address;
    }
    return first_weak ? first_weak : fallback;
}

static uint32_t weak_adjusted(const char *name, uint32_t address)
{
    uint32_t hash = export_hash(name);
    for (struct gimage *image = loader_images; image; image = image->next) {
        const struct gexport *e = find_hashed(image, name, hash);
        if (e && !e->reexport_from && !e->reexport_name && e->address == address) {
            return e->weak ? coalesced_lookup(name, address) : address;
        }
    }
    return address;
}

static uint32_t resolve_export(struct gimage *image, const struct gexport *e, int depth)
{
    if (e->reexport_from) {
        struct gdep *dep = e->reexport_from;
        if (dep->image) return lookup_depth(dep->image, e->reexport_name, depth + 1);
        return bridge_resolve(e->reexport_name, dep->name, 0);
    }
    if (e->reexport_name) {
        uint32_t v = lookup_depth(image, e->reexport_name, depth + 1);
        return v ? v : bridge_resolve(e->reexport_name, image->path, 0);
    }
    return e->address;
}

static uint32_t lookup_depth(struct gimage *image, const char *name, int depth)
{
    if (!image || depth > 16) return 0;
    const struct gexport *e = find_export(image, name);
    if (e) return resolve_export(image, e, depth);
    for (unsigned k = 0; k < image->ndeps; ++k) {
        if (!image->deps[k].reexport) continue;
        if (image->deps[k].image) {
            uint32_t v = lookup_depth(image->deps[k].image, name, depth + 1);
            if (v) return v;
        }
    }
    return 0;
}

/* binding (or image) uses something at address; the library there must stay as long as it does */
static uint32_t note_use(struct gimage *image, uint32_t address)
{
    static struct gimage *last;
    if (!image || !address || holds(image, address) == 2) return address;
    struct gimage *found = last && holds(last, address) == 2 ? last : loader_image_at(address);
    if (!found || found == image) return address;
    last = found;
    for (unsigned k = 0; k < image->nuses; ++k)
        if (image->uses[k] == found) return address;
    image->uses = realloc(image->uses, (image->nuses + 1) * sizeof(*image->uses));
    image->uses[image->nuses++] = found;
    return address;
}

uint32_t loader_lookup(struct gimage *image, const char *name)
{
    return lookup_depth(image, name, 0);
}

/* as dlsym looks through a library: itself, all it links to, then what each of those links to */
static uint32_t lookup_linked(const struct gimage *image, const char *name, uint8_t *seen)
{
    uint32_t found = 0;
    unsigned fresh = 0;
    struct gimage **next = calloc(image->ndeps + 1, sizeof(*next));
    for (unsigned k = 0; k < image->ndeps && !found; ++k) {
        struct gimage *linked = image->deps[k].image;
        if (!linked || seen[linked->index]) continue;
        seen[linked->index] = 1;
        next[fresh++] = linked;
        found = loader_lookup(linked, name);
    }
    for (unsigned k = 0; k < fresh && !found; ++k) found = lookup_linked(next[k], name, seen);
    free(next);
    return found;
}

uint32_t loader_lookup_with_linked(struct gimage *image, const char *name)
{
    uint32_t found = loader_lookup(image, name);
    if (found || !image) return found;
    uint8_t *seen = calloc((size_t)image_count + 1, 1);
    seen[image->index] = 1;
    found = lookup_linked(image, name, seen);
    free(seen);
    return found;
}

uint32_t loader_lookup_global(const char *name)
{
    for (struct gimage *image = loader_images; image; image = image->next) {
        uint32_t v = loader_lookup(image, name);
        if (v) return v;
    }
    return 0;
}

static int binding_calls;

static uint32_t bridged(const char *name, const char *library, int weak)
{
    int own = binding && binding->runtime;
    if (binding_calls || (own && weak)) return bridge_resolve_call(name, library, weak, own);
    return bridge_resolve(name, library, weak);
}

static uint32_t resolve_symbol(struct gimage *image, const char *name, int ordinal, int weak)
{
    struct gimage *target = NULL;
    const char *library = NULL;
    int flat = !(image->flags & MH_TWOLEVEL) || ordinal == DYNAMIC_LOOKUP_ORDINAL ||
               ordinal == (int8_t)BIND_SPECIAL_DYLIB_FLAT_LOOKUP;
    if (flat) {
        uint32_t v = note_use(image, loader_lookup_global(name));
        return v ? v : bridged(name, NULL, weak);
    }
    if (ordinal == SELF_LIBRARY_ORDINAL) {
        target = image;
    } else if (ordinal == EXECUTABLE_ORDINAL || ordinal == (int8_t)BIND_SPECIAL_DYLIB_MAIN_EXECUTABLE) {
        target = loader_main;
    } else if (ordinal >= 1 && (unsigned)ordinal <= image->ndeps) {
        struct gdep *dep = &image->deps[ordinal - 1];
        target = dep->image;
        library = dep->name;
        if (!target) {
            uint32_t v = lookup_runtime(name);
            if (!v) v = bridge_steam_import(name, library);
            return v ? v : bridged(name, library, weak || dep->weak);
        }
    } else {
        uint32_t v = note_use(image, loader_lookup_global(name));
        return v ? v : bridged(name, NULL, weak);
    }
    uint32_t v = loader_lookup(target, name);
    if (v) return note_use(image, weak_adjusted(name, v));
    v = lookup_runtime(name);
    if (v) return weak_adjusted(name, v);
    return bridged(name, library ? library : target->path, weak);
}

static void write_bind(uint32_t address, uint32_t value, int type, int32_t addend)
{
    if (type == BIND_TYPE_TEXT_PCREL32) gw32(address, value + (uint32_t)addend - (address + 4));
    else gw32(address, value + (uint32_t)addend);
}

static uint32_t segment_address(struct gimage *image, unsigned index, uint64_t offset)
{
    if (index >= image->nsegments) return 0;
    return image->segments[index].vmaddr + image->slide + (uint32_t)offset;
}

static int run_rebase(struct gimage *image)
{
    if (!image->dyld_info || !image->dyld_info->rebase_size || !image->slide) return 0;
    if (!inside(image->dyld_info->rebase_off, image->dyld_info->rebase_size, image->file_size)) {
        return fail(image->path, "rebase info is outside the file");
    }
    const uint8_t *p = image->file + image->dyld_info->rebase_off;
    const uint8_t *end = p + image->dyld_info->rebase_size;
    int type = REBASE_TYPE_POINTER;
    uint32_t address = 0;
    while (p < end) {
        uint8_t byte = *p++;
        uint8_t opcode = byte & REBASE_OPCODE_MASK, imm = byte & REBASE_IMMEDIATE_MASK;
        switch (opcode) {
        case REBASE_OPCODE_DONE:
            return 0;
        case REBASE_OPCODE_SET_TYPE_IMM:
            type = imm;
            break;
        case REBASE_OPCODE_SET_SEGMENT_AND_OFFSET_ULEB:
            address = segment_address(image, imm, uleb(&p, end));
            break;
        case REBASE_OPCODE_ADD_ADDR_ULEB:
            address += (uint32_t)uleb(&p, end);
            break;
        case REBASE_OPCODE_ADD_ADDR_IMM_SCALED:
            address += imm * 4u;
            break;
        case REBASE_OPCODE_DO_REBASE_IMM_TIMES:
        case REBASE_OPCODE_DO_REBASE_ULEB_TIMES:
        case REBASE_OPCODE_DO_REBASE_ADD_ADDR_ULEB:
        case REBASE_OPCODE_DO_REBASE_ULEB_TIMES_SKIPPING_ULEB: {
            uint64_t count = opcode == REBASE_OPCODE_DO_REBASE_IMM_TIMES ? imm :
                             opcode == REBASE_OPCODE_DO_REBASE_ADD_ADDR_ULEB ? 1 : uleb(&p, end);
            uint64_t skip = opcode == REBASE_OPCODE_DO_REBASE_ULEB_TIMES_SKIPPING_ULEB ? uleb(&p, end) :
                            opcode == REBASE_OPCODE_DO_REBASE_ADD_ADDR_ULEB ? uleb(&p, end) : 0;
            for (uint64_t n = 0; n < count; ++n) {
                if (!mapped4(address)) return fail(image->path, "rebase outside the image");
                if (type == REBASE_TYPE_TEXT_PCREL32) gw32(address, gr32(address) - image->slide);
                else gw32(address, gr32(address) + image->slide);
                address += 4 + (uint32_t)skip;
            }
            break;
        }
        default:
            return fail(image->path, "unknown rebase opcode");
        }
    }
    return 0;
}

static int call_slot(const struct gimage *image, uint32_t address)
{
    for (unsigned k = 0; k < image->nsections; ++k) {
        const struct gsection *s = &image->sections[k];
        uint32_t type = s->flags & SECTION_TYPE;
        if (address - s->addr < s->size) return type == S_LAZY_SYMBOL_POINTERS || type == S_SYMBOL_STUBS;
    }
    return 0;
}

static int run_binds(struct gimage *image, uint32_t offset, uint32_t size, int lazy)
{
    if (!size) return 0;
    if (!inside(offset, size, image->file_size)) return fail(image->path, "bind info is outside the file");
    const uint8_t *p = image->file + offset;
    const uint8_t *end = p + size;
    int ordinal = 0, type = BIND_TYPE_POINTER, weak = 0;
    const char *name = NULL;
    int64_t addend = 0;
    uint32_t address = 0;
    while (p < end) {
        uint8_t byte = *p++;
        uint8_t opcode = byte & BIND_OPCODE_MASK, imm = byte & BIND_IMMEDIATE_MASK;
        switch (opcode) {
        case BIND_OPCODE_DONE:
            if (!lazy) return 0;
            break;
        case BIND_OPCODE_SET_DYLIB_ORDINAL_IMM:
            ordinal = imm;
            break;
        case BIND_OPCODE_SET_DYLIB_ORDINAL_ULEB:
            ordinal = (int)uleb(&p, end);
            break;
        case BIND_OPCODE_SET_DYLIB_SPECIAL_IMM:
            ordinal = imm ? (int8_t)(BIND_OPCODE_MASK | imm) : 0;
            break;
        case BIND_OPCODE_SET_SYMBOL_TRAILING_FLAGS_IMM:
            name = (const char *)p;
            weak = (imm & BIND_SYMBOL_FLAGS_WEAK_IMPORT) != 0;
            p += strnlen(name, (size_t)(end - p)) + 1;
            break;
        case BIND_OPCODE_SET_TYPE_IMM:
            type = imm;
            break;
        case BIND_OPCODE_SET_ADDEND_SLEB:
            addend = sleb(&p, end);
            break;
        case BIND_OPCODE_SET_SEGMENT_AND_OFFSET_ULEB:
            address = segment_address(image, imm, uleb(&p, end));
            break;
        case BIND_OPCODE_ADD_ADDR_ULEB:
            address += (uint32_t)uleb(&p, end);
            break;
        case BIND_OPCODE_DO_BIND:
        case BIND_OPCODE_DO_BIND_ADD_ADDR_ULEB:
        case BIND_OPCODE_DO_BIND_ADD_ADDR_IMM_SCALED:
        case BIND_OPCODE_DO_BIND_ULEB_TIMES_SKIPPING_ULEB: {
            uint64_t count = 1, skip = 0;
            if (opcode == BIND_OPCODE_DO_BIND_ULEB_TIMES_SKIPPING_ULEB) {
                count = uleb(&p, end);
                skip = uleb(&p, end);
            }
            if (!name) return fail(image->path, "bind without a symbol");
            binding_calls = lazy || call_slot(image, address);
            uint32_t value = resolve_symbol(image, name, ordinal, weak);
            binding_calls = 0;
            for (uint64_t n = 0; n < count; ++n) {
                if (!mapped4(address)) return fail(image->path, "bind outside the image");
                uint32_t target = value;
                if (!target && (lazy || call_slot(image, address)))
                    target = image->runtime ? bridge_resolve_call(name, NULL, 0, 1) : bridge_fail_soft(name);
                write_bind(address, target, type, (int32_t)addend);
                address += 4 + (uint32_t)skip;
            }
            if (opcode == BIND_OPCODE_DO_BIND_ADD_ADDR_ULEB) address += (uint32_t)uleb(&p, end);
            if (opcode == BIND_OPCODE_DO_BIND_ADD_ADDR_IMM_SCALED) address += imm * 4u;
            break;
        }
        default:
            return fail(image->path, "unknown bind opcode");
        }
    }
    return 0;
}

static uint32_t classic_symbol_value(struct gimage *image, uint32_t index)
{
    const struct nlist *s = &symbols(image)[index];
    const char *name = symbol_name(image, index);
    if (!name) return 0;
    uint8_t type = s->n_type & N_TYPE;
    if (type == N_SECT) {
        if (s->n_desc & N_WEAK_DEF) return coalesced_lookup(name, s->n_value + image->slide);
        return s->n_value + image->slide;
    }
    if (type == N_ABS) return s->n_value;
    int ordinal = (image->flags & MH_TWOLEVEL) ? GET_LIBRARY_ORDINAL(s->n_desc) : DYNAMIC_LOOKUP_ORDINAL;
    return resolve_symbol(image, name, ordinal, (s->n_desc & N_WEAK_REF) != 0);
}

static int classic_rebase(struct gimage *image)
{
    if (!image->slide || !image->dysymtab) return 0;
    const struct dysymtab_command *d = image->dysymtab;
    if (!inside(d->locreloff, (size_t)d->nlocrel * sizeof(struct relocation_info), image->file_size)) {
        return fail(image->path, "local relocations are outside the file");
    }
    const struct relocation_info *relocs = (const void *)(image->file + d->locreloff);
    uint32_t base = image->segments[0].vmaddr + image->slide;
    for (uint32_t k = 0; k < d->nlocrel; ++k) {
        uint32_t word0;
        memcpy(&word0, &relocs[k], 4);
        if (word0 & R_SCATTERED) {
            const struct scattered_relocation_info *s = (const void *)&relocs[k];
            uint32_t address = s->r_address + base;
            if (s->r_length != 2) continue;
            if (s->r_type == GENERIC_RELOC_VANILLA) gw32(address, gr32(address) + image->slide);
            else if (s->r_type == GENERIC_RELOC_PB_LA_PTR) gw32(address, (uint32_t)s->r_value + image->slide);
            continue;
        }
        const struct relocation_info *r = &relocs[k];
        if (r->r_length != 2 || r->r_type != GENERIC_RELOC_VANILLA || r->r_pcrel) continue;
        uint32_t address = (uint32_t)r->r_address + base;
        if (!mapped4(address)) return fail(image->path, "local relocation outside the image");
        gw32(address, gr32(address) + image->slide);
    }
    return 0;
}

static int classic_bind(struct gimage *image)
{
    if (!image->symtab || !image->dysymtab) return 0;
    const struct dysymtab_command *d = image->dysymtab;
    if (!inside(d->indirectsymoff, (size_t)d->nindirectsyms * 4, image->file_size)) {
        return fail(image->path, "indirect symbols are outside the file");
    }
    const uint32_t *indirect = (const void *)(image->file + d->indirectsymoff);
    for (unsigned k = 0; k < image->nsections; ++k) {
        const struct gsection *s = &image->sections[k];
        uint32_t type = s->flags & SECTION_TYPE;
        uint32_t stride;
        int is_stub = 0;
        if (type == S_NON_LAZY_SYMBOL_POINTERS || type == S_LAZY_SYMBOL_POINTERS) {
            stride = 4;
        } else if (type == S_SYMBOL_STUBS && (s->flags & S_ATTR_SELF_MODIFYING_CODE) && s->reserved2 == 5) {
            stride = 5;
            is_stub = 1;
        } else {
            continue;
        }
        uint32_t count = s->size / stride;
        if (s->reserved1 > d->nindirectsyms || count > d->nindirectsyms - s->reserved1) {
            return fail(image->path, "indirect symbol section is out of range");
        }
        for (uint32_t n = 0; n < count; ++n) {
            uint32_t index = indirect[s->reserved1 + n];
            uint32_t address = s->addr + n * stride;
            if (index & INDIRECT_SYMBOL_ABS) continue;
            if (index & INDIRECT_SYMBOL_LOCAL) {
                if (!is_stub && image->slide) gw32(address, gr32(address) + image->slide);
                continue;
            }
            if (index >= image->symtab->nsyms) return fail(image->path, "bad indirect symbol index");
            binding_calls = type != S_NON_LAZY_SYMBOL_POINTERS;
            uint32_t value = classic_symbol_value(image, index);
            binding_calls = 0;
            if (!value && type != S_NON_LAZY_SYMBOL_POINTERS && symbol_name(image, index))
                value = bridge_fail_soft(symbol_name(image, index));
            if (is_stub) {
                uint8_t *stub = g2h(address);
                uint32_t rel = value - (address + 5);
                stub[0] = 0xe9;
                memcpy(stub + 1, &rel, 4);
            } else {
                gw32(address, value);
            }
        }
    }

    if (!inside(d->extreloff, (size_t)d->nextrel * sizeof(struct relocation_info), image->file_size)) {
        return fail(image->path, "external relocations are outside the file");
    }
    const struct relocation_info *relocs = (const void *)(image->file + d->extreloff);
    uint32_t base = image->segments[0].vmaddr + image->slide;
    int prebound = (image->flags & MH_PREBOUND) != 0;
    for (uint32_t k = 0; k < d->nextrel; ++k) {
        const struct relocation_info *r = &relocs[k];
        if (!r->r_extern || r->r_length != 2 || r->r_type != GENERIC_RELOC_VANILLA) {
            return fail(image->path, "unsupported external relocation");
        }
        if (r->r_symbolnum >= image->symtab->nsyms) return fail(image->path, "bad relocation symbol");
        uint32_t address = (uint32_t)r->r_address + base;
        if (!mapped4(address)) return fail(image->path, "external relocation outside the image");
        const struct nlist *sym = &symbols(image)[r->r_symbolnum];
        uint32_t value = gr32(address);
        if (r->r_pcrel) value += address + 4 - image->slide;
        if (prebound) {
            if ((sym->n_type & N_TYPE) == N_SECT && (sym->n_desc & N_WEAK_DEF)) {
                const struct gsection *home = sym->n_sect >= 1 && sym->n_sect <= image->nsections ?
                    &image->sections[sym->n_sect - 1] : NULL;
                uint32_t unslid = home ? home->addr - image->slide : 0;
                if (value == sym->n_value || (home && value >= unslid && value < unslid + home->size)) {
                    value -= sym->n_value;
                } else {
                    value = 0;
                }
            } else {
                value -= sym->n_value;
            }
        }
        value += classic_symbol_value(image, r->r_symbolnum);
        if (r->r_pcrel) gw32(address, value - (address + 4));
        else gw32(address, value);
    }
    return 0;
}

static uint32_t dyld_header;

static void bind_dyld_section(struct gimage *image)
{
    const struct gsection *s = loader_section(image, "__DATA", "__dyld");
    if (!s || s->size < 8) return;
    gw32(s->addr, dyld_header + DYLD_BINDER);
    gw32(s->addr + 4, dyld_header + DYLD_LOOKUP);
}

static void setup_thread_locals(struct gimage *image)
{
    uint32_t start = 0, end = 0;
    int descriptors = 0;
    for (unsigned k = 0; k < image->nsections; ++k) {
        const struct gsection *s = &image->sections[k];
        uint32_t type = s->flags & SECTION_TYPE;
        if (type == S_THREAD_LOCAL_REGULAR || type == S_THREAD_LOCAL_ZEROFILL) {
            if (!start) start = s->addr;
            end = s->addr + s->size;
        } else if (type == S_THREAD_LOCAL_VARIABLES) {
            descriptors = 1;
        } else if (type == S_THREAD_LOCAL_INIT_FUNCTION_POINTERS && s->size) {
            s32_warn("loader: %s has thread-local initializers, which are not run", image->path);
        }
    }
    if (!descriptors || loader_check_only) return;
    uint32_t thunk = loader_lookup_global(cpu_current_kind() == CPU_INTERP ? "_s32_tlv_get_addr" : "_s32_tlv_get_addr_slow");
    uint32_t key = thunk ? s32_tlv_register(start, end - start) : 0;
    if (!key) {
        s32_warn("loader: no thread-local storage for %s", image->path);
        return;
    }
    for (unsigned k = 0; k < image->nsections; ++k) {
        const struct gsection *s = &image->sections[k];
        if ((s->flags & SECTION_TYPE) != S_THREAD_LOCAL_VARIABLES) continue;
        for (uint32_t offset = 0; offset + 12 <= s->size; offset += 12) {
            gw32(s->addr + offset, thunk);
            gw32(s->addr + offset + 4, key);
        }
    }
}

const struct gsection *loader_section(const struct gimage *image, const char *segname,
                                      const char *sectname)
{
    for (unsigned k = 0; k < image->nsections; ++k) {
        if (!strcmp(image->sections[k].segname, segname) && !strcmp(image->sections[k].sectname, sectname)) {
            return &image->sections[k];
        }
    }
    return NULL;
}

static char *join_path(const char *directory, const char *rest)
{
    size_t a = strlen(directory), b = strlen(rest);
    char *out = malloc(a + b + 2);
    if (!out) return NULL;
    memcpy(out, directory, a);
    out[a] = '/';
    memcpy(out + a + 1, rest, b + 1);
    return out;
}

static char *directory_of(const char *path)
{
    char *copy = strdup(path);
    char *slash = strrchr(copy, '/');
    if (slash && slash != copy) *slash = '\0';
    else if (slash) slash[1] = '\0';
    else strcpy(copy, ".");
    return copy;
}

static int is_system_path(const char *path)
{
    return !strncmp(path, "/usr/lib/", 9) || !strncmp(path, "/System/", 8) ||
           !strncmp(path, "/usr/X11/", 9) || !strncmp(path, "/usr/X11R6/", 11);
}

static char *existing_i386(char *candidate)
{
    if (!candidate) return NULL;
    char resolved[PATH_MAX];
    if (realpath(candidate, resolved) && loader_file_has_i386(resolved)) {
        free(candidate);
        return strdup(resolved);
    }
    free(candidate);
    return NULL;
}

static char *runtime_directory;

static const char *guest_runtime_directory(void)
{
    if (runtime_directory) return runtime_directory[0] ? runtime_directory : NULL;
    const char *configured = getenv("S32_GUEST_LIBRARIES");
    if (configured && configured[0]) {
        runtime_directory = strdup(configured);
        return runtime_directory;
    }
    char executable[PATH_MAX];
    uint32_t size = sizeof(executable);
    char resolved[PATH_MAX];
    if (_NSGetExecutablePath(executable, &size) == 0 && realpath(executable, resolved)) {
        static const char *const places[] = {"../runtime/i386", "../SharedSupport/32Silicon/Runtime", "i386",
                                              "32Silicon/Runtime", "Runtime"};
        char *directory = directory_of(resolved);
        for (size_t k = 0; k < sizeof(places) / sizeof(places[0]); ++k) {
            char *candidate = join_path(directory, places[k]);
            char real[PATH_MAX];
            int found = realpath(candidate, real) != NULL;
            free(candidate);
            if (found) {
                free(directory);
                runtime_directory = strdup(real);
                return runtime_directory;
            }
        }
        free(directory);
    }
    runtime_directory = strdup("");
    return NULL;
}

char *loader_runtime_file(const char *name)
{
    const char *directory = guest_runtime_directory();
    return directory ? join_path(directory, name) : NULL;
}

static char **runtime_names;
static int runtime_listed;

static int runtime_may_have(const char *directory, const char *base)
{
    if (!runtime_listed) {
        runtime_listed = 1;
        DIR *d = opendir(directory);
        if (d) {
            size_t count = 0, capacity = 16;
            runtime_names = calloc(capacity, sizeof(*runtime_names));
            for (struct dirent *e; runtime_names && (e = readdir(d));) {
                if (count + 1 >= capacity) {
                    char **grown = realloc(runtime_names, 2 * capacity * sizeof(*runtime_names));
                    if (!grown) break;
                    runtime_names = grown;
                    capacity *= 2;
                }
                runtime_names[count++] = strdup(e->d_name);
                runtime_names[count] = NULL;
            }
            closedir(d);
        }
    }
    if (!runtime_names) return 1;
    for (char **n = runtime_names; *n; ++n) {
        if (!strcasecmp(*n, base)) return 1;
    }
    return 0;
}

/* The later names all mean 2.7, as on the last systems for 32-bit programs, where 2.5 and 2.6 were links to it. */
static const char *system_python(const char *name)
{
    static const char *const versions[] = {"2.3", "2.5", "2.6", "2.7", "Current"};
    if (!strstr(name, "ython")) return NULL;
    if (!strcmp(name, "/System/Library/Frameworks/Python.framework/Python") || !strcmp(name, "/usr/lib/libpython.dylib")) return "Python2.7";
    for (unsigned k = 0; k < sizeof(versions) / sizeof(*versions); ++k) {
        char framework[80], library[40];
        snprintf(framework, sizeof(framework), "/System/Library/Frameworks/Python.framework/Versions/%s/Python", versions[k]);
        snprintf(library, sizeof(library), "/usr/lib/libpython%s.dylib", versions[k]);
        if (!strcmp(name, framework) || !strcmp(name, library)) return k ? "Python2.7" : "Python2.3";
    }
    return NULL;
}

/* A copy the program brings goes before these; the short names meant 0.9.8 from Mac OS X 10.6 on, and 0.9 is 10.2's 0.9.6. */
static const char *system_library(const char *name)
{
    const char *base = strncmp(name, "/usr/lib/", 9) ? "" : name + 9;
    if (!strcmp(base, "libsqlite3.dylib") || !strcmp(base, "libsqlite3.0.dylib")) return "libsqlite3.0.dylib";
    if (!strcmp(base, "libxml2.dylib") || !strcmp(base, "libxml2.2.dylib") || !strncmp(base, "libxml2.2.", 10)) return "libxml2.2.dylib";
    if (!strcmp(base, "libcrypto.dylib")) return "libcrypto.0.9.8.dylib";
    if (!strcmp(base, "libssl.dylib")) return "libssl.0.9.8.dylib";
    if (!strcmp(base, "libcrypto.0.9.dylib")) return "libcrypto.0.9.7.dylib";
    if (!strcmp(base, "libssl.0.9.dylib")) return "libssl.0.9.7.dylib";
    return !strncmp(base, "libcrypto.0.9.", 14) || !strncmp(base, "libssl.0.9.", 11) ? base : NULL;
}

static int may_be_brought(const char *base)
{
    return !strncmp(base, "libcrypto.", 10) || !strncmp(base, "libssl.", 7) || !strncmp(base, "libsqlite3.", 11) || !strncmp(base, "libxml2.", 8);
}

static char *guest_library_override(const char *name)
{
    const char *directory = guest_runtime_directory();
    if (!directory) return NULL;
    const char *base = strrchr(name, '/'), *python = system_python(name);
    base = python ? python : base ? base + 1 : name;
    if (may_be_brought(base) && !(base = system_library(name))) return NULL;
    if (!runtime_may_have(directory, base)) return NULL;
    return existing_i386(join_path(directory, base));
}

static int in_runtime_directory(const char *path)
{
    const char *directory = guest_runtime_directory();
    size_t length = directory ? strlen(directory) : 0;
    return directory && !strncmp(path, directory, length) && path[length] == '/';
}

static struct gimage *system_support;

/* what libs32.dylib has of the system's libraries, which a program can also ask for by their handles */
uint32_t loader_lookup_support(const char *name) { return system_support ? loader_lookup(system_support, name) : 0; }

static uint32_t lookup_runtime(const char *name)
{
    for (struct gimage *image = loader_images; image; image = image->next) {
        if (!image->runtime) continue;
        uint32_t v = loader_lookup(image, name);
        if (v) return v;
    }
    return 0;
}

static char *image_directory(struct gimage *image)
{
    if (image == loader_main && loader_process.executable_path) return directory_of(loader_process.executable_path);
    return directory_of(image->path);
}

static char *search_library_path(const char *variable, const char *name)
{
    const char *list = getenv(variable);
    if (!list || !*list) return NULL;
    const char *base = strrchr(name, '/');
    base = base ? base + 1 : name;
    while (*list) {
        const char *end = strchr(list, ':');
        size_t length = end ? (size_t)(end - list) : strlen(list);
        if (length) {
            char *directory = strndup(list, length);
            char *path = existing_i386(join_path(directory, base));
            free(directory);
            if (path) return path;
        }
        list += length + (end ? 1 : 0);
    }
    return NULL;
}

static uint32_t dylib_version(const char *path)
{
    uint32_t version = 0;
    struct stat st;
    int fd = open(path, O_RDONLY);
    void *mapping = fd >= 0 && fstat(fd, &st) == 0 && st.st_size > 0 ? mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0) : MAP_FAILED;
    if (fd >= 0) close(fd);
    if (mapping == MAP_FAILED) return 0;
    size_t size = 0;
    const uint8_t *slice = find_slice(mapping, (size_t)st.st_size, &size);
    const struct mach_header *header = (const struct mach_header *)slice;
    size_t at = sizeof(*header), end = slice && size >= at ? at + header->sizeofcmds : 0;
    while (end <= size && at + sizeof(struct dylib_command) <= end) {
        struct dylib_command command;
        memcpy(&command, slice + at, sizeof(command));
        if (command.cmd == LC_ID_DYLIB) version = command.dylib.current_version;
        if (version || command.cmdsize < sizeof(struct load_command)) break;
        at += command.cmdsize;
    }
    munmap(mapping, (size_t)st.st_size);
    return version;
}

static char *resolve_own(struct gimage *requester, const char *name);

/* Ours is as new as Apple's last libstdc++, 7.9. A program built by a newer GCC brings the one it needs. */
static char *newer_cxx_library(struct gimage *requester, const char *name)
{
    const char *base = strrchr(name, '/');
    if (name[0] != '@' || !base || strncmp(base, "/libstdc++.6.", 13)) return NULL;
    char *path = resolve_own(requester, name);
    if (path && dylib_version(path) > 0x070900) return path;
    free(path);
    return NULL;
}

static char *resolve_dependency(struct gimage *requester, const char *name)
{
    char *path = newer_cxx_library(requester, name);
    if (!path) path = guest_library_override(name);
    return path ? path : resolve_own(requester, name);
}

static char *installed_library(const char *name)
{
    static const char private_frameworks[] = "/System/Library/PrivateFrameworks/";
    const char *root = getenv("S32_INSTALL_ROOT"), *folder = "";
    if (!strncmp(name, private_frameworks, sizeof(private_frameworks) - 1)) folder = "/Library/Application Support/32Silicon";
    else if (is_system_path(name)) return NULL;
    char path[PATH_MAX];
    if (root && name[0] == '/' && snprintf(path, sizeof(path), "%s%s%s", root, folder, name) < (int)sizeof(path)) {
        char *found = existing_i386(strdup(path));
        if (found) return found;
    }
    snprintf(path, sizeof(path), "%s%s", folder, name);
    return existing_i386(strdup(path));
}

static char *resolve_own(struct gimage *requester, const char *name)
{
    char *override = search_library_path("DYLD_LIBRARY_PATH", name);
    if (override) return override;
    if (!strncmp(name, "@executable_path/", 17)) {
        char *directory = directory_of(loader_process.executable_path ? loader_process.executable_path :
                                       loader_main ? loader_main->path : requester->path);
        char *path = existing_i386(join_path(directory, name + 17));
        free(directory);
        return path;
    }
    if (!strncmp(name, "@loader_path/", 13)) {
        char *directory = image_directory(requester);
        char *path = existing_i386(join_path(directory, name + 13));
        free(directory);
        return path;
    }
    if (!strncmp(name, "@rpath/", 7)) {
        for (struct gimage *image = requester; image; image = image->parent) {
            for (unsigned k = 0; k < image->nrpaths; ++k) {
                const char *rpath = image->rpaths[k];
                char *expanded;
                if (!strncmp(rpath, "@executable_path", 16)) {
                    char *directory = loader_main ? image_directory(loader_main) : directory_of(image->path);
                    expanded = join_path(directory, rpath[16] == '/' ? rpath + 17 : rpath + 16);
                    free(directory);
                } else if (!strncmp(rpath, "@loader_path", 12)) {
                    char *directory = image_directory(image);
                    expanded = join_path(directory, rpath[12] == '/' ? rpath + 13 : rpath + 12);
                    free(directory);
                } else {
                    expanded = strdup(rpath);
                }
                char *path = existing_i386(join_path(expanded, name + 7));
                free(expanded);
                if (path) return path;
            }
        }
        return NULL;
    }
    return installed_library(name);
}

static struct gimage *find_loaded(const char *path)
{
    for (struct gimage *image = loader_images; image; image = image->next) {
        if (!strcmp(image->path, path)) return image;
    }
    return NULL;
}

static void release_mapping(void *mapping, size_t size, int heap)
{
    if (heap) free(mapping);
    else munmap(mapping, size);
}

static void append_image(struct gimage *image)
{
    image->index = image_count++;
    image->next = NULL;
    ++loader_changes;
    if (images_tail) images_tail->next = image;
    else loader_images = image;
    images_tail = image;
}

enum { IN_MEMORY = 2 }; /* is_main for a program that the running one has put where it belongs */

static struct gimage *open_bytes(const char *path, void *mapping, size_t size, int heap, int file_pages, struct gimage *parent,
                                 int is_main)
{
    size_t slice_size = 0;
    const uint8_t *slice = find_slice(mapping, size, &slice_size);
    if (!slice) {
        release_mapping(mapping, size, heap);
        const char *kind = is_main || parent ? loader_foreign_code(path) : NULL;
        if (kind) s32_error("%s has only %s code, and 32Silicon runs 32-bit Intel code", path, kind);
        else s32_error("%s: no i386 code in this file", path);
        return NULL;
    }
    struct gimage *image = calloc(1, sizeof(*image));
    image->path = strdup(path);
    image->mapping = mapping;
    image->mapping_size = size;
    image->heap_mapping = heap;
    image->file_pages = file_pages;
    image->in_memory = is_main == IN_MEMORY;
    image->file = slice;
    image->file_size = slice_size;
    image->parent = parent;
    if (parse_commands(image) != 0 || map_image(image, is_main && image->filetype == MH_EXECUTE) != 0) {
        release_mapping(mapping, size, heap);
        free(image);
        return NULL;
    }
    image->runtime = in_runtime_directory(image->path);
    append_image(image);
    build_exports(image);
    s32_debug("loader: mapped %s at 0x%08x-0x%08x (slide 0x%x, %s)", path, image->low, image->high,
              image->slide, image->dyld_info ? "compressed" : "classic");
    return image;
}

static int uses_objc(const struct gimage *image)
{
    for (unsigned k = 0; k < image->nsections; ++k)
        if (!strcmp(image->sections[k].segname, "__OBJC") || !strncmp(image->sections[k].sectname, "__objc_", 7)) return 1;
    return 0;
}

static int same_file(const struct gimage *image, const struct stat *st)
{
    return st->st_dev == image->device && st->st_ino == image->inode && (size_t)st->st_size == image->mapping_size &&
           st->st_mtimespec.tv_sec == image->changed.tv_sec && st->st_mtimespec.tv_nsec == image->changed.tv_nsec;
}

/* A closed library's memory stays where it is for a while, so what still points there does no harm. Opened again, the
   library starts from the file's contents. */
static struct gimage *reopen_image(struct gimage **link, struct gimage *parent)
{
    struct gimage *image = *link;
    *link = image->closed;
    image->shared = 0;
    for (unsigned k = 0; k < image->nsegments; ++k)
        if (!keeps_nothing(&image->segments[k])) map_segment(image, &image->segments[k]);
    for (unsigned k = 0; k < image->ndeps; ++k) image->deps[k].image = NULL;
    image->parent = parent;
    image->initialized = image->bound = image->protected_ = image->observed = 0;
    image->nuses = 0;
    append_image(image);
    s32_debug("loader: %s starts afresh at 0x%08x", image->path, image->low);
    return image;
}

/* The host's strings for the program's constant ones are found by their addresses. */
static int stays_in_place(const struct gimage *image)
{
    return image->stays || loader_section(image, "__DATA", "__cfstring") || loader_section(image, "__OBJC", "__cstring_object") ||
           loader_section(image, "__OBJC", "__string_object") || uses_objc(image);
}

/* Other libraries may still look for theirs beside this one's path, so that much of it is kept. */
static int give_back(struct gimage **link)
{
    struct gimage *image = *link;
    if (stays_in_place(image)) return 0;
    *link = image->closed;
    s32_debug("loader: giving back the memory of %s at 0x%08x", image->path, image->low);
    if (image->slide) gmem_unmap(image->low & ~(uint32_t)(GMEM_PAGE - 1), image->high - (image->low & ~(uint32_t)(GMEM_PAGE - 1)));
    for (unsigned k = 0; !image->slide && k < image->nsegments; ++k) {
        const struct gsegment *s = &image->segments[k];
        if (!keeps_nothing(s)) gmem_unmap(s->vmaddr, s->vmsize);
    }
    image->low = image->high = 0;
    image->nsegments = image->nsections = image->export_capacity = image->export_count = 0;
    free(image->exports);
    image->exports = NULL;
    release_mapping(image->mapping, image->mapping_size, image->heap_mapping);
    image->mapping = NULL;
    image->file = NULL;
    image->symtab = NULL;
    image->dysymtab = NULL;
    image->dyld_info = NULL;
    return 1;
}

static void give_back_oldest(void)
{
    enum { KEPT = 128 << 20 };
    uint64_t kept = 0;
    for (struct gimage **link = &closed_images; *link;) {
        uint32_t size = (*link)->high - (*link)->low;
        if (kept + size > KEPT && give_back(link)) continue;
        kept += size;
        link = &(*link)->closed;
    }
}

/* A program may write the file anew for each level, over the old one, and then the mapping shows what was written. */
static void remember_contents(struct gimage *image)
{
    struct stat st;
    int known = image->known;
    image->known = !image->heap_mapping && !stat(image->path, &st) && same_file(image, &st);
    if (image->known && !known) CC_SHA256(image->mapping, (CC_LONG)image->mapping_size, image->contents);
}

static int same_contents(struct gimage *image, int fd, const struct stat *st)
{
    uint8_t contents[CC_SHA256_DIGEST_LENGTH];
    size_t size = image->mapping_size;
    if (!image->known || (size_t)st->st_size != size) return 0;
    void *mapping = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
    if (mapping == MAP_FAILED) return 0;
    CC_SHA256(mapping, (CC_LONG)size, contents);
    munmap(mapping, size);
    if (memcmp(contents, image->contents, sizeof(contents)) ||
        mmap(image->mapping, size, PROT_READ, MAP_PRIVATE | MAP_FIXED, fd, 0) == MAP_FAILED)
        return 0;
    image->device = st->st_dev;
    image->inode = st->st_ino;
    image->changed = st->st_mtimespec;
    return 1;
}

static struct gimage *reopen_file(const char *path, struct gimage *parent)
{
    struct stat st;
    int fd = closed_images ? open(path, O_RDONLY) : -1;
    if (fd < 0) return NULL;
    struct gimage **link = fstat(fd, &st) ? NULL : &closed_images, *found = NULL;
    while (link && *link && !found) {
        struct gimage *image = *link;
        if (!image->heap_mapping && !strcmp(image->path, path)) {
            if (same_file(image, &st) || same_contents(image, fd, &st)) found = reopen_image(link, parent);
            else if (give_back(link)) continue;
        }
        link = &image->closed;
    }
    close(fd);
    return found;
}

static struct gimage *reopen_bytes(const char *name, const void *bytes, size_t size, struct gimage *parent)
{
    for (struct gimage **link = &closed_images; *link;) {
        struct gimage *image = *link;
        if (image->heap_mapping && !image->stays && !strcmp(image->path, name)) {
            if (image->mapping_size == size && !memcmp(image->mapping, bytes, size)) return reopen_image(link, parent);
            if (give_back(link)) continue;
        }
        link = &image->closed;
    }
    return NULL;
}

static struct gimage *open_image(const char *path, struct gimage *parent, int is_main)
{
    struct gimage *again = is_main ? NULL : reopen_file(path, parent);
    if (again) return again;
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        s32_error("%s: %s", path, strerror(errno));
        return NULL;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size <= 0) {
        close(fd);
        s32_error("%s: cannot read", path);
        return NULL;
    }
    void *mapping = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    int stays = file_stays(fd);
    close(fd);
    if (mapping == MAP_FAILED) {
        s32_error("%s: %s", path, strerror(errno));
        return NULL;
    }
    struct gimage *image = open_bytes(path, mapping, (size_t)st.st_size, 0, stays, parent, is_main);
    if (!image) return NULL;
    image->device = st.st_dev;
    image->inode = st.st_ino;
    image->changed = st.st_mtimespec;
    return image;
}

static void unwinder_wanted(const struct gimage *image, const char *name, const char *library, int weak, void *context)
{
    (void)image, (void)library, (void)weak;
    if (!strncmp(name, "__Unwind_", 9) || !strncmp(name, "_unw_", 5) || !strcmp(name, "___register_frame") || !strcmp(name, "___deregister_frame"))
        *(int *)context = 1;
}

static int load_dependencies(struct gimage *image);

/* Since Mac OS X 10.6 libSystem has the unwinder, so a program need not name the library that holds it here. */
static int load_unwinder(struct gimage *image)
{
    static struct gimage *unwinder;
    int wanted = 0;
    if (!unwinder) loader_each_undefined(image, unwinder_wanted, &wanted);
    char *path = wanted ? guest_library_override("/usr/lib/libgcc_s.1.dylib") : NULL;
    if (!path) return 0;
    unwinder = find_loaded(path);
    if (!unwinder) unwinder = open_image(path, image, 0);
    free(path);
    return unwinder ? load_dependencies(unwinder) : 0;
}

static int load_dependencies(struct gimage *image)
{
    for (unsigned k = 0; k < image->ndeps; ++k) {
        struct gdep *dep = &image->deps[k];
        char *path = resolve_dependency(image, dep->name);
        if (!path) {
            if (is_system_path(dep->name)) s32_host_framework_preload(dep->name);
            if (dep->name[0] == '@' || (!is_system_path(dep->name) && access(dep->name, F_OK) == 0)) {
                if (!dep->weak) s32_warn("%s: could not find i386 library %s; bridging it",
                                         image->path, dep->name);
            } else if (!is_system_path(dep->name) && !dep->weak) {
                s32_warn("%s needs the library %s, which is not on this Mac", image->path, dep->name);
            }
            continue;
        }
        struct gimage *loaded = find_loaded(path);
        if (!loaded) {
            loaded = open_image(path, image, 0);
            if (!loaded) {
                free(path);
                if (dep->weak) continue;
                return -1;
            }
            if (load_dependencies(loaded) != 0) {
                free(path);
                return -1;
            }
        }
        free(path);
        dep->image = loaded;
    }
    return load_unwinder(image);
}

static int bind_image_now(struct gimage *image)
{
    if (image->dyld_info) {
        if (run_rebase(image) != 0) return -1;
        if (run_binds(image, image->dyld_info->bind_off, image->dyld_info->bind_size, 0) != 0) return -1;
        if (run_binds(image, image->dyld_info->lazy_bind_off, image->dyld_info->lazy_bind_size, 1) != 0) return -1;
    } else {
        if (classic_rebase(image) != 0) return -1;
        if (classic_bind(image) != 0) return -1;
    }
    bind_dyld_section(image);
    setup_thread_locals(image);
    return 0;
}

static int bind_image(struct gimage *image)
{
    if (image->bound) return 0;
    image->bound = 1;
    if (uses_objc(image)) bridge_need_host();
    struct gimage *outer = binding;
    binding = image;
    int result = bind_image_now(image);
    binding = outer;
    return result;
}

struct gimage *loader_binding_image(void)
{
    return binding;
}

static int run_weak_binds(struct gimage *image)
{
    if (!image->dyld_info || !image->dyld_info->weak_bind_size) return 0;
    uint32_t offset = image->dyld_info->weak_bind_off, size = image->dyld_info->weak_bind_size;
    if (!inside(offset, size, image->file_size)) return fail(image->path, "weak bind info is outside the file");
    const uint8_t *p = image->file + offset;
    const uint8_t *end = p + size;
    int type = BIND_TYPE_POINTER;
    const char *name = NULL;
    int64_t addend = 0;
    uint32_t address = 0;
    while (p < end) {
        uint8_t byte = *p++;
        uint8_t opcode = byte & BIND_OPCODE_MASK, imm = byte & BIND_IMMEDIATE_MASK;
        switch (opcode) {
        case BIND_OPCODE_DONE:
            return 0;
        case BIND_OPCODE_SET_SYMBOL_TRAILING_FLAGS_IMM:
            name = (const char *)p;
            p += strnlen(name, (size_t)(end - p)) + 1;
            break;
        case BIND_OPCODE_SET_TYPE_IMM:
            type = imm;
            break;
        case BIND_OPCODE_SET_ADDEND_SLEB:
            addend = sleb(&p, end);
            break;
        case BIND_OPCODE_SET_SEGMENT_AND_OFFSET_ULEB:
            address = segment_address(image, imm, uleb(&p, end));
            break;
        case BIND_OPCODE_ADD_ADDR_ULEB:
            address += (uint32_t)uleb(&p, end);
            break;
        case BIND_OPCODE_DO_BIND:
        case BIND_OPCODE_DO_BIND_ADD_ADDR_ULEB:
        case BIND_OPCODE_DO_BIND_ADD_ADDR_IMM_SCALED:
        case BIND_OPCODE_DO_BIND_ULEB_TIMES_SKIPPING_ULEB: {
            uint64_t count = 1, skip = 0;
            if (opcode == BIND_OPCODE_DO_BIND_ULEB_TIMES_SKIPPING_ULEB) {
                count = uleb(&p, end);
                skip = uleb(&p, end);
            }
            if (!name) return fail(image->path, "weak bind without a symbol");
            uint32_t value = note_use(image, coalesced_lookup(name, 0));
            for (uint64_t n = 0; n < count && value; ++n) {
                if (!mapped4(address)) return fail(image->path, "weak bind outside the image");
                write_bind(address, value, type, (int32_t)addend);
                address += 4 + (uint32_t)skip;
            }
            if (!value) address += (uint32_t)(count * (4 + skip));
            if (opcode == BIND_OPCODE_DO_BIND_ADD_ADDR_ULEB) address += (uint32_t)uleb(&p, end);
            if (opcode == BIND_OPCODE_DO_BIND_ADD_ADDR_IMM_SCALED) address += imm * 4u;
            break;
        }
        default:
            return fail(image->path, "unknown weak bind opcode");
        }
    }
    return 0;
}

struct image_observer {
    void (*fn)(struct gimage *image);
    struct image_observer *next;
};
static struct image_observer *observers;

void loader_add_image_observer(void (*fn)(struct gimage *image))
{
    struct image_observer *o = malloc(sizeof(*o));
    o->fn = fn;
    o->next = NULL;
    struct image_observer **tail = &observers;
    while (*tail) tail = &(*tail)->next;
    *tail = o;
    for (struct gimage *image = loader_images; image; image = image->next) {
        if (image->observed) fn(image);
    }
}

static void notify_observers(void)
{
    for (struct gimage *image = loader_images; image; image = image->next) {
        if (image->observed || !image->protected_) continue;
        image->observed = 1;
        for (struct image_observer *o = observers; o; o = o->next) o->fn(image);
    }
}

static int bind_all(void)
{
    for (struct gimage *image = loader_images; image; image = image->next) {
        if (bind_image(image) != 0) return -1;
    }
    for (struct gimage *image = loader_images; image; image = image->next) {
        if (image->protected_) continue;
        if (run_weak_binds(image) != 0) return -1;
        protect_image(image);
        cpu_flush_code(image->low, image->high - image->low);
        for (unsigned k = 0; k < image->nsegments; ++k) {
            const struct gsegment *s = &image->segments[k];
            if (s->vmsize && (s->initprot & VM_PROT_EXECUTE) && !(s->initprot & VM_PROT_WRITE))
                cpu_code_static(s->vmaddr + image->slide, s->vmsize);
        }
        image->protected_ = 1;
    }
    if (!loader_check_only) notify_observers();
    return 0;
}

static int insert_library(struct gimage *main_image, const char *path)
{
    struct gimage *image = find_loaded(path);
    if (!image) {
        image = open_image(path, main_image, 0);
        if (!image || load_dependencies(image) != 0) return -1;
    }
    image->inserted = 1;
    return 0;
}

static int uses_steam_drm(const struct gimage *image)
{
    static const char marker[] = "/src/drm/mach-o/";
    const size_t length = sizeof(marker) - 1, dash = (size_t)(strchr(marker, '-') - marker);
    if (image->file_size < length) return 0;
    const uint8_t *p = image->file + dash, *end = image->file + image->file_size - (length - dash) + 1;
    while (p < end && (p = memchr(p, '-', (size_t)(end - p)))) {
        if (!memcmp(p - dash, marker, length)) return 1;
        ++p;
    }
    return 0;
}

static int insert_libraries(struct gimage *main_image)
{
    int inserted = 0;
    const char *list = getenv("DYLD_INSERT_LIBRARIES");
    if (list && *list) {
        char *copy = strdup(list), *rest = copy, *path;
        while ((path = strsep(&rest, ":"))) {
            if (!*path || !loader_file_has_i386(path)) continue;
            if (insert_library(main_image, path) != 0) {
                free(copy);
                return -1;
            }
            ++inserted;
        }
        free(copy);
    }
    if (inserted || !uses_steam_drm(main_image)) return 0;
    const struct passwd *user = getpwuid(getuid());
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/Library/Application Support/Steam/Steam.AppBundle/Steam/Contents/MacOS/steamloader.dylib",
             user && user->pw_dir ? user->pw_dir : "");
    if (!loader_file_has_i386(path))
        return fail(main_image->path, "this game uses Steam's DRM, and Steam's steamloader.dylib was not found; install Steam");
    s32_debug("loader: inserting %s for Steam's DRM", path);
    return insert_library(main_image, path);
}

uint32_t loader_dyld_image(void) { return dyld_header; }
uint32_t loader_dyld_function(unsigned index) { return dyld_header + DYLD_FUNCTIONS + 8 * index; }

static void dyld_jump(uint32_t offset, uint32_t target)
{
    uint32_t at = dyld_header + offset;
    gw8(at, 0xe9);
    gw32(at + 1, target - (at + 5));
    memset(g2h(at + 5), 0x90, 3);
}

/* Until Mac OS X 10.7 dyld lay here in every i386 program. Steam's older copy protection reads the symbol table there, to get
   at everything else through the one function in it. Programs that import nothing find the header through the first pointer
   in their __dyld section, which leads to the start of dyld's text as on a Mac. */
static void map_dyld(void)
{
    enum { PLACE = 0x8fe00000, TEXT_SIZE = 0x2000, SIZE = 0x3000 };
    static const char name[] = "/usr/lib/dyld", names[] = "\0_dyld_func_lookup\0__dyld_start\0_stub_binding_helper";
    const uint32_t binder = bridge_resolve("__dyld_stub_binding_helper", NULL, 0);
    const uint32_t lookup = bridge_resolve("__dyld_func_lookup", NULL, 0);
    dyld_header = gmem_map(gmem_is_free(PLACE, SIZE) ? PLACE : 0, SIZE, GPROT_RW, gmem_is_free(PLACE, SIZE));
    if (!dyld_header) s32_fatal("out of guest address space for dyld");
    const struct nlist symbols[] = {
        {{1}, N_SECT | N_EXT, 1, 0, dyld_header + DYLD_LOOKUP},
        {{20}, N_SECT | N_EXT, 1, 0, dyld_header + DYLD_START},
        {{33}, N_SECT | N_EXT, 1, 0, dyld_header + DYLD_BINDER},
    };
    struct {
        struct mach_header header;
        struct segment_command text;
        struct section code;
        struct segment_command linkedit;
        struct symtab_command symbols;
        struct dylinker_command id;
        char name[(sizeof(name) + 3) & ~3u];
        struct { uint32_t cmd, cmdsize, flavor, count, registers[16]; } thread;
    } image = {
        {MH_MAGIC, CPU_TYPE_I386, CPU_SUBTYPE_I386_ALL, MH_DYLINKER, 5, sizeof(image) - sizeof(image.header), 0},
        {LC_SEGMENT, sizeof(image.text) + sizeof(image.code), SEG_TEXT, dyld_header, TEXT_SIZE, 0, TEXT_SIZE, VM_PROT_ALL,
         VM_PROT_READ | VM_PROT_EXECUTE, 1, 0},
        {SECT_TEXT, SEG_TEXT, dyld_header + DYLD_BINDER, TEXT_SIZE - DYLD_BINDER, DYLD_BINDER, 4, 0, 0,
         S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS, 0, 0},
        {LC_SEGMENT, sizeof(image.linkedit), SEG_LINKEDIT, dyld_header + TEXT_SIZE, SIZE - TEXT_SIZE, TEXT_SIZE, SIZE - TEXT_SIZE,
         VM_PROT_ALL, VM_PROT_READ, 0, 0},
        {LC_SYMTAB, sizeof(image.symbols), TEXT_SIZE, sizeof(symbols) / sizeof(symbols[0]), TEXT_SIZE + sizeof(symbols), sizeof(names)},
        {LC_ID_DYLINKER, sizeof(image.id) + sizeof(image.name), {sizeof(image.id)}},
        {0},
        {LC_UNIXTHREAD, sizeof(image.thread), 1, 16, {[10] = dyld_header + DYLD_START}},
    };
    memcpy(image.name, name, sizeof(name));
    memcpy(g2h(dyld_header), &image, sizeof(image));
    memcpy(g2h(dyld_header + TEXT_SIZE), symbols, sizeof(symbols));
    memcpy(g2h(dyld_header + TEXT_SIZE + (uint32_t)sizeof(symbols)), names, sizeof(names));
    memset(g2h(dyld_header + DYLD_BINDER), 0x90, TEXT_SIZE - DYLD_BINDER);
    dyld_jump(DYLD_BINDER, binder);
    dyld_jump(DYLD_LOOKUP, lookup);
    if (!loader_check_only) {
        gw16(dyld_header + DYLD_START, 0xed31); /* xorl %ebp, %ebp */
        dyld_jump(DYLD_START + 2, bridge_lookup("__dyld_start"));
        for (uint32_t k = 0, function; (function = s32_dyld_function(k)); ++k) dyld_jump(DYLD_FUNCTIONS + 8 * k, function);
    }
    gmem_protect(dyld_header, SIZE, GPROT_R | GPROT_X);
}

/* Steam starts Left 4 Dead's and Garry's Mod's program itself, not the script beside it that names the folder of its libraries to dyld. */
static void look_in_bin(struct gimage *image)
{
    for (unsigned k = 0; k < image->ndeps; ++k) {
        const struct gdep *dep = &image->deps[k];
        if (dep->weak || (strncmp(dep->name, "@loader_path/", 13) && strncmp(dep->name, "@rpath/", 7))) continue;
        char *found = resolve_dependency(image, dep->name);
        if (found) {
            free(found);
            continue;
        }
        char *folder = image_directory(image), *bin = join_path(folder, "bin");
        found = existing_i386(join_path(bin, strchr(dep->name, '/') + 1));
        const char *list = getenv("DYLD_LIBRARY_PATH");
        char *longer = NULL;
        if (found && asprintf(&longer, "%s%s%s", bin, list && *list ? ":" : "", list ? list : "") >= 0)
            setenv("DYLD_LIBRARY_PATH", longer, 1);
        int done = found != NULL;
        free(longer);
        free(found);
        free(bin);
        free(folder);
        if (done) return;
    }
}

int loader_load_main(const char *path)
{
    char resolved[PATH_MAX];
    if (!realpath(path, resolved)) {
        s32_error("%s: %s", path, strerror(errno));
        return -1;
    }
    if (!loader_process.executable_path) {
        char shown[PATH_MAX];
        strlcpy(shown, resolved, sizeof(shown));
        s32_show_folder(shown, sizeof(shown));
        loader_process.executable_path = strdup(shown);
    }
    struct gimage *image = open_image(resolved, NULL, 1);
    if (!image) return -1;
    if (image->filetype != MH_EXECUTE) return fail(resolved, "not an executable");
    if (!image->entry) return fail(resolved, "no entry point");
    loader_main = image;
    map_dyld();
    const char *runtime = guest_runtime_directory();
    if (runtime) {
        char *support = existing_i386(join_path(runtime, "libs32.dylib"));
        if (support) {
            struct gimage *library = system_support = open_image(support, image, 0);
            free(support);
            if (!library || load_dependencies(library) != 0) return -1;
        }
    }
    look_in_bin(image);
    if (!loader_check_only && insert_libraries(image) != 0) return -1;
    if (load_dependencies(image) != 0) return -1;
    return bind_all();
}

static void remove_image(struct gimage *image)
{
    struct gimage *before = NULL;
    for (struct gimage *k = loader_images; k; k = k->next) {
        if (k->next == image) before = k;
        if (k->index > image->index) --k->index;
    }
    if (before) before->next = image->next;
    else loader_images = image->next;
    if (images_tail == image) images_tail = before;
    --image_count;
    ++loader_changes;
    image->closed = closed_images;
    closed_images = image;
}

/* A library that could not be loaded leaves nothing behind, nor does what came with it. */
static struct gimage *undo_since(struct gimage *last)
{
    while (images_tail != last) {
        remove_image(images_tail);
        give_back(&closed_images);
    }
    return NULL;
}

struct gimage *loader_load_memory(const char *name, const void *bytes, size_t size, struct gimage *requester)
{
    struct gimage *last = images_tail;
    struct gimage *image = reopen_bytes(name, bytes, size, requester);
    if (!image) {
        void *copy = malloc(size);
        if (!copy) return NULL;
        memcpy(copy, bytes, size);
        image = open_bytes(name, copy, size, 1, 0, requester, 0);
        if (!image) return NULL;
    }
    if (load_dependencies(image) != 0 || bind_all() != 0) return undo_since(last);
    image->opened = 1;
    return image;
}

void loader_run_inserted_initializers(void)
{
    for (struct gimage *image = loader_images; image; image = image->next) {
        if (image->inserted) loader_run_initializers(image);
    }
}

struct gimage *loader_dlopen(const char *path, struct gimage *requester, int *created)
{
    *created = 0;
    char *resolved = NULL;
    if (requester && path[0] == '@') resolved = resolve_dependency(requester, path);
    else if (system_python(path) || system_library(path)) resolved = guest_library_override(path);
    else if (!(resolved = search_library_path("DYLD_LIBRARY_PATH", path)) && !is_system_path(path))
        resolved = existing_i386(strdup(path));
    if (!resolved) {
        if (path[0] == '/' && !is_system_path(path)) note_unusable(path);
        return NULL;
    }
    struct gimage *image = find_loaded(resolved);
    if (image) {
        free(resolved);
        return image;
    }
    struct gimage *last = images_tail;
    image = open_image(resolved, requester, 0);
    free(resolved);
    if (!image) return NULL;
    if (load_dependencies(image) != 0 || bind_all() != 0) return undo_since(last);
    *created = 1;
    return image;
}

static uint32_t guest_string_array(char **strings_in, uint32_t *count_out)
{
    uint32_t count = 0;
    while (strings_in && strings_in[count]) ++count;
    uint32_t array = gcalloc(count + 1, 4);
    for (uint32_t k = 0; k < count; ++k) gw32(array + 4 * k, gstrdup(strings_in[k]));
    if (count_out) *count_out = count;
    return array;
}

/* where the start code of the program keeps argc, argv, environ and the program's name; libraries read them there before that code runs */
static uint32_t program_variable(unsigned index, const char *name)
{
    for (unsigned k = 0; loader_main && k < loader_main->nsections; ++k) {
        const struct gsection *s = &loader_main->sections[k];
        if (strcmp(s->sectname, "__program_vars") || s->size < 4 * (index + 1)) continue;
        uint32_t address = gr32(s->addr + 4 * index);
        if (holds(loader_main, address) == 2) return address;
    }
    uint32_t address = loader_main ? loader_lookup(loader_main, name) : 0;
    return address && holds(loader_main, address) == 2 ? address : 0;
}

static const char *added[8];
static int added_count;

void loader_add_argument(const char *text)
{
    if (added_count < (int)(sizeof(added) / sizeof(added[0]))) added[added_count++] = text;
}

static void set_process_cells(const char *program)
{
    uint32_t system_environ = bridge_lookup("_environ");
    if (!(loader_process.argc_cell = program_variable(1, "_NXArgc"))) loader_process.argc_cell = gcalloc(1, 4);
    if (!(loader_process.argv_cell = program_variable(2, "_NXArgv"))) loader_process.argv_cell = gcalloc(1, 4);
    if (!(loader_process.environ_cell = program_variable(3, "_environ"))) loader_process.environ_cell = system_environ;
    if (!(loader_process.progname_cell = program_variable(4, "___progname"))) loader_process.progname_cell = gcalloc(1, 4);
    gw32(loader_process.argc_cell, loader_process.argc);
    gw32(loader_process.argv_cell, loader_process.argv);
    gw32(system_environ, loader_process.envp);
    gw32(loader_process.environ_cell, loader_process.envp);
    const char *slash = strrchr(program, '/');
    gw32(loader_process.progname_cell, gstrdup(slash ? slash + 1 : program));
    loader_process.program_vars = gcalloc(5, 4);
    gw32(loader_process.program_vars + 0, loader_main ? loader_main->header : 0);
    gw32(loader_process.program_vars + 4, loader_process.argc_cell);
    gw32(loader_process.program_vars + 8, loader_process.argv_cell);
    gw32(loader_process.program_vars + 12, loader_process.environ_cell);
    gw32(loader_process.program_vars + 16, loader_process.progname_cell);
}

int loader_setup_process(int argc, char **argv, char **envp)
{
    s32_fork_lock(&images_lock, 1);
    uint32_t count = 0;
    char *all[argc + added_count + 1];
    /* Doom 3 takes none of its arguments if the first is the Finder's process serial number */
    if (added_count && argc == 2 && !strncmp(argv[1], "-psn_", 5)) argc = 1;
    memcpy(all, argv, (size_t)argc * sizeof(*all));
    memcpy(all + argc, added, (size_t)added_count * sizeof(*all));
    all[argc + added_count] = NULL;
    loader_process.argv = guest_string_array(all, &count);
    loader_process.argc = count;
    loader_process.envp = guest_string_array(envp, NULL);
    char apple0[PATH_MAX + 32];
    snprintf(apple0, sizeof(apple0), "executable_path=%s",
             loader_process.executable_path ? loader_process.executable_path : "");
    char *apple[] = {apple0, NULL};
    loader_process.apple = guest_string_array(apple, NULL);
    set_process_cells(argv && argv[0] ? argv[0] : "");
    return 0;
}

static const struct segment_command *next_segment(const struct mach_header *header, const struct segment_command *last)
{
    const uint8_t *at = (const uint8_t *)(header + 1), *end = at + header->sizeofcmds;
    for (uint32_t k = 0; k < header->ncmds && at + sizeof(struct load_command) <= end; ++k) {
        const struct segment_command *s = (const void *)at;
        if (s->cmdsize < sizeof(struct load_command)) break;
        if (s->cmd == LC_SEGMENT && s > last && s->cmdsize >= sizeof(*s) && at + sizeof(*s) <= end) return s;
        at += s->cmdsize;
    }
    return NULL;
}

/* the file that the program at address was mapped from, put together from its segments */
static uint8_t *file_in_memory(uint32_t address, size_t *size)
{
    const struct mach_header *header = g2h(address);
    if (!gmem_is_mapped(address, sizeof(*header)) || header->magic != MH_MAGIC || header->filetype != MH_EXECUTE ||
        header->sizeofcmds > 0x100000 || !gmem_is_mapped(address, (uint32_t)sizeof(*header) + header->sizeofcmds)) return NULL;
    int whole = 0;
    *size = 0;
    for (const struct segment_command *s = NULL; (s = next_segment(header, s));) {
        if (!s->filesize) continue;
        if (!gmem_is_mapped(s->vmaddr, s->filesize)) return NULL;
        if (!s->fileoff) whole = s->vmaddr == address;
        if ((size_t)s->fileoff + s->filesize > *size) *size = (size_t)s->fileoff + s->filesize;
    }
    uint8_t *file = whole ? calloc(1, *size) : NULL;
    for (const struct segment_command *s = NULL; file && (s = next_segment(header, s));)
        memcpy(file + s->fileoff, g2h(s->vmaddr), s->filesize);
    return file;
}

static void make_first(struct gimage *image)
{
    struct gimage *before = loader_images;
    while (before != image && before->next != image) before = before->next;
    if (before == image) return;
    before->next = image->next;
    if (images_tail == image) images_tail = before;
    image->next = loader_images;
    loader_images = image;
    int index = 0;
    for (struct gimage *k = loader_images; k; k = k->next) k->index = index++;
    ++loader_changes;
}

/* What dyld's start does when a program jumps there: it takes the program at address, which the running one has put into
   memory, for the main program. Returns where that starts. */
uint32_t loader_start_in_memory(uint32_t address, uint32_t stack)
{
    size_t size;
    uint8_t *file = file_in_memory(address, &size);
    if (!file) return 0;
    loader_lock();
    struct gimage *last = loader_main, *image = open_bytes(last->path, file, size, 1, 0, NULL, IN_MEMORY);
    int ready = 0;
    if (image && image->entry && !image->entry_is_main) {
        last->stays = 1;
        remove_image(last);
        make_first(image);
        image->device = last->device;
        image->inode = last->inode;
        loader_main = image;
        loader_process.argc = gr32(stack);
        loader_process.argv = stack + 4;
        loader_process.envp = loader_process.argv + 4 * (loader_process.argc + 1);
        for (loader_process.apple = loader_process.envp; gr32(loader_process.apple);) loader_process.apple += 4;
        loader_process.apple += 4;
        set_process_cells(loader_process.argc ? gp(gr32(loader_process.argv)) : "");
        ready = load_dependencies(image) == 0 && bind_all() == 0;
    }
    loader_unlock();
    if (!ready) return 0;
    loader_run_initializers(image);
    return image->entry;
}

static const struct gsegment *steam_segment(const struct gimage *image)
{
    for (unsigned k = 0; k < image->nsegments; ++k) {
        if (!strcmp(image->segments[k].name, "__STEAM") && image->segments[k].vmsize) return &image->segments[k];
    }
    return NULL;
}

static uint32_t steam_displaced_initializer(const struct gimage *image, const struct gsegment *steam)
{
    static const uint8_t tail[] = {0x85, 0xc0, 0x0f, 0x84, 0x02, 0x00, 0x00, 0x00, 0xff, 0xe0};
    uint32_t start = steam->vmaddr + image->slide;
    const uint8_t *stub = g2h(start);
    for (uint32_t offset = 0; offset + 5 + sizeof(tail) <= steam->vmsize; ++offset) {
        if (stub[offset] != 0xb8 || memcmp(stub + offset + 5, tail, sizeof(tail)) != 0) continue;
        uint32_t target;
        memcpy(&target, stub + offset + 1, 4);
        if (target >= image->low && target < start) return target;
    }
    return 0;
}

/* The wrapper scrambles four bytes of the program and puts them back once Steam has said that the player owns the game.
   When they hold an address, binding has changed them in between, and what the wrapper puts back is wrong. */
struct steam_word {
    uint32_t address, file, bound;
};

static struct steam_word steam_scrambled_address(const struct gimage *image)
{
    const struct gsection *data = loader_section(image, "__STEAM", "__data");
    const struct dysymtab_command *d = image->dysymtab;
    if (!data || data->size < 4 || !d) return (struct steam_word){0};
    uint32_t key = gr32(data->addr), base = image->segments[0].vmaddr + image->slide;
    const struct relocation_info *relocs = (const void *)(image->file + d->extreloff);
    for (uint32_t k = 0; k < d->nextrel; ++k) {
        uint32_t address = (uint32_t)relocs[k].r_address + base, file;
        for (unsigned n = 0; n < image->nsegments && !relocs[k].r_pcrel; ++n) {
            const struct gsegment *s = &image->segments[n];
            uint32_t offset = address - s->vmaddr - image->slide;
            if (offset >= s->filesize || s->filesize - offset < 4) continue;
            memcpy(&file, image->file + s->fileoff + offset, 4);
            if (file >> 16 && file >> 16 == key >> 16) return (struct steam_word){address, file, gr32(address)};
        }
    }
    return (struct steam_word){0};
}

static void steam_bind_again(const struct steam_word *word)
{
    uint32_t now = gr32(word->address);
    if (now != word->bound) gw32(word->address, (word->file ^ word->bound ^ now) + (word->bound - word->file));
}

static void run_section_functions(struct gimage *image, uint32_t type)
{
    const struct gsegment *steam = steam_segment(image);
    for (unsigned k = 0; k < image->nsections; ++k) {
        const struct gsection *s = &image->sections[k];
        if ((s->flags & SECTION_TYPE) != type) continue;
        for (uint32_t offset = 0; offset + 4 <= s->size; offset += 4) {
            uint32_t function = gr32(s->addr + offset);
            struct steam_word word = {0};
            if (!function) continue;
            if (steam && type == S_MOD_INIT_FUNC_POINTERS && function >= steam->vmaddr + image->slide &&
                function < steam->vmaddr + image->slide + steam->vmsize) {
                word = steam_scrambled_address(image);
                if (!word.address) {
                    uint32_t displaced = steam_displaced_initializer(image, steam);
                    s32_debug("loader: skipping the Steam ownership stub at 0x%08x, running 0x%08x instead",
                              function, displaced);
                    if (!displaced) continue;
                    function = displaced;
                }
            }
            if (type == S_MOD_TERM_FUNC_POINTERS) {
                struct term_func *t = malloc(sizeof(*t));
                t->address = function;
                t->next = terminators;
                terminators = t;
                continue;
            }
            const uint32_t args[] = {
                loader_process.argc, loader_process.argv, loader_process.envp,
                loader_process.apple, loader_process.program_vars,
            };
            s32_debug("loader: initializer 0x%08x in %s", function, image->path);
            cpu_call(function, args, 5);
            if (word.address) steam_bind_again(&word);
        }
    }
}

void loader_run_initializers(struct gimage *image)
{
    if (!image || image->initialized) return;
    image->initialized = 1;
    for (unsigned k = 0; k < image->ndeps; ++k) {
        if (!image->deps[k].upward) loader_run_initializers(image->deps[k].image);
    }
    image->order = ++initialized_count;
    if (image->init_routine) {
        const uint32_t args[] = {loader_process.argc, loader_process.argv, loader_process.envp,
                                 loader_process.apple, loader_process.program_vars};
        cpu_call(image->init_routine, args, 5);
    }
    run_section_functions(image, S_MOD_INIT_FUNC_POINTERS);
    run_section_functions(image, S_MOD_TERM_FUNC_POINTERS);
}

void loader_run_terminators(void)
{
    while (terminators) {
        struct term_func *t = terminators;
        terminators = t->next;
        cpu_call(t->address, NULL, 0);
        free(t);
    }
}

static int has_thread_locals(const struct gimage *image)
{
    for (unsigned k = 0; k < image->nsections; ++k)
        if ((image->sections[k].flags & SECTION_TYPE) == S_THREAD_LOCAL_VARIABLES) return 1;
    return 0;
}

static void mark_needed(struct gimage *image, uint8_t *needed)
{
    if (!image || needed[image->index]) return;
    needed[image->index] = 1;
    for (unsigned k = 0; k < image->ndeps; ++k) mark_needed(image->deps[k].image, needed);
    for (unsigned k = 0; k < image->nuses; ++k) mark_needed(image->uses[k], needed);
}

static void run_own_terminators(const struct gimage *image)
{
    for (struct term_func **link = &terminators; *link;) {
        struct term_func *t = *link;
        if (t->address < image->low || t->address >= image->high) {
            link = &t->next;
            continue;
        }
        *link = t->next;
        cpu_call(t->address, NULL, 0);
        free(t);
        link = &terminators;
    }
}

static void unload_unneeded(void)
{
    uint8_t *needed = calloc((size_t)image_count, 1);
    struct gimage **leaving = calloc((size_t)image_count, sizeof(*leaving));
    unsigned count = 0;
    mark_needed(loader_main, needed);
    for (struct gimage *k = loader_images; k; k = k->next)
        if (k->permanent || k->opened || k->runtime || k->inserted || !k->protected_ || uses_objc(k) || has_thread_locals(k)) mark_needed(k, needed);
    for (struct gimage *k = loader_images; k; k = k->next) {
        if (needed[k->index]) continue;
        unsigned at = count++;
        for (; at && leaving[at - 1]->order < k->order; --at) leaving[at] = leaving[at - 1];
        leaving[at] = k;
    }
    for (unsigned k = 0; k < count; ++k) {
        s32_debug("loader: unloading %s", leaving[k]->path);
        if (loader_closing_hook) loader_closing_hook(leaving[k]);
        run_own_terminators(leaving[k]);
    }
    for (unsigned k = 0; k < count; ++k) {
        remember_contents(leaving[k]);
        remove_image(leaving[k]);
    }
    if (count) give_back_oldest();
    free(needed);
    free(leaving);
}

/* The last dlclose unloads a library and those that only it needed, but, as on a Mac, none that the program links to,
   that another way of loading brought in, or that has Objective-C classes or thread-local variables. A library that
   closes others while it leaves lets them go after it. */
int loader_dlclose(struct gimage *image)
{
    static int unloading, again;
    if (!image->opened) return image->permanent || image == loader_main ? 0 : -1;
    if (--image->opened) return 0;
    again = 1;
    if (unloading) return 0;
    unloading = 1;
    while (again) {
        again = 0;
        unload_unneeded();
    }
    unloading = 0;
    return 0;
}

/* 2 in a segment with something in it, 1 in memory that is only set aside or between two segments: a program can span
   the places of its libraries. */
static int holds(const struct gimage *image, uint32_t address)
{
    if (address < image->low || address >= image->high) return 0;
    for (unsigned k = 0; k < image->nsegments; ++k) {
        const struct gsegment *s = &image->segments[k];
        if ((s->filesize || s->vmsize < SPACIOUS) && address - (s->vmaddr + image->slide) < s->vmsize) return 2;
    }
    return 1;
}

struct gimage *loader_image_at(uint32_t address)
{
    struct gimage *around = NULL;
    for (struct gimage *image = loader_images; image; image = image->next) {
        int held = holds(image, address);
        if (held == 2) return image;
        if (held && !around) around = image;
    }
    return around;
}

/* their memory is kept, so an address in one can still be named */
struct gimage *loader_closed_image_at(uint32_t address)
{
    for (struct gimage *image = closed_images; image; image = image->closed)
        if (holds(image, address)) return image;
    return NULL;
}

void loader_each_library(void (*use)(const struct gimage *image, int closed))
{
    for (const struct gimage *image = loader_images; image; image = image->next)
        if (!image->runtime) use(image, 0);
    for (const struct gimage *image = closed_images; image; image = image->closed) use(image, 1);
}

unsigned loader_image_count(void)
{
    return (unsigned)image_count;
}

struct gimage *loader_image_index(unsigned index)
{
    for (struct gimage *image = loader_images; image; image = image->next) {
        if ((unsigned)image->index == index) return image;
    }
    return NULL;
}

int loader_is_system_path(const char *path)
{
    return is_system_path(path);
}

int loader_defines(const char *name)
{
    for (struct gimage *image = loader_images; image; image = image->next) {
        if (find_export(image, name)) return 1;
    }
    return 0;
}

void loader_each_undefined(const struct gimage *image,
                           void (*fn)(const struct gimage *image, const char *name, const char *library, int weak,
                                      void *context),
                           void *context)
{
    if (!image->symtab) return;
    const struct nlist *syms = symbols(image);
    uint32_t first = 0, count = image->symtab->nsyms;
    if (image->dysymtab && image->dysymtab->nundefsym) {
        first = image->dysymtab->iundefsym;
        count = image->dysymtab->nundefsym;
        if (first > image->symtab->nsyms || count > image->symtab->nsyms - first) {
            first = 0;
            count = image->symtab->nsyms;
        }
    }
    for (uint32_t k = first; k < first + count; ++k) {
        const struct nlist *s = &syms[k];
        if ((s->n_type & N_STAB) || !(s->n_type & N_EXT) || (s->n_type & N_TYPE) != N_UNDF || s->n_value) continue;
        const char *name = symbol_name(image, k);
        if (!name || !name[0]) continue;
        int ordinal = (image->flags & MH_TWOLEVEL) ? GET_LIBRARY_ORDINAL(s->n_desc) : DYNAMIC_LOOKUP_ORDINAL;
        const struct gdep *dep = ordinal >= 1 && (unsigned)ordinal <= image->ndeps ? &image->deps[ordinal - 1] : NULL;
        fn(image, name, dep ? dep->name : NULL, (s->n_desc & N_WEAK_REF) || (dep && dep->weak), context);
    }
}

uint32_t loader_local_symbol(const struct gimage *image, const char *name)
{
    if (!image || !image->symtab) return 0;
    const struct nlist *syms = symbols(image);
    for (uint32_t k = 0; k < image->symtab->nsyms; ++k) {
        const struct nlist *s = &syms[k];
        if ((s->n_type & N_STAB) || (s->n_type & N_TYPE) != N_SECT) continue;
        const char *found = symbol_name(image, k);
        if (found && !strcmp(found, name)) return s->n_value + image->slide;
    }
    return 0;
}

const char *loader_symbol_for(uint32_t address, uint32_t *offset)
{
    struct gimage *image = loader_image_at(address);
    if (!image || !image->symtab) return NULL;
    const struct nlist *syms = symbols(image);
    const char *best = NULL;
    uint32_t best_value = 0;
    for (uint32_t k = 0; k < image->symtab->nsyms; ++k) {
        const struct nlist *s = &syms[k];
        if ((s->n_type & N_STAB) || (s->n_type & N_TYPE) != N_SECT) continue;
        uint32_t value = s->n_value + image->slide;
        if (value <= address && value >= best_value) {
            const char *name = symbol_name(image, k);
            if (name && name[0]) {
                best = name;
                best_value = value;
            }
        }
    }
    if (best && offset) *offset = address - best_value;
    return best;
}
