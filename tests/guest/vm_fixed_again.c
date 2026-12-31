// The first pages of a mapping are given back, and their place is taken again.
#include <fcntl.h>
#include <mach/mach.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

enum { P = 4096, SIZE = 16 * P };

int main(void)
{
    static const char *kinds[] = {"private", "shared", "a file", "a file only to read"};
    char path[] = "/tmp/vm-fixed-again-XXXXXX", data[SIZE];
    int fd = mkstemp(path), only = open(path, O_RDONLY);
    unlink(path);
    memset(data, 0x5a, SIZE);
    write(fd, data, SIZE);
    for (int kind = 0; kind < 4; ++kind)
        for (int with = 0; with < 2; ++with) {
            printf("%s, %s:", kinds[kind], with ? "munmap" : "vm_deallocate");
            for (int size = P; size <= 8 * P; size *= 2) {
                char *p = mmap(NULL, SIZE, PROT_READ | PROT_WRITE, (kind < 2 ? MAP_ANON : 0) | (kind == 1 ? MAP_SHARED : MAP_PRIVATE), kind < 2 ? -1 : kind == 2 ? fd : only, 0);
                memset(p, 0x5a, SIZE);
                if (with) munmap(p, size);
                else vm_deallocate(mach_task_self(), (vm_address_t)p, size);
                vm_address_t at = (vm_address_t)p;
                int result = vm_allocate(mach_task_self(), &at, size, 0), zero = 1, kept = 1;
                for (int k = 0; !result && k < size; ++k) zero &= p[k] == 0;
                if (!result) p[0] = p[size - 1] = 1;
                for (int k = size; k < SIZE; ++k) kept &= p[k] == 0x5a;
                printf(" %d %d %d", result, zero, kept);
                munmap(p, SIZE);
            }
            printf("\n");
        }
    pread(fd, data, SIZE, 0);
    int same = 1;
    for (int k = 0; k < SIZE; ++k) same &= data[k] == 0x5a;
    printf("the file is the same %d\n", same);

    /* the end of a shared file, whose last page is not full */
    ftruncate(fd, P + 100);
    char *p = mmap(NULL, 4 * P, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    munmap(p, 4 * P);
    p = mmap(p, 2 * P, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    vm_address_t at = (vm_address_t)p + 2 * P;
    printf("behind a shared file %d", vm_allocate(mach_task_self(), &at, P, 0));
    ((char *)at)[5] = 1;
    printf(", file %d\n", (int)lseek(fd, 0, SEEK_END) == P + 100 && p[P] == 0x5a);
    return 0;
}
