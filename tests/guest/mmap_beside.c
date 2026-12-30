#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

int main(void)
{
    char path[] = "/tmp/s32_mmap_beside_XXXXXX", text[0x6000];
    int fd = mkstemp(path);
    memset(text, 'f', sizeof(text));
    write(fd, text, sizeof(text));
    char *area = mmap(0, 0x20000, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    area = (char *)(((unsigned long)area + 0x7fff) & ~0x3fff);
    int flags[] = {MAP_PRIVATE, MAP_SHARED};
    for (int k = 0; k < 2; ++k) {
        for (int pages = 1; pages < 6; ++pages) {
            memset(area - 0x1000, 'a', 0x9000);
            char *p = mmap(area, pages * 0x1000, PROT_READ | PROT_WRITE, MAP_FIXED | flags[k], fd, 0);
            printf("%s, %d pages: %d,", k ? "shared" : "private", pages, p == area);
            for (int page = -1; page < 8; ++page) printf(" %c", area[page * 0x1000]);
            memset(area - 0x1000, 'b', 0x9000);
            char now;
            msync(area, pages * 0x1000, MS_SYNC);
            pread(fd, &now, 1, pages * 0x1000 - 1);
            printf(", the file %c\n", now);
            munmap(area, pages * 0x1000);
            mmap(area, 0x8000, PROT_READ | PROT_WRITE, MAP_FIXED | MAP_ANON | MAP_PRIVATE, -1, 0);
            pwrite(fd, text, sizeof(text), 0);
        }
    }
    unlink(path);
    return 0;
}
