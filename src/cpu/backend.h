#ifndef S32_BACKEND_H
#define S32_BACKEND_H

#include "cpu.h"
#include "../gmem.h"
#include "../log.h"

struct cpu_backend {
    const char *name;
    const char *(*title)(void);
    int (*init)(void);
    void (*write_stub)(uint32_t address, uint32_t id);
    int (*thread_init)(struct gthread *t);
    void (*thread_free)(struct gthread *t);
    uint64_t (*call)(struct gthread *t, uint32_t function, const uint32_t *args,
                     unsigned count, double *fp);
    void (*start)(struct gthread *t, uint32_t eip, uint32_t esp) __attribute__((noreturn));
    void (*flush)(uint32_t address, uint32_t size);
    void (*code_static)(uint32_t address, uint32_t size);
    void (*report_current)(const char *what);
    int (*fpu)(struct gthread *t, struct cpu_fpu *fpu, int set);
    int (*thread_state)(struct gthread *t, uint32_t regs[16], uint8_t fx[288]);
    void (*resume)(struct gthread *t, const struct cpu_state *s) __attribute__((noreturn));
    void (*breakpoints)(struct gthread *t, const uint32_t values[8]); /* the debug registers, which can go back to the program */
    int (*many_left)(struct gthread *t, uint32_t esp);
    int (*signal_here)(struct gthread *t, void *context, int system_call);
    uint32_t (*leaf_work)(struct gthread *t, uint32_t (*work)(void *), void *opaque);
    unsigned (*new_code)(struct gthread *t, uint32_t *out, unsigned most); /* where the code run for the first time starts, the last first */
};

extern const struct cpu_backend interp_backend;
#if defined(__x86_64__)
extern const struct cpu_backend compat32_backend;
#endif

static inline uint32_t cpu_frame_top(struct gthread *t, unsigned words)
{
    uint32_t top = t->depth ? t->sp - 128 : t->stack_high;
    uint32_t lowest = top - words * 4;
    uint32_t sp = (lowest & ~15u) | 12u;
    if (sp > lowest) sp -= 16;
    int own = top >= t->stack_low && top <= t->stack_high;
    if (own && sp < t->stack_low + 0x1000) s32_fatal("guest stack exhausted by nested calls");
    return sp;
}

void cpu_report_crash(const char *what, uint32_t eip, const uint32_t regs[8],
                      uint32_t eflags, uint32_t fault_address);
void cpu_report_lost(uint32_t eip, const uint32_t regs[8], uint32_t eflags, uint32_t fault_address);
void cpu_report_threads(void);
void cpu_report_taken(int kind, uint32_t eip, const uint32_t regs[8], uint32_t eflags, uint32_t fault_address);
void cpu_report_sample(const char *what, uint32_t eip, const uint32_t regs[8], uint32_t eflags);

/* How often another process has written into this one's memory, and how much of that is dealt with. The translated code
   there is forgotten when a function returns to the program. */
void s32_forget_written_code(void);
static inline int cpu_others_wrote(void)
{
    const uint32_t *count = g2h(S32_OTHERS_WROTE);
    return __atomic_load_n(&count[0], __ATOMIC_RELAXED) != __atomic_load_n(&count[1], __ATOMIC_RELAXED);
}

#endif
