// framework: Foundation
// sdk: 10.6
// Objects that go when macOS cleans up behind an ended thread: their faults arrive, and signals do not.
#import <Foundation/Foundation.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>

enum { UNALIGNED, READ, DIVIDE, ILLEGAL, BREAK, BLOCKED, KINDS };
static const char *names[] = {"a write over 16 bytes", "a read of a closed page", "a division by zero", "an illegal instruction", "a breakpoint", "a signal"};

#if defined(__x86_64__)
#define PLACE __rip
#else
#define PLACE __eip
#endif

static volatile int kind, came, caught, skip;
static char *buffer, *closed;

static void handler(int sig, siginfo_t *info, void *context)
{
    caught = sig;
    ((ucontext_t *)context)->uc_mcontext->__ss.PLACE += skip;
}

@interface Late : NSObject
@end

@implementation Late
- (void)dealloc
{
    came = 1;
    if (kind == UNALIGNED) {
        volatile unsigned *odd = (volatile unsigned *)(buffer + 14);
        *odd = 0x12345678;
        if (*odd != 0x12345678) came = 2;
    } else if (kind == READ) {
        void *from = closed;
        skip = 2;
        __asm__ volatile("movl (%0), %%ecx" : "+c"(from));
    } else if (kind == DIVIDE) {
        skip = 2;
        __asm__ volatile("divl %%ecx" : : "a"(1), "d"(0), "c"(0) : "cc");
    } else if (kind == ILLEGAL) {
        skip = 2;
        __asm__ volatile("ud2");
    } else if (kind == BREAK) {
        skip = 0;
        __asm__ volatile("int3");
    } else {
        kill(getpid(), SIGUSR1);
    }
    [super dealloc];
    came = 5;
}
@end

static void *body(void *leave)
{
    [[[Late alloc] init] autorelease];
    if (leave) pthread_exit(NULL);
    return NULL;
}

int main(void)
{
    static const int faults[] = {SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGTRAP, SIGUSR1};
    struct sigaction action = {{0}};
    sigset_t one;
    action.sa_sigaction = handler;
    action.sa_flags = SA_SIGINFO;
    for (int k = 0; k < 6; ++k) sigaction(faults[k], &action, NULL);
    sigemptyset(&one);
    sigaddset(&one, SIGUSR1);
    pthread_sigmask(SIG_BLOCK, &one, NULL);
    setvbuf(stdout, NULL, _IONBF, 0);
    buffer = (char *)(((unsigned long)malloc(64) + 15) & ~15ul);
    closed = mmap(NULL, 0x10000, PROT_NONE, MAP_ANON | MAP_PRIVATE, -1, 0);
    for (kind = 0; kind < KINDS; ++kind) {
        printf("%s:", names[kind]);
        for (long leave = 0; leave < 2; ++leave) {
            pthread_t thread;
            came = caught = skip = 0;
            pthread_create(&thread, NULL, body, (void *)leave);
            for (int n = 0; n < 1000 && came != 5; ++n) usleep(10000);
            if (came != 5) {
                printf(" stuck at %d\n", came);
                _exit(1);
            }
            pthread_join(thread, NULL);
            printf(" %d", kind == READ ? caught == SIGSEGV || caught == SIGBUS : caught);
        }
        printf("\n");
    }
    pthread_sigmask(SIG_UNBLOCK, &one, NULL);
    printf("open again: %d\n", caught == SIGUSR1);
    return 0;
}
