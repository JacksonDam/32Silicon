/* getcontext and what belongs to it, which this Mac has for its processor only */
#define _XOPEN_SOURCE 600
#define _DARWIN_C_SOURCE
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <ucontext.h>
#include <unistd.h>

typedef struct __darwin_x86_thread_state64 registers;

#define AT(name) (offsetof(ucontext_t, __mcontext_data) + offsetof(_STRUCT_MCONTEXT, __ss) + offsetof(registers, name))
_Static_assert(AT(__rax) == 72 && AT(__rbx) == 80 && AT(__rdi) == 104 && AT(__rsp) == 128 && AT(__r12) == 168 && AT(__rip) == 200, "the numbers below");

__attribute__((used)) static int fill(ucontext_t *u)
{
    unsigned short control;
    unsigned vectors;
    __asm__("fnstcw %0\n\tstmxcsr %1" : "=m"(control), "=m"(vectors));
    memcpy(&u->__mcontext_data.__fs.__fpu_fcw, &control, 2);
    u->__mcontext_data.__fs.__fpu_mxcsr = vectors;
    u->uc_onstack = 0;
    u->uc_mcsize = sizeof(u->__mcontext_data);
    u->uc_mcontext = &u->__mcontext_data;
    sigprocmask(SIG_BLOCK, NULL, &u->uc_sigmask);
    return 0;
}

#define SAVE \
    "movq $0, 72(%rdi)\n movq %rbx, 80(%rdi)\n movq %rbp, 120(%rdi)\n movq %rdi, 104(%rdi)\n movq %rsi, 112(%rdi)\n" \
    "leaq 8(%rsp), %rax\n movq %rax, 128(%rdi)\n movq (%rsp), %rax\n movq %rax, 200(%rdi)\n" \
    "movq %r12, 168(%rdi)\n movq %r13, 176(%rdi)\n movq %r14, 184(%rdi)\n movq %r15, 192(%rdi)\n"

__asm__(".globl _getcontext\n_getcontext:\n" SAVE "jmp _fill\n"
        ".globl _swapcontext\n_swapcontext:\n" SAVE "pushq %rsi\n call _fill\n popq %rdi\n jmp _setcontext\n"
        "_restore:\n" /* rdi: the registers */
        "movq 56(%rdi), %rsp\n pushq 128(%rdi)\n"
        "movq (%rdi), %rax\n movq 8(%rdi), %rbx\n movq 16(%rdi), %rcx\n movq 24(%rdi), %rdx\n movq 40(%rdi), %rsi\n movq 48(%rdi), %rbp\n"
        "movq 64(%rdi), %r8\n movq 72(%rdi), %r9\n movq 80(%rdi), %r10\n movq 88(%rdi), %r11\n movq 96(%rdi), %r12\n movq 104(%rdi), %r13\n"
        "movq 112(%rdi), %r14\n movq 120(%rdi), %r15\n movq 32(%rdi), %rdi\n ret\n"
        "_ended:\n movq %rbx, %rdi\n call _after\n");

extern void restore(const registers *) __attribute__((noreturn));
extern void ended(void);

int setcontext(const ucontext_t *u)
{
    unsigned short control;
    memcpy(&control, &u->uc_mcontext->__fs.__fpu_fcw, 2);
    unsigned vectors = u->uc_mcontext->__fs.__fpu_mxcsr;
    if (control && vectors) __asm__ volatile("fldcw %0\n\tldmxcsr %1" : : "m"(control), "m"(vectors));
    sigprocmask(SIG_SETMASK, &u->uc_sigmask, NULL);
    restore(&u->uc_mcontext->__ss);
}

__attribute__((used, noreturn)) static void after(ucontext_t *u)
{
    if (u->uc_link) setcontext(u->uc_link);
    if (!pthread_main_np()) pthread_exit(NULL);
    _exit(0);
}

void makecontext(ucontext_t *u, void (*function)(void), int count, ...)
{
    registers *r = &u->uc_mcontext->__ss;
    uint64_t *const in[] = {&r->__rdi, &r->__rsi, &r->__rdx, &r->__rcx, &r->__r8, &r->__r9};
    int more = count > 6 ? count - 6 : 0;
    uint64_t *top = (uint64_t *)(((uintptr_t)u->uc_stack.ss_sp + u->uc_stack.ss_size - (size_t)more * 8) & ~(uintptr_t)15);
    va_list list;
    va_start(list, count);
    for (int k = 0; k < count; ++k) {
        uint64_t value = va_arg(list, uint64_t);
        *(k < 6 ? in[k] : &top[k - 6]) = value;
    }
    va_end(list);
    *--top = (uint64_t)ended;
    r->__rsp = (uint64_t)top;
    r->__rbp = 0;
    r->__rax = 0;
    r->__rbx = (uint64_t)u;
    r->__rip = (uint64_t)function;
}
