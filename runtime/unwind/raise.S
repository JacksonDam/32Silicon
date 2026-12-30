/* What libc++abi throws with. The unwinder must find its caller where it would be without this. */
    .text
    .globl _s32_raise_exception
    .p2align 4, 0x90
_s32_raise_exception:
    movl 4(%esp), %eax
    subl $8, %esp
    pushl %eax
    call _s32_note_exception
    addl $12, %esp
    jmp __Unwind_RaiseException
