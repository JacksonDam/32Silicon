#ifndef S32_X64_CALL_H
#define S32_X64_CALL_H

#include "x64.h"

#include <mach/mach.h>
#include <pthread.h>
#include <signal.h>

/* The registers of a native call. */
struct x64_host {
    uint64_t x[10]; /* x[8]: where a large result goes */
    x64_xmm q[8];
};

enum x64_move_kind {
    M_COPY,
    M_SIGNED, /* a number of 1, 2 or 4 bytes that fills 8 there */
    M_UNSIGNED,
    M_ADDRESS, /* the address of the structure, which lies on the Intel stack */
    M_CONTENTS, /* and back: the structure behind the pointer */
    M_LONG_DOUBLE,
    M_FUNCTION,
    M_CALLBACKS, /* a pointer to a structure that holds functions */
    M_BLOCK,
    M_VA_LIST,
    M_EXCHANGED, /* a number of which two values change places: more is the sum of the two, 1 or 3 */
};

static inline uint64_t x64_exchanged(uint64_t value, const void *sum)
{
    uint64_t first = (uint64_t)sum / 2;
    return value == first || value == first + 1 ? (uint64_t)sum - value : value;
}

struct x64_move {
    uint8_t kind;
    uint8_t from_stack, to_stack; /* 0: in the registers, struct x64_cpu or struct x64_host */
    uint16_t from, to, size;
    const void *more;
};

struct x64_moves {
    unsigned count;
    struct x64_move *move;
};

struct x64_callbacks {
    unsigned count;
    struct {
        uint16_t offset;
        const struct x64_signature *how;
    } at[];
};

enum x64_result { R_REGISTERS, R_LONG_DOUBLE, R_LONG_DOUBLES, R_MEMORY, R_MEMORY_HERE }; /* the last: in memory for Intel, in registers natively */
enum x64_varies { V_NONE, V_WORDS, V_PRINTF, V_SCANF, V_SENTINEL, V_PAIRS, V_DOUBLES, V_UNKNOWN };

enum { N_NOT, N_U8, N_S8, N_U16, N_S16, N_KINDS };
static inline uint64_t x64_narrow(unsigned how, uint64_t v)
{
    return how == N_U8 ? (uint8_t)v : how == N_S8 ? (uint64_t)(int8_t)v : how == N_U16 ? (uint16_t)v : how == N_S16 ? (uint64_t)(int16_t)v : v;
}

struct x64_signature {
    const char *text;
    uint8_t plain_out, plain_in; /* the default rule does it */
    uint8_t narrow; /* and this to the result of a plain_in: N_* */
    uint8_t widens; /* and this to its arguments: they have less than 32 bits */
    const void *entry; /* x64_jit_entry has made this for it */
    uint8_t result, varies;
    uint8_t text_format; /* 1: the format is a string object, 2: wide characters */
    uint8_t integers, vectors; /* the Intel registers that the named arguments take */
    uint16_t format; /* the argument that holds the format, or the number of words, or of those behind the empty one */
    uint16_t format_at, format_stack;
    uint16_t host_stack, guest_stack;
    uint16_t result_size;
    struct x64_moves out, in; /* the arguments of a call to the system, and of one from it */
    struct x64_moves back, give; /* the results */
};

const struct x64_signature *x64_signature_text(const char *text, size_t length);
uint64_t x64_by_name(const char *name, uint64_t address); /* name without the underscore: address, or one that stands for it */
void x64_signatures_fork(int when);
double x64_from_long_double(const void *ten_bytes);
void x64_to_long_double(double value, void *ten_bytes);

/* An address in executable memory that stands for a function of the program */
struct entry {
    uint64_t function;
    const struct x64_signature *how;
    uint64_t address;
    struct entry *next;
};

struct slot {
    const void *common; /* gets the address of the slot in x17 */
    struct entry *entry;
};

/* entry.S */
void x64_invoke(uint64_t function, struct x64_host *h, const void *stack, size_t bytes, uint64_t take);
void x64_invoke_plain(struct x64_cpu *c, uint64_t function, uint64_t take);
extern const char x64_entry_page[], x64_entry_common[];
const void *x64_jit_entry(struct x64_signature *how); /* jit.c: does the same for functions that are plain_in, 0: it cannot */
unsigned long x64_thread_key(void);

/* call.c */
void x64_call_start(void);
void x64_replace(const struct x64_replacement *list);
uint64_t x64_replaced(const char *name); /* the address that stands for it, or 0 */
uint64_t x64_alias(uint64_t function, const struct x64_signature *how); /* another address for it, with this description */
void x64_enter(struct x64_cpu *c, uint64_t function, uint64_t rsp); /* with the arguments in place; rsp is that of the caller */

/* signals.c */
void x64_signals_start(void);
int x64_sigaction(struct x64_cpu *c);
int x64_set_signal(struct x64_cpu *c);
int x64_sigaltstack(struct x64_cpu *c);

/* A run of the engine that a longjmp of the program can come back to. */

struct x64_port {
    mach_port_t port;
    exception_behavior_t behavior;
    thread_state_flavor_t flavor;
};

struct x64_thread {
    struct x64_cpu cpu; /* first */
    struct x64_thread *next;
    pthread_t thread;
    uint8_t *stack;
    size_t stack_size; /* without the guard page below */
    int ending;
    volatile uint32_t signals; /* that wait, with what is known about them */
    siginfo_t waiting[32];
    stack_t other_stack; /* sigaltstack */
    char *dl_error, *dl_error_given;
    volatile uint32_t in_system; /* in a function of the system, everything of the program is in cpu */
    uint32_t park; /* who waits for it to stop between two instructions */
    volatile uint32_t parked; /* everything is in cpu, and what is changed there counts */
    struct x64_port ports[EXC_TYPES_COUNT];
    uint16_t trap;
    uint32_t trap_error; /* of an access: 4, and 2 for a write */
    uint64_t trap_address;
};
#define X64_THREAD(c) ((struct x64_thread *)(c))
struct x64_thread *x64_thread_of(mach_port_t port); /* NULL: it has not run anything of the program yet */
void x64_park(struct x64_thread *t);
void x64_signals_in_system(struct x64_cpu *c);
int x64_exception(struct x64_cpu *c, int number, int code, uint64_t address); /* 1: the program has dealt with it */
int x64_get_state(struct x64_cpu *c), x64_set_state(struct x64_cpu *c), x64_suspend(struct x64_cpu *c), x64_set_ports(struct x64_cpu *c), x64_get_ports(struct x64_cpu *c),
    x64_swap_ports(struct x64_cpu *c);
int x64_stack_of(pthread_t thread, uint64_t *start, uint64_t *size); /* 0: it has not run anything of the program yet */

#endif
