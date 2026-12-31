.text

.macro save_registers
    movl 4(%esp), %ecx
    movl %ebx, 12(%ecx)
    movl %edi, 24(%ecx)
    movl %esi, 28(%ecx)
    movl %ebp, 32(%ecx)
    leal 4(%esp), %eax
    movl %eax, 36(%ecx)
    movl (%esp), %eax
    movl %eax, 48(%ecx)
    fnstcw 0(%ecx)
    stmxcsr 8(%ecx)
.endm

.globl __setjmp
.p2align 4
__setjmp:
    save_registers
    xorl %eax, %eax
    ret

.globl _setjmp
.p2align 4
_setjmp:
    save_registers
    subl $28, %esp
    leal 4(%ecx), %eax
    movl %eax, 8(%esp)
    movl $0, 4(%esp)
    movl $1, (%esp)
    call _sigprocmask
    addl $28, %esp
    xorl %eax, %eax
    ret

.globl __longjmp
.p2align 4
__longjmp:
    movl 4(%esp), %ecx
    movl 8(%esp), %eax
    testl %eax, %eax
    jnz 1f
    incl %eax
1:
    fldcw 0(%ecx)
    ldmxcsr 8(%ecx)
    movl 12(%ecx), %ebx
    movl 24(%ecx), %edi
    movl 28(%ecx), %esi
    movl 32(%ecx), %ebp
    movl 36(%ecx), %esp
    jmp *48(%ecx)

.globl _longjmp
.p2align 4
_longjmp:
    movl 4(%esp), %ecx
    movl 8(%esp), %eax
    subl $28, %esp
    movl %ecx, (%esp)
    movl %eax, 4(%esp)
    call _s32_long_jump
    addl $28, %esp
    jmp __longjmp

.globl _sigsetjmp
.p2align 4
_sigsetjmp:
    movl 4(%esp), %ecx
    movl 8(%esp), %eax
    movl %eax, 72(%ecx)
    testl %eax, %eax
    jz __setjmp
    jmp _setjmp

.globl _siglongjmp
.p2align 4
_siglongjmp:
    movl 4(%esp), %ecx
    cmpl $0, 72(%ecx)
    jz __longjmp
    jmp _longjmp
