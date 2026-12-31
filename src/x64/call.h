#ifndef S32_X64_CALL_H
#define S32_X64_CALL_H

#include "x64.h"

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
};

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
enum x64_varies { V_NONE, V_WORDS, V_PRINTF, V_SCANF, V_SENTINEL, V_DOUBLES, V_UNKNOWN };

struct x64_signature {
    const char *text;
    uint8_t plain_out, plain_in; /* the default rule does it */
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

/* entry.S */
void x64_invoke(uint64_t function, struct x64_host *h, const void *stack, size_t bytes, uint64_t take);
void x64_invoke_plain(struct x64_cpu *c, uint64_t function, uint64_t take);
extern const char x64_entry_page[], x64_entry_common[];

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
struct x64_frame {
    uint64_t rsp;
    struct x64_frame *outer;
    uint64_t serial;
    uint32_t depth;
};

struct x64_thread {
    struct x64_cpu cpu; /* first */
    struct x64_frame *frame;
    uint64_t frames;
    uint8_t *stack;
    size_t stack_size; /* without the guard page below */
    int ending;
    volatile uint32_t signals; /* that wait, with what is known about them */
    siginfo_t waiting[32];
    stack_t other_stack; /* sigaltstack */
    char *dl_error, *dl_error_given;
    volatile uint32_t in_system; /* in a function of the system, everything of the program is in cpu */
};
#define X64_THREAD(c) ((struct x64_thread *)(c))

#endif
