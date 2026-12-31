// Loops in code the program writes itself keep all registers while signals for the alternate stack interrupt them.
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

enum { TURNS = 200000, ROUNDS = 60, LOOPS = 8 };
static volatile int handled, elsewhere, stop;
static pthread_t target;

static void handler(int sig, siginfo_t *info, void *context)
{
    if (!pthread_equal(pthread_self(), target)) ++elsewhere;
    ++handled;
}

static void *sender(void *unused)
{
    while (!stop) {
        pthread_kill(target, SIGUSR1);
        usleep(300);
    }
    return NULL;
}

typedef void (*loop)(int turns, void *data);
#define LOOP(name, body) \
    extern const char f_##name[], end_##name[]; \
    __asm__(".text\n.globl _f_" #name ", _end_" #name "\n.p2align 4\n_f_" #name ": movl 4(%esp), %ecx\n movl 8(%esp), %eax\n" body "\n_end_" #name ":\n")

LOOP(integers, "movdqu (%eax), %xmm0\n movdqu 16(%eax), %xmm1\n1: paddd %xmm1, %xmm0\n decl %ecx\n jnz 1b\n movdqu %xmm0, (%eax)\n ret");
LOOP(singles, "movups (%eax), %xmm0\n movups 16(%eax), %xmm1\n1: addps %xmm1, %xmm0\n subps %xmm1, %xmm0\n decl %ecx\n jnz 1b\n movups %xmm0, (%eax)\n ret");
LOOP(doubles, "movsd (%eax), %xmm0\n movsd 8(%eax), %xmm1\n movapd %xmm1, %xmm2\n unpcklpd %xmm2, %xmm2\n1: addsd %xmm1, %xmm0\n addpd %xmm2, %xmm2\n"
              "mulpd %xmm2, %xmm2\n xorpd %xmm2, %xmm2\n decl %ecx\n jnz 1b\n movsd %xmm0, (%eax)\n ret");
LOOP(stack, "fldl 8(%eax)\n fldl (%eax)\n1: fadd %st(1), %st\n testl $1, %ecx\n jz 2f\n fadd %st(1), %st\n2: decl %ecx\n jnz 1b\n fstpl (%eax)\n fstp %st(0)\n ret");
LOOP(mmx, "movq (%eax), %mm0\n movq 8(%eax), %mm1\n1: paddd %mm1, %mm0\n decl %ecx\n jnz 1b\n movq %mm0, (%eax)\n emms\n ret");
LOOP(blocks, "movdqu (%eax), %xmm0\n movdqu 16(%eax), %xmm1\n1: paddd %xmm1, %xmm0\n testl $1, %ecx\n jz 2f\n paddd %xmm1, %xmm0\n jmp 3f\n"
             "2: psubd %xmm1, %xmm0\n paddd %xmm1, %xmm0\n3: decl %ecx\n jnz 1b\n movdqu %xmm0, (%eax)\n ret");
LOOP(calls, "movdqu (%eax), %xmm0\n movdqu 16(%eax), %xmm1\n1: call 5f\n decl %ecx\n jnz 1b\n movdqu %xmm0, (%eax)\n ret\n5: paddd %xmm1, %xmm0\n ret");
LOOP(carry, "movl (%eax), %edx\n clc\n1: adcl $0x7fffffff, %edx\n decl %ecx\n jnz 1b\n movl %edx, (%eax)\n ret");

int main(void)
{
    static const struct {
        const char *name, *code, *end;
        union {
            unsigned u[4];
            float f[4];
            double d[2];
        } in[2];
    } loops[LOOPS] = {
        {"integers", f_integers, end_integers, {{{1, 2, 3, 4}}, {{1, 3, 5, 7}}}},
        {"singles", f_singles, end_singles, {{.f = {1, 2, 3, 4}}, {.f = {1, 2, 4, 8}}}},
        {"doubles", f_doubles, end_doubles, {{.d = {0.5, 1}}}},
        {"stack", f_stack, end_stack, {{.d = {0.5, 1}}}},
        {"mmx", f_mmx, end_mmx, {{{1, 2, 3, 4}}}},
        {"blocks", f_blocks, end_blocks, {{{1, 2, 3, 4}}, {{1, 3, 5, 7}}}},
        {"calls", f_calls, end_calls, {{{1, 2, 3, 4}}, {{1, 3, 5, 7}}}},
        {"carry", f_carry, end_carry, {{{5}}}},
    };
    unsigned expected[LOOPS][8];
    int wrong[2][LOOPS] = {{0}};
    loop run[2][LOOPS];
    struct sigaction action;
    pthread_t thread;
    char *copies = mmap(NULL, LOOPS * 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_ANON | MAP_PRIVATE, -1, 0);
    for (int k = 0; k < LOOPS; ++k) {
        run[0][k] = (loop)loops[k].code;
        run[1][k] = (loop)memcpy(copies + k * 4096, loops[k].code, loops[k].end - loops[k].code);
        memcpy(expected[k], loops[k].in, 32);
        run[0][k](TURNS, expected[k]);
    }
    printf("integers %u %u %u %u, doubles %g\n", expected[0][0], expected[0][1], expected[0][2], expected[0][3], *(double *)expected[2]);
    target = pthread_self();
    sigaltstack(&(stack_t){malloc(0x10000), 0x10000, 0}, NULL);
    memset(&action, 0, sizeof(action));
    action.sa_sigaction = handler;
    action.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESTART;
    sigaction(SIGUSR1, &action, NULL);
    pthread_create(&thread, NULL, sender, NULL);
    for (int round = 0; round < ROUNDS || (handled < 50 && round < 100 * ROUNDS); ++round) {
        for (int copy = 0; copy < 2; ++copy)
            for (int k = 0; k < LOOPS; ++k) {
                unsigned data[8];
                memcpy(data, loops[k].in, 32);
                run[copy][k](TURNS, data);
                wrong[copy][k] += memcmp(data, expected[k], 32) != 0;
            }
    }
    stop = 1;
    pthread_join(thread, NULL);
    for (int copy = 0; copy < 2; ++copy) {
        printf("%s:", copy ? "in memory it may write" : "in the program");
        for (int k = 0; k < LOOPS; ++k) printf(" %s %d", loops[k].name, wrong[copy][k]);
        printf("\n");
    }
    printf("handled %d, on another thread %d\n", handled >= 50, elsewhere);
    return 0;
}
