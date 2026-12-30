// sdk: 10.6
// The old way to ask which image an address is in.
#include <dlfcn.h>
#include <mach-o/dyld.h>
#include <stdio.h>

static int here;

int main(void)
{
    Dl_info info;
    dladdr((void *)main, &info);
    printf("code %d data %d\n", _dyld_get_image_header_containing_address((void *)main) == info.dli_fbase,
           _dyld_get_image_header_containing_address(&here) == info.dli_fbase);
    printf("magic %x\n", _dyld_get_image_header_containing_address((void *)main)->magic);
    int stack;
    printf("stack %p nothing %p\n", _dyld_get_image_header_containing_address(&stack), _dyld_get_image_header_containing_address(NULL));
    printf("in an image %d, stack %d\n", _dyld_image_containing_address((void *)main), _dyld_image_containing_address(&stack));
    printf("bind %d, stack %d\n", _dyld_bind_fully_image_containing_address((void *)main),
           _dyld_bind_fully_image_containing_address(&stack));
    return 0;
}
