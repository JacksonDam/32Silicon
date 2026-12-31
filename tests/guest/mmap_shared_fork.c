#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

static void with(const char *what, int flags, size_t length, int fd)
{
    char *p = mmap(NULL, length, PROT_READ | PROT_WRITE, MAP_ANON | flags, fd, 0);
    if (p == MAP_FAILED) {
        printf("%s: failed\n", what);
        return;
    }
    int clear = 1;
    for (size_t k = 0; k < length; ++k) clear &= p[k] == 0;
    strcpy(p, "parent");
    pid_t pid = fork();
    if (!pid) {
        strcpy(p + length - 8, "child");
        _exit(strcmp(p, "parent") != 0);
    }
    int status = -1;
    waitpid(pid, &status, 0);
    printf("%s: clear %d, child read %d, parent sees \"%s\"", what, clear, status == 0, p + length - 8);
    printf(", unmapped %d\n", munmap(p, length));
}

int main(void)
{
    with("shared page", MAP_SHARED, 4096, -1);
    with("shared pages", MAP_SHARED, 5 * 4096, -1);
    with("shared with a tag", MAP_SHARED, 65536, 240 << 24);
    with("private pages", MAP_PRIVATE, 5 * 4096, -1);
    return 0;
}
