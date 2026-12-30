#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

void *old_mmap(void *, size_t, int, int, int, off_t) __asm__("_mmap");
void *new_mmap(void *, size_t, int, int, int, off_t) __asm__("_mmap$UNIX2003");

static char *place;

static void show(const char *what, void *(*map)(void *, size_t, int, int, int, off_t), unsigned at, size_t length, int flags, int fd, off_t offset)
{
    memset(place, 1, 0x8000);
    errno = 0;
    char *p = map(place + at, length, PROT_READ, flags, fd, offset);
    int error = errno;
    printf("%s, %s: ", map == old_mmap ? "old" : "new", what);
    if (p == MAP_FAILED) printf("errno %d, still %d\n", error, place[at & ~0xfff]);
    else printf("at %x, holds %.4s\n", (unsigned)(p - place), p);
    mmap(place, 0x8000, PROT_READ | PROT_WRITE, MAP_ANON | MAP_FIXED | MAP_PRIVATE, -1, 0);
}

int main(void)
{
    char path[] = "/tmp/s32_mmap_errors_XXXXXX", text[0x3000];
    int fd = mkstemp(path);
    for (unsigned k = 0; k < sizeof(text); k += 4) memcpy(text + k, (char[5]){'a' + (k >> 12), 'a' + (k >> 8 & 15), 'a' + (k >> 4 & 15), '.'}, 4);
    write(fd, text, sizeof(text));
    place = mmap(0, 0x8000, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    void *(*maps[])(void *, size_t, int, int, int, off_t) = {old_mmap, new_mmap};
    for (int k = 0; k < 2; ++k) {
        show("in order", maps[k], 0x4000, 0x1000, MAP_FIXED | MAP_PRIVATE, fd, 0x1000);
        show("offset within a page", maps[k], 0x4000, 0x1000, MAP_FIXED | MAP_PRIVATE, fd, 0x400);
        show("address and offset within a page", maps[k], 0x4400, 0x1000, MAP_FIXED | MAP_PRIVATE, fd, 0x1400);
        show("address within a page", maps[k], 0x4400, 0x1000, MAP_FIXED | MAP_PRIVATE, fd, 0x1000);
        show("no such file", maps[k], 0x4000, 0x1000, MAP_FIXED | MAP_PRIVATE, 77, 0);
        show("neither private nor shared", maps[k], 0x4000, 0x1000, MAP_FIXED, fd, 0x2000);
        char *p = maps[k](0, 0x100, PROT_READ, MAP_PRIVATE, fd, 0x1230);
        if (p == MAP_FAILED) printf("  anywhere: errno %d\n", errno);
        else printf("  anywhere: %x, holds %.4s\n", (unsigned)p & 0xfff, p);
    }
    unlink(path);
    return 0;
}
