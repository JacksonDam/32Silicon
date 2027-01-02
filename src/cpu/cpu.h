#ifndef S32_CPU_H
#define S32_CPU_H

#include <signal.h>
#include <stddef.h>
#include <stdint.h>

struct gcall {
    uint32_t *args;
    uint32_t sp;
    uint32_t ret;
    uint32_t id;
    uint32_t eax;
    uint32_t edx;
    uint32_t pop;
    int fp;
    double fpv;
    uint8_t fpx[10];
};

typedef void (*bridge_fn)(struct gcall *c);

enum cpu_kind {
    CPU_COMPAT32 = 1,
    CPU_INTERP = 2,
};

enum {
    STUB_SIZE = 16,
    STUB_CAPACITY = 0x10000,
    STUB_BASE = 0xff000000u,
    STUB_END = STUB_BASE + STUB_SIZE * STUB_CAPACITY,
    RUNTIME_CODE = STUB_END,
    RUNTIME_CODE_SIZE = 0x10000,
    RUNTIME_DATA = RUNTIME_CODE + RUNTIME_CODE_SIZE,
    RUNTIME_DATA_SIZE = 0x00100000,
    EXIT_STUB = RUNTIME_CODE,
    S32_OTHERS_WROTE = RUNTIME_DATA + 0x60,
};

struct gthread {
    uint32_t stack_low;
    uint32_t stack_high;
    int stack_given; /* the program's memory */
    uint32_t sp;
    uint32_t errno_cell;
    uint32_t tsd;
    uint32_t pthread_self;
    int keep_tsd;
    int depth;
    void *backend;
    uintptr_t host_thread;
    uint32_t sig_pending;
    uint32_t sig_mask;
    uint32_t sig_wait;
    uint32_t sig_force;
    int sig_sleep;
    int sig_alternate; /* it has an alternate stack, so handlers on that must run on this thread */
    volatile int sig_held; /* above 0 its signals have to wait for a moment */
    int sig_again; /* the next HERE_SIGNAL is the runtime's */
    uint32_t sig_sp; /* the stack pointer of what the handler that starts now interrupts */
    int sig_crowd; /* handlers in a row that ended with the next signal waiting, and until when it waits after many */
    uint64_t sig_rest;
    int sched_policy;
    int sched_priority;
    int main;
    struct exception_ports *exception_ports;
    const struct cpu_fault *fault; /* while a port of the program's hears of a fault */
    struct cpu_state *fault_state;
    uint32_t system_call; /* its number, from the instruction to its function */
    uint32_t start_function; /* what pthread_create was given, and who called it */
    uint32_t start_argument;
    uint32_t start_caller;
    void (*begun)(void *); /* called once the thread's first code has run up to its first call of a function of macOS */
    void *begun_context;
};

/* A system call by an instruction of the program: number, with SYSTEM_CALL_MACH for one of Mach's. */
enum { SYSTEM_CALL_MACH = 0x10000 };
void s32_system_call(struct gthread *t, uint32_t number, uint32_t next, uint32_t *esp, uint32_t *eip);

int cpu_init(enum cpu_kind kind);
enum cpu_kind cpu_current_kind(void);

/* what rdtsc counts in a second where instructions are translated: 2 GHz, as Gestalt says */
#define INTERP_CLOCK_HZ 2000000000u
const char *cpu_name(void);
int cpu_available(enum cpu_kind kind);

void cpu_write_stub(uint32_t address, uint32_t id);
void cpu_stubs_changed(uint32_t address, uint32_t size);

struct gthread *gthread_current(void);
struct gthread *gthread_attach(void);
uint32_t gthread_main_stack_high(void);
struct gthread *gthread_attach_sized(uint32_t stack_size);
struct gthread *gthread_attach_on(uint32_t stack_high, uint32_t stack_size);
void gthread_detach(void);
struct gthread *gthread_signal_current(void);
void gthread_hold_signals(void);
void gthread_let_signals(void);
void s32_signals_thread_added(struct gthread *t);
void s32_signals_thread_removed(struct gthread *t);
void s32_signals_thread_ends(struct gthread *t);

struct cpu_state {
    uint32_t regs[8];
    uint32_t eip;
    uint32_t eflags;
    uint8_t fx[288];
    uint16_t fs, gs;
};

enum { THREAD_GS = 0x37 }; /* what %gs is while it leads to the thread's data */
extern uint16_t s32_guest_cs, s32_guest_ds; /* %cs, and what the others are */

/* a hardware exception as a signal: its number and code, and what the exception state shows */
struct cpu_fault {
    int sig;
    int code;
    uint32_t addr;
    int trapno;
    uint32_t err;
    uint32_t vaddr;
};

/* The same for the next waiting signal of a thread that would go on with s. */
int s32_signal_inject(struct gthread *t, struct cpu_state *s);
/* Runs the handlers of the waiting signals now. s, if known, is what the thread goes on with: 2 when they changed it. */
int s32_signal_deliver_nested(struct gthread *t, struct cpu_state *s);
/* Where macOS begins to call a signal's handler. A fault that is reported there came together with another signal, whose
   handler runs next, and comes again afterwards. */
extern uintptr_t s32_signal_entry;
void s32_find_signal_entry(void);
/* In a host signal handler: runs them on the thread it stopped, in a system call or not. 0 when that cannot be done there. */
int cpu_signal_here(void *context, int system_call);
/* Sends a fault to the guest's handler: s becomes the state that runs it. 0 when no handler takes it. */
int s32_signal_fault(struct gthread *t, struct cpu_fault *f, struct cpu_state *s);
/* Runs the handler for a fault inside a host function: 0 when none takes it, 2 when it changed s. */
int s32_signal_fault_nested(struct gthread *t, struct cpu_fault *f, struct cpu_state *s);

/* where the thread's last signal handler left off */
struct signal_return {
    uint32_t eip, esp, count;
    uint64_t at;
};
const struct signal_return *s32_signal_last_return(void);
extern int s32_fault_handlers;
void interp_bridge_return(uint32_t eip);
/* around the start of another runtime that handles faults, and then for each fault that is not the program's */
void s32_faults_before_sharing(void);
void s32_faults_shared(int started);
int s32_fault_offered(int sig, siginfo_t *info, void *context); /* 1 when it has dealt with it */
int s32_fault_came_back(siginfo_t *info); /* for the start of our handlers: 1 when they have to return at once */
/* Leaves the innermost host calls and goes on with s in the innermost run of guest code. */
__attribute__((noreturn)) void cpu_resume(const struct cpu_state *s);
void cpu_breakpoints(struct gthread *t, const uint32_t values[8]);
void s32_debug_status(uint32_t bits);
/* Whether a jump of the program to esp leaves behind so many callbacks and handlers that their part of the host stack must go. */
int cpu_many_left(uint32_t esp);

/* Does work for a leaf bridge that may call guest code, which leaf bridges are not set up for. */
uint32_t cpu_leaf_work(uint32_t (*work)(void *), void *opaque);

void cpu_report_current(const char *what);
void cpu_report_end(const char *what); /* the same, and all that may say why the program gives up */
int cpu_follows_call(uint32_t address);
void cpu_report_main_thread(void);
void cpu_report_threads(void);
void cpu_describe(char *out, size_t size, uint32_t address);
uint64_t cpu_call(uint32_t function, const uint32_t *args, unsigned count);
void cpu_begun(struct gthread *t);
double cpu_call_fp(uint32_t function, const uint32_t *args, unsigned count);
__attribute__((noreturn)) void cpu_start(uint32_t eip, uint32_t esp);

void cpu_flush_code(uint32_t address, uint32_t size);
void cpu_code_static(uint32_t address, uint32_t size);

struct cpu_fpu {
    uint16_t cw;
    uint16_t sw;
    uint32_t mxcsr;
};

int cpu_fpu_get(struct cpu_fpu *fpu);
int cpu_fpu_set(const struct cpu_fpu *fpu);
int cpu_thread_state(struct gthread *t, uint32_t regs[16], uint8_t fx[288]);

void bridge_dispatch(uint32_t id, struct gcall *c);
void s32_leave_to_exit(const char *what); /* returns unless another thread ends the program */

#endif
