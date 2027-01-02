/* The first free page from 0xffc00000 on, where mach_override puts the jumps to the functions it replaces. */
#include <mach/mach.h>
#include <mach/mach_error.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum { PAGE = 4096 };

static kern_return_t room(vm_address_t *found)
{
    for (vm_address_t page = 0xffc00000u; page != 0xfffe0000u; page += PAGE) {
        kern_return_t r = vm_allocate(mach_task_self(), &page, PAGE, 0);
        if (r == KERN_SUCCESS) *found = page;
        if (r != KERN_NO_SPACE) return r;
    }
    return KERN_NO_SPACE;
}

static int added(int a, int b) { return a + b; }

int main(void)
{
    vm_address_t a = 0, b = 0, again;
    printf("%d\n", room(&a));
    printf("%d, %s\n", room(&b), b > a ? "after the first" : "not after the first");
    if (!a || !b) return 1;
    int zero = 1;
    for (int k = 0; k < PAGE; ++k) zero &= !((uint8_t *)a)[k];
    printf("zero %d\n", zero);

    uint8_t *code = (uint8_t *)a;
    int32_t distance = (int32_t)((uintptr_t)added - (a + 5));
    code[0] = 0xe9;
    memcpy(code + 1, &distance, 4);
    printf("protect %d\n", vm_protect(mach_task_self(), a, PAGE, 0, VM_PROT_ALL));
    int (*jump)(int, int) = (int (*)(int, int))code;
    printf("through the jump %d\n", jump(30, 12));

    again = a;
    printf("taken %d\n", vm_allocate(mach_task_self(), &again, PAGE, 0) == KERN_NO_SPACE);
    printf("given back %d\n", vm_deallocate(mach_task_self(), a, PAGE));
    printf("again %d\n", vm_allocate(mach_task_self(), &again, PAGE, 0));
    printf("zero %d\n", !*(int *)again);
    vm_deallocate(mach_task_self(), again, PAGE);
    vm_deallocate(mach_task_self(), b, PAGE);
    return 0;
}
