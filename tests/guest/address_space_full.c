// sdk: 10.6
// A program that takes all 4 GB is told so, and carries on.
#include <mach/mach.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
enum { STEP = 32 << 20 };

static int fill(vm_address_t *at, int way)
{
    int n = 0;
    while (n < 128) {
        void *p = 0;
        if (way == 0 && vm_allocate(mach_task_self(), &at[n], STEP, VM_FLAGS_ANYWHERE)) break;
        if (way == 1 && (p = mmap(0, STEP, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0)) == MAP_FAILED) break;
        if (way == 2 && !(p = malloc(STEP))) break;
        if (way) at[n] = (vm_address_t)p;
        *(int *)at[n] = n;
        ++n;
    }
    return n;
}

int main(void)
{
    static const char *const ways[] = {"vm_allocate", "mmap", "malloc"};
    static vm_address_t at[128];
    for (int way = 0; way < 3; ++way) {
        int n = fill(at, way), wrong = 0;
        vm_address_t more = 0;
        kern_return_t again = vm_allocate(mach_task_self(), &more, 256 << 20, VM_FLAGS_ANYWHERE);
        for (int k = 0; k < n; ++k) {
            wrong += *(int *)at[k] != k;
            if (way == 2) free((void *)at[k]);
            else vm_deallocate(mach_task_self(), at[k], STEP);
        }
        printf("%s: over 2.5 GB %d, all of it %d, wrong %d, then %s\n", ways[way], n > 80, n == 128, wrong, mach_error_string(again));
    }
    vm_address_t back = 0;
    printf("room again: %d\n", vm_allocate(mach_task_self(), &back, 256 << 20, VM_FLAGS_ANYWHERE));
    return 0;
}
