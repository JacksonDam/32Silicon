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
    uint64_t gs; /* what gs:0 stands for */
    void *engine; /* the engine's part of this thread, the x87 registers among it */
    volatile uint32_t wanted; /* not 0: a signal waits, and the engine calls x64_wanted before the next block */
    uint64_t handed_over; /* objc.m: an object on its way from one method to the next */
    uint64_t passing; /* throw.m: an exception of the program that is not an object, on its way through the system's frames */
    uint64_t translated[12]; /* the engine's: what translated code hands to it and gets from it */
};

/* What an Intel function sees and returns, for both directions of a call. */
struct x64_cpu *x64_this_thread(void); /* call.c: with a stack of the program's for each thread */

/* cpu.c */
enum { FORK_BEFORE, FORK_PARENT, FORK_CHILD };
void x64_engine_start(void);
void x64_engine_fork(int when);
uint64_t x64_flags(struct x64_cpu *c); /* brings c->flags up to date */
void x64_set_flags(struct x64_cpu *c, uint64_t flags);
void x64_run(struct x64_cpu *c); /* from c->rip until the program returns to X64_RETURN; a longjmp may leave it for good */
void x64_engine_end(struct x64_cpu *c); /* the thread is over */
enum { X64_NO_CODE, X64_CODE, X64_CODE_WRITABLE /* by the program itself */ };
void x64_code(uint64_t start, uint64_t size, int kind); /* where the program's code is */
int x64_is_code(uint64_t address);
int x64_may_change(uint64_t address); /* code that the program can write to */
void x64_code_changed(uint64_t start, uint64_t size);
void x64_aliased(uint64_t start, uint64_t size, int yes); /* its contents may change through another address */
void x64_shared(void); /* before another thread or process sees the memory of the program */
void x64_kernel_writes(uint64_t start, uint64_t size); /* before a system call writes there, which may be a page of code */
long double x64_st0(struct x64_cpu *c); /* pops */
void x64_push_st0(struct x64_cpu *c, double value);
int x64_engine_fault(struct x64_cpu *c, void *context); /* 1: a fault that the engine made for itself: go back and try again */
int x64_at_fault(struct x64_cpu *c, void *context); /* in the handler of a fault: 1, an instruction of the program caused it, and c is as before it */
int x64_read_class(struct x64_cpu *c); /* 1: the instruction was to read the class from the address of an object that is a tagged pointer, and has it now */
uint64_t x64_tagged_class(uint64_t object); /* swift.m: 0, it is none */
__attribute__((noreturn)) void x64_resume(struct x64_cpu *c); /* gives up the native code of the running engine and goes on at c->rip */
/* Each call from the system into the program is a level. */
int x64_inside(struct x64_cpu *c); /* 0: this thread does not run the program */
uint64_t x64_level(struct x64_cpu *c, uint64_t *serial); /* the current one, for x64_resume_at */
void x64_resume_at(struct x64_cpu *c, uint64_t level, uint64_t serial); /* x64_resume in an outer level; comes back when it is the current one or over */
void x64_leave_level(struct x64_cpu *c); /* an exception goes on to the function that made the call */
extern const char x64_return[]; /* the address the program returns to when a call from the system is over */
#define X64_RETURN ((uint64_t)x64_return)

/* call.c: the program has called or jumped to an address that is not its code. The return address is at [rsp]; on return
   it is popped, rip is there and the result is in place. */
void x64_call_host(struct x64_cpu *c, uint64_t function);
struct x64_signature;
void x64_call_host_as(struct x64_cpu *c, uint64_t function, const struct x64_signature *how); /* the same without a search; NULL: registers as they are */
enum { X64_BY_DISPATCHER, X64_DIRECT, X64_DIRECT_STACK, X64_DIRECT_MODE, X64_MESSAGE, X64_MESSAGE_SUPER, X64_MESSAGE_STRUCTURE, X64_MESSAGE_SUPER_STRUCTURE, X64_GIVE, X64_TAKE, X64_THREAD_VARIABLE,
       X64_NO_STACK_BLOCK = 16 /* with one of the first ones: but not when the receiver is a block on the stack */ };
uint64_t x64_function_start(uint64_t address); /* load.c */
int x64_direct(uint64_t function); /* how translated code may call it: right away, with the words on the stack as well, without a change of FPCR, or
                                      as one of the functions of the runtime that it does itself */
int x64_keeps_mode(uint64_t function); /* math.c */
int x64_direct_as(const struct x64_signature *how);
void x64_wanted(struct x64_cpu *c); /* between two instructions, everything written back to c; may change rip and registers */

void x64_system_call(struct x64_cpu *c); /* replaced.c: the instruction syscall */

/* signals.c: a signal for the instruction at c->rip. Comes back when a handler of the program has returned, with what it left
   in c; without a handler the program ends. */
void x64_signal(struct x64_cpu *c, int number, int code, uint64_t address);

/* Functions that an Intel program needs in another form than the system's. x64_symbol gives the address of run, and
   x64_call_host calls it: 0, the result is in place and the return address is popped as usual; 1, rip and rsp are set. */
struct x64_replacement {
    const char *name; /* names are always as a file's symbol table has them, with the underscore */
    int (*run)(struct x64_cpu *c);
};

/* call.c: the system calls the program. What a function pointer's type says decides where the arguments are; without a
   description every register is passed on as it is. */
const struct x64_signature *x64_signature_of(uint64_t host_function);
uint64_t x64_event_tap(const char *name, uint64_t function); /* event_tap.c: function, or what takes its place for a program */
const struct x64_signature *x64_signature_objc(const char *types); /* a method's type encoding */
const char *x64_numbers_method(const char *selector, int (*is)(const char *class, void *context), void *context); /* with other numbers for arm64, or NULL */
const struct x64_signature *x64_signature_method(const char *selector, const char *types); /* also for what types leave out */
void *x64_entry(uint64_t guest_function, const struct x64_signature *how); /* an address that the system can call */
uint64_t x64_entry_target(const void *entry); /* 0: not one of ours */
uint64_t x64_call(uint64_t guest_function, int count, const uint64_t *arguments); /* integers only */

/* load.c */
int x64_main(const char *path, int argc, char **argv, char **envp);
int x64_check(const char *path); /* loads it without running anything and prints what is missing */
uint64_t x64_symbol(const char *name, int *weak); /* in the program and its libraries, then in the system */
uint64_t x64_missing(const char *name); /* an address for a function that is not there: a call of it ends the program with its name */

const char *x64_image_path(const void *header); /* the file of a loaded image, NULL when it is not the program's */

void x64_jit_method(uint64_t code, uint64_t selector, uint64_t program, int how); /* what a message found: a function of the program, or how to call it */
int x64_runtime_function(uint64_t function); /* objc.m: X64_MESSAGE to X64_TAKE, or 0 */
void x64_caught(struct x64_cpu *c, void *exception); /* throw.m: a native exception came to the translated code that called the system */

/* objc.m */
int x64_objc_image(const void *header, intptr_t slide); /* registers the classes, categories and protocols of a loaded image */
void x64_objc_load(const void *header); /* +load, right before the image's initialisers */
extern const struct x64_replacement x64_objc_functions[]; /* ends with a name of NULL */
uint64_t x64_objc_symbol(const char *name); /* asked first for _OBJC_IVAR_$_..., last for other names of classes */
uint64_t x64_objc_missing(const char *name); /* something that takes the place of a class that this macOS does not have, 0 for other names */
void x64_block_out(uint64_t block, const struct x64_signature *how); /* the system is about to get this block */
const struct x64_signature *x64_block_signature(struct x64_cpu *c, uint64_t function); /* when function belongs to the block in rdi */
int x64_takes_result(uint64_t return_address); /* the program takes over the object that comes back, instead of the autorelease pool */
void x64_give_result(struct x64_cpu *c, uint64_t object); /* and here it is, retained */
int x64_guarded(struct x64_cpu *c, void (*call)(void *), void *context); /* 1: something was thrown, rip and rsp are set */

#endif
