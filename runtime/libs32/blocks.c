#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct objc_object *id;
typedef struct objc_selector *SEL;

extern id objc_msgSend(id self, SEL op, ...);
extern SEL sel_registerName(const char *name);

void *_NSConcreteStackBlock[32];
void *_NSConcreteMallocBlock[32];
void *_NSConcreteGlobalBlock[32];
void *_NSConcreteAutoBlock[32];
void *_NSConcreteFinalizingBlock[32];
void *_NSConcreteWeakBlockVariable[32];

enum {
    REFCOUNT_MASK = 0xfffe,
    NEEDS_FREE = 1 << 24,
    HAS_COPY_DISPOSE = 1 << 25,
    IS_GLOBAL = 1 << 28,
};

enum {
    FIELD_IS_OBJECT = 3,
    FIELD_IS_BLOCK = 7,
    FIELD_IS_BYREF = 8,
    FIELD_IS_WEAK = 16,
    BYREF_CALLER = 128,
};

struct descriptor {
    unsigned long reserved;
    unsigned long size;
    void (*copy)(void *dst, const void *src);
    void (*dispose)(const void *);
};

struct block {
    void *isa;
    volatile int flags;
    int reserved;
    void (*invoke)(void *, ...);
    struct descriptor *descriptor;
};

struct byref {
    void *isa;
    struct byref *forwarding;
    volatile int flags;
    int size;
    void (*keep)(struct byref *dst, struct byref *src);
    void (*destroy)(struct byref *);
};

static SEL selector(SEL *cache, const char *name)
{
    if (!*cache) *cache = sel_registerName(name);
    return *cache;
}

static void retain_object(const void *object)
{
    static SEL retain;
    if (object) objc_msgSend((id)object, selector(&retain, "retain"));
}

static void release_object(const void *object)
{
    static SEL release;
    if (object) objc_msgSend((id)object, selector(&release, "release"));
}

static void increment(volatile int *flags)
{
    int old;
    do {
        old = *flags;
        if ((old & REFCOUNT_MASK) == REFCOUNT_MASK) return;
    } while (!__sync_bool_compare_and_swap(flags, old, old + 2));
}

static int decrement(volatile int *flags)
{
    int old;
    do {
        old = *flags;
        if ((old & REFCOUNT_MASK) == REFCOUNT_MASK) return 0;
        if ((old & REFCOUNT_MASK) == 0) return 0;
    } while (!__sync_bool_compare_and_swap(flags, old, old - 2));
    return ((old - 2) & REFCOUNT_MASK) == 0;
}

void *_Block_copy(const void *arg)
{
    struct block *b = (struct block *)arg;
    if (!b) return NULL;
    if (b->flags & NEEDS_FREE) {
        increment(&b->flags);
        return b;
    }
    if (b->flags & IS_GLOBAL) return b;
    struct block *copy = malloc(b->descriptor->size);
    if (!copy) return NULL;
    memmove(copy, b, b->descriptor->size);
    copy->flags &= ~REFCOUNT_MASK;
    copy->flags |= NEEDS_FREE | 2;
    copy->isa = _NSConcreteMallocBlock;
    if (b->flags & HAS_COPY_DISPOSE) b->descriptor->copy(copy, b);
    return copy;
}

void _Block_release(const void *arg)
{
    struct block *b = (struct block *)arg;
    if (!b || !(b->flags & NEEDS_FREE)) return;
    if (decrement(&b->flags)) {
        if (b->flags & HAS_COPY_DISPOSE) b->descriptor->dispose(b);
        free(b);
    }
}

static struct byref *byref_copy(struct byref *src)
{
    if ((src->forwarding->flags & REFCOUNT_MASK) == 0) {
        struct byref *copy = malloc((size_t)src->size);
        copy->isa = NULL;
        copy->flags = src->flags | NEEDS_FREE | 4;
        copy->forwarding = copy;
        src->forwarding = copy;
        copy->size = src->size;
        if (src->flags & HAS_COPY_DISPOSE) {
            copy->keep = src->keep;
            copy->destroy = src->destroy;
            src->keep(copy, src);
        } else {
            memmove((char *)copy + 16, (char *)src + 16, (size_t)src->size - 16);
        }
    } else if (src->forwarding->flags & NEEDS_FREE) {
        increment(&src->forwarding->flags);
    }
    return src->forwarding;
}

static void byref_release(struct byref *b)
{
    b = b->forwarding;
    if (!(b->flags & NEEDS_FREE)) return;
    if (decrement(&b->flags)) {
        if (b->flags & HAS_COPY_DISPOSE) b->destroy(b);
        free(b);
    }
}

void _Block_object_assign(void *dest, const void *object, const int flags)
{
    void **slot = dest;
    if (flags & BYREF_CALLER) {
        *slot = (void *)object;
        return;
    }
    switch (flags & (FIELD_IS_OBJECT | FIELD_IS_BLOCK | FIELD_IS_BYREF | FIELD_IS_WEAK)) {
    case FIELD_IS_OBJECT:
        retain_object(object);
        *slot = (void *)object;
        break;
    case FIELD_IS_BLOCK:
        *slot = _Block_copy(object);
        break;
    case FIELD_IS_BYREF:
    case FIELD_IS_BYREF | FIELD_IS_WEAK:
        *slot = byref_copy((struct byref *)object);
        break;
    default:
        *slot = (void *)object;
        break;
    }
}

void _Block_object_dispose(const void *object, const int flags)
{
    if (flags & BYREF_CALLER) return;
    switch (flags & (FIELD_IS_OBJECT | FIELD_IS_BLOCK | FIELD_IS_BYREF | FIELD_IS_WEAK)) {
    case FIELD_IS_OBJECT:
        release_object(object);
        break;
    case FIELD_IS_BLOCK:
        _Block_release(object);
        break;
    case FIELD_IS_BYREF:
    case FIELD_IS_BYREF | FIELD_IS_WEAK:
        byref_release((struct byref *)object);
        break;
    default:
        break;
    }
}

void *s32_block_self(void *block)
{
    return block;
}

void *s32_block_retain(void *block)
{
    struct block *b = block;
    if (b->flags & NEEDS_FREE) increment(&b->flags);
    return block;
}
