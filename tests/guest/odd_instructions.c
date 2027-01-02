// sdk: 10.6
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/ucontext.h>
#include <unistd.h>

/* What copy protections use and compilers don't: int1, into, bound, arpl, lar, lsl, verr and verw. */
extern char after[] __asm__("_after");
static volatile int from;

static void caught(int signal, siginfo_t *info, void *context)
{
    mcontext_t m = ((ucontext_t *)context)->uc_mcontext;
    if (m->__ss.__eip - (unsigned)from > 2) _exit(0); /* Rosetta knows none of them */
    printf("  signal %d code %d trap %d, %d bytes from the start\n", signal, info->si_code, m->__es.__trapno, (int)(m->__ss.__eip - (unsigned)from));
    m->__ss.__eip = (unsigned)after;
}

static unsigned query(int which, unsigned selector, int *ok)
{
    unsigned value = 0x5a5a5a5a;
    unsigned char zero;
    switch (which) {
    case 0: __asm__ volatile("lar %2, %0\n\tsetz %1" : "+r"(value), "=q"(zero) : "r"(selector) : "cc"); value &= ~0xf0000u; break;
    case 1: __asm__ volatile("lsl %2, %0\n\tsetz %1" : "+r"(value), "=q"(zero) : "r"(selector) : "cc"); break;
    case 2: __asm__ volatile("verr %w1\n\tsetz %0" : "=q"(zero) : "r"(selector) : "cc"); break;
    default: __asm__ volatile("verw %w1\n\tsetz %0" : "=q"(zero) : "r"(selector) : "cc"); break;
    }
    *ok = zero;
    return value;
}

static void arpl(unsigned a, unsigned b)
{
    unsigned char zero;
    unsigned short memory = (unsigned short)a;
    __asm__ volatile("arpl %w2, %w0\n\tsetz %1" : "+r"(a), "=q"(zero) : "r"(b) : "cc");
    printf("arpl %x %d", a, zero);
    __asm__ volatile("arpl %w2, %0\n\tsetz %1" : "+m"(memory), "=q"(zero) : "r"(b) : "cc");
    printf(", in memory %x %d\n", memory, zero);
}

int main(void)
{
    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_sigaction = caught;
    action.sa_flags = SA_SIGINFO;
    sigaction(SIGTRAP, &action, NULL);
    sigaction(SIGFPE, &action, NULL);
    sigaction(SIGILL, &action, NULL);
    sigaction(SIGSEGV, &action, NULL);
    sigaction(SIGBUS, &action, NULL);
    setvbuf(stdout, NULL, _IONBF, 0);

    static const int range[2] = {-3, 10};
    static const short small[2] = {-3, 10};
    extern void odd(int which, volatile int *from, const void *range);
    static const char *const names[] = {"int1", "into without an overflow", "into after an overflow", "bound inside", "bound below", "bound above", "bound of words above"};
    for (int k = 0; k < 7; ++k) {
        printf("%s\n", names[k]);
        odd(k, &from, k == 6 ? (const void *)small : range);
    }
    arpl(0x18, 0x23);
    arpl(0x1b, 0x20);
    arpl(0x12341, 2);
    unsigned code, data;
    __asm__ volatile("movl %%cs, %0\n\tmovl %%ds, %1" : "=r"(code), "=r"(data));
    const unsigned selectors[] = {code & 0xffff, data & 0xffff, 0, 8, 0xfff7};
    for (int k = 0; k < 5; ++k) {
        for (int which = 0; which < 4; ++which) {
            int ok;
            unsigned value = query(which, selectors[k], &ok);
            if (which < 2) printf("%s %d %x  ", which ? "lsl" : "lar", ok, value);
            else printf("%s %d%s", which == 2 ? "verr" : "verw", ok, which == 2 ? "  " : "\n");
        }
    }
    return 0;
}

__asm__(".text\n.globl _odd\n_odd:\n"
        "pushl %ebp\nmovl %esp, %ebp\npushl %ebx\npushl %esi\npushl %edi\n"
        "movl 12(%ebp), %edi\nmovl 16(%ebp), %ecx\nmovl 8(%ebp), %eax\n"
        "call 1f\n1: popl %esi\n"
        "testl %eax, %eax\nje 10f\ncmpl $1, %eax\nje 11f\ncmpl $2, %eax\nje 12f\ncmpl $3, %eax\nje 13f\ncmpl $4, %eax\nje 14f\ncmpl $5, %eax\nje 15f\njmp 16f\n"
        "10: addl $(20f-1b), %esi\nmovl %esi, (%edi)\n20: .byte 0xf1\njmp _after\n"
        "11: addl $(21f-1b), %esi\nmovl %esi, (%edi)\nxorl %eax, %eax\n21: into\njmp _after\n"
        "12: addl $(22f-1b), %esi\nmovl %esi, (%edi)\nmovl $0x7fffffff, %eax\naddl $1, %eax\n22: into\njmp _after\n"
        "13: addl $(23f-1b), %esi\nmovl %esi, (%edi)\nmovl $10, %eax\n23: .byte 0x62, 0x01\njmp _after\n"
        "14: addl $(24f-1b), %esi\nmovl %esi, (%edi)\nmovl $-4, %eax\n24: .byte 0x62, 0x01\njmp _after\n"
        "15: addl $(25f-1b), %esi\nmovl %esi, (%edi)\nmovl $11, %eax\n25: .byte 0x62, 0x01\njmp _after\n"
        "16: addl $(26f-1b), %esi\nmovl %esi, (%edi)\nmovl $0x1000b, %eax\n26: .byte 0x66, 0x62, 0x01\njmp _after\n"
        ".globl _after\n_after:\n"
        "leal -12(%ebp), %esp\npopl %edi\npopl %esi\npopl %ebx\npopl %ebp\nret\n");
