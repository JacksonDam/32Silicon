#include "call.h"
#include "load.h"
#include "../log.h"

#include <crt_externs.h>
#include <dlfcn.h>
#include <errno.h>
#include <fenv.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <mach-o/getsect.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/sysctl.h>
#include <sys/utsname.h>
#include <unistd.h>

enum { PAGE = 0x4000, INTEL_PAGE = 0x1000 };

static uint64_t argument(const struct x64_cpu *c, unsigned n)
{
    static const uint8_t order[] = {X_RDI, X_RSI, X_RDX, X_RCX, X_R8, X_R9};
    return n < 6 ? c->r[order[n]] : ((const uint64_t *)c->r[X_RSP])[n - 5];
}

static int give(struct x64_cpu *c, uint64_t value)
{
    c->r[X_RAX] = value;
    return 0;
}

static uint64_t caller(const struct x64_cpu *c) { return *(const uint64_t *)c->r[X_RSP]; }

/* setjmp: the start of the buffer is laid out as Libc does it for Intel */

struct place {
    uint64_t rbx, rbp, rsp, r12, r13, r14, r15, rip, flags;
    uint32_t mxcsr, control;
    uint32_t mask, mask_saved;
    uint64_t serial;
    struct x64_frame *frame;
};

static int set_place(struct x64_cpu *c, int save_mask)
{
    struct place *p = (struct place *)c->r[X_RDI];
    struct x64_thread *t = X64_THREAD(c);
    sigset_t mask = 0;
    if (save_mask) pthread_sigmask(SIG_SETMASK, NULL, &mask);
    *p = (struct place){c->r[X_RBX], c->r[X_RBP], c->r[X_RSP] + 8, c->r[X_R12], c->r[X_R13], c->r[X_R14], c->r[X_R15], caller(c), c->flags,
                        c->mxcsr, 0x37f, mask, (uint32_t)save_mask, t->frame ? t->frame->serial : 0, t->frame};
    return give(c, 0);
}

static int go_to_place(struct x64_cpu *c, int restore_mask)
{
    const struct place p = *(const struct place *)c->r[X_RDI];
    struct x64_thread *t = X64_THREAD(c);
    uint32_t value = (uint32_t)c->r[X_RSI];
    if (restore_mask && p.mask_saved) pthread_sigmask(SIG_SETMASK, &p.mask, NULL);
    c->r[X_RAX] = value ? value : 1;
    c->r[X_RBX] = p.rbx;
    c->r[X_RBP] = p.rbp;
    c->r[X_RSP] = p.rsp;
    c->r[X_R12] = p.r12;
    c->r[X_R13] = p.r13;
    c->r[X_R14] = p.r14;
    c->r[X_R15] = p.r15;
    c->rip = p.rip;
    c->mxcsr = p.mxcsr;
    struct x64_frame *f = t->frame;
    while (f && (f != p.frame || f->serial != p.serial)) f = f->outer;
    if (f && f != t->frame) {
        t->frame = f;
        t->in_system = 0;
        c->depth = f->depth;
        x64_resume_at(c, f->rsp);
    }
    return 1;
}

static int do_setjmp(struct x64_cpu *c) { return set_place(c, 1); }
static int do_setjmp_bare(struct x64_cpu *c) { return set_place(c, 0); }
static int do_sigsetjmp(struct x64_cpu *c) { return set_place(c, c->r[X_RSI] & 0xffffffff ? 1 : 0); }
static int do_longjmp(struct x64_cpu *c) { return go_to_place(c, 1); }
static int do_longjmp_bare(struct x64_cpu *c) { return go_to_place(c, 0); }

/* Variables of each thread: every register but rax and rdi must stay as it is */

int x64_thread_variable(struct x64_cpu *c)
{
    const uint64_t *variable = (const uint64_t *)c->r[X_RDI];
    struct x64_image *image = (struct x64_image *)variable[1];
    uint8_t *block = pthread_getspecific(image->thread_key);
    if (!block) {
        block = aligned_alloc(64, (image->thread_size + 63) & ~(uint64_t)63);
        memset(block, 0, image->thread_size);
        memcpy(block, (const void *)image->thread_start, image->thread_filled);
        pthread_setspecific(image->thread_key, block);
    }
    return give(c, (uint64_t)block + variable[2]);
}

int x64_thread_place(uint64_t at, unsigned long *key, uint64_t *offset)
{
    const struct x64_image *image = x64_image_at(at);
    for (unsigned k = 0; image && k < image->nsegments; ++k) {
        const struct section_64 *s = (const void *)(image->segment[k] + 1);
        for (uint32_t n = 0; n < image->segment[k]->nsects; ++n) {
            uint64_t from = at - (uint64_t)image->slide - s[n].addr;
            if ((s[n].flags & SECTION_TYPE) != S_THREAD_LOCAL_VARIABLES || from >= s[n].size || from % 24) continue;
            const uint64_t *variable = (const uint64_t *)at;
            if (variable[0] != (uint64_t)x64_thread_variable || variable[1] != (uint64_t)image) return 0;
            *key = image->thread_key;
            *offset = variable[2];
            return 1;
        }
    }
    return 0;
}

static int do_nothing(struct x64_cpu *c) { return 0; }

/* The dynamic linker */

static void set_dl_error(struct x64_cpu *c, const char *text)
{
    free(X64_THREAD(c)->dl_error);
    X64_THREAD(c)->dl_error = strdup(text);
}

static uint64_t is_image(uint64_t handle)
{
    for (struct x64_image *image = x64_images; image; image = image->next)
        if ((uint64_t)image == handle) return 1;
    return 0;
}

static int do_dlopen(struct x64_cpu *c)
{
    const char *name = (const char *)argument(c, 0);
    int mode = (int)argument(c, 1);
    struct x64_image *from = x64_image_at(caller(c)), *image = NULL;
    void *system = NULL;
    if (!name) return give(c, (uint64_t)x64_program);
    x64_loader_lock(1);
    if (mode & RTLD_NOLOAD) {
        int there;
        image = x64_loaded(name, from, &there);
        if (!there) system = dlopen(name, mode);
    } else {
        image = x64_load(name, from, &system);
    }
    if (image) {
        ++image->users;
        x64_initialise(image);
    } else if (!system) {
        char text[1200];
        snprintf(text, sizeof(text), "dlopen(%s, 0x%04x): %s", name, mode, x64_load_error);
        set_dl_error(c, text);
    }
    x64_loader_lock(0);
    return give(c, image ? (uint64_t)image : (uint64_t)system);
}

static int do_dlsym(struct x64_cpu *c)
{
    int64_t handle = (int64_t)argument(c, 0);
    const char *plain = (const char *)argument(c, 1);
    char name[2048], text[2200];
    snprintf(name, sizeof(name), "_%s", plain);
    uint64_t found = 0;
    x64_loader_lock(1);
    if (is_image((uint64_t)handle) && handle != (int64_t)x64_program) {
        found = x64_export_linked((struct x64_image *)handle, name);
    } else if (handle == (int64_t)RTLD_DEFAULT || handle == (int64_t)x64_program || !handle) {
        found = x64_symbol(name, NULL);
    } else if (handle == (int64_t)RTLD_MAIN_ONLY) {
        found = x64_export(x64_program, name);
    } else if (handle == (int64_t)RTLD_SELF || handle == (int64_t)RTLD_NEXT) {
        struct x64_image *image = x64_image_at(caller(c));
        if (image && handle == (int64_t)RTLD_NEXT) image = image->next;
        for (; image && !found; image = image->next) found = x64_export(image, name);
        if (!found) found = x64_system_symbol(NULL, name);
    } else {
        found = x64_replaced(name);
        if (!found) found = x64_replaced_data(name);
        if (!found && dlsym((void *)handle, plain)) found = x64_system_symbol((void *)handle, name);
    }
    x64_loader_lock(0);
    if (!found) {
        snprintf(text, sizeof(text), "dlsym(0x%llx, %s): symbol not found", (unsigned long long)handle, plain);
        set_dl_error(c, text);
    }
    return give(c, found);
}

static int do_dlerror(struct x64_cpu *c)
{
    struct x64_thread *t = X64_THREAD(c);
    free(t->dl_error_given);
    t->dl_error_given = t->dl_error;
    t->dl_error = NULL;
    return give(c, (uint64_t)t->dl_error_given);
}

static int do_dlclose(struct x64_cpu *c)
{
    uint64_t handle = argument(c, 0);
    if (is_image(handle)) {
        struct x64_image *image = (struct x64_image *)handle;
        if (image->users) --image->users; /* libraries stay */
        return give(c, 0);
    }
    return give(c, (uint64_t)dlclose((void *)handle));
}

static int do_dladdr(struct x64_cpu *c)
{
    uint64_t address = argument(c, 0), start = 0;
    Dl_info *info = (Dl_info *)argument(c, 1);
    struct x64_image *image;
    const char *name = x64_symbol_at(address, &start, &image);
    if (!image) {
        uint64_t target = x64_entry_target((void *)address);
        if (target && (name = x64_symbol_at(target, &start, &image), image)) start = address;
    }
    if (!image) return give(c, (uint64_t)dladdr((void *)address, info));
    *info = (Dl_info){image->path, (void *)image->header, name ? name + (name[0] == '_') : NULL, (void *)start};
    return give(c, 1);
}

static int do_dlopen_preflight(struct x64_cpu *c)
{
    int there;
    x64_loaded((const char *)argument(c, 0), x64_image_at(caller(c)), &there);
    return give(c, there || dlopen_preflight((const char *)argument(c, 0)));
}

/* The program's images come first, then those of the system without this runtime itself. */
static struct x64_image *image_number(uint32_t n)
{
    struct x64_image *image = x64_images;
    while (image && n--) image = image->next;
    return image;
}

static uint32_t image_count(void)
{
    uint32_t n = 0;
    for (struct x64_image *image = x64_images; image; image = image->next) ++n;
    return n;
}

static int do_image_count(struct x64_cpu *c) { return give(c, image_count() + _dyld_image_count() - 1); }

static int do_image_header(struct x64_cpu *c)
{
    uint32_t n = (uint32_t)argument(c, 0), count = image_count();
    return give(c, n < count ? (uint64_t)image_number(n)->header : (uint64_t)_dyld_get_image_header(n - count + 1));
}

static int do_image_slide(struct x64_cpu *c)
{
    uint32_t n = (uint32_t)argument(c, 0), count = image_count();
    return give(c, n < count ? (uint64_t)image_number(n)->slide : (uint64_t)_dyld_get_image_vmaddr_slide(n - count + 1));
}

static int do_image_name(struct x64_cpu *c)
{
    uint32_t n = (uint32_t)argument(c, 0), count = image_count();
    return give(c, n < count ? (uint64_t)image_number(n)->path : (uint64_t)_dyld_get_image_name(n - count + 1));
}

static uint64_t added[64];
static unsigned added_count;

static void image_added(struct x64_image *image)
{
    for (unsigned k = 0; k < added_count; ++k) x64_call(added[k], 2, (const uint64_t[]){(uint64_t)image->header, (uint64_t)image->slide});
}

static int do_register_added(struct x64_cpu *c)
{
    uint64_t function = argument(c, 0);
    x64_loader_lock(1);
    for (struct x64_image *image = x64_images; image; image = image->next)
        if (image->bound) x64_call(function, 2, (const uint64_t[]){(uint64_t)image->header, (uint64_t)image->slide});
    for (uint32_t k = 1; k < _dyld_image_count(); ++k)
        x64_call(function, 2, (const uint64_t[]){(uint64_t)_dyld_get_image_header(k), (uint64_t)_dyld_get_image_vmaddr_slide(k)});
    if (added_count < 64) added[added_count++] = function;
    x64_image_added = image_added;
    x64_loader_lock(0);
    return 0;
}

struct unwind_sections {
    const void *header, *dwarf;
    uint64_t dwarf_size;
    const void *compact;
    uint64_t compact_size;
};

static int do_find_unwind(struct x64_cpu *c)
{
    struct x64_image *image = x64_image_at(argument(c, 0));
    struct unwind_sections *out = (struct unwind_sections *)argument(c, 1);
    if (!image) return give(c, 0);
    const struct section_64 *dwarf = x64_section(image, "__TEXT", "__eh_frame"), *compact = x64_section(image, "__TEXT", "__unwind_info");
    *out = (struct unwind_sections){image->header, dwarf ? (const void *)(dwarf->addr + (uint64_t)image->slide) : NULL, dwarf ? dwarf->size : 0,
                                    compact ? (const void *)(compact->addr + (uint64_t)image->slide) : NULL, compact ? compact->size : 0};
    return give(c, 1);
}

static int do_executable_path(struct x64_cpu *c)
{
    char *buffer = (char *)argument(c, 0);
    uint32_t *size = (uint32_t *)argument(c, 1), length = (uint32_t)strlen(x64_program->path) + 1;
    if (*size < length) {
        *size = length;
        return give(c, (uint64_t)-1);
    }
    memcpy(buffer, x64_program->path, length);
    return give(c, 0);
}

/* how programs for 10.4 reach the dynamic linker */
static int do_func_lookup(struct x64_cpu *c)
{
    uint64_t found = x64_symbol((const char *)argument(c, 0), NULL);
    *(uint64_t *)argument(c, 1) = found ? found : (uint64_t)do_nothing;
    return give(c, 1);
}

static int do_program_header(struct x64_cpu *c) { return give(c, (uint64_t)x64_program->header); }

static int do_header_containing(struct x64_cpu *c)
{
    struct x64_image *image = x64_image_at(argument(c, 0));
    Dl_info info;
    return give(c, image ? (uint64_t)image->header : dladdr((void *)argument(c, 0), &info) ? (uint64_t)info.dli_fbase : 0);
}

static int do_path_containing(struct x64_cpu *c)
{
    struct x64_image *image = x64_image_at(argument(c, 0));
    Dl_info info;
    return give(c, image ? (uint64_t)image->path : dladdr((void *)argument(c, 0), &info) ? (uint64_t)info.dli_fname : 0);
}

static int do_section_by_name(struct x64_cpu *c) { return give(c, (uint64_t)x64_section(x64_program, (const char *)argument(c, 0), (const char *)argument(c, 1))); }

static int do_segment_by_name(struct x64_cpu *c)
{
    for (unsigned k = 0; k < x64_program->nsegments; ++k)
        if (!strncmp(x64_program->segment[k]->segname, (const char *)argument(c, 0), 16)) return give(c, (uint64_t)x64_program->segment[k]);
    return give(c, 0);
}

static int do_section_data(struct x64_cpu *c)
{
    const struct section_64 *s = x64_section(x64_program, (const char *)argument(c, 0), (const char *)argument(c, 1));
    *(unsigned long *)argument(c, 2) = s ? s->size : 0;
    return give(c, s ? s->addr : 0);
}

static int do_program_sdk(struct x64_cpu *c) { return give(c, x64_program->sdk); }
static int do_program_least(struct x64_cpu *c) { return give(c, x64_program->least); }

/* Threads */

static int do_stack_address(struct x64_cpu *c)
{
    uint64_t start, size;
    return give(c, x64_stack_of((pthread_t)argument(c, 0), &start, &size) ? start + size : (uint64_t)pthread_get_stackaddr_np((pthread_t)argument(c, 0)));
}

static int do_stack_size(struct x64_cpu *c)
{
    uint64_t start, size;
    return give(c, x64_stack_of((pthread_t)argument(c, 0), &start, &size) ? size : pthread_get_stacksize_np((pthread_t)argument(c, 0)));
}

static int do_fork(struct x64_cpu *c) { return give(c, (uint64_t)(int64_t)fork()); }

/* Memory. The program works with pages of 4 KB, macOS with 16 KB. */

static void note_code(uint64_t start, uint64_t size, int protection)
{
    x64_code(start, size, !(protection & PROT_EXEC) ? X64_NO_CODE : protection & PROT_WRITE ? X64_CODE_WRITABLE : X64_CODE);
}

static void note_new(uint64_t start, uint64_t size, int protection, int flags)
{
    x64_aliased(start, size, flags & MAP_SHARED);
    note_code(start, size, protection);
}

static int do_mmap(struct x64_cpu *c)
{
    uint64_t address = argument(c, 0), size = argument(c, 1), offset = argument(c, 5);
    int protection = (int)argument(c, 2), flags = (int)argument(c, 3), fd = (int)argument(c, 4);
    uint64_t skip = flags & MAP_ANON ? 0 : offset & (PAGE - 1);
    if (flags & MAP_SHARED) x64_shared();
    flags &= ~MAP_JIT;
    int native = protection & ~PROT_EXEC;
    if (protection & PROT_EXEC) native |= PROT_READ;
    if (!(flags & MAP_FIXED)) {
        uint8_t *at = mmap((void *)(address & ~(uint64_t)(PAGE - 1)), size + skip, native, flags, fd, (off_t)(offset - skip));
        if (at == MAP_FAILED) return give(c, (uint64_t)at);
        note_new((uint64_t)at + skip, size, protection, flags);
        return give(c, (uint64_t)at + skip);
    }
    if (!(address & (PAGE - 1)) && !skip && !((size + INTEL_PAGE - 1) & ~(uint64_t)(INTEL_PAGE - 1) & (PAGE - 1))) {
        void *at = mmap((void *)address, size, native, flags, fd, (off_t)offset);
        if (at != MAP_FAILED) note_new(address, size, protection, flags);
        return give(c, (uint64_t)at);
    }
    /* part of a page: what is around it stays, so the contents are copied */
    if (address & (INTEL_PAGE - 1) || (flags & MAP_SHARED && !(flags & MAP_ANON))) {
        errno = EINVAL;
        return give(c, (uint64_t)MAP_FAILED);
    }
    uint64_t start = address & ~(uint64_t)(PAGE - 1), end = (address + size + PAGE - 1) & ~(uint64_t)(PAGE - 1);
    for (uint64_t page = start; page < end; page += PAGE) {
        char there;
        if (mincore((void *)page, 1, &there) == 0 && mprotect((void *)page, PAGE, PROT_READ | PROT_WRITE) == 0) continue;
        if (mmap((void *)page, PAGE, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE | MAP_FIXED, -1, 0) == MAP_FAILED) return give(c, (uint64_t)MAP_FAILED);
    }
    memset((void *)address, 0, (size + INTEL_PAGE - 1) & ~(uint64_t)(INTEL_PAGE - 1));
    if (!(flags & MAP_ANON) && pread(fd, (void *)address, size, (off_t)offset) < 0) return give(c, (uint64_t)MAP_FAILED);
    note_code(address, size, protection);
    return give(c, address);
}

static int do_munmap(struct x64_cpu *c)
{
    uint64_t start = argument(c, 0), end = start + ((argument(c, 1) + INTEL_PAGE - 1) & ~(uint64_t)(INTEL_PAGE - 1));
    if (start & (INTEL_PAGE - 1) || !argument(c, 1)) {
        errno = EINVAL;
        return give(c, (uint64_t)-1);
    }
    x64_code(start, end - start, X64_NO_CODE);
    start = (start + PAGE - 1) & ~(uint64_t)(PAGE - 1);
    end &= ~(uint64_t)(PAGE - 1);
    return give(c, start < end ? (uint64_t)(int64_t)munmap((void *)start, end - start) : 0);
}

/* A page of macOS gets a protection when all of it is to have it, or more rights than before when only a part of it is. */
static int protect_pages(uint64_t start, uint64_t size, int protection)
{
    uint64_t end = (start + size + INTEL_PAGE - 1) & ~(uint64_t)(INTEL_PAGE - 1), first = (start + PAGE - 1) & ~(uint64_t)(PAGE - 1), last = end & ~(uint64_t)(PAGE - 1);
    int native = (protection & ~PROT_EXEC) | (protection & PROT_EXEC ? PROT_READ : 0), result = 0;
    if (start & (INTEL_PAGE - 1)) {
        errno = EINVAL;
        return -1;
    }
    if (first < last) result = mprotect((void *)first, last - first, native);
    if (!result && native & PROT_WRITE) {
        if (start < first) result = mprotect((void *)(first - PAGE), PAGE, PROT_READ | PROT_WRITE);
        if (end > last && last >= first) result |= mprotect((void *)last, PAGE, PROT_READ | PROT_WRITE);
    }
    if (!result) note_code(start, end - start, protection);
    return result;
}

static int do_mprotect(struct x64_cpu *c) { return give(c, (uint64_t)(int64_t)protect_pages(argument(c, 0), argument(c, 1), (int)argument(c, 2))); }

static int do_msync(struct x64_cpu *c)
{
    uint64_t start = argument(c, 0), in = start & (PAGE - 1);
    if (start & (INTEL_PAGE - 1)) in = 0;
    return give(c, (uint64_t)(int64_t)msync((void *)(start - in), argument(c, 1) + in, (int)argument(c, 2)));
}

/* macOS would give up all of a page of which the program gives up a part */
static int do_madvise(struct x64_cpu *c)
{
    uint64_t start = argument(c, 0), size = argument(c, 1);
    int advice = (int)argument(c, 2);
    if (advice == MADV_ZERO) {
        x64_kernel_writes(start, size);
        memset((void *)start, 0, size);
        return give(c, 0);
    }
    if (advice == MADV_FREE || (advice > MADV_FREE && advice != MADV_PAGEOUT)) {
        uint64_t end = (start + size) & ~(uint64_t)(PAGE - 1);
        start = (start + PAGE - 1) & ~(uint64_t)(PAGE - 1);
        if (start >= end) return give(c, 0);
        size = end - start;
    }
    return give(c, (uint64_t)(int64_t)madvise((void *)start, size, advice));
}

static int do_mincore(struct x64_cpu *c)
{
    uint64_t start = argument(c, 0) & ~(uint64_t)(INTEL_PAGE - 1), end = argument(c, 0) + argument(c, 1);
    char *there = (char *)argument(c, 2), page = 0;
    for (uint64_t at = start; at < end; at += INTEL_PAGE) {
        if ((at == start || !(at & (PAGE - 1))) && mincore((void *)(at & ~(uint64_t)(PAGE - 1)), 1, &page)) return give(c, (uint64_t)-1);
        there[(at - start) / INTEL_PAGE] = page;
    }
    return give(c, 0);
}

static int do_vm_protect(struct x64_cpu *c)
{
    if (argument(c, 0) != mach_task_self() || argument(c, 3) & 1)
        return give(c, (uint64_t)mach_vm_protect((mach_port_t)argument(c, 0), argument(c, 1), argument(c, 2), (boolean_t)argument(c, 3), (vm_prot_t)argument(c, 4) & ~VM_PROT_EXECUTE));
    uint64_t start = argument(c, 1) & ~(uint64_t)(INTEL_PAGE - 1);
    return give(c, protect_pages(start, argument(c, 1) + argument(c, 2) - start, (int)argument(c, 4) & 7) ? KERN_INVALID_ADDRESS : KERN_SUCCESS);
}

/* Other calls that change what is at an address */
static int do_vm_write(struct x64_cpu *c)
{
    uint64_t start = argument(c, 1), size = (mach_msg_type_number_t)argument(c, 3);
    x64_kernel_writes(start, size);
    kern_return_t result = mach_vm_write((mach_port_t)argument(c, 0), start, argument(c, 2), (mach_msg_type_number_t)size);
    if (!result && argument(c, 0) == mach_task_self()) x64_code_changed(start, size);
    return give(c, (uint64_t)result);
}

static int do_vm_copy(struct x64_cpu *c)
{
    x64_kernel_writes(argument(c, 3), argument(c, 2));
    kern_return_t result = mach_vm_copy((mach_port_t)argument(c, 0), argument(c, 1), argument(c, 2), argument(c, 3));
    if (!result && argument(c, 0) == mach_task_self()) x64_code_changed(argument(c, 3), argument(c, 2));
    return give(c, (uint64_t)result);
}

static int do_vm_deallocate(struct x64_cpu *c)
{
    if (argument(c, 0) == mach_task_self()) x64_code(argument(c, 1), argument(c, 2), X64_NO_CODE);
    return give(c, (uint64_t)mach_vm_deallocate((mach_port_t)argument(c, 0), argument(c, 1), argument(c, 2)));
}

/* The copy of code is code */
static int do_vm_remap(struct x64_cpu *c)
{
    const uint64_t *more = (const uint64_t *)(c->r[X_RSP] + 8);
    mach_vm_address_t *at = (mach_vm_address_t *)argument(c, 1);
    uint64_t size = argument(c, 2), from = more[0];
    int code = (mach_port_t)argument(c, 5) == mach_task_self() && x64_is_code(from);
    if (argument(c, 0) != argument(c, 5)) x64_shared();
    kern_return_t result = mach_vm_remap((mach_port_t)argument(c, 0), at, size, argument(c, 3), (int)argument(c, 4), (mach_port_t)argument(c, 5), from, (boolean_t)more[1],
                                         (vm_prot_t *)more[2], (vm_prot_t *)more[3], (vm_inherit_t)more[4]);
    if (!result && argument(c, 0) == mach_task_self()) {
        int alias = code && !more[1] && x64_may_change(from);
        if (alias) x64_aliased(from, size, 1);
        x64_aliased(*at, size, alias);
        x64_code(*at, size, code ? X64_CODE : X64_NO_CODE);
        if (code) *(vm_prot_t *)more[2] |= VM_PROT_EXECUTE;
        if (code) *(vm_prot_t *)more[3] |= VM_PROT_EXECUTE;
    }
    return give(c, (uint64_t)result);
}

/* Who asks for it here can live with any answer and gets the true one: a virtual machine that takes the access to a page away
   needs that. Memory allocators that are built for 4 KB ask sysconf and end the program when it says something else. */
static int do_page_size(struct x64_cpu *c) { return give(c, PAGE); }

static int do_sysconf(struct x64_cpu *c) { return give(c, (int)argument(c, 0) == _SC_PAGESIZE ? INTEL_PAGE : (uint64_t)sysconf((int)argument(c, 0))); }

static vm_size_t page_size = INTEL_PAGE, page_mask = INTEL_PAGE - 1;
static int page_shift = 12;

uint64_t x64_replaced_data(const char *name)
{
    static const struct {
        const char *name;
        const void *at;
    } list[] = {{"_vm_page_size", &page_size}, {"_vm_page_mask", &page_mask}, {"_vm_page_shift", &page_shift}};
    for (size_t k = 0; k < sizeof(list) / sizeof(list[0]); ++k)
        if (!strcmp(name, list[k].name)) return (uint64_t)list[k].at;
    return 0;
}

/* The processor */

static const struct {
    const char *name;
    int number;
    const char *text;
} answers[] = {
    {"hw.machine", 0, "x86_64"},
    {"hw.cputype", CPU_TYPE_X86, NULL},
    {"hw.cpusubtype", CPU_SUBTYPE_X86_64_H, NULL},
    {"hw.cpu64bit_capable", 1, NULL},
    {"hw.optional.arm64", 0, NULL},
    {"hw.optional.floatingpoint", 1, NULL},
    {"hw.optional.mmx", 1, NULL},
    {"hw.optional.sse", 1, NULL},
    {"hw.optional.sse2", 1, NULL},
    {"hw.optional.sse3", 1, NULL},
    {"hw.optional.supplementalsse3", 1, NULL},
    {"hw.optional.sse4_1", 1, NULL},
    {"hw.optional.sse4_2", 1, NULL},
    {"hw.optional.x86_64", 1, NULL},
    {"hw.optional.aes", 0, NULL},
    {"hw.optional.avx1_0", 0, NULL},
    {"hw.optional.avx2_0", 0, NULL},
    {"machdep.cpu.vendor", 0, "GenuineIntel"},
    {"machdep.cpu.brand_string", 0, "Intel(R) Core(TM)2 Duo CPU     T9600  @ 2.80GHz"},
    {"machdep.cpu.family", 6, NULL},
    {"machdep.cpu.features", 0, "FPU VME DE PSE TSC MSR PAE MCE CX8 APIC SEP MTRR PGE MCA CMOV PAT PSE36 CLFSH MMX FXSR SSE SSE2 SS HTT SSE3 SSSE3 CX16 SSE4.1 SSE4.2 POPCNT"},
};

static int answer(const void *value, size_t length, void *out, size_t *size)
{
    if (!size) return 0;
    if (out && *size < length) {
        memcpy(out, value, *size);
        errno = ENOMEM;
        return -1;
    }
    if (out) memcpy(out, value, length);
    *size = length;
    return 0;
}

static int sysctl_by_name(const char *name, void *out, size_t *size, void *new, size_t new_size)
{
    int64_t page = INTEL_PAGE;
    if (!strcmp(name, "hw.pagesize") || !strcmp(name, "vm.pagesize")) return answer(&page, size && *size == 4 ? 4 : 8, out, size);
    for (size_t k = 0; k < sizeof(answers) / sizeof(answers[0]); ++k) {
        if (strcmp(name, answers[k].name)) continue;
        return answers[k].text ? answer(answers[k].text, strlen(answers[k].text) + 1, out, size) : answer(&answers[k].number, 4, out, size);
    }
    if (!strncmp(name, "hw.optional.arm", 15) || !strcmp(name, "sysctl.proc_translated")) {
        errno = ENOENT;
        return -1;
    }
    return sysctlbyname(name, out, size, new, new_size);
}

static int do_sysctlbyname(struct x64_cpu *c)
{
    if (argument(c, 2)) x64_kernel_writes(argument(c, 1), *(size_t *)argument(c, 2));
    x64_kernel_writes(argument(c, 2), 8);
    return give(c, (uint64_t)(int64_t)sysctl_by_name((const char *)argument(c, 0), (void *)argument(c, 1), (size_t *)argument(c, 2), (void *)argument(c, 3), argument(c, 4)));
}

static int do_sysctl(struct x64_cpu *c)
{
    int *name = (int *)argument(c, 0);
    void *out = (void *)argument(c, 2);
    size_t *size = (size_t *)argument(c, 3);
    if (size) x64_kernel_writes(argument(c, 2), *size);
    x64_kernel_writes(argument(c, 3), 8);
    if (argument(c, 1) == 2 && name[0] == CTL_HW && name[1] == HW_PAGESIZE) return give(c, (uint64_t)(int64_t)sysctl_by_name("hw.pagesize", out, size, NULL, 0));
    if (argument(c, 1) == 2 && name[0] == CTL_HW && name[1] == HW_MACHINE) return give(c, (uint64_t)(int64_t)sysctl_by_name("hw.machine", out, size, NULL, 0));
    return give(c, (uint64_t)(int64_t)sysctl(name, (u_int)argument(c, 1), out, size, (void *)argument(c, 4), argument(c, 5)));
}

static int do_uname(struct x64_cpu *c)
{
    struct utsname *name = (struct utsname *)argument(c, 0);
    int result = uname(name);
    if (!result) strlcpy(name->machine, "x86_64", sizeof(name->machine));
    return give(c, (uint64_t)(int64_t)result);
}

/* The numbers of macOS are the same for both processors, only without a class in the upper bits. */
static uint64_t kernel(int64_t number, const uint64_t a[8], uint64_t *second, int *failed)
{
    register uint64_t x0 __asm__("x0") = a[0], x1 __asm__("x1") = a[1], x2 __asm__("x2") = a[2], x3 __asm__("x3") = a[3];
    register uint64_t x4 __asm__("x4") = a[4], x5 __asm__("x5") = a[5], x6 __asm__("x6") = a[6], x7 __asm__("x7") = a[7];
    register int64_t x16 __asm__("x16") = number;
    __asm__ volatile("svc #0x80\n\tcset x7, cs" : "+r"(x0), "+r"(x1), "+r"(x7), "+r"(x16) : "r"(x2), "r"(x3), "r"(x4), "r"(x5), "r"(x6) : "x17", "memory", "cc");
    *second = x1;
    *failed = (int)x7;
    return x0;
}

static int raw_sigaction(struct x64_cpu *c)
{
    struct raw { void *handler, *back; sigset_t mask; int flags; } *new = (struct raw *)argument(c, 1);
    struct sigaction plain;
    if (new) {
        plain = (struct sigaction){.sa_mask = new->mask, .sa_flags = new->flags};
        plain.sa_handler = (void (*)(int))new->handler;
        c->r[X_RSI] = (uint64_t)&plain;
    }
    return x64_sigaction(c);
}

static int raw_fork(struct x64_cpu *c)
{
    pid_t child = fork();
    c->r[X_RDX] = !child;
    return give(c, (uint64_t)(int64_t)(child ? child : getppid()));
}

/* a signal is delivered at once meanwhile, as in a function of the system */
static uint64_t interruptible(struct x64_cpu *c, int64_t number, const uint64_t a[8], uint64_t *second, int *failed)
{
    struct x64_thread *t = X64_THREAD(c);
    uint32_t outer = t->in_system;
    t->in_system = 1;
    if (t->signals) x64_signals_in_system(c);
    uint64_t result = kernel(number, a, second, failed);
    t->in_system = outer;
    return result;
}

void x64_system_call(struct x64_cpu *c)
{
    static const struct { int number; int (*run)(struct x64_cpu *c); } calls[] = {
        {SYS_fork, raw_fork}, {SYS_vfork, raw_fork}, {SYS_sigaction, raw_sigaction}, {SYS_mmap, do_mmap}, {SYS_munmap, do_munmap}, {SYS_mprotect, do_mprotect}, {SYS_msync, do_msync},
        {SYS_madvise, do_madvise}, {SYS_mincore, do_mincore}};
    unsigned class = (unsigned)c->r[X_RAX] >> 24, number = (unsigned)c->r[X_RAX] & 0xffffff;
    const uint64_t *stack = (const uint64_t *)c->r[X_RSP];
    uint64_t a[8] = {c->r[X_RDI], c->r[X_RSI], c->r[X_RDX], c->r[X_R10], c->r[X_R8], c->r[X_R9], stack[1], stack[2]};
    uint64_t back = c->rip, flags = c->flags, second = 0;
    int failed = 0;
    if (class == 1 || number == SYS_shmat) x64_shared();
    if (class == 1) {
        c->r[X_RAX] = interruptible(c, -(int64_t)number, a, &second, &failed);
        failed = 0;
    } else if (class == 2) {
        unsigned k = 0;
        while (k < sizeof(calls) / sizeof(calls[0]) && calls[k].number != (int)number) ++k;
        if (k < sizeof(calls) / sizeof(calls[0])) {
            uint64_t rcx = c->r[X_RCX];
            c->r[X_RCX] = c->r[X_R10];
            calls[k].run(c);
            c->r[X_RCX] = rcx;
            failed = c->r[X_RAX] == ~0ull;
            if (failed) c->r[X_RAX] = (uint64_t)errno;
        } else {
            for (unsigned m = 0; m < 6; ++m) x64_kernel_writes(a[m], m < 5 && a[m + 1] < 1u << 30 ? a[m + 1] : 1);
            c->r[X_RAX] = interruptible(c, number, a, &second, &failed);
            if (!failed) c->r[X_RDX] = second;
        }
    } else if (class == 3 && number == 3) {
        c->gs = c->r[X_RDI];
        c->r[X_RAX] = 0;
    } else {
        c->r[X_RAX] = ENOSYS;
        failed = 1;
    }
    c->r[X_RCX] = back;
    c->r[X_R11] = flags;
    x64_set_flags(c, (flags & ~1ull) | (failed != 0));
}

const struct x64_replacement x64_functions[] = {
    {"_setjmp", do_setjmp},
    {"__setjmp", do_setjmp_bare},
    {"_sigsetjmp", do_sigsetjmp},
    {"_longjmp", do_longjmp},
    {"__longjmp", do_longjmp_bare},
    {"_siglongjmp", do_longjmp},
    {"____chkstk_darwin", do_nothing},
    {"___chkstk_darwin", do_nothing},
    {"__tlv_bootstrap", x64_thread_variable},
    {"_dlopen", do_dlopen},
    {"_dlsym", do_dlsym},
    {"_dlerror", do_dlerror},
    {"_dlclose", do_dlclose},
    {"_dladdr", do_dladdr},
    {"_dlopen_preflight", do_dlopen_preflight},
    {"__dyld_func_lookup", do_func_lookup},
    {"__dyld_image_count", do_image_count},
    {"__dyld_get_image_header", do_image_header},
    {"__dyld_get_image_vmaddr_slide", do_image_slide},
    {"__dyld_get_image_name", do_image_name},
    {"__dyld_register_func_for_add_image", do_register_added},
    {"__dyld_register_func_for_remove_image", do_nothing},
    {"__dyld_find_unwind_sections", do_find_unwind},
    {"__dyld_get_prog_image_header", do_program_header},
    {"_dyld_image_header_containing_address", do_header_containing},
    {"_dyld_image_path_containing_address", do_path_containing},
    {"_dyld_get_program_sdk_version", do_program_sdk},
    {"_dyld_get_program_min_os_version", do_program_least},
    {"__NSGetExecutablePath", do_executable_path},
    {"__NSGetMachExecuteHeader", do_program_header},
    {"_getsectbyname", do_section_by_name},
    {"_getsegbyname", do_segment_by_name},
    {"_getsectdata", do_section_data},
    {"_sigaction", x64_sigaction},
    {"_signal", x64_set_signal},
    {"_bsd_signal", x64_set_signal},
    {"_sigaltstack", x64_sigaltstack},
    {"_pthread_get_stackaddr_np", do_stack_address},
    {"_thread_get_state", x64_get_state},
    {"_thread_set_state", x64_set_state},
    {"_thread_suspend", x64_suspend},
    {"_task_set_exception_ports", x64_set_ports},
    {"_task_get_exception_ports", x64_get_ports},
    {"_task_swap_exception_ports", x64_swap_ports},
    {"_thread_set_exception_ports", x64_set_ports},
    {"_thread_get_exception_ports", x64_get_ports},
    {"_thread_swap_exception_ports", x64_swap_ports},
    {"_pthread_get_stacksize_np", do_stack_size},
    {"_vfork", do_fork},
    {"_mmap", do_mmap},
    {"_munmap", do_munmap},
    {"_mprotect", do_mprotect},
    {"_msync", do_msync},
    {"_madvise", do_madvise},
    {"_mincore", do_mincore},
    {"_vm_protect", do_vm_protect},
    {"_mach_vm_protect", do_vm_protect},
    {"_vm_write", do_vm_write},
    {"_mach_vm_write", do_vm_write},
    {"_vm_copy", do_vm_copy},
    {"_mach_vm_copy", do_vm_copy},
    {"_vm_deallocate", do_vm_deallocate},
    {"_mach_vm_deallocate", do_vm_deallocate},
    {"_vm_remap", do_vm_remap},
    {"_mach_vm_remap", do_vm_remap},
    {"_getpagesize", do_page_size},
    {"_sysconf", do_sysconf},
    {"_sysctlbyname", do_sysctlbyname},
    {"_sysctl", do_sysctl},
    {"_uname", do_uname},
    {NULL, NULL},
};
