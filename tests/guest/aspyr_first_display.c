// sdk: 10.6
#include <stdio.h>

/* The start of the loop over the displays as Civilization IV and Duke Nukem Forever were compiled: what it returns is the
   display that counts as the one before the first. */

int display_before_first(void);
__asm__(".text\n"
        ".globl _display_before_first\n"
        "_display_before_first:\n"
        "pushl %ebp\n"
        "movl %esp, %ebp\n"
        "subl $0xe8, %esp\n"
        "movl $1, %ecx\n"
        "movl $0, -0x90(%ebp)\n"
        "movl $0, -0xc8(%ebp)\n"
        "movl $0, -0xa8(%ebp)\n"
        "movl %ecx, %eax\n"
        "addl -0x90(%ebp), %eax\n"
        "leave\n"
        "ret\n");

int main(int argc, char **argv)
{
    const char *setting = argc > 5 ? argv[1] : "ASLFixedWindowedResolutions";
    printf("%s: the first display is compared with %d\n", setting, display_before_first());
    return 0;
}
