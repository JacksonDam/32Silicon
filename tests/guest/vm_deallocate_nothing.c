// Giving back no memory at all changes nothing, also in the middle of a page.
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <stdio.h>
#include <string.h>

enum { SIZE = 0x8000 };

int main(void)
{
    static const int offsets[] = {0, 0x1000, 0x1010, 0x4000, 0x4fff};
    vm_address_t a = 0;
    vm_allocate(mach_task_self(), &a, SIZE, VM_FLAGS_ANYWHERE);
    memset((void *)a, 7, SIZE);
    for (int k = 0; k < 5; ++k) {
        vm_address_t at = (a + offsets[k]) & ~(vm_address_t)0xfff;
        printf("%x: %d", offsets[k], vm_deallocate(mach_task_self(), a + offsets[k], 0));
        printf(" %d", mach_vm_deallocate(mach_task_self(), a + offsets[k], 0));
        printf(", taken again %d\n", vm_allocate(mach_task_self(), &at, 0x1000, VM_FLAGS_FIXED));
    }
    int kept = 1;
    for (int k = 0; k < SIZE; ++k) kept &= ((char *)a)[k] == 7;
    printf("kept %d\n", kept);
    return 0;
}
