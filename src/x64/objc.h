#ifndef S32_X64_OBJC_H
#define S32_X64_OBJC_H

#include "x64.h"

/* What a compiler writes for classes, the same on both processors. */
struct x64_methods {
    uint32_t entry_size, count; /* the highest bit: three relative offsets for each method */
};

struct x64_method {
    const char *name, *types;
    uint64_t code;
};

struct x64_class_data {
    uint32_t flags, start, size, reserved;
    const uint8_t *strong;
    const char *name;
    struct x64_methods *methods;
    void *protocols, *variables;
    const uint8_t *weak;
    void *properties;
};

struct x64_class {
    struct x64_class *meta, *super;
    void *cache;
    uint64_t cache_more, data;
};

struct x64_category {
    const char *name;
    struct x64_class *class;
    struct x64_methods *methods, *class_methods;
    void *protocols, *properties, *class_properties;
};

int x64_run_block_copy(struct x64_cpu *c);
int x64_run_block_assign(struct x64_cpu *c);
int x64_run_throw(struct x64_cpu *c);
int x64_run_rethrow(struct x64_cpu *c);
int x64_run_begin_catch(struct x64_cpu *c);
int x64_run_end_catch(struct x64_cpu *c);
int x64_run_personality(struct x64_cpu *c);
int x64_run_terminate(struct x64_cpu *c);
int x64_run_boundary(struct x64_cpu *c);
int x64_run_leave(struct x64_cpu *c);

void x64_end_of_frames(void); /* before anything of the program can throw */
void x64_blocks_in(uint64_t start, uint64_t size); /* the literals without variables in a loaded image */

static inline int x64_go(struct x64_cpu *c, uint64_t guest_function)
{
    c->rip = guest_function;
    return 1;
}

#endif
