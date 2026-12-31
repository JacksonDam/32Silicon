// The instruction syscall, as the system's library uses it.
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

static long call(long number, long a, long b, long c, long d, long e, long f, int *failed, long *second)
{
    register long r10 __asm__("r10") = d, r8 __asm__("r8") = e, r9 __asm__("r9") = f;
    unsigned char carry;
    __asm__ volatile("syscall\n\tsetc %1" : "+a"(number), "=r"(carry), "+d"(c), "+r"(r10), "+r"(r8), "+r"(r9) : "D"(a), "S"(b) : "rcx", "r11", "memory", "cc");
    if (failed) *failed = carry;
    if (second) *second = c;
    return number;
}
#define UNIX(n) (0x2000000 | (n))

static volatile int signals;
static void got(int number) { signals += number; }

int main(void)
{
    int failed;
    long second;
    static const char words[] = "written by the kernel\n";
    printf("%ld %d\n", call(UNIX(SYS_write), 1, (long)words, sizeof(words) - 1, 0, 0, 0, &failed, NULL), failed);
    printf("%d\n", call(UNIX(SYS_getpid), 0, 0, 0, 0, 0, 0, NULL, NULL) == getpid());
    printf("%d\n", (int)call(UNIX(SYS_open), (long)"/absent/file", O_RDONLY, 0, 0, 0, 0, &failed, NULL) == ENOENT);
    printf("%d\n", failed);
    struct stat s;
    printf("%ld %d\n", call(UNIX(SYS_stat64), (long)"/", (long)&s, 0, 0, 0, 0, &failed, NULL), S_ISDIR(s.st_mode));
    int ends[2];
    ends[0] = (int)call(UNIX(SYS_pipe), 0, 0, 0, 0, 0, 0, &failed, &second);
    ends[1] = (int)second;
    char text[8] = {0};
    printf("%zd", write(ends[1], "pipe", 4));
    printf(" %zd %s\n", read(ends[0], text, 8), text);
    char *memory = (char *)call(UNIX(SYS_mmap), 0, 20000, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0, &failed, NULL);
    memory[19999] = 5;
    printf("%d %d\n", failed, memory[19999] + memory[0]);
    printf("%ld\n", call(UNIX(SYS_munmap), (long)memory, 20000, 0, 0, 0, 0, &failed, NULL));
    printf("%d\n", call(0x1000000 | 28, 0, 0, 0, 0, 0, 0, NULL, NULL) != 0);
    signal(SIGUSR1, got);
    printf("%ld %d\n", call(UNIX(SYS_kill), getpid(), SIGUSR1, 1, 0, 0, 0, &failed, NULL), signals);
    fflush(stdout);
    long child = call(UNIX(SYS_fork), 0, 0, 0, 0, 0, 0, &failed, &second);
    if (second) call(UNIX(SYS_exit), 7, 0, 0, 0, 0, 0, NULL, NULL);
    int status;
    printf("%d %d\n", waitpid((pid_t)child, &status, 0) == child, WEXITSTATUS(status));
    return 0;
}
