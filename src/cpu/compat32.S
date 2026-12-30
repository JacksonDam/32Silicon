#if defined(__x86_64__)
.text
.p2align 4, 0x90
.globl _s32_run_compat32
_s32_run_compat32:
    pushq %rbp
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    subq $24, %rsp
    movq %rsp, (%rcx)
    movq %rcx, 16(%rsp)
    cmpb $0, _s32_load_data_segments(%rip)
    je 1f
    movw %ss, %ax
    movw %ax, %ds
    movw %ax, %es
1:
    movl %edi, (%rsp)
    movl %edx, 4(%rsp)
    movl %esi, %r14d
    xchgq %r14, %rsp
    ljmp *(%r14)
    ud2

.p2align 4, 0x90
.globl _s32_c32_leave
_s32_c32_leave:
    movq %rdi, %rsp
    movq %rsi, %rax
    addq $24, %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    popq %rbp
    retq

.p2align 4, 0x90
.globl _s32_c32_switch
_s32_c32_switch:
    ud2

.p2align 4, 0x90
.globl _s32_c32_gateway
_s32_c32_gateway:
    /* unwinds as the frame of s32_run_compat32 below it: host exceptions leave the guest's code */
    .cfi_startproc
    xchgq %r14, %rsp
    pushq %rbx
    pushq %rbp
    pushq %rsi
    pushq %rdi
    .cfi_def_cfa %rsp, 112
    .cfi_offset %rbp, -16
    .cfi_offset %rbx, -24
    .cfi_offset %r12, -32
    .cfi_offset %r13, -40
    .cfi_offset %r14, -48
    .cfi_offset %r15, -56
    movl (%r14), %edi
    leaq 8(%r14), %rsi
    movl 4(%r14), %edx
    callq _s32_c32_dispatch
    subq $16, %rsp
    movq %rax, (%rsp)
    callq _s32_c32_finish
    movl %eax, 8(%rsp)
    movq (%rsp), %rax
    movl 4(%r14), %r11d
    addl 8(%rsp), %r14d
    movl %r11d, 4(%r14)
    addq $16, %rsp
    movq %rax, %rdx
    shrq $32, %rdx
    movl %eax, %eax /* Rosetta takes all 64 bits for a 32-bit jump through it */
    popq %rdi
    popq %rsi
    popq %rbp
    popq %rbx
    movl _s32_c32_landing(%rip), %ecx
    movl %ecx, (%rsp)
    movzwl _s32_c32_cs32(%rip), %ecx
    movl %ecx, 4(%rsp)
    leal 4(%r14), %r14d
    xchgq %r14, %rsp
    ljmp *(%r14)
    .cfi_endproc
#endif
