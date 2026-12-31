#define CPU_RCX 8
#define CPU_RDX 16
#define CPU_RSP 32
#define CPU_RSI 48
#define CPU_R8 64
#define CPU_XMM 144
#define HOST_Q 80

.text
.p2align 4
.globl _x64_invoke
_x64_invoke: /* function, struct x64_host *, stack, its size, a multiple of 16, whether the object is taken over */
    .cfi_startproc
    stp x29, x30, [sp, #-32]!
    stp x19, x20, [sp, #16]
    mov x29, sp
    .cfi_def_cfa w29, 32
    .cfi_offset w30, -24
    .cfi_offset w29, -32
    .cfi_offset w19, -16
    .cfi_offset w20, -8
    mov x19, x1
    mov x20, x4
    mov x16, x0
    sub sp, sp, x3
    mov x9, sp
1:  cbz x3, 2f
    ldp x10, x11, [x2], #16
    stp x10, x11, [x9], #16
    sub x3, x3, #16
    b 1b
2:  ldp q0, q1, [x19, #HOST_Q]
    ldp q2, q3, [x19, #HOST_Q + 32]
    ldp q4, q5, [x19, #HOST_Q + 64]
    ldp q6, q7, [x19, #HOST_Q + 96]
    ldp x0, x1, [x19]
    ldp x2, x3, [x19, #16]
    ldp x4, x5, [x19, #32]
    ldp x6, x7, [x19, #48]
    ldr x8, [x19, #64]
    cbnz x20, 1f
    blr x16
    b 2f
1:  blr x16
    mov x29, x29 /* the runtime looks for this: it does not use the autorelease pool then */
    bl _objc_retainAutoreleasedReturnValue
2:
    stp x0, x1, [x19]
    stp q0, q1, [x19, #HOST_Q]
    stp q2, q3, [x19, #HOST_Q + 32]
    mov sp, x29
    ldp x19, x20, [sp, #16]
    ldp x29, x30, [sp], #32
    .cfi_def_cfa wsp, 0
    .cfi_same_value w30
    .cfi_same_value w29
    .cfi_same_value w19
    .cfi_same_value w20
    ret
    .cfi_endproc

/* Up to 16 whole numbers and pointers and 8 floating-point numbers. */
.p2align 4
.globl _x64_invoke_plain
_x64_invoke_plain: /* struct x64_cpu *, function, whether the object is taken over */
    .cfi_startproc
    stp x29, x30, [sp, #-32]!
    stp x19, x20, [sp, #16]
    mov x29, sp
    .cfi_def_cfa w29, 32
    .cfi_offset w30, -24
    .cfi_offset w29, -32
    .cfi_offset w19, -16
    .cfi_offset w20, -8
    mov x19, x0
    mov x20, x2
    mov x16, x1
    ldr x9, [x19, #CPU_RSP]
    sub sp, sp, #64
    add x10, x9, #24
    ldp q0, q1, [x10]
    ldp q2, q3, [x10, #32]
    stp q0, q1, [sp]
    stp q2, q3, [sp, #32]
    ldp x6, x7, [x9, #8]
    ldp q0, q1, [x19, #CPU_XMM]
    ldp q2, q3, [x19, #CPU_XMM + 32]
    ldp q4, q5, [x19, #CPU_XMM + 64]
    ldp q6, q7, [x19, #CPU_XMM + 96]
    ldp x3, x2, [x19, #CPU_RCX]
    ldp x1, x0, [x19, #CPU_RSI]
    ldp x4, x5, [x19, #CPU_R8]
    cbnz x20, 1f
    blr x16
    b 2f
1:  blr x16
    mov x29, x29 /* the runtime looks for this: it does not use the autorelease pool then */
    bl _objc_retainAutoreleasedReturnValue
2:
    str x0, [x19]
    str x1, [x19, #CPU_RDX]
    stp q0, q1, [x19, #CPU_XMM]
    mov sp, x29
    ldp x19, x20, [sp, #16]
    ldp x29, x30, [sp], #32
    .cfi_def_cfa wsp, 0
    .cfi_same_value w30
    .cfi_same_value w29
    .cfi_same_value w19
    .cfi_same_value w20
    ret
    .cfi_endproc

.p2align 4
.globl _x64_entry_common
_x64_entry_common: /* x17: the slot */
    .cfi_startproc
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    .cfi_def_cfa w29, 16
    .cfi_offset w30, -8
    .cfi_offset w29, -16
    sub sp, sp, #208
    stp x0, x1, [sp]
    stp x2, x3, [sp, #16]
    stp x4, x5, [sp, #32]
    stp x6, x7, [sp, #48]
    str x8, [sp, #64]
    stp q0, q1, [sp, #HOST_Q]
    stp q2, q3, [sp, #HOST_Q + 32]
    stp q4, q5, [sp, #HOST_Q + 64]
    stp q6, q7, [sp, #HOST_Q + 96]
    mov x0, x17
    mov x1, sp
    add x2, x29, #16
    bl _x64_entered
    ldp q0, q1, [sp, #HOST_Q]
    ldp q2, q3, [sp, #HOST_Q + 32]
    ldp x0, x1, [sp]
    mov sp, x29
    ldp x29, x30, [sp], #16
    .cfi_def_cfa wsp, 0
    .cfi_same_value w30
    .cfi_same_value w29
    ret
    .cfi_endproc

/* This page is mapped again behind a page with 1024 slots of 16 bytes. */
.section __TEXT,__entries,regular,pure_instructions
.p2align 14
.globl _x64_entry_page
_x64_entry_page:
.rept 1024
    adr x17, . - 0x4000
    ldr x16, [x17]
    br x16
    nop
.endr
.p2align 14
