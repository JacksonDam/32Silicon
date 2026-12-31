#import <objc/runtime.h>

#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <stdatomic.h>
#include <stdlib.h>

#include "objc.h"

extern void *_NSConcreteGlobalBlock[];
extern void _Block_object_assign(void *to, const void *object, const int flags);
extern void *_Block_copy(const void *block);
extern const char *_Block_signature(void *block);

enum {
    HAS_HELPERS = 1 << 25,
    IS_GLOBAL = 1 << 28,
    HAS_SIGNATURE = 1 << 30,
    FIELD_IS_BLOCK = 7,
    FIELD_IS_VARIABLE = 8,
};

struct descriptor {
    uint64_t reserved, size;
    uint64_t more[3]; /* copy and dispose if there are any, then the signature */
};

struct block {
    void *isa;
    uint32_t flags, reserved;
    uint64_t code;
    struct descriptor *descriptor;
};

struct variable { /* __block */
    void *isa;
    struct variable *forwarding;
    uint32_t flags, size;
    uint64_t keep, destroy;
};

struct known {
    struct known *next;
    uint64_t code;
    const struct x64_signature *how;
    uint64_t entry;
};

enum { PLACES = 1 << 12 };
static _Atomic(struct known *) program_blocks[PLACES], system_blocks[PLACES];

static struct known *find(_Atomic(struct known *) *table, uint64_t code)
{
    struct known *k = atomic_load_explicit(&table[(code >> 2 ^ code >> 14) & (PLACES - 1)], memory_order_acquire);
    while (k && k->code != code) k = k->next;
    return k;
}

static struct known *remember(_Atomic(struct known *) *table, uint64_t code, const struct x64_signature *how, uint64_t entry)
{
    _Atomic(struct known *) *place = &table[(code >> 2 ^ code >> 14) & (PLACES - 1)];
    struct known *k = malloc(sizeof(*k));
    *k = (struct known){atomic_load(place), code, how, entry};
    while (!atomic_compare_exchange_weak(place, &k->next, k)) {}
    return k;
}

static void change(uint64_t *code)
{
    if (x64_is_code(*code)) *code = (uint64_t)x64_entry(*code, NULL);
}

void x64_block_out(uint64_t address, const struct x64_signature *how)
{
    struct block *b = (struct block *)address;
    if (!b || !x64_is_code(b->code)) return;
    struct known *k = find(program_blocks, b->code);
    if (!k || (!k->how && how)) {
        struct descriptor *d = b->descriptor;
        if (b->flags & HAS_SIGNATURE) how = x64_signature_objc((const char *)d->more[b->flags & HAS_HELPERS ? 2 : 0]);
        if (b->flags & HAS_HELPERS) {
            change(&d->more[0]);
            change(&d->more[1]);
        }
        k = remember(program_blocks, b->code, how, (uint64_t)x64_entry(b->code, how));
    }
    b->code = k->entry;
}

void x64_blocks_in(uint64_t start, uint64_t size)
{
    for (uint64_t at = start; size >= sizeof(struct block) && at <= start + size - sizeof(struct block); at += 8) {
        const struct block *b = (const void *)at;
        if (b->isa == _NSConcreteGlobalBlock && b->flags & IS_GLOBAL) x64_block_out(at, NULL);
    }
}

static int readable(uint64_t address, void *to, uint64_t size)
{
    mach_vm_size_t got = 0;
    return mach_vm_read_overwrite(mach_task_self(), address, size, (mach_vm_address_t)to, &got) == KERN_SUCCESS && got == size;
}

const struct x64_signature *x64_block_signature(struct x64_cpu *c, uint64_t function)
{
    struct known *k = find(system_blocks, function);
    if (k) return k->how;
    for (int n = 0; n < 2; ++n) {
        uint64_t address = c->r[n ? X_RSI : X_RDI]; /* the second when a structure comes back */
        struct block b;
        if (address & 7 || address >> 47 || !readable(address, &b, sizeof(b)) || b.code != function) continue;
        const struct x64_signature *how = b.flags & HAS_SIGNATURE ? x64_signature_objc(_Block_signature((void *)address)) : NULL;
        return remember(system_blocks, function, how, 0)->how;
    }
    return NULL;
}

int x64_run_block_copy(struct x64_cpu *c)
{
    x64_block_out(c->r[X_RDI], NULL);
    x64_call_host_as(c, (uint64_t)_Block_copy, NULL);
    return 1;
}

int x64_run_block_assign(struct x64_cpu *c)
{
    uint64_t object = c->r[X_RSI];
    int kind = (int)c->r[X_RDX] & 15;
    if (kind == FIELD_IS_BLOCK) x64_block_out(object, NULL);
    if (kind == FIELD_IS_VARIABLE) {
        struct variable *v = ((struct variable *)object)->forwarding;
        if (v->flags & HAS_HELPERS) {
            change(&v->keep);
            change(&v->destroy);
        }
    }
    x64_call_host_as(c, (uint64_t)_Block_object_assign, NULL);
    return 1;
}
