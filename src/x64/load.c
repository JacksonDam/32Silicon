#include "load.h"
#include "call.h"
#include "../log.h"

#include <crt_externs.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <mach-o/fat.h>
#include <mach-o/fixup-chains.h>
#include <mach-o/getsect.h>
#include <mach-o/nlist.h>
#include <mach-o/reloc.h>
#include <mach-o/x86_64/reloc.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define ROOM_START 0x100000000
#define ROOM_SIZE 0x60000000
enum { PAGE = 0x4000, WEAK_LOOKUP = -3, FLAT = -2, PROGRAM = -1 };

struct x64_image *x64_images, *x64_program;
char x64_load_error[1024];
void (*x64_image_added)(struct x64_image *image);
const char *x64_shown_path;
void (*x64_looked_up)(const struct x64_image *image, const char *name, const char *library, int found, int weak);

static pthread_mutex_t lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;

void x64_loader_lock(int take) { take ? pthread_mutex_lock(&lock) : pthread_mutex_unlock(&lock); }

__attribute__((format(printf, 1, 2))) static int fail(const char *format, ...)
{
    va_list list;
    va_start(list, format);
    vsnprintf(x64_load_error, sizeof(x64_load_error), format, list);
    va_end(list);
    return -1;
}

static uint64_t uleb(const uint8_t **p, const uint8_t *end)
{
    uint64_t result = 0;
    for (int shift = 0; *p < end; shift += 7) {
        uint8_t byte = *(*p)++;
        if (shift < 64) result |= (uint64_t)(byte & 0x7f) << shift;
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

/* Files */

static int find_slice(int fd, uint64_t *offset, uint64_t *size)
{
    union {
        uint32_t magic;
        struct mach_header_64 header;
        struct fat_header fat;
        uint8_t bytes[4096];
    } start;
    struct stat st;
    ssize_t n = pread(fd, &start, sizeof(start), 0);
    if (n < (ssize_t)sizeof(start.header) || fstat(fd, &st) != 0) return 0;
    *offset = 0;
    *size = (uint64_t)st.st_size;
    if (start.magic == MH_MAGIC_64) return start.header.cputype == CPU_TYPE_X86_64;
    if (start.magic != FAT_CIGAM && start.magic != FAT_CIGAM_64) return 0;
    int wide = start.magic == FAT_CIGAM_64;
    uint32_t count = OSSwapBigToHostInt32(start.fat.nfat_arch);
    for (uint32_t k = 0; k < count; ++k) {
        const uint8_t *at = start.bytes + sizeof(struct fat_header) + k * (wide ? sizeof(struct fat_arch_64) : sizeof(struct fat_arch));
        if (at + sizeof(struct fat_arch_64) > start.bytes + n) return 0;
        if (OSReadBigInt32(at, 0) != CPU_TYPE_X86_64) continue;
        *offset = wide ? OSReadBigInt64(at, 8) : OSReadBigInt32(at, 8);
        *size = wide ? OSReadBigInt64(at, 16) : OSReadBigInt32(at, 12);
        return *offset < (uint64_t)st.st_size && *size <= (uint64_t)st.st_size - *offset;
    }
    return 0;
}

int x64_has_code(const char *path)
{
    uint64_t offset, size;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    int found = find_slice(fd, &offset, &size);
    close(fd);
    return found;
}

/* Commands */

static const char *text_of(const struct load_command *command, uint32_t offset) { return offset < command->cmdsize ? (const char *)command + offset : "?"; }

static void read_commands(struct x64_image *image, const struct mach_header_64 *header)
{
    const uint8_t *p = (const uint8_t *)(header + 1), *end = p + header->sizeofcmds;
    unsigned libraries = 0, rpaths = 0, segments = 0;
    for (int pass = 0; pass < 2; ++pass) {
        p = (const uint8_t *)(header + 1);
        if (pass) {
            image->library = calloc(libraries + 1, sizeof(*image->library));
            image->rpath = calloc(rpaths + 1, sizeof(*image->rpath));
            image->segment = calloc(segments + 1, sizeof(*image->segment));
        }
        for (uint32_t k = 0; k < header->ncmds && p + sizeof(struct load_command) <= end; ++k) {
            const struct load_command *command = (const void *)p;
            if (command->cmdsize < sizeof(*command) || command->cmdsize > (size_t)(end - p)) break;
            p += command->cmdsize;
            switch (command->cmd) {
            case LC_SEGMENT_64:
                if (pass) image->segment[image->nsegments++] = (const void *)command;
                else ++segments;
                break;
            case LC_LOAD_DYLIB: case LC_LOAD_WEAK_DYLIB: case LC_REEXPORT_DYLIB: case LC_LAZY_LOAD_DYLIB: case LC_LOAD_UPWARD_DYLIB:
                if (pass) {
                    const struct dylib_command *d = (const void *)command;
                    image->library[image->nlibraries++] = (struct x64_library){
                        .name = strdup(text_of(command, d->dylib.name.offset)), .weak = command->cmd == LC_LOAD_WEAK_DYLIB,
                        .reexport = command->cmd == LC_REEXPORT_DYLIB, .upward = command->cmd == LC_LOAD_UPWARD_DYLIB};
                } else {
                    ++libraries;
                }
                break;
            case LC_RPATH:
                if (pass) image->rpath[image->nrpaths++] = strdup(text_of(command, ((const struct rpath_command *)command)->path.offset));
                else ++rpaths;
                break;
            case LC_ID_DYLIB:
                if (pass) image->install_name = strdup(text_of(command, ((const struct dylib_command *)command)->dylib.name.offset));
                break;
            case LC_SYMTAB: image->symtab = (const void *)command; break;
            case LC_DYSYMTAB: image->dysymtab = (const void *)command; break;
            case LC_DYLD_INFO: case LC_DYLD_INFO_ONLY: image->info = (const void *)command; break;
            case LC_DYLD_CHAINED_FIXUPS: image->fixups = (const void *)command; break;
            case LC_DYLD_EXPORTS_TRIE: image->trie = (const void *)command; break;
            case LC_FUNCTION_STARTS: image->functions = (const void *)command; break;
            case LC_MAIN:
                image->entry_offset = ((const struct entry_point_command *)command)->entryoff;
                image->stack_size = ((const struct entry_point_command *)command)->stacksize;
                break;
            case LC_UNIXTHREAD: {
                const uint32_t *words = (const uint32_t *)(command + 1); /* flavour, count, then rax rbx rcx rdx rdi rsi rbp rsp r8-r15 rip */
                if (command->cmdsize >= 16 + 17 * 8 && words[0] == 4) memcpy(&image->entry, words + 2 + 2 * 16, 8);
                break;
            }
            case LC_VERSION_MIN_MACOSX:
                image->least = ((const struct version_min_command *)command)->version;
                image->sdk = ((const struct version_min_command *)command)->sdk;
                break;
            case LC_BUILD_VERSION:
                image->least = ((const struct build_version_command *)command)->minos;
                image->sdk = ((const struct build_version_command *)command)->sdk;
                break;
            }
        }
    }
}

/* Memory */

static int is_guard(const struct segment_command_64 *s) { return !s->vmsize || !strcmp(s->segname, SEG_PAGEZERO) || (!s->filesize && !s->initprot && !s->maxprot); }

static int map(struct x64_image *image, int fd, uint64_t offset, uint64_t size)
{
    struct mach_header_64 first;
    if (pread(fd, &first, sizeof(first), (off_t)offset) != sizeof(first)) return fail("%s: %s", image->path, strerror(errno));
    size_t length = sizeof(first) + first.sizeofcmds;
    if (length > size) return fail("%s: the file is cut short", image->path);
    struct mach_header_64 *header = malloc(length);
    if (pread(fd, header, length, (off_t)offset) != (ssize_t)length) {
        free(header);
        return fail("%s: %s", image->path, strerror(errno));
    }
    struct x64_image draft = {0};
    read_commands(&draft, header);
    uint64_t low = UINT64_MAX, high = 0, text = UINT64_MAX;
    const char *wrong = NULL;
    for (unsigned k = 0; k < draft.nsegments; ++k) {
        const struct segment_command_64 *s = draft.segment[k];
        if (is_guard(s)) continue;
        if (s->flags & SG_PROTECTED_VERSION_1) wrong = "it is encrypted";
        if (s->filesize && (s->fileoff > size || s->filesize > size - s->fileoff)) wrong = "the file is cut short";
        if (s->vmaddr < low) low = s->vmaddr;
        if (s->vmaddr + s->vmsize > high) high = s->vmaddr + s->vmsize;
        if (!s->fileoff && s->filesize && s->vmaddr < text) text = s->vmaddr;
    }
    if (low == UINT64_MAX || text == UINT64_MAX) wrong = "it has no code";
    if (first.filetype != MH_EXECUTE && first.filetype != MH_DYLIB && first.filetype != MH_BUNDLE) wrong = "it is neither a program nor a library";
    int failed = wrong ? fail("%s: %s", image->path, wrong) : 0;
    if (!failed) {
        mach_vm_address_t wish = low & ~(uint64_t)(PAGE - 1), at = wish;
        mach_vm_size_t span = ((high + PAGE - 1) & ~(uint64_t)(PAGE - 1)) - wish;
        int program = first.filetype == MH_EXECUTE;
        int kept = program && !x64_program && at >= ROOM_START && at + span <= ROOM_START + ROOM_SIZE; /* room.S */
        kern_return_t result = program ? mach_vm_allocate(mach_task_self(), &at, span, VM_FLAGS_FIXED | (kept ? VM_FLAGS_OVERWRITE : 0)) : KERN_NO_SPACE;
        if (result && (!program || first.flags & MH_PIE)) {
            at = 0;
            result = mach_vm_allocate(mach_task_self(), &at, span, VM_FLAGS_ANYWHERE);
        }
        if (result) {
            failed = fail("%s: no room at 0x%llx: %s", image->path, wish, mach_error_string(result));
        } else {
            image->slide = (intptr_t)(at - wish);
            image->start = low + (uint64_t)image->slide;
            image->end = high + (uint64_t)image->slide;
            image->header = (const void *)(text + (uint64_t)image->slide);
        }
    }
    for (unsigned k = 0; !failed && k < draft.nsegments; ++k) {
        const struct segment_command_64 *s = draft.segment[k];
        uint64_t left = is_guard(s) ? 0 : s->filesize < s->vmsize ? s->filesize : s->vmsize, from = offset + s->fileoff;
        uint8_t *to = (uint8_t *)s->vmaddr + image->slide;
        while (left) {
            ssize_t n = pread(fd, to, left > 0x40000000 ? 0x40000000 : left, (off_t)from);
            if (n <= 0) {
                failed = fail("%s: %s", image->path, n ? strerror(errno) : "the file is cut short");
                break;
            }
            left -= (uint64_t)n;
            from += (uint64_t)n;
            to += n;
        }
    }
    if (!failed) read_commands(image, image->header);
    free(header);
    return failed;
}

static uint8_t *linkedit(const struct x64_image *image, uint64_t offset)
{
    for (unsigned k = 0; k < image->nsegments; ++k) {
        const struct segment_command_64 *s = image->segment[k];
        if (offset >= s->fileoff && offset - s->fileoff < s->filesize) return (uint8_t *)s->vmaddr + image->slide + (offset - s->fileoff);
    }
    return NULL;
}

/* A page that any segment writes to stays writable, the others are for reading. */
static void protect(const struct x64_image *image)
{
    for (unsigned k = 0; k < image->nsegments; ++k) {
        const struct segment_command_64 *s = image->segment[k];
        if (is_guard(s) || s->initprot & VM_PROT_WRITE) continue;
        uint64_t start = (s->vmaddr + (uint64_t)image->slide) & ~(uint64_t)(PAGE - 1), end = s->vmaddr + (uint64_t)image->slide + s->vmsize;
        end = (end + PAGE - 1) & ~(uint64_t)(PAGE - 1);
        for (unsigned n = 0; n < image->nsegments; ++n) {
            const struct segment_command_64 *w = image->segment[n];
            if (is_guard(w) || !(w->initprot & VM_PROT_WRITE)) continue;
            uint64_t from = w->vmaddr + (uint64_t)image->slide, to = from + w->vmsize;
            if (from < end && to > start) {
                if (from > start) end = from & ~(uint64_t)(PAGE - 1);
                else start = (to + PAGE - 1) & ~(uint64_t)(PAGE - 1);
            }
        }
        if (start < end) mprotect((void *)start, end - start, PROT_READ);
    }
}

/* what is only read once the image is bound */
int x64_constant(uint64_t address)
{
    const struct x64_image *image = x64_image_at(address);
    for (unsigned k = 0; image && k < image->nsegments; ++k) {
        const struct segment_command_64 *s = image->segment[k];
        uint64_t at = address - (uint64_t)image->slide;
        if (is_guard(s) || at - s->vmaddr >= s->vmsize) continue;
        if (!(s->initprot & VM_PROT_WRITE) || s->flags & SG_READ_ONLY) return 1;
        const struct section_64 *t = (const void *)(s + 1);
        for (uint32_t n = 0; n < s->nsects; ++n)
            if (at - t[n].addr < t[n].size) return (t[n].flags & SECTION_TYPE) == S_NON_LAZY_SYMBOL_POINTERS || (t[n].flags & SECTION_TYPE) == S_LAZY_SYMBOL_POINTERS;
    }
    return 0;
}

static void announce_code(const struct x64_image *image, int add)
{
    for (unsigned k = 0; k < image->nsegments; ++k) {
        const struct segment_command_64 *s = image->segment[k];
        if (!is_guard(s) && s->initprot & VM_PROT_EXECUTE)
            x64_code(s->vmaddr + (uint64_t)image->slide, s->vmsize, !add ? X64_NO_CODE : s->initprot & VM_PROT_WRITE ? X64_CODE_WRITABLE : X64_CODE);
    }
}

const struct section_64 *x64_section(const struct x64_image *image, const char *segment, const char *section)
{
    for (unsigned k = 0; k < image->nsegments; ++k) {
        const struct section_64 *s = (const void *)(image->segment[k] + 1);
        for (uint32_t n = 0; n < image->segment[k]->nsects; ++n)
            if (!strncmp(s[n].sectname, section, 16) && !strncmp(s[n].segname, segment, 16)) return &s[n];
    }
    return NULL;
}

struct x64_image *x64_image_at(uint64_t address)
{
    for (struct x64_image *image = x64_images; image; image = image->next) {
        if (address < image->start || address >= image->end) continue;
        for (unsigned k = 0; k < image->nsegments; ++k)
            if (!is_guard(image->segment[k]) && address - (uint64_t)image->slide - image->segment[k]->vmaddr < image->segment[k]->vmsize) return image;
    }
    return NULL;
}

/* the start of the function there, 0 when the image does not say */
uint64_t x64_function_start(uint64_t address)
{
    static pthread_mutex_t starts_lock = PTHREAD_MUTEX_INITIALIZER;
    struct x64_image *image = x64_image_at(address);
    const uint64_t text = image ? (uint64_t)image->header : 0;
    if (!image || !image->functions || address < text) return 0;
    if (!__atomic_load_n(&image->function_starts, __ATOMIC_ACQUIRE)) {
        pthread_mutex_lock(&starts_lock);
        const uint8_t *p = linkedit(image, image->functions->dataoff), *end = p + image->functions->datasize;
        uint32_t *starts = image->function_starts ? NULL : malloc((image->functions->datasize + 1) * sizeof(*starts)), n = 0;
        for (uint64_t at = 0; starts && p && p < end;) {
            uint64_t by = 0;
            for (unsigned shift = 0; p < end; shift += 7) {
                by |= (uint64_t)(*p & 0x7f) << shift;
                if (!(*p++ & 0x80)) break;
            }
            if (!by) break;
            starts[n++] = (uint32_t)(at += by);
        }
        if (starts) {
            image->nfunctions = n;
            __atomic_store_n(&image->function_starts, starts, __ATOMIC_RELEASE);
        }
        pthread_mutex_unlock(&starts_lock);
    }
    uint32_t low = 0, high = image->nfunctions;
    while (low < high) {
        uint32_t k = (low + high) / 2;
        if (text + image->function_starts[k] <= address) low = k + 1;
        else high = k;
    }
    return low ? text + image->function_starts[low - 1] : 0;
}

/* Exports */

static uint64_t in_library(const struct x64_library *library, const char *name, int depth);

static const uint8_t *walk_trie(const uint8_t *start, const uint8_t *end, const char *name)
{
    const uint8_t *p = start;
    for (int depth = 0; p < end && depth < 1000; ++depth) {
        uint64_t size = uleb(&p, end);
        if (!*name && size) return p;
        p += size;
        if (p >= end) return NULL;
        unsigned children = *p++;
        const uint8_t *next = NULL;
        while (children--) {
            const char *edge = (const char *)p;
            size_t length = strnlen(edge, (size_t)(end - p));
            p += length + 1;
            uint64_t offset = uleb(&p, end);
            if (!strncmp(edge, name, length)) { /* an edge can be empty */
                name += length;
                next = start + offset;
                break;
            }
        }
        if (!next || next < start) return NULL;
        p = next;
    }
    return NULL;
}

static uint32_t hash(const char *name)
{
    uint32_t h = 5381;
    while (*name) h = h * 33 ^ (uint8_t)*name++;
    return h;
}

static void hash_names(struct x64_image *image)
{
    uint32_t count = 0;
#define EXPORTED(s) (!((s)->n_type & N_STAB) && (s)->n_type & N_EXT && ((s)->n_type & N_TYPE) != N_UNDF && !((s)->n_type & N_PEXT))
    for (uint32_t k = 0; k < image->symtab->nsyms; ++k) count += EXPORTED(&image->symbols[k]);
    for (image->names_size = 16; image->names_size < 2 * count; image->names_size *= 2) {}
    image->names = calloc(image->names_size, 4);
    for (uint32_t k = 0; k < image->symtab->nsyms; ++k) {
        if (!EXPORTED(&image->symbols[k])) continue;
        uint32_t at = hash(image->strings + image->symbols[k].n_un.n_strx);
        while (image->names[at & (image->names_size - 1)]) ++at;
        image->names[at & (image->names_size - 1)] = k + 1;
    }
}

static uint64_t find_export(struct x64_image *image, const char *name, int *weak, int depth)
{
    uint32_t offset = image->trie ? image->trie->dataoff : image->info ? image->info->export_off : 0;
    uint32_t size = image->trie ? image->trie->datasize : image->info ? image->info->export_size : 0;
    *weak = 0;
    if (size) {
        const uint8_t *start = linkedit(image, offset), *end = start + size, *p = start ? walk_trie(start, end, name) : NULL;
        if (!p) return 0;
        uint64_t flags = uleb(&p, end), value = uleb(&p, end);
        *weak = (flags & EXPORT_SYMBOL_FLAGS_WEAK_DEFINITION) != 0;
        if (flags & EXPORT_SYMBOL_FLAGS_REEXPORT) {
            const char *imported = *p ? (const char *)p : name;
            return value && value <= image->nlibraries ? in_library(&image->library[value - 1], imported, depth + 1) : 0;
        }
        if ((flags & EXPORT_SYMBOL_FLAGS_KIND_MASK) == EXPORT_SYMBOL_FLAGS_KIND_ABSOLUTE) return value;
        if (flags & EXPORT_SYMBOL_FLAGS_STUB_AND_RESOLVER) return x64_call((uint64_t)image->header + uleb(&p, end), 0, NULL);
        return (uint64_t)image->header + value;
    }
    if (image->info || image->trie || !image->symbols) return 0;
    if (!image->names) hash_names(image);
    for (uint32_t at = hash(name);; ++at) {
        uint32_t index = image->names[at & (image->names_size - 1)];
        if (!index) return 0;
        const struct nlist_64 *s = &image->symbols[index - 1];
        if (strcmp(image->strings + s->n_un.n_strx, name)) continue;
        *weak = (s->n_desc & N_WEAK_DEF) != 0;
        if ((s->n_type & N_TYPE) == N_INDR) return 0;
        return (s->n_type & N_TYPE) == N_ABS ? s->n_value : s->n_value + (uint64_t)image->slide;
    }
}

static uint64_t export_at(struct x64_image *image, const char *name, int depth)
{
    int weak;
    if (depth > 16) return 0;
    uint64_t found = find_export(image, name, &weak, depth);
    for (unsigned k = 0; !found && k < image->nlibraries; ++k)
        if (image->library[k].reexport) found = in_library(&image->library[k], name, depth + 1);
    return found;
}

uint64_t x64_export(struct x64_image *image, const char *name) { return export_at(image, name, 0); }

uint64_t x64_export_linked(struct x64_image *image, const char *name)
{
    uint64_t found = x64_export(image, name);
    for (unsigned k = 0; !found && k < image->nlibraries; ++k)
        if (image->library[k].image && image->library[k].image != image) found = x64_export(image->library[k].image, name);
    return found;
}

static struct x64_image *supports[3];
static int loading;

/* What belongs to C++ and its unwinder must be the Intel one, also for a program that has no C++ library; and libx64system
   has what only the system for Intel has, or has in another way. */
static uint64_t support_symbol(const char *name)
{
    static int tried;
    if (!tried) {
        tried = 1;
        static const char *const names[] = {"/usr/lib/libx64system.dylib", "/usr/lib/libc++abi.dylib", "/usr/lib/libunwind.dylib"};
        void *system;
        for (int n = 0; n < 3; ++n) supports[n] = loading ? x64_open_library(names[n], x64_program, &system) : x64_load(names[n], x64_program, &system);
    }
    static const char *const starts[] = {"__Unwind_", "_unw_", "___cxa_", "___gxx_", "___register_frame", "___deregister_frame",
                                         "__ZTIN10__cxxabiv1", "__ZTVN10__cxxabiv1", "__Zn", "__Zd"};
    unsigned k = 0;
    uint64_t found = supports[0] ? x64_export(supports[0], name) : 0;
    while (!found && k < sizeof(starts) / sizeof(starts[0]) && strncmp(name, starts[k], strlen(starts[k]))) ++k;
    for (int n = 1; !found && k < sizeof(starts) / sizeof(starts[0]) && n < 3; ++n) found = supports[n] ? x64_export(supports[n], name) : 0;
    return found;
}

static uint64_t replaced(const char *name)
{
    uint64_t found = x64_replaced(name);
    return found ? found : x64_replaced_data(name);
}

/* What a library in DYLD_INSERT_LIBRARIES puts in the place of a function; dlsym still gives the function. */
static uint64_t inserted(uint64_t function)
{
    static const struct { uint64_t mine, theirs; } *lists[8];
    static unsigned long counts[8];
    static int nlists = -1;
    if (nlists < 0) {
        nlists = 0;
        for (uint32_t k = 0; getenv("DYLD_INSERT_LIBRARIES") && k < _dyld_image_count() && nlists < 8; ++k) {
            unsigned long size = 0;
            const struct mach_header_64 *header = (const struct mach_header_64 *)_dyld_get_image_header(k);
            if (header->flags & MH_DYLIB_IN_CACHE || !(lists[nlists] = (const void *)getsectiondata(header, "__DATA", "__interpose", &size))) continue;
            counts[nlists++] = size / 16;
        }
    }
    for (int n = 0; n < nlists; ++n)
        for (unsigned long k = 0; k < counts[n]; ++k)
            if (lists[n][k].theirs == function) return lists[n][k].mine;
    return function;
}

static uint64_t from_system(void *library, const char *name)
{
    uint64_t found = library ? (uint64_t)dlsym(library, name + 1) : 0;
    if (!found) found = (uint64_t)dlsym(RTLD_DEFAULT, name + 1);
    return found ? x64_by_name(name + 1, x64_event_tap(name, inserted(found))) : 0;
}

uint64_t x64_system_symbol(void *library, const char *name)
{
    char plain[1024];
    uint64_t found = replaced(name);
    if (!found && !strncmp(name, "_OBJC_IVAR_$_", 13)) found = x64_objc_symbol(name);
    if (!found) found = support_symbol(name);
    if (found || name[0] != '_') return found;
    if ((found = from_system(library, name)) || (found = x64_objc_symbol(name))) return found;
    const char *variant = strchr(name, '$');
    if (!variant || variant - name >= (long)sizeof(plain) || !strncmp(name, "_OBJC_", 6)) return found;
    static const char *const same[] = {"$INODE64", "$NOCANCEL", "$DARWIN_EXTSN", "$UNIX2003", "$1050", "$NCANCEL", "$fenv_access_off"};
    for (size_t k = 0; k < sizeof(same) / sizeof(same[0]); ++k) {
        if (strncmp(variant, same[k], strlen(same[k]))) continue;
        snprintf(plain, sizeof(plain), "%.*s", (int)(variant - name), name);
        /* the plain names of libx64system are the ones with small inode numbers */
        found = k == 6 ? support_symbol(plain) : 0;
        if (!found) found = replaced(plain);
        return found ? found : from_system(library, plain);
    }
    return 0;
}

static uint64_t in_library(const struct x64_library *library, const char *name, int depth)
{
    return library->image ? export_at(library->image, name, depth) : x64_system_symbol(library->system, name);
}

static uint64_t in_images(const char *name)
{
    int weak;
    for (struct x64_image *image = x64_images; image; image = image->next) {
        uint64_t found = find_export(image, name, &weak, 0);
        if (found) return found;
    }
    return 0;
}

uint64_t x64_symbol(const char *name, int *weak)
{
    uint64_t found = in_images(name);
    if (weak) *weak = 0;
    return found ? found : x64_system_symbol(NULL, name);
}

/* C++: of several definitions of one thing the whole program uses the first, but a strong one before weak ones. */
static uint64_t coalesced(const char *name)
{
    uint64_t first = 0;
    for (struct x64_image *image = x64_images; image; image = image->next) {
        int weak;
        if (!(image->header->flags & (MH_WEAK_DEFINES | MH_BINDS_TO_WEAK))) continue;
        uint64_t found = find_export(image, name, &weak, 0);
        if (found && !weak) return found;
        if (!first) first = found;
    }
    return first;
}

static uint64_t resolve(struct x64_image *image, const char *name, int ordinal)
{
    if (ordinal > 0) return ordinal <= (int)image->nlibraries ? in_library(&image->library[ordinal - 1], name, 0) : 0;
    if (!ordinal) return x64_export(image, name);
    if (ordinal == PROGRAM) return x64_program ? x64_export(x64_program, name) : 0;
    uint64_t found = ordinal == WEAK_LOOKUP ? coalesced(name) : 0;
    return found ? found : x64_symbol(name, NULL);
}

static int checking;
static unsigned missing;

static uint64_t resolve_or_miss(struct x64_image *image, const char *name, int ordinal, int weak)
{
    const char *library = ordinal > 0 && ordinal <= (int)image->nlibraries ? image->library[ordinal - 1].name : "any library";
    uint64_t found = x64_swift_symbol(image->path, name);
    if (!found && (!strcmp(name, "_vm_remap") || !strcmp(name, "_mach_vm_remap"))) image->remaps = 1;
    if (!found) found = resolve(image, name, ordinal);
    int binder = !found && (!strcmp(name, "_dyld_stub_binder") || !strcmp(name, "dyld_stub_binder"));
    if (x64_looked_up && !binder) x64_looked_up(image, name, library, found != 0, weak);
    if (found || weak) return found;
    if (binder) return x64_missing(name);
    s32_debug("%s: %s is missing (%s)", image->path, name, library);
    if (checking) printf("missing %s (%s)\n", name, library);
    ++missing;
    found = x64_objc_missing(name);
    return found ? found : x64_missing(name);
}

/* Fixups */

static uint64_t in_segment(const struct x64_image *image, unsigned index, uint64_t offset)
{
    return index < image->nsegments ? image->segment[index]->vmaddr + (uint64_t)image->slide + offset : 0;
}

static int holds(const struct x64_image *image, uint64_t address) { return address >= image->start && address <= image->end - 8; }

static int rebase(struct x64_image *image)
{
    const uint8_t *p = linkedit(image, image->info->rebase_off), *end = p + image->info->rebase_size;
    uint64_t address = 0;
    if (!image->info->rebase_size || !image->slide) return 0;
    if (!p) return fail("%s: the fixups are missing", image->path);
    while (p < end) {
        uint8_t opcode = *p & REBASE_OPCODE_MASK, imm = *p & REBASE_IMMEDIATE_MASK;
        uint64_t count = 0, skip = 0;
        ++p;
        switch (opcode) {
        case REBASE_OPCODE_DONE: return 0;
        case REBASE_OPCODE_SET_TYPE_IMM: break;
        case REBASE_OPCODE_SET_SEGMENT_AND_OFFSET_ULEB: address = in_segment(image, imm, uleb(&p, end)); break;
        case REBASE_OPCODE_ADD_ADDR_ULEB: address += uleb(&p, end); break;
        case REBASE_OPCODE_ADD_ADDR_IMM_SCALED: address += imm * 8u; break;
        case REBASE_OPCODE_DO_REBASE_IMM_TIMES: count = imm; break;
        case REBASE_OPCODE_DO_REBASE_ULEB_TIMES: count = uleb(&p, end); break;
        case REBASE_OPCODE_DO_REBASE_ADD_ADDR_ULEB:
            count = 1;
            skip = uleb(&p, end);
            break;
        case REBASE_OPCODE_DO_REBASE_ULEB_TIMES_SKIPPING_ULEB:
            count = uleb(&p, end);
            skip = uleb(&p, end);
            break;
        default: return fail("%s: unknown rebase opcode %x", image->path, opcode);
        }
        for (; count; --count, address += 8 + skip) {
            if (!holds(image, address)) return fail("%s: a fixup outside the image", image->path);
            *(uint64_t *)address += (uint64_t)image->slide;
        }
    }
    return 0;
}

static int bind(struct x64_image *image, uint32_t offset, uint32_t size, int lazy, int weak_ones)
{
    const uint8_t *p = linkedit(image, offset), *end = p + size;
    int ordinal = 0, weak = 0;
    const char *name = NULL;
    int64_t addend = 0;
    uint64_t address = 0, value = 0;
    int known = 0;
    if (!size) return 0;
    if (!p) return fail("%s: the fixups are missing", image->path);
    while (p < end) {
        uint8_t opcode = *p & BIND_OPCODE_MASK, imm = *p & BIND_IMMEDIATE_MASK;
        uint64_t count = 0, skip = 0;
        ++p;
        switch (opcode) {
        case BIND_OPCODE_DONE:
            if (!lazy) return 0;
            break;
        case BIND_OPCODE_SET_DYLIB_ORDINAL_IMM: ordinal = imm, known = 0; break;
        case BIND_OPCODE_SET_DYLIB_ORDINAL_ULEB: ordinal = (int)uleb(&p, end), known = 0; break;
        case BIND_OPCODE_SET_DYLIB_SPECIAL_IMM: ordinal = imm ? (int8_t)(BIND_OPCODE_MASK | imm) : 0, known = 0; break;
        case BIND_OPCODE_SET_SYMBOL_TRAILING_FLAGS_IMM:
            name = (const char *)p;
            weak = (imm & BIND_SYMBOL_FLAGS_WEAK_IMPORT) != 0;
            p += strnlen(name, (size_t)(end - p)) + 1;
            known = 0;
            break;
        case BIND_OPCODE_SET_TYPE_IMM: break;
        case BIND_OPCODE_SET_ADDEND_SLEB: addend = sleb(&p, end); break;
        case BIND_OPCODE_SET_SEGMENT_AND_OFFSET_ULEB: address = in_segment(image, imm, uleb(&p, end)); break;
        case BIND_OPCODE_ADD_ADDR_ULEB: address += uleb(&p, end); break;
        case BIND_OPCODE_DO_BIND: count = 1; break;
        case BIND_OPCODE_DO_BIND_ADD_ADDR_ULEB:
            count = 1;
            skip = uleb(&p, end);
            break;
        case BIND_OPCODE_DO_BIND_ADD_ADDR_IMM_SCALED:
            count = 1;
            skip = imm * 8u;
            break;
        case BIND_OPCODE_DO_BIND_ULEB_TIMES_SKIPPING_ULEB:
            count = uleb(&p, end);
            skip = uleb(&p, end);
            break;
        default: return fail("%s: unknown bind opcode %x", image->path, opcode);
        }
        if (count && !known) {
            if (!name) return fail("%s: a fixup without a name", image->path);
            value = weak_ones ? coalesced(name) : resolve_or_miss(image, name, ordinal, weak);
            known = 1;
        }
        for (; count; --count, address += 8 + skip) {
            if (!holds(image, address)) return fail("%s: a fixup outside the image", image->path);
            if (value) *(uint64_t *)address = value + (uint64_t)addend;
            else if (!weak_ones) *(uint64_t *)address = 0;
        }
    }
    return 0;
}

static int chained(struct x64_image *image)
{
    const uint8_t *start = linkedit(image, image->fixups->dataoff);
    if (!image->fixups->datasize) return 0;
    if (!start) return fail("%s: the fixups are missing", image->path);
    const struct dyld_chained_fixups_header *header = (const void *)start;
    if (header->symbols_format) return fail("%s: compressed symbol names", image->path);
    const char *names = (const char *)start + header->symbols_offset;
    const uint8_t *import = start + header->imports_offset;
    uint64_t *targets = malloc(8 * (size_t)header->imports_count + 8);
    int failed = 0;
    for (uint32_t k = 0; k < header->imports_count; ++k) {
        int ordinal, weak;
        uint32_t name;
        int64_t addend = 0;
        if (header->imports_format == DYLD_CHAINED_IMPORT_ADDEND64) {
            const struct dyld_chained_import_addend64 *i = (const void *)(import + k * sizeof(*i));
            ordinal = (int16_t)i->lib_ordinal;
            weak = i->weak_import;
            name = i->name_offset;
            addend = (int64_t)i->addend;
        } else {
            const struct dyld_chained_import *i =
                (const void *)(import + k * (header->imports_format == DYLD_CHAINED_IMPORT_ADDEND ? sizeof(struct dyld_chained_import_addend) : sizeof(*i)));
            ordinal = i->lib_ordinal > 0xf0 ? (int8_t)i->lib_ordinal : (int)i->lib_ordinal;
            weak = i->weak_import;
            name = i->name_offset;
            if (header->imports_format == DYLD_CHAINED_IMPORT_ADDEND) addend = ((const struct dyld_chained_import_addend *)i)->addend;
        }
        targets[k] = resolve_or_miss(image, names + name, ordinal, weak);
        if (targets[k]) targets[k] += (uint64_t)addend;
    }
    const struct dyld_chained_starts_in_image *all = (const void *)(start + header->starts_offset);
    for (uint32_t k = 0; !failed && k < all->seg_count; ++k) {
        if (!all->seg_info_offset[k]) continue;
        const struct dyld_chained_starts_in_segment *s = (const void *)((const uint8_t *)all + all->seg_info_offset[k]);
        if (s->pointer_format != DYLD_CHAINED_PTR_64 && s->pointer_format != DYLD_CHAINED_PTR_64_OFFSET) {
            failed = fail("%s: fixups of the unknown kind %u", image->path, s->pointer_format);
            break;
        }
        uint64_t base = s->pointer_format == DYLD_CHAINED_PTR_64 ? (uint64_t)image->slide : (uint64_t)image->header;
        for (uint32_t page = 0; page < s->page_count; ++page) {
            uint16_t first = s->page_start[page];
            if (first == DYLD_CHAINED_PTR_START_NONE) continue;
            uint8_t *at = (uint8_t *)image->header + s->segment_offset + (uint64_t)page * s->page_size + first;
            for (;;) {
                uint64_t raw = *(uint64_t *)at;
                if (raw >> 63) {
                    uint32_t index = raw & 0xffffff;
                    if (index >= header->imports_count) {
                        failed = fail("%s: a fixup without a symbol", image->path);
                        break;
                    }
                    *(uint64_t *)at = targets[index] ? targets[index] + (raw >> 24 & 0xff) : 0;
                } else {
                    *(uint64_t *)at = ((raw & 0xfffffffff) + base) | (raw >> 36 & 0xff) << 56;
                }
                uint64_t next = raw >> 51 & 0xfff;
                if (!next) break;
                at += 4 * next;
            }
        }
    }
    free(targets);
    return failed;
}

static uint64_t classic_value(struct x64_image *image, uint32_t index)
{
    const struct nlist_64 *s = &image->symbols[index];
    const char *name = image->strings + s->n_un.n_strx;
    uint8_t type = s->n_type & N_TYPE;
    if (type == N_SECT) {
        uint64_t shared = s->n_desc & N_WEAK_DEF ? coalesced(name) : 0;
        return shared ? shared : s->n_value + (uint64_t)image->slide;
    }
    if (type == N_ABS) return s->n_value;
    int ordinal = GET_LIBRARY_ORDINAL(s->n_desc);
    ordinal = !(image->header->flags & MH_TWOLEVEL) || ordinal == DYNAMIC_LOOKUP_ORDINAL ? FLAT : ordinal == EXECUTABLE_ORDINAL ? PROGRAM : ordinal;
    return resolve_or_miss(image, name, ordinal, (s->n_desc & N_WEAK_REF) != 0);
}

static int classic(struct x64_image *image)
{
    const struct dysymtab_command *d = image->dysymtab;
    if (!d || !image->symbols) return 0;
    uint64_t base = image->start;
    for (unsigned k = 0; k < image->nsegments; ++k) {
        if (is_guard(image->segment[k]) || !(image->segment[k]->initprot & VM_PROT_WRITE)) continue;
        base = image->segment[k]->vmaddr + (uint64_t)image->slide;
        break;
    }
    const struct relocation_info *r = (const void *)linkedit(image, d->locreloff);
    for (uint32_t k = 0; r && image->slide && k < d->nlocrel; ++k) {
        uint64_t address = base + (uint64_t)(int64_t)r[k].r_address;
        if (!holds(image, address)) return fail("%s: a relocation outside the image", image->path);
        if (r[k].r_length == 3) *(uint64_t *)address += (uint64_t)image->slide;
    }
    const uint32_t *indirect = (const void *)linkedit(image, d->indirectsymoff);
    for (unsigned k = 0; indirect && k < image->nsegments; ++k) {
        const struct section_64 *s = (const void *)(image->segment[k] + 1);
        for (uint32_t n = 0; n < image->segment[k]->nsects; ++n) {
            uint32_t type = s[n].flags & SECTION_TYPE;
            if (type != S_NON_LAZY_SYMBOL_POINTERS && type != S_LAZY_SYMBOL_POINTERS) continue;
            for (uint32_t i = 0; i < s[n].size / 8 && s[n].reserved1 + i < d->nindirectsyms; ++i) {
                uint32_t index = indirect[s[n].reserved1 + i];
                uint64_t *at = (uint64_t *)(s[n].addr + (uint64_t)image->slide) + i;
                if (index & INDIRECT_SYMBOL_ABS) continue;
                if (index & INDIRECT_SYMBOL_LOCAL) {
                    if (image->slide && *at + (uint64_t)image->slide - image->start < image->end - image->start && !holds(image, *at)) *at += (uint64_t)image->slide;
                } else if (index < image->symtab->nsyms) {
                    *at = classic_value(image, index);
                }
            }
        }
    }
    r = (const void *)linkedit(image, d->extreloff);
    for (uint32_t k = 0; r && k < d->nextrel; ++k) {
        uint64_t address = base + (uint64_t)(int64_t)r[k].r_address;
        if (!holds(image, address) || r[k].r_symbolnum >= image->symtab->nsyms) return fail("%s: a relocation outside the image", image->path);
        if (r[k].r_length == 3 && r[k].r_type == X86_64_RELOC_UNSIGNED) *(uint64_t *)address += classic_value(image, r[k].r_symbolnum);
    }
    return 0;
}

static void thread_variables(struct x64_image *image)
{
    uint64_t start = UINT64_MAX, end = 0, filled = 0;
    for (unsigned k = 0; k < image->nsegments; ++k) {
        const struct section_64 *s = (const void *)(image->segment[k] + 1);
        for (uint32_t n = 0; n < image->segment[k]->nsects; ++n) {
            uint32_t type = s[n].flags & SECTION_TYPE;
            if (type != S_THREAD_LOCAL_REGULAR && type != S_THREAD_LOCAL_ZEROFILL) continue;
            if (s[n].addr < start) start = s[n].addr;
            if (s[n].addr + s[n].size > end) end = s[n].addr + s[n].size;
            if (type == S_THREAD_LOCAL_REGULAR && s[n].addr + s[n].size > filled) filled = s[n].addr + s[n].size;
        }
    }
    for (unsigned k = 0; k < image->nsegments; ++k) {
        const struct section_64 *s = (const void *)(image->segment[k] + 1);
        for (uint32_t n = 0; n < image->segment[k]->nsects; ++n) {
            if ((s[n].flags & SECTION_TYPE) != S_THREAD_LOCAL_VARIABLES) continue;
            if (!image->has_threads) {
                image->has_threads = 1;
                pthread_key_create(&image->thread_key, free);
                if (end) {
                    image->thread_start = start + (uint64_t)image->slide;
                    image->thread_size = end - start;
                    image->thread_filled = filled > start ? filled - start : 0;
                }
            }
            uint64_t *variable = (uint64_t *)(s[n].addr + (uint64_t)image->slide);
            for (uint64_t i = 0; i < s[n].size / 24; ++i, variable += 3) {
                variable[0] = (uint64_t)x64_thread_variable;
                variable[1] = (uint64_t)image;
            }
        }
    }
}

static void old_linker(const struct x64_image *image)
{
    const struct section_64 *s = x64_section(image, "__DATA", "__dyld");
    if (s && s->size >= 16) ((uint64_t *)(s->addr + (uint64_t)image->slide))[1] = x64_replaced("__dyld_func_lookup");
}

/* Where libraries are */

static int has_runtime(char folder[PATH_MAX], const char *base, const char *place)
{
    char library[PATH_MAX];
    snprintf(folder, PATH_MAX, "%s/%s", base, place);
    snprintf(library, sizeof(library), "%s/libx64system.dylib", folder);
    return !access(library, F_OK);
}

static const char *runtime_folder(void)
{
    static char folder[PATH_MAX];
    if (folder[0]) return folder;
    char path[PATH_MAX], real[PATH_MAX];
    uint32_t size = sizeof(path);
    const char *set = getenv("S32_X64_RUNTIME");
    if (set) {
        snprintf(folder, sizeof(folder), "%s", set);
        return folder;
    }
    if (_NSGetExecutablePath(path, &size) || !realpath(path, real)) return "";
    *strrchr(real, '/') = '\0';
    static const char *const places[] = {"../SharedSupport/32Silicon/Runtime", "32Silicon/Runtime", "Runtime", "x86_64", "../runtime/x86_64", "../Frameworks/x86_64"};
    for (unsigned k = 0; k < sizeof(places) / sizeof(places[0]); ++k) {
        if (has_runtime(folder, real, places[k])) return folder;
    }
    for (char *slash; (slash = strrchr(real, '/')) && slash > real;) { // a helper uses the one of the app it is in
        *slash = '\0';
        if (has_runtime(folder, real, "SharedSupport/32Silicon/Runtime")) return folder;
    }
    return folder;
}

int x64_is_system(const char *path) { return !strncmp(path, "/usr/lib/", 9) || !strncmp(path, "/System/Library/", 16); }

static char *folder_of(const char *path)
{
    const char *slash = strrchr(path, '/');
    return slash ? strndup(path, (size_t)(slash - path)) : strdup(".");
}

static char *usable(char *path)
{
    if (x64_has_code(path)) return path;
    free(path);
    return NULL;
}

static char *expand(const char *name, struct x64_image *loader)
{
    char *path = NULL;
    size_t length = strcspn(name, "/");
    if ((length == 16 && !strncmp(name, "@executable_path", 16)) || (length == 12 && !strncmp(name, "@loader_path", 12))) {
        struct x64_image *from = name[1] == 'e' || !loader ? x64_program : loader;
        char *folder = folder_of(from ? from->path : loader ? loader->path : "./");
        asprintf(&path, "%s%s", folder, name + length);
        free(folder);
    } else {
        path = strdup(name);
    }
    return path;
}

static char *in_folders(const char *variable, const char *fallback, const char *rest)
{
    const char *folders = getenv(variable);
    if (!folders) folders = fallback;
    while (folders && *folders) {
        size_t length = strcspn(folders, ":");
        char *path;
        asprintf(&path, "%.*s/%s", (int)length, folders, rest);
        if (length && (path = usable(path))) return path;
        folders += length + (folders[length] == ':');
    }
    return NULL;
}

/* the part from NAME.framework/ on */
static const char *framework_part(const char *name)
{
    const char *found = strstr(name, ".framework/");
    while (found && found > name && found[-1] != '/') --found;
    return found;
}

/* The file for a library's name: NULL for the system's and for what is not there. */
static char *locate(const char *name, struct x64_image *loader)
{
    const char *leaf = strrchr(name, '/'), *framework = framework_part(name);
    char *path = framework ? in_folders("DYLD_FRAMEWORK_PATH", NULL, framework) : NULL;
    leaf = leaf ? leaf + 1 : name;
    if (!path) path = in_folders("DYLD_LIBRARY_PATH", NULL, leaf);
    if (path) return path;
    if (x64_is_system(name)) {
        asprintf(&path, "%s/%s", runtime_folder(), leaf);
        return usable(path);
    }
    if (!strncmp(name, "@rpath/", 7)) {
        for (struct x64_image *from = loader ? loader : x64_program; from; from = from->loader) {
            for (unsigned k = 0; k < from->nrpaths; ++k) {
                char *folder = expand(from->rpath[k], from);
                asprintf(&path, "%s%s%s", folder, folder[strlen(folder) - 1] == '/' ? "" : "/", name + 7);
                free(folder);
                if ((path = usable(path))) return path;
            }
        }
        if (x64_program) {
            for (unsigned k = 0; k < x64_program->nrpaths; ++k) {
                char *folder = expand(x64_program->rpath[k], x64_program);
                asprintf(&path, "%s/%s", folder, name + 7);
                free(folder);
                if ((path = usable(path))) return path;
            }
        }
        name += 7;
    } else if ((path = usable(expand(name, loader)))) {
        return path;
    }
    if (framework && (path = in_folders("DYLD_FALLBACK_FRAMEWORK_PATH", "/Library/Frameworks", framework))) return path;
    if (!framework) return in_folders("DYLD_FALLBACK_LIBRARY_PATH", "/usr/local/lib", leaf);
    return NULL;
}

/* A library of the system by the name that a program knows it by. */
static void *open_system(const char *name)
{
    void *system = dlopen(name, RTLD_LAZY | RTLD_GLOBAL);
    const char *leaf = strrchr(name, '/'), *framework = framework_part(name);
    char path[PATH_MAX];
    leaf = leaf ? leaf + 1 : name;
    if (!system && !strncmp(name, "@rpath/libswift", 15)) {
        snprintf(path, sizeof(path), "/usr/lib/swift/%s", leaf);
        system = dlopen(path, RTLD_LAZY | RTLD_GLOBAL);
    }
    if (!system && framework) {
        snprintf(path, sizeof(path), "/System/Library/Frameworks/%.*s/%s", (int)(strstr(framework, ".framework/") - framework) + 10, framework, leaf);
        system = dlopen(path, RTLD_LAZY | RTLD_GLOBAL);
    }
    return system;
}

/* Loading */

static struct x64_image *find_loaded(const char *path)
{
    struct stat st;
    int there = !stat(path, &st);
    for (struct x64_image *image = x64_images; image; image = image->next)
        if (!strcmp(image->path, path) || (there && image->device == (uint64_t)st.st_dev && image->inode == st.st_ino)) return image;
    return NULL;
}

static struct x64_image *find_by_name(const char *name)
{
    for (struct x64_image *image = x64_images; image; image = image->next)
        if (image->install_name && !strcmp(image->install_name, name)) return image;
    return NULL;
}

static struct x64_image *open_image(const char *path, struct x64_image *loader);

struct x64_image *x64_open_library(const char *name, struct x64_image *loader, void **system)
{
    *system = NULL;
    struct x64_image *image = find_by_name(name);
    if (image) return image;
    char *path = locate(name, loader);
    if (path) {
        image = open_image(path, loader);
        free(path);
        return image;
    }
    *system = open_system(name);
    if (!*system) fail("Library not loaded: %s\n  Referenced from: %s\n  Reason: image not found", name, loader ? loader->path : "");
    return NULL;
}

static int open_libraries(struct x64_image *image)
{
    for (unsigned k = 0; k < image->nlibraries; ++k) {
        struct x64_library *l = &image->library[k];
        l->image = x64_open_library(l->name, image, &l->system);
        if (l->image || l->system || l->weak || x64_looked_up) continue;
        if (!x64_is_system(l->name)) return -1;
        s32_warn("%s is not in this macOS any more", l->name);
    }
    return 0;
}

static void give_up(struct x64_image *before) /* everything behind it is taken out again */
{
    struct x64_image **link = before ? &before->next : &x64_images;
    for (struct x64_image *image = *link, *next; image; image = next) {
        next = image->next;
        mach_vm_address_t start = image->start & ~(uint64_t)(PAGE - 1);
        if (image->bound) announce_code(image, 0);
        if (image->end) mach_vm_deallocate(mach_task_self(), start, ((image->end + PAGE - 1) & ~(uint64_t)(PAGE - 1)) - start);
        free(image->path);
        free(image->function_starts);
        free(image);
    }
    *link = NULL;
}

static struct x64_image *open_image(const char *path, struct x64_image *loader)
{
    struct x64_image *image = find_loaded(path);
    if (image) return image;
    uint64_t offset, size;
    struct stat st;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        fail("%s: %s", path, strerror(errno));
        return NULL;
    }
    if (!find_slice(fd, &offset, &size)) {
        close(fd);
        fail("%s: no code for 64-bit Intel", path);
        return NULL;
    }
    image = calloc(1, sizeof(*image));
    char real[PATH_MAX];
    image->path = strdup(realpath(path, real) ? real : path);
    image->loader = loader;
    fstat(fd, &st);
    image->device = (uint64_t)st.st_dev;
    image->inode = st.st_ino;
    struct x64_image **link = &x64_images;
    while (*link) link = &(*link)->next;
    *link = image;
    int failed = map(image, fd, offset, size);
    close(fd);
    if (failed) return NULL;
    if (image->symtab) {
        image->symbols = (const void *)linkedit(image, image->symtab->symoff);
        image->strings = (const char *)linkedit(image, image->symtab->stroff);
        if (!image->strings) image->symbols = NULL;
    }
    s32_debug("%s at 0x%llx", image->path, image->start);
    if (!x64_program && image->header->filetype == MH_EXECUTE) {
        x64_program = image;
        if (x64_shown_path) {
            free(image->path);
            image->path = strdup(x64_shown_path);
        }
    }
    return open_libraries(image) ? NULL : image;
}

static int fix(struct x64_image *image)
{
    if (image->fixups) return chained(image);
    if (!image->info) return classic(image);
    return rebase(image) || bind(image, image->info->bind_off, image->info->bind_size, 0, 0) ||
           bind(image, image->info->lazy_bind_off, image->info->lazy_bind_size, 1, 0);
}

static void objc(struct x64_image *image)
{
    if (image->objc) return;
    image->objc = 1;
    for (unsigned k = 0; k < image->nlibraries; ++k)
        if (image->library[k].image) objc(image->library[k].image);
    x64_objc_image(image->header, image->slide);
}

struct x64_image *x64_load(const char *name, struct x64_image *loader, void **system)
{
    x64_loader_lock(1);
    ++loading;
    struct x64_image *last = x64_images;
    while (last && last->next) last = last->next;
    struct x64_image *image = system ? x64_open_library(name, loader, system) : open_image(name, loader);
    int failed = !image && !(system && *system);
    for (struct x64_image *new = x64_images; !failed && new; new = new->next) {
        if (new->bound) continue;
        new->bound = 1;
        thread_variables(new);
        old_linker(new);
        failed = fix(new);
        if (!failed && new->info) failed = bind(new, new->info->weak_bind_off, new->info->weak_bind_size, 0, 1);
        x64_swift_image(new);
        if (new->remaps) x64_double_buffers(new);
        announce_code(new, 1); /* a resolver of one image may be needed for the next */
    }
    if (failed) {
        give_up(last);
        image = NULL;
    }
    struct x64_image *first = last ? last->next : x64_images;
    for (struct x64_image *new = first; new; new = new->next) protect(new);
    if (image) objc(image);
    for (struct x64_image *new = first; new; new = new->next) {
        if (new != x64_program) x64_bundle_of(new->path);
        if (x64_image_added) x64_image_added(new);
    }
    --loading;
    x64_loader_lock(0);
    return image;
}

struct x64_image *x64_loaded(const char *name, struct x64_image *loader, int *there)
{
    x64_loader_lock(1);
    struct x64_image *image = find_by_name(name);
    char *path = image ? NULL : locate(name, loader);
    if (path) image = find_loaded(path);
    *there = image || path;
    free(path);
    x64_loader_lock(0);
    return image;
}

static void run_initialisers(struct x64_image *image)
{
    struct {
        const void *header;
        int *argc;
        char ***argv, ***envp, **name;
    } variables = {image->header, _NSGetArgc(), _NSGetArgv(), _NSGetEnviron(), _NSGetProgname()};
    static const char *apple[] = {"", NULL};
    const uint64_t arguments[] = {(uint64_t)*_NSGetArgc(), (uint64_t)*_NSGetArgv(), (uint64_t)*_NSGetEnviron(), (uint64_t)apple, (uint64_t)&variables};
    const uint8_t *p = (const uint8_t *)(image->header + 1);
    for (uint32_t k = 0; k < image->header->ncmds; ++k, p += ((const struct load_command *)p)->cmdsize) {
        const struct routines_command_64 *r = (const void *)p;
        if (r->cmd == LC_ROUTINES_64) x64_call(r->init_address + (uint64_t)image->slide, 5, arguments);
    }
    for (unsigned k = 0; k < image->nsegments; ++k) {
        const struct section_64 *s = (const void *)(image->segment[k] + 1);
        for (uint32_t n = 0; n < image->segment[k]->nsects; ++n) {
            uint64_t start = s[n].addr + (uint64_t)image->slide;
            uint32_t type = s[n].flags & SECTION_TYPE;
            if (type == S_MOD_INIT_FUNC_POINTERS)
                for (uint64_t i = 0; i < s[n].size / 8; ++i) x64_call(((const uint64_t *)start)[i], 5, arguments);
            else if (type == S_INIT_FUNC_OFFSETS)
                for (uint64_t i = 0; i < s[n].size / 4; ++i) x64_call((uint64_t)image->header + ((const uint32_t *)start)[i], 5, arguments);
        }
    }
}

void x64_initialise(struct x64_image *image)
{
    if (image->initialised) return;
    image->initialised = 1;
    for (unsigned k = 0; k < 3; ++k)
        if (supports[k]) x64_initialise(supports[k]);
    for (unsigned k = 0; k < image->nlibraries; ++k)
        if (image->library[k].image && !image->library[k].upward) x64_initialise(image->library[k].image);
    for (unsigned k = 0; k < image->nlibraries; ++k)
        if (image->library[k].image) x64_initialise(image->library[k].image);
    x64_objc_load(image->header);
    run_initialisers(image);
}

/* the last ones first, like exit */
static void run_terminators(void)
{
    unsigned count = 0;
    for (struct x64_image *image = x64_images; image; image = image->next) ++count;
    while (count--) {
        struct x64_image *image = x64_images;
        for (unsigned k = 0; k < count; ++k) image = image->next;
        for (unsigned k = 0; image->initialised && k < image->nsegments; ++k) {
            const struct section_64 *s = (const void *)(image->segment[k] + 1);
            for (uint32_t n = 0; n < image->segment[k]->nsects; ++n) {
                if ((s[n].flags & SECTION_TYPE) != S_MOD_TERM_FUNC_POINTERS) continue;
                for (uint64_t i = s[n].size / 8; i--;) x64_call(((const uint64_t *)(s[n].addr + (uint64_t)image->slide))[i], 0, NULL);
            }
        }
    }
}

const char *x64_image_path(const void *header)
{
    for (struct x64_image *image = x64_images; image; image = image->next)
        if (image->header == header) return image->path;
    return NULL;
}

const char *x64_symbol_at(uint64_t address, uint64_t *start, struct x64_image **found)
{
    struct x64_image *image = x64_image_at(address);
    const struct nlist_64 *best = NULL;
    if (found) *found = image;
    for (uint32_t k = 0; image && image->symbols && k < image->symtab->nsyms; ++k) {
        const struct nlist_64 *s = &image->symbols[k];
        if (s->n_type & N_STAB || (s->n_type & N_TYPE) != N_SECT || s->n_value + (uint64_t)image->slide > address) continue;
        if (!best || s->n_value > best->n_value) best = s;
    }
    if (!best) return NULL;
    if (start) *start = best->n_value + (uint64_t)image->slide;
    return image->strings + best->n_un.n_strx;
}

/* The stack as the kernel makes it: the count, the arguments, the environment and what the kernel adds. */
static uint64_t first_stack(struct x64_cpu *c, int argc, char **argv, char **envp)
{
    size_t environment = 0;
    while (envp[environment]) ++environment;
    size_t words = 1 + (size_t)argc + 1 + environment + 1 + 2;
    uint64_t *at = (uint64_t *)((c->r[X_RSP] - 8 * words) & ~(uint64_t)15), *p = at;
    *p++ = (uint64_t)argc;
    for (int k = 0; k <= argc; ++k) *p++ = (uint64_t)argv[k];
    for (size_t k = 0; k <= environment; ++k) *p++ = (uint64_t)envp[k];
    *p++ = (uint64_t)x64_program->path;
    *p = 0;
    return (uint64_t)at;
}

void x64_start_engine(void)
{
    x64_call_start();
    x64_signals_start();
    x64_replace(x64_functions);
    x64_replace(x64_objc_functions);
    x64_replace(x64_bundle_functions);
    x64_replace(x64_child_functions);
    x64_replace(x64_module_functions);
    x64_replace(x64_swift_functions);
    x64_bundles_start();
}

int x64_check(const char *path)
{
    unsigned count = 0;
    x64_start_engine();
    checking = 1;
    if (!x64_load(path, NULL, NULL)) {
        printf("%s\n", x64_load_error);
        return 1;
    }
    for (struct x64_image *image = x64_images; image; image = image->next) ++count;
    printf("%u images, %u missing\n", count, missing);
    return missing != 0;
}

int x64_main(const char *path, int argc, char **argv, char **envp)
{
    x64_start_engine();
    if (!x64_load(path, NULL, NULL)) {
        s32_error("%s", x64_load_error);
        return 66;
    }
    *_NSGetArgc() = argc;
    *_NSGetArgv() = argv;
    const char *name = argc ? argv[0] : path, *slash = strrchr(name, '/');
    setprogname(slash ? slash + 1 : name);
    atexit(run_terminators);
    x64_initialise(x64_program);
    struct x64_cpu *c = x64_this_thread();
    if (x64_program->entry) {
        c->r[X_RSP] = first_stack(c, argc, argv, envp);
        c->rip = x64_program->entry + (uint64_t)x64_program->slide;
        x64_run(c);
        return 0;
    }
    const uint64_t arguments[] = {(uint64_t)argc, (uint64_t)argv, (uint64_t)envp, (uint64_t)&(const char *[]){x64_program->path, NULL}};
    exit((int)x64_call((uint64_t)x64_program->header + x64_program->entry_offset, 4, arguments));
}
