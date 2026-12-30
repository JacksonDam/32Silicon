#include <mach/mach.h>
#include <stdio.h>
#include <string.h>

enum { PAGE = 4096, PAGES = 24 };

static vm_address_t base;

static kern_return_t again(int page, int count, int flags, vm_prot_t prot)
{
    vm_address_t at = base + page * PAGE;
    kern_return_t r = vm_map(mach_task_self(), &at, count * PAGE, 0, VM_FLAGS_FIXED | flags, MACH_PORT_NULL, 0, FALSE, prot, VM_PROT_ALL, VM_INHERIT_DEFAULT);
    if (r == KERN_SUCCESS && at != base + page * PAGE) printf("page %d came back elsewhere\n", page);
    return r;
}

static int holds(int page, int value)
{
    const unsigned char *p = (const unsigned char *)base + page * PAGE;
    for (int k = 0; k < PAGE; ++k) if (p[k] != value) return 0;
    return 1;
}

static void refill(void)
{
    for (int k = 0; k < PAGES; ++k) memset((char *)base + k * PAGE, k + 1, PAGE);
}

int main(void)
{
    vm_allocate(mach_task_self(), &base, PAGES * PAGE, VM_FLAGS_ANYWHERE);
    refill();
    int refused = 0, dirty = 0, lost = 0;
    for (int k = 0; k < PAGES; ++k) {
        if (vm_deallocate(mach_task_self(), base + k * PAGE, PAGE)) printf("page %d was not released\n", k);
        kern_return_t r = again(k, 1, 0, VM_PROT_DEFAULT);
        if (r) {
            ++refused;
            continue;
        }
        if (!holds(k, 0)) ++dirty;
        memset((char *)base + k * PAGE, k + 1, PAGE);
        for (int j = 0; j < PAGES; ++j) lost += j != k && !holds(j, j + 1);
    }
    printf("one page at a time: %d refused, %d not empty, %d neighbours changed\n", refused, dirty, lost);
    if (refused) return 1;

    printf("where memory is: %d, page kept %d\n", again(5, 1, 0, VM_PROT_DEFAULT), holds(5, 6));
    printf("half of it in use: %d", (vm_deallocate(mach_task_self(), base + 6 * PAGE, PAGE), again(5, 2, 0, VM_PROT_DEFAULT)));
    printf(", then the free half: %d %d\n", again(6, 1, 0, VM_PROT_DEFAULT), holds(6, 0));

    refill();
    vm_deallocate(mach_task_self(), base + 9 * PAGE, 5 * PAGE);
    printf("five pages in two steps: %d %d", again(9, 2, 0, VM_PROT_DEFAULT), again(11, 3, 0, VM_PROT_DEFAULT));
    for (int k = 9, empty = 0; k < 15; ++k) {
        empty += k < 14 && holds(k, 0);
        if (k == 14) printf(", %d empty, neighbours %d %d\n", empty, holds(8, 9), holds(14, 15));
    }

    vm_deallocate(mach_task_self(), base + 17 * PAGE, PAGE);
    printf("only to read: %d", again(17, 1, 0, VM_PROT_READ));
    char byte = 1;
    printf(", reads %d, writes %d\n", holds(17, 0), vm_write(mach_task_self(), base + 17 * PAGE, (vm_offset_t)&byte, 1) == KERN_SUCCESS);

    vm_address_t at = base + 1 * PAGE;
    vm_deallocate(mach_task_self(), base + PAGE, PAGE);
    if (base & (2 * PAGE - 1)) at = base + 2 * PAGE, vm_deallocate(mach_task_self(), at, PAGE);
    printf("against the mask: %d\n", vm_map(mach_task_self(), &at, PAGE, 2 * PAGE - 1, VM_FLAGS_FIXED, MACH_PORT_NULL, 0, FALSE, VM_PROT_DEFAULT, VM_PROT_ALL, VM_INHERIT_DEFAULT));
    return 0;
}
