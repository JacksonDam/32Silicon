#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>

/* Arithmetic flags that live across a ret used as a jump: the address was pushed, or written over the one on the stack. */

#define TELL " pushfl\n popl %eax\n andl $0x8c5, %eax\n ret\n"
#define FORM(name, text) \
    extern uint32_t name(uint32_t, uint32_t); \
    __asm__(".text\n .align 4, 0x90\n_" #name ":\n movl 4(%esp), %eax\n movl 8(%esp), %ecx\n" text "\n .align 4, 0x90\n9:\n" TELL);

FORM(pushed, " xorl %edx, %edx\n subl %ecx, %eax\n pushl $9f\n ret\n")
FORM(pushed_first, " pushl $9f\n cmpl %ecx, %eax\n ret\n")
FORM(pushed_register, " movl $9f, %edx\n testl %ecx, %eax\n pushl %edx\n ret\n")
FORM(stored, " cmpl %ecx, %eax\n leal -4(%esp), %esp\n movl $9f, (%esp)\n ret\n")
FORM(exchanged, " pushl %ebx\n movl $9f, %ebx\n xchgl %ebx, (%esp)\n addl %ecx, %eax\n ret\n")
FORM(adjusted, " pushl $9f-64\n addl $64, (%esp)\n cmpl %ecx, %eax\n ret\n")
FORM(with_bytes, " pushl $0\n pushl $9f\n cmpl %ecx, %eax\n ret $4\n")
FORM(popped, " pushl $9f\n jmp 1f\n .align 4, 0x90\n1: cmpl %ecx, %eax\n pushfl\n addl $77, %edx\n popfl\n jmp 2f\n .align 4, 0x90\n2: ret\n")
FORM(jump_then_push, " cmpl %ecx, %eax\n jmp 1f\n .align 4, 0x90\n1: pushl $9f\n jmp 2f\n .align 4, 0x90\n2: ret\n")
FORM(branch, " pushl $9f\n cmpl %ecx, %eax\n jne 1f\n 2: ret\n .align 4, 0x90\n1: ret\n")
FORM(two_steps, " cmpl %ecx, %eax\n pushl $9f\n pushl $1f\n ret\n .align 4, 0x90\n1: ret\n")

extern char made_target[];
__asm__(".text\n .globl _made_target\n .align 4, 0x90\n_made_target:\n" TELL);

static const struct { const char *name; uint32_t (*f)(uint32_t, uint32_t); int kind; } forms[] = {
    {"pushed", pushed, 0}, {"pushed first", pushed_first, 0}, {"pushed register", pushed_register, 1}, {"stored", stored, 0},
    {"exchanged", exchanged, 2}, {"adjusted", adjusted, 0}, {"with bytes", with_bytes, 0},
    {"popped", popped, 0}, {"jump then push", jump_then_push, 0}, {"branch", branch, 0}, {"two steps", two_steps, 0}};

static uint32_t flags_of(uint32_t a, uint32_t b, int kind)
{
    uint32_t r = kind == 0 ? a - b : kind == 1 ? (a & b) : a + b;
    uint32_t carry = kind == 0 ? a < b : kind == 1 ? 0 : r < a;
    uint32_t over = kind == 0 ? ((a ^ b) & (a ^ r)) >> 31 : kind == 1 ? 0 : (~(a ^ b) & (a ^ r)) >> 31;
    return carry | !(__builtin_popcount(r & 0xff) & 1) << 2 | !r << 6 | (r >> 31) << 7 | over << 11;
}

int main(void)
{
    static const uint32_t v[] = {0, 1, 2, 0x7f, 0xff, 0x100, 0x7fffffff, 0x80000000, 0xfffffffe, 0xffffffff};
    enum { N = sizeof(v) / sizeof(v[0]) };
    for (unsigned k = 0; k < sizeof(forms) / sizeof(forms[0]); ++k) {
        unsigned wrong = 0;
        for (unsigned round = 0; round < 200; ++round)
            for (unsigned x = 0; x < N; ++x)
                for (unsigned y = 0; y < N; ++y) wrong += forms[k].f(v[x], v[y]) != flags_of(v[x], v[y], forms[k].kind);
        printf("%s: %u wrong\n", forms[k].name, wrong);
    }

    /* the same from memory, rewritten each time: test eax, eax; push target; ret */
    uint8_t *code = mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANON, -1, 0);
    unsigned wrong = 0;
    for (unsigned k = 0; k < 2000; ++k) {
        static const uint8_t start[] = {0x8b, 0x44, 0x24, 0x04, 0x85, 0xc0, 0x68};
        uint32_t to = (uint32_t)made_target;
        memset(code, 0x90, 32);
        memcpy(code + (k & 3), start, sizeof(start));
        memcpy(code + (k & 3) + sizeof(start), &to, 4);
        code[(k & 3) + sizeof(start) + 4] = 0xc3;
        uint32_t value = k % 3 ? k : 0;
        wrong += ((uint32_t (*)(uint32_t))code)(value) != flags_of(value, value, 1);
    }
    printf("written code: %u wrong\n", wrong);
    return 0;
}
