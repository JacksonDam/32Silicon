// Memory without a file that is mapped with few rights and gets more later, private and shared.
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

enum { P = 4096, N = 16 };

static void more_rights(const char *name, int kind, int prot)
{
    char *p = mmap(NULL, N * P, prot, MAP_ANON | kind, -1, 0);
    int pipes[2], zero = open("/dev/zero", O_RDONLY);
    printf("%s, %s: %d", name, prot ? "only to read" : "closed", mprotect(p, N * P, PROT_READ | PROT_WRITE));
    errno = 0;
    printf(", read %d %d", (int)read(zero, p, P), errno);
    close(zero);
    pipe(pipes);
    write(pipes[1], "hello", 5);
    printf(", from a pipe %d %s", (int)read(pipes[0], p + 5 * P, 5), p + 5 * P);
    p[8 * P] = 1;
    memset(p, 2, N * P);
    pid_t child = fork();
    if (!child) {
        p[3 * P] = 9;
        _exit(0);
    }
    waitpid(child, NULL, 0);
    printf(", written %d, by a child %d\n", p[N * P - 1], p[3 * P]);
    close(pipes[0]);
    close(pipes[1]);
}

int main(void)
{
    more_rights("private", MAP_PRIVATE, PROT_NONE);
    more_rights("private", MAP_PRIVATE, PROT_READ);
    more_rights("shared", MAP_SHARED, PROT_NONE);
    more_rights("shared", MAP_SHARED, PROT_READ);
    char *p = mmap(NULL, 3 * P, PROT_READ, MAP_ANON | MAP_SHARED, -1, 0);
    printf("one page of three %d", mprotect(p + P, P, PROT_READ | PROT_WRITE));
    p[P + 1] = 7;
    printf(", %d %d %d\n", p[0], p[P + 1], p[2 * P]);
    return 0;
}
