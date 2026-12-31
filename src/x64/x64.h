#ifndef S32_X64_H
#define S32_X64_H

#include <stddef.h>
#include <stdint.h>

/* A 64-bit Intel program lives in this process: its addresses are ours, and the system's functions and objects are the
   real ones. Only its code is translated. */

enum { X_RAX, X_RCX, X_RDX, X_RBX, X_RSP, X_RBP, X_RSI, X_RDI, X_R8, X_R9, X_R10, X_R11, X_R12, X_R13, X_R14, X_R15 };

typedef union {
    uint8_t b[16];
    uint16_t w[8];
    uint32_t d[4];
    uint64_t q[2];
    float f[4];
    double fd[2];
} x64_xmm;

struct x64_cpu {
    uint64_t r[16];
    uint64_t rip;
    uint64_t flags; /* as pushfq shows them; the engine may keep them lazily and brings them up to date before it leaves */
    x64_xmm x[16] __attribute__((aligned(16)));
    uint32_t mxcsr;
    uint32_t depth; /* calls from the system into the program that have not returned */
    uint64_t gs; /* what gs:0 stands for */
    void *engine; /* the engine's part of this thread, the x87 registers among it */
    volatile uint32_t wanted; /* not 0: a signal waits, and the engine calls x64_wanted before the next block */
};

/* What an Intel function sees and returns, for both directions of a call. */
struct x64_cpu *x64_this_thread(void);

/* cpu.c */
void x64_run(struct x64_cpu *c); /* from c->rip until the program returns to X64_RETURN; a longjmp may leave it for good */
void x64_code(uint64_t start, uint64_t size, int add); /* where the program's code is */
int x64_is_code(uint64_t address);
void x64_code_changed(uint64_t start, uint64_t size);
long double x64_st0(struct x64_cpu *c); /* pops */
void x64_push_st0(struct x64_cpu *c, double value);
extern const char x64_return[]; /* the address the program returns to when a call from the system is over */
#define X64_RETURN ((uint64_t)x64_return)

/* call.c: the program has called or jumped to an address that is not its code. The return address is at [rsp]; on return
   it is popped, rip is there and the result is in place. */
void x64_call_host(struct x64_cpu *c, uint64_t function);
void x64_wanted(struct x64_cpu *c); /* between two instructions, everything written back to c; may change rip and registers */

/* call.c: the system calls the program. What a function pointer's type says decides where the arguments are; without a
   description every register is passed on as it is. */
struct x64_signature;
const struct x64_signature *x64_signature_of(uint64_t host_function);
const struct x64_signature *x64_signature_objc(const char *types); /* a method's type encoding */
const struct x64_signature *x64_signature_method(const char *selector, const char *types); /* also for what types leave out */
void *x64_entry(uint64_t guest_function, const struct x64_signature *how); /* an address that the system can call */
uint64_t x64_entry_target(const void *entry); /* 0: not one of ours */
uint64_t x64_call(uint64_t guest_function, int count, const uint64_t *arguments); /* integers only */

/* load.c */
int x64_main(int argc, char **argv, char **envp); /* argv[0] is the program */
uint64_t x64_symbol(const char *name, int *weak); /* in the program and its libraries, then in the system */

/* objc.m */
int x64_objc_image(const void *header, intptr_t slide); /* registers the classes, categories and protocols of a loaded image */
int x64_objc_send(struct x64_cpu *c, uint64_t function); /* 1: it was objc_msgSend or a relative, and it is done or rip is set */

#endif
