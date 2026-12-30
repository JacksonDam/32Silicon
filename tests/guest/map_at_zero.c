// link: -image_base 0x1000000 -pagezero_name RESERVED -pagezero_prot 7
#include <errno.h>
#include <fcntl.h>
#include <mach/mach.h>
#include <stdio.h>
#include <sys/mman.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    char *volatile zero = 0;
    zero[5] = 3;
    printf("reserved, holds %d\n", zero[5]);
    char *a = mmap((void *)0x1000, 0x10f000, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_ANON | MAP_FIXED | MAP_PRIVATE, -1, 0);
    printf("from 0x1000: %p\n", a);
    char *b = mmap(0, 0x110000, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_ANON | MAP_FIXED | MAP_PRIVATE, -1, 0);
    printf("from 0: %p, holds %d\n", b, zero[5]);
    for (volatile char *p = zero; p != zero + 0x110000; ++p) *p = 7;
    printf("filled %d %d\n", zero[0], zero[0x10ffff]);
    int fd = open(argv[0], O_RDONLY);
    b = mmap(0, 0x1000, PROT_READ, MAP_FILE | MAP_FIXED | MAP_PRIVATE, fd, 0);
    printf("a file at 0: %p, holds %x\n", b, *(volatile unsigned *)zero);
    printf("unmapped: %d\n", munmap(0, 0x110000));
    vm_address_t at = 0;
    int r = vm_allocate(mach_task_self(), &at, 0x2000, 0);
    zero[0x1fff] = 4;
    printf("vm_allocate: %d at %x, holds %d %d\n", r, (unsigned)at, zero[0], zero[0x1fff]);
    return 0;
}
