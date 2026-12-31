// The end of a stack, and calls for single pages of 4 KB
#include <errno.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <sys/mman.h>
#include <sys/ucontext.h>
#include <unistd.h>

static sigjmp_buf back;
static char other[2][65536], *volatile address;
static volatile int code, error;

static void handler(int number, siginfo_t *info, void *context)
{
    address = info->si_addr;
    code = info->si_code;
    error = (int)((ucontext_t *)context)->uc_mcontext->__es.__err;
    siglongjmp(back, number);
}

__attribute__((noinline)) static int deep(int n)
{
    volatile char some[100];
    some[0] = (char)n;
    return deep(n + 1) + some[0];
}

static void *overflow(void *argument)
{
    stack_t stack = {argument, sizeof(other[0]), 0};
    sigaltstack(&stack, NULL);
    int number = sigsetjmp(back, 1);
    if (!number) deep(0);
    char *low = (char *)pthread_get_stackaddr_np(pthread_self()) - pthread_get_stacksize_np(pthread_self());
    printf("signal %d, code %d, error %x, below the end %d\n", number, code, error, address < low && address > low - 4096);
    for (int k = 0; k < 3; ++k) printf("%d ", msync((void *)(((long)address & -4096) - 4096 * k), 1, MS_ASYNC));
    printf("\n");
    return NULL;
}

#define SHOW(call) do { errno = 0; int result = call; printf("%s: %d %d\n", #call, result, errno); } while (0)

int main(void)
{
    struct sigaction action = {.sa_sigaction = handler, .sa_flags = SA_SIGINFO | SA_ONSTACK};
    sigaction(SIGSEGV, &action, 0);
    sigaction(SIGBUS, &action, 0);
    pthread_t thread;
    pthread_create(&thread, NULL, overflow, other[0]);
    pthread_join(thread, NULL);
    overflow(other[1]);

    char *m = mmap(NULL, 65536, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0), there[16] = {0};
    for (int k = 0; k < 65536; ++k) m[k] = (char)(k >> 12);
    int number = sigsetjmp(back, 1);
    if (!number) printf("%d\n", *(volatile char *)0x123450);
    else printf("signal %d, code %d, error %x\n", number, code, error);
    SHOW(mincore(m, 65536, there));
    for (int k = 0; k < 16; ++k) printf("%d", there[k] & 1);
    printf("\n");
    SHOW(mincore(m + 4096, 8192, there));
    SHOW(msync(m + 4096, 4096, MS_ASYNC));
    SHOW(msync(m + 5, 4096, MS_ASYNC));
    SHOW(mlock(m + 4096, 4096));
    SHOW(munlock(m + 4096, 4096));
    SHOW(minherit(m + 4096, 4096, 1));
    for (int k = 1; k < 16; k += 2) {
        if (madvise(m + 4096 * k, 4096, MADV_FREE_REUSABLE)) perror("free");
        if (madvise(m + 4096 * k, 4096, MADV_FREE_REUSE)) perror("use again");
        if (madvise(m + 4096 * k, 4096, MADV_FREE)) perror("free");
    }
    SHOW(madvise(m + 5, 4096, MADV_WILLNEED));
    for (int k = 0; k < 16; k += 2) printf("%d ", m[4096 * k]);
    printf("\n");
    return 0;
}
