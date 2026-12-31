// sdk: 10.6
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
/* Windows programs in Wine map files with every right. */
int main(void)
{
    char path[] = "/tmp/s32.XXXXXX";
    int fd = mkstemp(path), kinds[] = {MAP_SHARED, MAP_PRIVATE};
    unlink(path);
    ftruncate(fd, 0x10000);
    pwrite(fd, "\xb8\x2a\0\0\0\xc3", 6, 0x8000);
    for (int k = 0; k < 2; ++k) {
        unsigned char *p = mmap(NULL, 0x10000, PROT_READ | PROT_WRITE | PROT_EXEC, kinds[k], fd, 0);
        if (p == MAP_FAILED) {
            printf("at once: %s\n", strerror(errno));
            continue;
        }
        printf("at once: %d", ((int (*)(void))(p + 0x8000))());
        p[0x8001] = 43 + k;
        unsigned char now;
        pread(fd, &now, 1, 0x8001);
        printf(", the file %d\n", now);
        p = mmap(NULL, 0x10000, PROT_READ | PROT_WRITE, kinds[k], fd, 0);
        printf("later: %s, %d\n", mprotect(p, 0x10000, PROT_READ | PROT_WRITE | PROT_EXEC) ? strerror(errno) : "ok",
               ((int (*)(void))(p + 0x8000))());
    }
    return 0;
}
