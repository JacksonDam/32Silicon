// environment: X64_ALL_FLAGS=2 X64_JIT_AFTER=1
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/ucontext.h>

/* The instruction of each case that faults; the handler prints what it is shown and goes on behind the case. In a case rbx
   is the address, rsi and rdi are 16 bytes before the end of what is accessible, rcx is 3 and rdx 5. */
#define CASES                                                                                                                    \
    X(load, 16384, "mov (%rbx), %rax")                                                                                           \
    X(load_later, 16384, "add $1, %ecx\nmov %rcx, %rdx\nmov 8(%rbx,%rcx,8), %eax\nmov $9, %edx")                                 \
    X(load_across, 16380, "mov (%rbx), %rax")                                                                                    \
    X(store, 16385, "mov %al, (%rbx)")                                                                                           \
    X(store_across, 16380, "mov %rax, (%rbx)")                                                                                   \
    X(store_across_sse, 16376, "movups %xmm1, (%rbx)")                                                                           \
    X(add_memory, 16384, "sub %edx, %ecx\nadd %eax, (%rbx)")                                                                     \
    X(add_across, 16382, "add %eax, (%rbx)")                                                                                     \
    X(add_from, 16384, "sub %edx, %ecx\nadc (%rbx), %rax")                                                                       \
    X(locked, 16384, "lock xadd %rax, (%rbx)")                                                                                   \
    X(compare, 16384, "cmpl $5, (%rbx)")                                                                                          \
    X(exchange, 16384, "xchg %rax, (%rbx)")                                                                                      \
    X(set, 16384, "stc\nsetc (%rbx)")                                                                                            \
    X(cmov, 16384, "cmp %eax, %eax\ncmovne (%rbx), %rax")                                                                        \
    X(shift, 16384, "stc\nrclq $1, (%rbx)")                                                                                       \
    X(bit, 16300, "mov $800, %eax\nbts %rax, (%rbx)")                                                                            \
    X(push, 16384, "lea 16384(%rbx), %rsp\nmov %rbx, %rsp\nadd $4, %rsp\npush %rax")                                             \
    X(push_memory, 16384, "pushq (%rbx)")                                                                                        \
    X(pop, 16384, "mov %rbx, %rsp\npop %rax")                                                                                    \
    X(pop_memory, 16384, "pushq $7\npopq (%rbx)")                                                                                \
    X(call, 16384, "lea 8(%rbx), %rsp\ncall _case_back")                                                                         \
    X(call_memory, 16384, "call *(%rbx)")                                                                                        \
    X(leave, 16384, "mov %rbx, %rbp\nleave")                                                                                     \
    X(movs, 16384, "mov $5, %ecx\nsub $8, %rdi\nrep movsq")                                                                      \
    X(movs_out, 16384, "mov $5, %ecx\nsub $8, %rsi\nrep movsq")                                                                  \
    X(stos, 16384, "mov $30, %ecx\nrep stosb")                                                                                   \
    X(scas, 16384, "mov $30, %ecx\nrepne scasb")                                                                                 \
    X(cmps, 16384, "mov $30, %ecx\nsub $16, %rdi\nrepe cmpsb")                                                                   \
    X(sse, 16384, "paddd %xmm1, %xmm1\npaddd (%rbx), %xmm1")                                                                     \
    X(sse_misaligned, 16356, "movaps (%rbx), %xmm1")                                                                             \
    X(sse_double, 16384, "cvtsi2sdl %ecx, %xmm1\naddsd (%rbx), %xmm1")                                                           \
    X(x87_load, 16384, "fldl (%rbx)")                                                                                            \
    X(x87_store, 16380, "fninit\nfldpi\nfstpt (%rbx)")                                                                           \
    X(cmpxchg16, 16384, "lock cmpxchg16b (%rbx)")                                                                                \
    X(high, 0, "mov $0x8000000000000000, %rbx\nmov (%rbx), %eax")                                                                \
    X(zero, 0, "xor %ebx, %ebx\nmov 0x10(%rbx), %eax")                                                                           \
    X(divide, 0, "mov $0, %ecx\ndiv %rcx")                                                                                     \
    X(divide_overflow, 0, "mov $-1, %rcx\ncqo\nmov $0x8000000000000000, %rax\nmov $-1, %rdx\nidiv %rcx")                         \
    X(divide_byte, 0, "mov $0x4000, %eax\nmov $2, %cl\ndiv %cl")                                                                 \
    X(invalid, 0, "inc %ecx\nud2")                                                                                               \
    X(breakpoint, 0, "inc %ecx\nint3\nmov $7, %ecx")                                                                             \
    X(privileged, 0, "mov $1, %ecx\nhlt")                                                                                            \
    X(jump, 16384, "jmp *%rbx")

#define X(name, at, code) __asm__(".text\n.globl _case_" #name "\n_case_" #name ":\n" code "\njmp _case_back\n");
CASES
#undef X
#define X(name, at, code) extern const char case_##name[];
CASES
#undef X

void case_run(const char *code, uint8_t *at, uint8_t *end);
extern const char case_back[];
uint64_t case_rsp;
__asm__(".text\n.globl _case_run\n_case_run:\n"
        "push %rbp\npush %rbx\npush %r12\npush %r13\npush %r14\npush %r15\npush %rax\nmov %rsp, _case_rsp(%rip)\n"
        "mov %rdi, %r15\nmov %rsi, %rbx\nlea -16(%rdx), %rsi\nmov %rsi, %rdi\nmov $0x1122334455667788, %rax\nmovq %rax, %xmm1\n"
        "mov $3, %ecx\nmov $5, %edx\nxor %ebp, %ebp\ncmp %edx, %ecx\njmp *%r15\n"
        ".globl _case_back\n_case_back:\n"
        "cld\nmov _case_rsp(%rip), %rsp\npop %rax\npop %r15\npop %r14\npop %r13\npop %r12\npop %rbx\npop %rbp\nret\n");

static uint8_t *page; /* behind the first 16384 bytes nothing is accessible */
static int seen;

static long long near(uint64_t at, uint64_t base) { return at - base + 65536 < 131072 ? (long long)(at - base) : 1000000; }

static void handler(int number, siginfo_t *info, void *context)
{
    ucontext_t *u = context;
    __typeof__(&u->uc_mcontext->__ss) s = &u->uc_mcontext->__ss;
    printf(" signal %d", number);
    if (number == SIGSEGV || number == SIGBUS) printf(" address %lld", near((uint64_t)info->si_addr, (uint64_t)page));
    printf(" rip %lld rax %llx rcx %llx rdx %llx", near(s->__rip, s->__r15), s->__rax, s->__rcx, s->__rdx);
    printf(" rsi %lld rdi %lld rsp %lld %lld", near(s->__rsi, (uint64_t)page), near(s->__rdi, (uint64_t)page), near(s->__rsp, case_rsp), near(s->__rsp, (uint64_t)page));
    printf(" flags %llx", s->__rflags & 0xcd5);
    const uint64_t *x = (const uint64_t *)&u->uc_mcontext->__fs.__fpu_xmm1;
    printf(" xmm1 %llx %llx", x[1], x[0]);
    seen = 1;
    s->__rip = (uint64_t)case_back;
}

int main(void)
{
    static const struct {
        const char *name, *code;
        int at;
    } cases[] = {
#define X(name, at, code) {#name, case_##name, at},
        CASES
    };
    static uint8_t other[65536];
    stack_t stack = {.ss_sp = other, .ss_size = sizeof(other)};
    sigaltstack(&stack, NULL);
    struct sigaction action = {.sa_sigaction = handler, .sa_flags = SA_SIGINFO | SA_ONSTACK};
    static const int numbers[] = {SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGTRAP};
    for (int k = 0; k < 5; ++k) sigaction(numbers[k], &action, NULL);
    page = mmap(NULL, 32768, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    mprotect(page + 16384, 16384, PROT_NONE);
    for (unsigned k = 0; k < sizeof(cases) / sizeof(cases[0]); ++k) {
        for (int n = 0; n < 16384; ++n) page[n] = (uint8_t)(n * 7 >> 3);
        printf("%-20s", cases[k].name);
        seen = 0;
        case_run(cases[k].code, page + cases[k].at, page + 16384);
        uint32_t sum = 0;
        for (int n = 0; n < 16384; ++n) sum = sum * 31 + page[n];
        printf("%s memory %08x\n", seen ? "" : " nothing", sum);
    }
    return 0;
}
