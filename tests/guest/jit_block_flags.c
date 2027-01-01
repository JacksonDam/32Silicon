#include <stdint.h>
#include <stdio.h>

/* All sixteen conditions on flags that an earlier block left, against the flags pushf reads right after the
   instruction, as setcc, cmovcc and jcc. */

uint32_t a, b, word, flags;
uint8_t set[16];
uint32_t moved[16], jumped;

#define JOIN " jmp 1f\n .align 4, 0x90\n1:\n"
#define ONE(cc, n) " set" cc " _set+" #n "\n"
#define ALL(X) X("o", 0) X("no", 1) X("b", 2) X("ae", 3) X("e", 4) X("ne", 5) X("be", 6) X("a", 7) X("s", 8) X("ns", 9) \
    X("p", 10) X("np", 11) X("l", 12) X("ge", 13) X("le", 14) X("g", 15)
#define MOVE(cc, n) " movl $0, %edx\n cmov" cc " %ebx, %edx\n movl %edx, _moved+4*" #n "\n"
#define JUMP(cc, n) " j" cc " 2f\n jmp 3f\n .align 4, 0x90\n2: leal 1<<" #n "(%edi), %edi\n .align 4, 0x90\n3:\n"
#define LOAD " pushal\n movl _a, %eax\n movl _b, %ecx\n movl %eax, _word\n movl $1, %ebx\n movl $0, %edi\n"
#define BODY(name, text)                                                                                     \
    extern void name##_t(void), name##_s(void), name##_m(void), name##_j(void);                              \
    __asm__(".text\n .align 4, 0x90\n_" #name "_t:" LOAD text "\n pushfl\n popl _flags\n popal\n ret\n"       \
            "_" #name "_s:" LOAD text "\n" JOIN ALL(ONE) " popal\n ret\n"                                    \
            "_" #name "_m:" LOAD text "\n" JOIN ALL(MOVE) " popal\n ret\n"                                   \
            "_" #name "_j:" LOAD text "\n" JOIN ALL(JUMP) " movl %edi, _jumped\n popal\n ret\n");

#define KINDS(X)                                                                                              \
    X(cmpl, "cmpl %ecx, %eax") X(cmpw, "cmpw %cx, %ax") X(cmpb, "cmpb %cl, %al")                               \
    X(cmpw_memory, "cmpw $0, _word") X(cmpw_imm, "cmpw $0x1234, _word") X(testl, "testl %ecx, %eax")           \
    X(testw, "testw %cx, %ax") X(testb, "testb %cl, %ah") X(testw_memory, "testw %cx, _word")                  \
    X(testw_imm, "testw $0x83ff, %ax")                                                                      \
    X(addl, "addl %ecx, %eax") X(addw, "addw %cx, %ax") X(addb, "addb %cl, %al")                               \
    X(adcl, "stc\n adcl %ecx, %eax") X(sbbl, "stc\n sbbl %ecx, %eax") X(subl, "subl %ecx, %eax")               \
    X(incl, "stc\n incl %eax") X(decl, "clc\n decl %eax") X(incw, "stc\n incw %ax") X(negl, "negl %eax")       \
    X(xorl, "xorl %ecx, %eax") X(shll, "shll $1, %eax") X(sarl, "sarl $1, %eax") X(btl, "cmpl %ecx, %eax\n btl $3, %eax") \
    X(sbbw, "stc\n sbbw %cx, %ax") X(adcb, "stc\n adcb %cl, %al") X(decb, "stc\n decb %al") X(shlw, "shlw $1, %ax")
KINDS(BODY)

static void check(const char *name, void (*t)(void), void (*s)(void), void (*m)(void), void (*j)(void))
{
    static const uint32_t v[] = {0, 1, 2, 0x7f, 0x80, 0xff, 0x100, 0x1234, 0x7fff, 0x8000, 0xffff, 0x10000, 0x12345678,
                                 0x7fffffff, 0x80000000, 0xffff8000, 0xfffffffe, 0xffffffff};
    enum { N = sizeof(v) / sizeof(v[0]) };
    unsigned wrong = 0;
    for (unsigned round = 0; round < 4; ++round) {
        for (unsigned x = 0; x < N; ++x) {
            for (unsigned y = 0; y < N; ++y) {
                a = v[x];
                b = v[y];
                t(), s(), m(), j();
                unsigned c = flags & 1, p = flags >> 2 & 1, z = flags >> 6 & 1, g = flags >> 7 & 1, o = flags >> 11 & 1;
                unsigned is[8] = {o, c, z, c | z, g, p, g ^ o, z | (g ^ o)};
                for (unsigned k = 0; k < 16; ++k) {
                    unsigned want = is[k >> 1] ^ (k & 1);
                    wrong += set[k] != want;
                    wrong += moved[k] != want;
                    wrong += (jumped >> k & 1) != want;
                }
            }
        }
    }
    printf("%s: %u wrong\n", name, wrong);
}

int main(void)
{
#define CHECK(name, text) check(#name, name##_t, name##_s, name##_m, name##_j);
    KINDS(CHECK)
    return 0;
}
