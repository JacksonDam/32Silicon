#include <mach/mach.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>

enum { P = 4096 };

static vm_address_t at;

static int take(vm_address_t where, vm_size_t size)
{
    at = where;
    return vm_allocate(mach_task_self(), &at, size, VM_FLAGS_FIXED);
}

static int map(vm_address_t where, vm_size_t size, int flags)
{
    at = where;
    return vm_map(mach_task_self(), &at, size, 0, VM_FLAGS_FIXED | flags, MEMORY_OBJECT_NULL, 0, 0, VM_PROT_READ | VM_PROT_WRITE, VM_PROT_ALL, VM_INHERIT_COPY);
}

/* Wine takes all that is free above the place where Windows programs live, in ever smaller pieces */
static int pieces;
static unsigned long long total;

static void reserve(unsigned long long from, unsigned long long end)
{
    unsigned long long size = end - from;
    if (from >= end) return;
    if (!take((vm_address_t)from, (vm_size_t)size)) {
        if (mmap((void *)at, (size_t)size, PROT_NONE, MAP_ANON | MAP_PRIVATE | MAP_FIXED | MAP_NORESERVE, -1, 0) != (void *)at) printf("not mapped\n");
        ++pieces;
        total += size;
        return;
    }
    if (size <= 0x100000) return;
    size = (size / 2) & ~0xffffull;
    reserve(from, from + size);
    reserve(from + size, end);
}

int main(void)
{
    vm_address_t a = 0;
    char text[64] = "still here";
    printf("anywhere %d\n", vm_allocate(mach_task_self(), &a, 8 * P, VM_FLAGS_ANYWHERE));
    int *p = (int *)a;
    *p = 77;
    printf("taken %d, kept %d\n", take(a, P), *p);
    printf("over the end %d\n", take(a + 7 * P, 2 * P));
    printf("mapped over %d, kept %d\n", map(a, P, 0), *p);
    printf("with permission %d, now %d\n", map(a, P, VM_FLAGS_OVERWRITE), *p);
    p[P / 4] = 5;
    vm_deallocate(mach_task_self(), a + P, P);
    printf("free again %d, zero %d\n", take(a + P, P), p[P / 4] == 0);
    vm_deallocate(mach_task_self(), a + P, P);
    printf("inside a page %d", take(a + P + 0x123, 100));
    printf(", at its start %d\n", at == a + P);
    vm_deallocate(mach_task_self(), a + P, P);
    printf("mapped where it is free %d", map(a + P + 0x123, 100, 0));
    printf(", at its start %d\n", at == a + P);
    printf("nothing %d", take(a + P, 0));
    printf(", at %x; nothing mapped %d\n", at, map(a, 0, 0));
    printf("mmap over %d", mmap(p, P, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE | MAP_FIXED, -1, 0) == p);
    printf(", now %d\n", *p);
    mprotect(p, P, PROT_NONE);
    printf("closed pages stay taken %d\n", take(a, P));
    printf("free %d, and again %d\n", vm_deallocate(mach_task_self(), a, 8 * P), vm_deallocate(mach_task_self(), a, 8 * P));
    printf("all of it %d\n", take(a, 8 * P));
    printf("at 0 %d, past the end %d %d\n", take(0, P), take(0xf0000000, 0x0ffff000), take(0xfffff000, 0x2000));
    printf("the stack %d, the program %d\n", take((vm_address_t)&a & ~(P - 1), P), take((vm_address_t)main & ~(P - 1), P));
    vm_address_t source = 0, there = 0;
    memory_object_size_t length = P;
    mach_port_t entry = 0;
    vm_allocate(mach_task_self(), &source, 4 * P, VM_FLAGS_ANYWHERE);
    *(int *)source = 42;
    printf("entry %d", mach_make_memory_entry_64(mach_task_self(), &length, source, VM_PROT_READ | VM_PROT_WRITE, &entry, MACH_PORT_NULL));
    vm_allocate(mach_task_self(), &there, 64 * P, VM_FLAGS_ANYWHERE);
    vm_deallocate(mach_task_self(), there, 64 * P);
    there = (there + 0xffff) & ~0xffff;
    for (int k = 0; k < 3; ++k) {
        at = there;
        printf(", at its place %d", vm_map(mach_task_self(), &at, P, 0, VM_FLAGS_FIXED | (k ? VM_FLAGS_OVERWRITE : 0), entry, 0, 0, VM_PROT_READ | VM_PROT_WRITE, VM_PROT_READ | VM_PROT_WRITE, VM_INHERIT_NONE));
        printf(" %d", *(int *)at);
        ++*(int *)source;
    }
    at = there;
    printf(", where it is %d %d\n", vm_map(mach_task_self(), &at, P, 0, VM_FLAGS_FIXED, entry, 0, 0, VM_PROT_READ | VM_PROT_WRITE, VM_PROT_READ | VM_PROT_WRITE, VM_INHERIT_NONE), *(int *)there);
    void *high = mmap((void *)0xfff00000, 0x2000, PROT_NONE, MAP_ANON | MAP_PRIVATE | MAP_FIXED, -1, 0);
    printf("mmap near the end %d, given back %d\n", high == (void *)0xfff00000, munmap(high, 0x2000));
    reserve(0x80000000u, 0x100000000ull);
    printf("reserved much %d in pieces %d, %s\n", total > 0x40000000, pieces > 1, text);
    FILE *f = fopen("/dev/null", "w");
    printf("the rest works %d\n", f && fprintf(f, "x") == 1 && !fclose(f));
    return 0;
}
