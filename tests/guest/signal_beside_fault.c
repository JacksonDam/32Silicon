// A signal that comes at the same moment as a fault: the fault's handler still learns where the program was.
// sdk: 10.6
#define _XOPEN_SOURCE 600
#define _DARWIN_C_SOURCE 1
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/ucontext.h>
#include <unistd.h>

enum { ROUNDS = 5000, PAGE = 0x4000 };
static char *page;
static volatile int faults, elsewhere, wrong_address, others, stop;
static pthread_t target;
extern char store[], stored[];

static void on_fault(int sig, siginfo_t *info, void *opaque)
{
    ucontext_t *uc = opaque;
    uintptr_t eip = uc->uc_mcontext->__ss.__eip;
    ++faults;
    if (eip != (uintptr_t)store) ++elsewhere;
    if (info->si_addr != page) ++wrong_address;
    mprotect(page, PAGE, PROT_READ | PROT_WRITE);
}

static void on_other(int sig) { ++others; }

static void *sender(void *unused)
{
    while (!stop) {
        pthread_kill(target, SIGEMT);
        usleep(10);
    }
    return NULL;
}

int main(void)
{
    struct sigaction action;
    pthread_t thread;
    stack_t stack = {malloc(0x10000), 0x10000, 0};
    int kept = 0;
    sigaltstack(&stack, NULL);
    memset(&action, 0, sizeof(action));
    action.sa_sigaction = on_fault;
    action.sa_flags = SA_SIGINFO;
    sigaction(SIGBUS, &action, NULL);
    sigaction(SIGSEGV, &action, NULL);
    memset(&action, 0, sizeof(action));
    action.sa_handler = on_other;
    action.sa_flags = SA_ONSTACK | SA_RESTART;
    sigaction(SIGEMT, &action, NULL);
    page = mmap(NULL, 2 * PAGE, PROT_READ, MAP_ANON | MAP_PRIVATE, -1, 0);
    page = (char *)(((uintptr_t)page + PAGE - 1) & ~(uintptr_t)(PAGE - 1));
    target = pthread_self();
    pthread_create(&thread, NULL, sender, NULL);
    for (int k = 0; k < ROUNDS || (!others && k < 100 * ROUNDS); ++k) {
        int value = k, after = 0;
        __asm__ volatile(".globl _store, _stored\n_store: movl %1, (%2)\n_stored: movl (%2), %0" : "=&r"(after) : "r"(value), "r"(page) : "memory");
        kept += after == value;
        mprotect(page, PAGE, PROT_READ);
    }
    stop = 1;
    pthread_join(thread, NULL);
    printf("a fault for each store %d, stored %d\n", faults >= ROUNDS, kept >= ROUNDS);
    printf("from elsewhere %d, with another address %d, other signals %d\n", elsewhere, wrong_address, others > 0);
    return 0;
}
