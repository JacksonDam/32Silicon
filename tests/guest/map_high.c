#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

enum { SIZE = 0x2000000 };

static void *share(const char *path)
{
    int fd = open(path, O_RDWR);
    void *p = mmap((void *)0xf0000000, SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    return p;
}

int main(int argc, char **argv)
{
    if (argc > 1) {
        char **p = share(argv[1]);
        printf("the other program: %p, reads %s\n", p, *p);
        strcpy(*p, "and answers");
        return 0;
    }
    char path[] = "/tmp/s32_map_high_XXXXXX";
    int fd = mkstemp(path);
    ftruncate(fd, SIZE);
    close(fd);
    char **p = share(path);
    printf("%p\n", p);
    p[0] = (char *)(p + 0x4000);
    strcpy(p[0], "through a pointer");
    fflush(stdout);
    if (!fork()) {
        execl(argv[0], argv[0], path, (char *)0);
        _exit(1);
    }
    int status;
    wait(&status);
    printf("status %d, %s\n", status, p[0]);
    unlink(path);
    return 0;
}
