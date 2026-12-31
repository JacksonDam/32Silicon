// A file that is mapped only to read, or closed, and gets more rights later.
#include <errno.h>
#include <fcntl.h>
#include <mach/mach.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

enum { P = 4096, N = 16 };
static char path[] = "/tmp/mmap-file-rights-XXXXXX";

static int in_file(int fd, int place)
{
    char c = 0;
    return pread(fd, &c, 1, place) == 1 ? c : -1;
}

static void more_rights(int fd, int kind, int prot, int mach)
{
    int zero = open("/dev/zero", O_RDONLY);
    char *p = mmap(NULL, N * P, prot, MAP_FILE | kind, fd, 0);
    errno = 0;
    int r = mach ? vm_protect(mach_task_self(), (vm_address_t)p, N * P, 0, VM_PROT_READ | VM_PROT_WRITE)
                 : mprotect(p, N * P, PROT_READ | PROT_WRITE);
    printf("%s, %s, %s: %d", kind == MAP_SHARED ? "shared" : "private", prot ? "only to read" : "closed", mach ? "vm_protect" : "mprotect", r);
    if (r) {
        printf(" %s, first %d\n", strerror(errno), p[0]);
    } else {
        printf(", first %d", p[1]);
        errno = 0;
        printf(", read %d %d", (int)read(zero, p + P, P), errno);
        p[1] = 9;
        printf(", now %d %d %d, in the file %d %d\n", p[1], p[P], p[3 * P], in_file(fd, 1), in_file(fd, P));
        p[1] = p[P] = 7;
        memset(p + P, 7, P);
    }
    munmap(p, N * P);
    close(zero);
}

int main(void)
{
    char data[N * P];
    int fd = mkstemp(path), only = open(path, O_RDONLY);
    memset(data, 7, sizeof(data));
    write(fd, data, sizeof(data));
    for (int mach = 0; mach < 2; ++mach)
        for (int prot = PROT_NONE; prot <= PROT_READ; ++prot) {
            more_rights(fd, MAP_PRIVATE, prot, mach);
            more_rights(fd, MAP_SHARED, prot, mach);
            more_rights(only, MAP_PRIVATE, prot, mach);
        }
    more_rights(only, MAP_SHARED, PROT_READ, 0);
    char *p = mmap(NULL, N * P, PROT_NONE, MAP_FILE | MAP_SHARED, only, 0);
    printf("closed, then to read: %d", mprotect(p + 4 * P, 4 * P, PROT_READ));
    printf(", %d\n", p[5 * P]);
    unlink(path);
    return 0;
}
