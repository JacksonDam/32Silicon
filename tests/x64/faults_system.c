#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/time.h>
#include <sys/ucontext.h>
#include <unistd.h>

/* Faults and signals inside functions of the system, and jumps to them without a return address. */
extern const char over[];
uint64_t kept;
uint64_t run(void *function, uint64_t a, uint64_t b, uint64_t c);
__asm__(".text\n.globl _run\n_run:\n"
        "push %rbp\npush %rbx\npush %r12\npush %r13\npush %r14\npush %r15\npush %rax\nmov %rsp, _kept(%rip)\n"
        "mov %rdi, %r11\nmov %rsi, %rdi\nmov %rdx, %rsi\nmov %rcx, %rdx\nxor %eax, %eax\n"
        "call *%r11\n"
        ".globl _over\n_over:\n"
        "mov _kept(%rip), %rsp\nadd $8, %rsp\npop %r15\npop %r14\npop %r13\npop %r12\npop %rbx\npop %rbp\nret\n"
        ".globl _run_jump\n_run_jump:\n"
        "push %rbp\npush %rbx\npush %r12\npush %r13\npush %r14\npush %r15\npush %rax\nmov %rsp, _kept(%rip)\n"
        "mov %rdi, %r11\nmov %rsi, %rdi\nxor %eax, %eax\npush $0\npush $0x14\njmp *%r11\n");
uint64_t run_jump(void *function, uint64_t a);

static uint8_t *page;
static int times, repair;

static void handler(int number, siginfo_t *info, void *context)
{
    ucontext_t *u = context;
    uint64_t address = (uint64_t)info->si_addr, rip = u->uc_mcontext->__ss.__rip;
    ++times;
    printf("signal %d, address %s", number, address - (uint64_t)page < 16384 ? "in the page" : address == 0x14 ? "0x14" : "elsewhere");
    printf("%s\n", rip == 0x14 ? ", rip 0x14" : "");
    if (repair) {
        mprotect(page, 16384, PROT_READ | PROT_WRITE);
        return;
    }
    u->uc_mcontext->__ss.__rip = (uint64_t)over;
    u->uc_mcontext->__ss.__rax = 1000 + (uint64_t)times;
}

static void alarmed(int number, siginfo_t *info, void *context)
{
    ucontext_t *u = context;
    u->uc_mcontext->__ss.__rip = (uint64_t)over;
    u->uc_mcontext->__ss.__rax = 77;
}

int main(void)
{
    struct sigaction action = {.sa_sigaction = handler, .sa_flags = SA_SIGINFO};
    sigaction(SIGSEGV, &action, NULL);
    sigaction(SIGBUS, &action, NULL);
    page = mmap(NULL, 16384, PROT_NONE, MAP_ANON | MAP_PRIVATE, -1, 0);
    for (int k = 0; k < 3; ++k) printf("strlen %llu\n", run(strlen, (uint64_t)page, 0, 0));
    printf("memset %llu\n", run(memset, (uint64_t)page, 5, 100));
    printf("jump to getpid %llu\n", run_jump(getpid, 0));
    printf("jump to strlen %llu\n", run_jump(strlen, (uint64_t)"four"));
    printf("jump to strlen %llu\n", run_jump(strlen, (uint64_t)page));
    printf("jump to nothing %llu\n", run_jump(page, 0));
    printf("strlen %llu\n", run(strlen, (uint64_t)"abc", 0, 0));
    repair = 1;
    memset(page, 'x', 100);
    printf("%zu %d\n", strlen((char *)page), times);
    repair = 0;
    action.sa_sigaction = alarmed;
    sigaction(SIGALRM, &action, NULL);
    struct itimerval soon = {{0, 0}, {0, 20000}};
    for (int k = 0; k < 3; ++k) {
        setitimer(ITIMER_REAL, &soon, NULL);
        printf("sleep %llu\n", run(sleep, 5, 0, 0));
    }
    sigset_t blocked;
    sigprocmask(SIG_BLOCK, NULL, &blocked);
    printf("%d %d\n", sigismember(&blocked, SIGALRM), sigismember(&blocked, SIGSEGV));
    return 0;
}
