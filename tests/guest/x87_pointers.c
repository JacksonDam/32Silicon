// sdk: 10.6
// What fnstenv, fnsave and fxsave say about the last x87 instruction and its operand.
#include <stdint.h>
#include <stdio.h>
#include <string.h>

struct env {
    uint16_t cw, r0, sw, r1, tw, r2;
    uint32_t ip;
    uint16_t cs, op;
    uint32_t data;
    uint16_t ds, r3;
};

static double value = 1.5, other = 2.5;
static float single = 3;

static void show(const char *what, const struct env *e, const void *ip, const void *data)
{
    uint16_t cs, ds;
    __asm__ volatile("movw %%cs, %0; movw %%ds, %1" : "=r"(cs), "=r"(ds));
    printf("%s: %s, %s, opcode %03x, operand %s, %s\n", what, e->ip == (uintptr_t)ip ? "there" : e->ip ? "elsewhere" : "nowhere",
           e->cs == cs ? "code" : e->cs ? "another segment" : "no segment", (e->op & 0xc0) == 0xc0 ? e->op & 0x7ff : e->op & 0x738,
           e->data == (uintptr_t)data ? "there" : e->data ? "elsewhere" : "nowhere", e->ds == ds ? "data" : e->ds ? "another segment" : "no segment");
}

#define AT(name) ({ void *a; __asm__("movl $" name ", %0" : "=r"(a)); a; })

int main(void)
{
    struct env e, f;
    uint8_t area[108], room[512 + 16], *fx = (uint8_t *)(((uintptr_t)room + 15) & ~(uintptr_t)15);

    __asm__ volatile("fninit; fnstenv %0" : "=m"(e));
    show("after fninit", &e, 0, 0);
    __asm__ volatile("Lone: fldz; fnstenv %0; fstp %%st(0)" : "=m"(e));
    show("fldz", &e, AT("Lone"), 0);
    __asm__ volatile("Ltwo: fldl %1; fnstenv %0; fstp %%st(0)" : "=m"(e) : "m"(value));
    show("fldl", &e, AT("Ltwo"), &value);
    __asm__ volatile("fldl %1\nLthree: faddl %2; fnstenv %0; fstp %%st(0)" : "=m"(e) : "m"(value), "m"(other));
    show("faddl", &e, AT("Lthree"), &other);
    __asm__ volatile("fldl %1; faddl %2\nLfour: fchs; fnstenv %0; fstp %%st(0)" : "=m"(e) : "m"(value), "m"(other));
    show("fchs after it", &e, AT("Lfour"), &other);
    __asm__ volatile("flds %1\nLfive: fabs; fnstcw %0; fldcw %0; fnstsw %%ax; fnclex; fnstenv %0; fstp %%st(0)" : "+m"(e) : "m"(single) : "eax");
    show("control instructions after fabs", &e, AT("Lfive"), &single);

    __asm__ volatile("Lsix: fldl %1; jmp 1f; 2: fnstenv %0; jmp 3f; 1: cmpl $0, %1; jmp 2b; 3: fstp %%st(0)" : "=m"(e) : "m"(value) : "cc");
    show("a jump later", &e, AT("Lsix"), &value);

    double table[8] = {0};
    int right = 0, operand = 0;
    for (int k = 0; k < 5000; ++k) {
        __asm__ volatile("fldl %1\nLseven: faddl %2; fstps %3\n jmp 1f; 1: fnstenv %0" : "=m"(e) : "m"(value), "m"(table[k & 7]), "m"(single));
        operand += e.data == (uintptr_t)&single;
        __asm__ volatile("fldl %1\nLeight: fmull %2; testl %3, %3; je 1f; 1: fnstenv %0; fstp %%st(0)"
                         : "=m"(f) : "m"(value), "m"(table[k & 7]), "r"(k & 1) : "cc");
        right += f.ip == (uintptr_t)AT("Leight") && f.data == (uintptr_t)&table[k & 7];
    }
    printf("5000 times: %d right, %d operands\n", right, operand);

    __asm__ volatile("fninit\nLnine: fldl %1; fnsave %0" : "=m"(area) : "m"(other));
    memcpy(&e, area, sizeof(e));
    show("fnsave", &e, AT("Lnine"), &other);
    __asm__ volatile("fnstenv %0" : "=m"(e));
    show("after fnsave", &e, 0, 0);
    __asm__ volatile("frstor %1; fnstenv %0; fstp %%st(0)" : "=m"(e) : "m"(area));
    show("after frstor", &e, AT("Lnine"), &other);
    __asm__ volatile("fninit; fldenv %1; fnstenv %0; fninit" : "=m"(f) : "m"(e));
    show("after fldenv", &f, AT("Lnine"), &other);

    __asm__ volatile("Lten: fldl %1; fxsave %0; fstp %%st(0)" : "=m"(*(uint8_t(*)[512])fx) : "m"(value));
    memset(&e, 0, sizeof(e));
    memcpy(&e.op, fx + 6, 2);
    memcpy(&e.ip, fx + 8, 4);
    memcpy(&e.cs, fx + 12, 2);
    memcpy(&e.data, fx + 16, 4);
    memcpy(&e.ds, fx + 20, 2);
    show("fxsave", &e, AT("Lten"), &value);

    uint16_t small[7];
    __asm__ volatile("Leleven: fldl %1; .byte 0x66; fnstenv %0; fstp %%st(0)" : "=m"(small) : "m"(value));
    printf("the short form: %d %d\n", small[3] == (uint16_t)(uintptr_t)AT("Leleven"), small[5] == (uint16_t)(uintptr_t)&value);

    uintptr_t here;
    __asm__ volatile("Ltwelve: fldz; fnstenv -12(%%esp); popl %0; fstp %%st(0); subl $4, %%esp" : "=r"(here)::"memory");
    printf("the address from the stack: %d\n", here == (uintptr_t)AT("Ltwelve"));
    return 0;
}
