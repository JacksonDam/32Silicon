    .text

    .globl _objc_msgSend
    .p2align 4, 0x90
_objc_msgSend:
    movl 4(%esp), %eax
    testl %eax, %eax
    je Lnil
    pushl 8(%esp)
    pushl %eax
    call _s32_objc_lookup
    addl $8, %esp
    jmp *%eax
Lnil:
    xorl %eax, %eax
    xorl %edx, %edx
    ret

    /* where a direct _s32_objc_lookup sends a message that its caches do not know */
    .globl _s32_objc_send_slow
    .p2align 4, 0x90
_s32_objc_send_slow:
    pushl 8(%esp)
    pushl 8(%esp)
    call _s32_objc_lookup_slow
    addl $8, %esp
    jmp *%eax

    .globl _objc_msgSend_fpret
    .p2align 4, 0x90
_objc_msgSend_fpret:
    movl 4(%esp), %eax
    testl %eax, %eax
    je Lnil_fp
    pushl 8(%esp)
    pushl %eax
    call _s32_objc_lookup
    addl $8, %esp
    jmp *%eax
Lnil_fp:
    xorl %eax, %eax
    xorl %edx, %edx
    fldz
    ret

    .globl _objc_msgSend_stret
    .p2align 4, 0x90
_objc_msgSend_stret:
    movl 8(%esp), %eax
    testl %eax, %eax
    je Lnil_stret
    pushl 12(%esp)
    pushl %eax
    call _s32_objc_lookup_stret
    addl $8, %esp
    jmp *%eax
Lnil_stret:
    movl 4(%esp), %eax
    ret $4

    .globl _objc_msgSendSuper
    .p2align 4, 0x90
_objc_msgSendSuper:
    movl 4(%esp), %eax
    movl (%eax), %ecx
    testl %ecx, %ecx
    je Lnil
    pushl 8(%esp)
    pushl %eax
    call _s32_objc_lookup_super
    addl $8, %esp
    movl 4(%esp), %ecx
    movl (%ecx), %ecx
    movl %ecx, 4(%esp)
    jmp *%eax

    .globl _objc_msgSendSuper_stret
    .p2align 4, 0x90
_objc_msgSendSuper_stret:
    movl 8(%esp), %eax
    movl (%eax), %ecx
    testl %ecx, %ecx
    je Lnil_stret
    pushl 12(%esp)
    pushl %eax
    call _s32_objc_lookup_super_stret
    addl $8, %esp
    movl 8(%esp), %ecx
    movl (%ecx), %ecx
    movl %ecx, 8(%esp)
    jmp *%eax

    .globl _s32_objc_throw_eax
    .p2align 4, 0x90
_s32_objc_throw_eax:
    andl $-16, %esp
    subl $12, %esp
    pushl %eax
    call _objc_exception_throw
    ud2

    /* goes on in the method at eax, whose caller is at edx */
    .globl _s32_objc_go_on
    .p2align 4, 0x90
_s32_objc_go_on:
    pushl %edx
    jmp *%eax
