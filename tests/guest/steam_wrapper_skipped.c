/* The same wrapper around a program whose addresses it left alone: only the initializer that it took the place of runs */
#include <stdio.h>

int ran, displaced_ran;
void displaced(void) { displaced_ran = 1; }
extern void wrapper(void);
__attribute__((section("__STEAM,__data"), used)) static unsigned key = 0x1c0c75b5;

__asm__(".section __STEAM,__text,regular,pure_instructions\n"
        ".globl _wrapper\n"
        "_wrapper:\n"
        "    movl $1, _ran\n"
        "    movl $_displaced, %eax\n"
        "    testl %eax, %eax\n"
        "    .byte 0x0f, 0x84, 2, 0, 0, 0\n"
        "    jmp *%eax\n"
        "    ret\n"
        ".text\n");

__attribute__((section("__DATA,__mod_init_func,mod_init_funcs"), used)) static void (*first)(void) = wrapper;

int main(void)
{
    printf("wrapper ran %d, the initializer it displaced %d\n", ran, displaced_ran);
    return 0;
}
