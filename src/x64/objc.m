#import <Foundation/Foundation.h>
#import <objc/message.h>
#import <objc/runtime.h>

#include <mach-o/loader.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "../log.h"
#include "objc.h"

/* for programs that make images without dyld: macOS 13 and later */
extern void _objc_map_images(unsigned count, const char *const *paths, const struct mach_header *const *headers) __attribute__((weak_import));
extern void _objc_load_image(const char *path, const struct mach_header *header) __attribute__((weak_import));
extern Class objc_readClassPair(Class class, const void *info);
extern char _objc_empty_cache;
extern id objc_retain(id object);
extern void objc_release(id object);
extern id objc_autorelease(id object);
extern id objc_retainAutorelease(id object);
extern void *_NSConcreteStackBlock[];
extern void *objc_ehtype_vtable[];

/* ---- images ---- */

struct image {
    struct image *next;
    const struct mach_header_64 *header;
    intptr_t slide;
    uint64_t start, end;
};

static _Atomic(struct image *) images;

static struct image *image_with(uint64_t address)
{
    for (struct image *i = atomic_load(&images); i; i = i->next)
        if (address >= i->start && address < i->end) return i;
    return NULL;
}

typedef void (*section_work)(void *start, uint64_t size, void *context);

static void each_section(const struct mach_header_64 *header, intptr_t slide, const char *name, section_work work, void *context)
{
    const struct load_command *command = (const void *)(header + 1);
    for (uint32_t n = 0; n < header->ncmds; ++n, command = (const void *)((const char *)command + command->cmdsize)) {
        if (command->cmd != LC_SEGMENT_64) continue;
        const struct segment_command_64 *segment = (const void *)command;
        const struct section_64 *section = (const void *)(segment + 1);
        if (strncmp(segment->segname, "__DATA", 6)) continue;
        for (uint32_t k = 0; k < segment->nsects; ++k, ++section) {
            if (name ? strncmp(section->sectname, name, 16) : (section->flags & SECTION_TYPE) != S_REGULAR) continue;
            work((void *)((intptr_t)section->addr + slide), section->size, context);
        }
    }
}

/* ---- methods ---- */

static const char *without_qualifiers(const char *types)
{
    while (*types && strchr("rnNoORV", *types)) ++types;
    return types;
}

/* BOOL is a signed char for Intel and may hold any number; the system's code looks at its lowest bit only. */
static int gives_char(struct x64_class *class, int meta, const char *name)
{
    while (class && image_with((uint64_t)class)) class = class->super;
    if (!class) return 0;
    Class system = meta ? object_getClass((id)class) : (Class)class;
    Method method = class_getInstanceMethod(system, sel_registerName(name));
    const char *types = method ? method_getTypeEncoding(method) : NULL;
    return types && *without_qualifiers(types) == 'c';
}

static int is_a(const char *name, void *class)
{
    Class wanted = objc_getClass(name);
    for (Class k = class; k && wanted; k = class_getSuperclass(k)) if (k == wanted) return 1;
    return 0;
}

/* class: the system's class that the method comes from or that the program's class descends from */
static const struct x64_signature *describe(Class class, const char *name, const char *types)
{
    const char *numbers = class ? x64_numbers_method(name, is_a, (void *)class) : NULL;
    return numbers ? x64_signature_objc(numbers) : x64_signature_method(name, types);
}

static const struct x64_signature *describe_program(struct x64_class *class, int meta, const char *name, const char *types)
{
    if (!types || !*types) return NULL;
    struct x64_class *system = class;
    while (system && image_with((uint64_t)system)) system = system->super;
    if (!meta && system && x64_numbers_method(name, is_a, system)) return describe((Class)system, name, types);
    const char *result = without_qualifiers(types);
    if (*result != 'c' || gives_char(class, meta, name)) return x64_signature_method(name, types);
    char *changed = strdup(types);
    changed[result - types] = 'B';
    const struct x64_signature *how = x64_signature_method(name, changed);
    free(changed);
    return how;
}

static struct x64_methods *with_entries(struct x64_methods *list, struct x64_class *class, int meta)
{
    if (!list) return NULL;
    struct x64_method *method = (void *)(list + 1);
    if (list->entry_size >> 31) {
        const int32_t *offset = (const void *)(list + 1);
        struct x64_methods *absolute = calloc(1, sizeof(*list) + list->count * sizeof(*method));
        absolute->entry_size = sizeof(*method);
        absolute->count = list->count;
        method = (void *)(absolute + 1);
        for (uint32_t n = 0; n < list->count; ++n, offset += 3) {
            method[n].name = *(const char **)((const char *)&offset[0] + offset[0]);
            method[n].types = (const char *)&offset[1] + offset[1];
            method[n].code = (uint64_t)((const char *)&offset[2] + offset[2]);
        }
        list = absolute;
    }
    for (uint32_t n = 0; n < list->count; ++n) {
        if (!x64_is_code(method[n].code)) continue;
        const struct x64_signature *how = describe_program(class, meta, method[n].name, method[n].types);
        method[n].code = (uint64_t)x64_entry(method[n].code, how);
    }
    return list;
}

static void prepare_classes(void *start, uint64_t size, void *context)
{
    struct x64_class **list = start;
    for (uint64_t n = 0; n < size / 8; ++n) {
        for (int meta = 0; meta < 2; ++meta) {
            struct x64_class *class = meta ? list[n]->meta : list[n];
            struct x64_class_data *data = (void *)(class->data & ~7ull);
            data->methods = with_entries(data->methods, class->super, meta);
            class->cache = &_objc_empty_cache;
            class->cache_more = 0;
        }
    }
}

static void prepare_categories(void *start, uint64_t size, void *context)
{
    struct x64_category **list = start;
    for (uint64_t n = 0; n < size / 8; ++n) {
        list[n]->methods = with_entries(list[n]->methods, list[n]->class, 0);
        list[n]->class_methods = with_entries(list[n]->class_methods, list[n]->class, 1);
    }
}

/* The Swift libraries that programs bring know their classes by bit 0 of data, and the runtime moves that to bit 1 when it
   reads a class. There macOS's Swift would take them for classes of arm64. */
static void keep_swift_mark(struct x64_class *class)
{
    for (int meta = 0; meta < 2 && class; ++meta, class = class->meta)
        if ((class->data & 3) == 2) class->data ^= 3;
}

static void swift_marks(void *start, uint64_t size, void *context)
{
    struct x64_class **list = start;
    for (uint64_t n = 0; n < size / 8; ++n) *(int *)context |= list[n]->data & 1;
}

static void mark_classes(void *start, uint64_t size, void *context)
{
    struct x64_class **list = start;
    for (uint64_t n = 0; n < size / 8; ++n) if (image_with((uint64_t)list[n])) keep_swift_mark(list[n]);
}

struct message {
    uint64_t function;
    const char *selector;
};

static void prepare_messages(void *start, uint64_t size, void *context)
{
    struct message *list = start;
    for (uint64_t n = 0; n < size / sizeof(*list); ++n) list[n].selector = sel_getName(sel_registerName(list[n].selector));
}

static void find_blocks(void *start, uint64_t size, void *context) { x64_blocks_in((uint64_t)start, size); }

static objc_hook_getImageName image_name_before;

static BOOL image_name(Class class, const char **name)
{
    struct image *i = image_with((uint64_t)class);
    const char *path = i ? x64_image_path(i->header) : NULL;
    if (!path) return image_name_before(class, name);
    *name = path;
    return YES;
}

static uint64_t nowhere[2]; /* what the runtime's lookup gives for a method that nobody has */

static uint64_t lookup(uint64_t object, uint64_t selector)
{
    register uint64_t x0 __asm__("x0") = object;
    register uint64_t x1 __asm__("x1") = selector;
    register uint64_t x17 __asm__("x17");
    __asm__ volatile("bl _objc_msgLookup" : "+r"(x0), "+r"(x1), "=r"(x17) :
                     : "x2", "x3", "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x30", "cc", "memory",
                       "v0", "v1", "v2", "v3", "v4", "v5", "v6", "v7", "v16", "v17", "v18", "v19", "v20", "v21", "v22", "v23", "v24", "v25",
                       "v26", "v27", "v28", "v29", "v30", "v31");
    return x17;
}

static uint64_t lookup_super(const struct objc_super *super, uint64_t selector)
{
    register uint64_t x0 __asm__("x0") = (uint64_t)super;
    register uint64_t x1 __asm__("x1") = selector;
    register uint64_t x17 __asm__("x17");
    __asm__ volatile("bl _objc_msgLookupSuper2" : "+r"(x0), "+r"(x1), "=r"(x17) :
                     : "x2", "x3", "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x30", "cc", "memory",
                       "v0", "v1", "v2", "v3", "v4", "v5", "v6", "v7", "v16", "v17", "v18", "v19", "v20", "v21", "v22", "v23", "v24", "v25",
                       "v26", "v27", "v28", "v29", "v30", "v31");
    return x17;
}

static void begin(void)
{
    if (!_objc_map_images || !_objc_load_image) s32_fatal("64-bit Intel programs need macOS 13 or later");
    objc_setHook_getImageName(image_name, &image_name_before);
    nowhere[0] = lookup((uint64_t)[NSObject class], (uint64_t)sel_getName(sel_registerName("x64_aMethodThatNobodyHas")));
    nowhere[1] = (uint64_t)_objc_msgForward;
}

static void begin_once(void)
{
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, begin);
}

int x64_objc_image(const void *start, intptr_t slide)
{
    const struct mach_header_64 *header = start;
    begin_once();
    struct image *image = calloc(1, sizeof(*image));
    image->header = header;
    image->slide = slide;
    image->start = UINT64_MAX;
    const struct load_command *command = (const void *)(header + 1);
    for (uint32_t n = 0; n < header->ncmds; ++n, command = (const void *)((const char *)command + command->cmdsize)) {
        const struct segment_command_64 *segment = (const void *)command;
        if (command->cmd != LC_SEGMENT_64 || !segment->initprot) continue;
        uint64_t from = segment->vmaddr + (uint64_t)slide, to = from + segment->vmsize;
        if (from < image->start) image->start = from;
        if (to > image->end) image->end = to;
    }
    image->next = atomic_load(&images);
    while (!atomic_compare_exchange_weak(&images, &image->next, image)) {}

    each_section(header, slide, NULL, find_blocks, NULL);
    each_section(header, slide, "__objc_msgrefs", prepare_messages, NULL);
    each_section(header, slide, "__objc_classlist", prepare_classes, NULL);
    each_section(header, slide, "__objc_catlist", prepare_categories, NULL);
    const char *path = x64_image_path(header);
    const struct mach_header *plain = (const void *)header;
    int marked = 0;
    each_section(header, slide, "__objc_classlist", swift_marks, &marked);
    _objc_map_images(1, &path, &plain);
    if (marked) each_section(header, slide, "__objc_classlist", mark_classes, NULL);
    return 0;
}

void x64_objc_load(const void *header)
{
    x64_end_of_frames();
    _objc_load_image(x64_image_path(header), header);
}

/* ---- names ---- */

static uint64_t variable_offset(const char *name)
{
    static struct offset {
        struct offset *next;
        int64_t value;
        char name[];
    } *offsets;
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    const char *dot = strchr(name, '.');
    char *class_name = dot ? strndup(name, (size_t)(dot - name)) : NULL;
    Class class = class_name ? objc_getClass(class_name) : Nil;
    Ivar variable = class ? class_getInstanceVariable(class, dot + 1) : NULL;
    free(class_name);
    if (!variable) return 0;
    pthread_mutex_lock(&lock);
    struct offset *o = offsets;
    while (o && strcmp(o->name, name)) o = o->next;
    if (!o) {
        o = malloc(sizeof(*o) + strlen(name) + 1);
        o->value = ivar_getOffset(variable);
        strcpy(o->name, name);
        o->next = offsets;
        offsets = o;
    }
    pthread_mutex_unlock(&lock);
    return (uint64_t)&o->value;
}

struct exception_type {
    void *const *table;
    const char *name;
    Class class;
};

static const char *after(const char *name, const char *start)
{
    size_t length = strlen(start);
    return strncmp(name, start, length) ? NULL : name + length;
}

static const uint64_t no_table; /* old compilers name it in every class; prepare_classes takes it out again */

uint64_t x64_objc_symbol(const char *name)
{
    const char *rest;
    if ((rest = after(name, "_OBJC_IVAR_$_"))) return variable_offset(rest);
    if ((rest = after(name, "_OBJC_CLASS_$_"))) return (uint64_t)objc_getClass(rest);
    if ((rest = after(name, "_OBJC_METACLASS_$_"))) {
        Class class = objc_getClass(rest);
        return class ? (uint64_t)object_getClass(class) : 0;
    }
    if ((rest = after(name, "_OBJC_EHTYPE_$_"))) {
        Class class = objc_getClass(rest);
        if (!class) return 0;
        struct exception_type *type = malloc(sizeof(*type));
        *type = (struct exception_type){objc_ehtype_vtable + 2, class_getName(class), class};
        return (uint64_t)type;
    }
    if (!strcmp(name, "__objc_empty_vtable")) return (uint64_t)&no_table;
    return 0;
}

static Class stand_in(const char *name)
{
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&lock);
    Class class = objc_getClass(name);
    if (!class && (class = objc_allocateClassPair([NSObject class], name, 0))) {
        s32_warn("this macOS has no class %s: an empty one stands for it", name);
        objc_registerClassPair(class);
    }
    pthread_mutex_unlock(&lock);
    return class;
}

uint64_t x64_objc_missing(const char *name)
{
    static int64_t no_offset;
    const char *rest;
    if (after(name, "_OBJC_IVAR_$_")) return (uint64_t)&no_offset;
    if (!(rest = after(name, "_OBJC_CLASS_$_")) && !(rest = after(name, "_OBJC_METACLASS_$_")) && !(rest = after(name, "_OBJC_EHTYPE_$_"))) return 0;
    return stand_in(rest) ? x64_objc_symbol(name) : 0;
}

/* ---- messages ---- */

struct plan {
    struct plan *next;
    uint64_t code;
    uint64_t selector;
    uint64_t program; /* when the code is the program's, without an entry */
    const struct x64_signature *how;
    int direct;
};

/* a block on the stack may be the receiver: see send */
static int copies_block(uint64_t code, uint64_t selector)
{
    const char *name = sel_getName((SEL)selector);
    return (strstr(name, "opy") || strstr(name, "erform")) && (uint64_t)class_getMethodImplementation((Class)&_NSConcreteStackBlock, (SEL)selector) == code;
}

enum { PLANS = 1 << 14 };
static _Atomic(struct plan *) plans[PLANS];

static const struct plan *plan_for(Class class, uint64_t selector, uint64_t code)
{
    _Atomic(struct plan *) *place = &plans[(code >> 2 ^ selector >> 1 ^ selector >> 15) & (PLANS - 1)];
    struct plan *first = atomic_load_explicit(place, memory_order_acquire);
    for (struct plan *p = first; p; p = p->next)
        if (p->code == code && p->selector == selector) return p;
    Method method = class_getInstanceMethod(class, (SEL)selector);
    struct plan *p = malloc(sizeof(*p));
    *p = (struct plan){first, code, selector, x64_is_code(code) ? code : 0,
                       describe(class_isMetaClass(class) ? Nil : class, sel_getName((SEL)selector), method ? method_getTypeEncoding(method) : NULL), 0};
    if (!p->program) p->direct = x64_direct_as(p->how);
    if (p->direct && copies_block(code, selector)) p->direct |= X64_NO_STACK_BLOCK;
    while (!atomic_compare_exchange_weak(place, &p->next, p)) {}
    return p;
}

/* the receiver answers for a method that it does not have */
static const struct x64_signature *describe_forwarded(id object, uint64_t selector)
{
    NSMethodSignature *signature = [object methodSignatureForSelector:(SEL)selector];
    if (!signature) return NULL;
    NSMutableString *types = [NSMutableString stringWithUTF8String:signature.methodReturnType];
    for (NSUInteger n = 0; n < signature.numberOfArguments; ++n) [types appendFormat:@"%s", [signature getArgumentTypeAtIndex:n]];
    return x64_signature_method(sel_getName((SEL)selector), types.UTF8String);
}

enum { PLAIN, STRUCTURE = 1, FLOAT = 2, TWO_FLOATS = 4, SUPER = 8, SUPER2 = 16, FIXUP = 32 };

struct search {
    int kind;
    uint64_t object, selector, code;
    const struct objc_super *super;
    const struct x64_signature *how;
};

static int nobody_has(uint64_t code) { return code == nowhere[0] || code == nowhere[1]; }

static void search(void *context)
{
    struct search *s = context;
    if (s->kind & SUPER) s->code = (uint64_t)class_getMethodImplementation(s->super->super_class, (SEL)s->selector);
    else s->code = s->super ? lookup_super(s->super, s->selector) : lookup(s->object, s->selector);
    if (nobody_has(s->code)) s->how = describe_forwarded((id)s->object, s->selector);
}

/* Searches that have found something. The class has begun by then, so the next one does not run the program's code. */
static uint64_t found[1 << 12];

static uint64_t found_key(const struct search *s)
{
    uint64_t class = (uint64_t)(s->super ? s->super->super_class : object_getClass((id)s->object)) + (s->super ? 1 : 0);
    return (class ^ s->selector * 0x9e3779b97f4a7c15) * 0xd6e8feb86659fd93;
}

static int run_dispose_class(struct x64_cpu *c) /* the next class may get its address */
{
    memset(found, 0, sizeof(found));
    x64_call_host_as(c, (uint64_t)objc_disposeClassPair, NULL);
    return 1;
}

static int run_read_class(struct x64_cpu *c)
{
    uint64_t class = c->r[X_RDI];
    int marked = class && ((struct x64_class *)class)->data & 1;
    if (class) prepare_classes(&class, 8, NULL);
    x64_call_host_as(c, (uint64_t)objc_readClassPair, NULL);
    if (marked) keep_swift_mark((struct x64_class *)c->r[X_RAX]);
    return 1;
}

static int nothing(struct x64_cpu *c, int kind)
{
    if (kind & STRUCTURE) {
        c->r[X_RAX] = c->r[X_RDI];
        return 0;
    }
    c->r[X_RAX] = c->r[X_RDX] = 0;
    c->x[0] = c->x[1] = (x64_xmm){0};
    if (kind & (FLOAT | TWO_FLOATS)) x64_push_st0(c, 0);
    if (kind & TWO_FLOATS) x64_push_st0(c, 0);
    return 0;
}

static int send(struct x64_cpu *c, int kind)
{
    int at = kind & STRUCTURE ? X_RSI : X_RDI, selector_at = kind & STRUCTURE ? X_RDX : X_RSI;
    if (kind & FIXUP) c->r[selector_at] = (uint64_t)((const struct message *)c->r[selector_at])->selector;
    struct search s = {.kind = kind, .selector = c->r[selector_at]};
    if (kind & (SUPER | SUPER2)) {
        s.super = (const struct objc_super *)c->r[at];
        c->r[at] = (uint64_t)s.super->receiver;
    }
    s.object = c->r[at];
    if (!s.object) return nothing(c, kind);

    uint64_t key = found_key(&s), *place = &found[key >> 52];
    if (__atomic_load_n(place, __ATOMIC_RELAXED) == key && !(kind & SUPER)) {
        search(&s);
    } else {
        /* it may run +initialize or +resolveInstanceMethod: of the program, in these registers */
        struct {
            uint64_t r[16];
            x64_xmm x[8];
        } kept;
        memcpy(kept.r, c->r, sizeof(kept.r));
        memcpy(kept.x, c->x, sizeof(kept.x));
        if (x64_guarded(c, search, &s)) return 1;
        memcpy(c->r, kept.r, sizeof(kept.r));
        memcpy(c->x, kept.x, sizeof(kept.x));
        if (!nobody_has(s.code)) __atomic_store_n(place, key, __ATOMIC_RELAXED);
    }

    uint64_t program = x64_entry_target((const void *)s.code);
    if (program) {
        x64_jit_method(s.code, s.selector, program, 0);
        return x64_go(c, program);
    }
    if (nobody_has(s.code)) {
        s.code = (uint64_t)_objc_msgForward;
    } else {
        Class class = kind & SUPER2 ? class_getSuperclass(s.super->super_class) : s.super ? s.super->super_class : object_getClass((id)s.object);
        const struct plan *plan = plan_for(class, s.selector, s.code);
        x64_jit_method(s.code, s.selector, plan->program, plan->direct);
        if (plan->program) return x64_go(c, plan->program);
        s.how = plan->how;
        if ((int64_t)s.object > 0 && *(void **)s.object == _NSConcreteStackBlock) x64_block_out(s.object, NULL);
    }
    x64_call_host_as(c, s.code, s.how);
    return 1;
}

#define MESSAGE(name, kind) \
    static int name(struct x64_cpu *c) { return send(c, kind); }
MESSAGE(run_send, PLAIN)
MESSAGE(run_send_stret, STRUCTURE)
MESSAGE(run_send_fpret, FLOAT)
MESSAGE(run_send_fp2ret, TWO_FLOATS)
MESSAGE(run_super, SUPER)
MESSAGE(run_super_stret, SUPER | STRUCTURE)
MESSAGE(run_super2, SUPER2)
MESSAGE(run_super2_stret, SUPER2 | STRUCTURE)
MESSAGE(run_send_fixup, FIXUP)
MESSAGE(run_send_stret_fixup, FIXUP | STRUCTURE)
MESSAGE(run_send_fpret_fixup, FIXUP | FLOAT)
MESSAGE(run_send_fp2ret_fixup, FIXUP | TWO_FLOATS)
MESSAGE(run_super2_fixup, FIXUP | SUPER2)
MESSAGE(run_super2_stret_fixup, FIXUP | SUPER2 | STRUCTURE)

static int forward(struct x64_cpu *c, int kind)
{
    struct search s = {.object = c->r[kind & STRUCTURE ? X_RSI : X_RDI], .selector = c->r[kind & STRUCTURE ? X_RDX : X_RSI]};
    if (!s.object) return nothing(c, kind);
    x64_call_host_as(c, (uint64_t)_objc_msgForward, describe_forwarded((id)s.object, s.selector));
    return 1;
}
#undef MESSAGE

static int run_forward(struct x64_cpu *c) { return forward(c, PLAIN); }
static int run_forward_stret(struct x64_cpu *c) { return forward(c, STRUCTURE); }

/* ---- functions of the runtime that take or give a method's code ---- */

static uint64_t code_out(IMP code)
{
    uint64_t program = x64_entry_target((const void *)code);
    return program ? program : (uint64_t)code;
}

static IMP code_in(uint64_t code, Class class, SEL selector, const char *types)
{
    if (code == (uint64_t)run_forward || code == (uint64_t)run_forward_stret) return (IMP)_objc_msgForward;
    if (!x64_is_code(code)) return (IMP)code;
    int meta = class && class_isMetaClass(class);
    struct x64_class *super = class ? (void *)class_getSuperclass(class) : NULL;
    if (meta) super = (void *)objc_getClass(class_getName((Class)super));
    return (IMP)x64_entry(code, describe_program(super, meta, sel_getName(selector), types));
}

static int run_add_method(struct x64_cpu *c)
{
    Class class = (Class)c->r[X_RDI];
    SEL selector = (SEL)c->r[X_RSI];
    const char *types = (const char *)c->r[X_RCX];
    c->r[X_RAX] = class_addMethod(class, selector, code_in(c->r[X_RDX], class, selector, types), types);
    return 0;
}

static int run_replace_method(struct x64_cpu *c)
{
    Class class = (Class)c->r[X_RDI];
    SEL selector = (SEL)c->r[X_RSI];
    const char *types = (const char *)c->r[X_RCX];
    c->r[X_RAX] = code_out(class_replaceMethod(class, selector, code_in(c->r[X_RDX], class, selector, types), types));
    return 0;
}

static int run_set_code(struct x64_cpu *c)
{
    Method method = (Method)c->r[X_RDI];
    if (method) c->r[X_RAX] = code_out(method_setImplementation(method, code_in(c->r[X_RSI], Nil, method_getName(method), method_getTypeEncoding(method))));
    else c->r[X_RAX] = 0;
    return 0;
}

static int run_get_code(struct x64_cpu *c)
{
    c->r[X_RAX] = code_out(method_getImplementation((Method)c->r[X_RDI]));
    return 0;
}

static void find_class_code(void *context)
{
    struct x64_cpu *c = context;
    c->r[X_RAX] = code_out(class_getMethodImplementation((Class)c->r[X_RDI], (SEL)c->r[X_RSI]));
}

static int run_class_code(struct x64_cpu *c) { return x64_guarded(c, find_class_code, c); }

static int run_block_code(struct x64_cpu *c)
{
    x64_block_out(c->r[X_RDI], NULL);
    x64_call_host_as(c, (uint64_t)imp_implementationWithBlock, NULL);
    return 1;
}

/* ---- the runtime's lists of images, which it makes with dyld's help ---- */

static int run_image_names(struct x64_cpu *c)
{
    unsigned count = 0;
    const char **names = objc_copyImageNames(&count);
    unsigned more = 0;
    for (struct image *i = atomic_load(&images); i; i = i->next) ++more;
    names = realloc(names, (count + more + 1) * sizeof(*names));
    for (struct image *i = atomic_load(&images); i; i = i->next) {
        const char *path = x64_image_path(i->header);
        if (path) names[count++] = path;
    }
    names[count] = NULL;
    if (c->r[X_RDI]) *(unsigned *)c->r[X_RDI] = count;
    c->r[X_RAX] = (uint64_t)names;
    return 0;
}

struct names {
    const char **list;
    unsigned count;
};

static void add_names(void *start, uint64_t size, void *context)
{
    struct names *n = context;
    n->list = realloc(n->list, (n->count + size / 8 + 1) * sizeof(*n->list));
    for (uint64_t k = 0; k < size / 8; ++k) {
        const char *name = class_getName(((Class *)start)[k]);
        if (objc_getClass(name) == ((Class *)start)[k]) n->list[n->count++] = name;
    }
    n->list[n->count] = NULL;
}

static int run_class_names(struct x64_cpu *c)
{
    const char *image = (const char *)c->r[X_RDI];
    for (struct image *i = atomic_load(&images); image && i; i = i->next) {
        const char *path = x64_image_path(i->header);
        if (!path || strcmp(path, image)) continue;
        struct names n = {0};
        each_section(i->header, i->slide, "__objc_classlist", add_names, &n);
        if (c->r[X_RSI]) *(unsigned *)c->r[X_RSI] = n.count;
        c->r[X_RAX] = (uint64_t)n.list;
        return 0;
    }
    x64_call_host_as(c, (uint64_t)objc_copyClassNamesForImage, NULL);
    return 1;
}

/* ---- results on their way from one method to the next ---- */

/* Compiled code gives a result with one of these and takes it with the other. When they follow each other directly, the
   object is handed over as it is, without a stay in the autorelease pool: programs notice when it goes away late. */

static int run_take_result(struct x64_cpu *c);
static int run_claim_result(struct x64_cpu *c);
static int run_give_result(struct x64_cpu *c);

int x64_runtime_function(uint64_t function)
{
    if (function == (uint64_t)run_send) return X64_MESSAGE;
    if (function == (uint64_t)run_super2) return X64_MESSAGE_SUPER;
    if (function == (uint64_t)run_send_stret) return X64_MESSAGE_STRUCTURE;
    if (function == (uint64_t)run_super2_stret) return X64_MESSAGE_SUPER_STRUCTURE;
    if (function == (uint64_t)run_give_result) return X64_GIVE;
    return function == (uint64_t)run_take_result ? X64_TAKE : 0;
}

void x64_give_result(struct x64_cpu *c, uint64_t object) { c->handed_over = object; }

int x64_takes_result(uint64_t at)
{
    int32_t distance;
    static const uint8_t to_argument[] = {0x48, 0x89, 0xc7}; /* movq %rax, %rdi */
    const uint8_t *p = (const uint8_t *)at;
    if (!x64_is_code(at) || memcmp(p, to_argument, sizeof(to_argument))) return 0;
    p += sizeof(to_argument);
    if (p[0] == 0xe8) { /* call of a stub */
        memcpy(&distance, p + 1, 4);
        p += 5 + distance;
        if (!x64_is_code((uint64_t)p) || p[0] != 0xff || p[1] != 0x25) return 0;
    } else if (p[0] != 0xff || p[1] != 0x15) { /* call through a pointer */
        return 0;
    }
    memcpy(&distance, p + 2, 4);
    uint64_t target;
    memcpy(&target, p + 6 + distance, 8);
    return target == (uint64_t)run_take_result || target == (uint64_t)run_claim_result;
}

static int give_result(struct x64_cpu *c, id (*otherwise)(id))
{
    uint64_t object = c->r[X_RDI];
    if (x64_takes_result(*(const uint64_t *)c->r[X_RSP])) {
        if (otherwise == objc_retainAutorelease) objc_retain((id)object);
        x64_give_result(c, object);
        c->r[X_RAX] = object;
    } else {
        c->r[X_RAX] = (uint64_t)otherwise((id)object);
    }
    return 0;
}

static int run_give_result(struct x64_cpu *c) { return give_result(c, objc_autorelease); }
static int run_give_retained_result(struct x64_cpu *c) { return give_result(c, objc_retainAutorelease); }

static int take(struct x64_cpu *c)
{
    uint64_t object = c->r[X_RDI];
    int mine = object && c->handed_over == object;
    c->handed_over = 0;
    c->r[X_RAX] = object;
    return mine;
}

static int run_take_result(struct x64_cpu *c)
{
    if (!take(c)) objc_retain((id)c->r[X_RDI]);
    return 0;
}

static int run_claim_result(struct x64_cpu *c)
{
    uint64_t object = c->r[X_RDI], rsp = c->r[X_RSP];
    if (!take(c)) return 0;
    x64_call_host_as(c, (uint64_t)objc_release, NULL); /* may run a dealloc of the program */
    if (c->r[X_RSP] == rsp + 8) c->r[X_RAX] = object;
    return 1;
}

const struct x64_replacement x64_objc_functions[] = {
    {"_objc_msgSend", run_send},
    {"_objc_msgSend_stret", run_send_stret},
    {"_objc_msgSend_fpret", run_send_fpret},
    {"_objc_msgSend_fp2ret", run_send_fp2ret},
    {"_objc_msgSendSuper", run_super},
    {"_objc_msgSendSuper_stret", run_super_stret},
    {"_objc_msgSendSuper2", run_super2},
    {"_objc_msgSendSuper2_stret", run_super2_stret},
    {"_objc_msgSend_debug", run_send},
    {"_objc_msgSend_stret_debug", run_send_stret},
    {"_objc_msgSend_fpret_debug", run_send_fpret},
    {"_objc_msgSend_fp2ret_debug", run_send_fp2ret},
    {"_objc_msgSendSuper2_debug", run_super2},
    {"_objc_msgSendSuper2_stret_debug", run_super2_stret},
    {"_objc_msgSend_fixup", run_send_fixup},
    {"_objc_msgSend_stret_fixup", run_send_stret_fixup},
    {"_objc_msgSend_fpret_fixup", run_send_fpret_fixup},
    {"_objc_msgSend_fp2ret_fixup", run_send_fp2ret_fixup},
    {"_objc_msgSendSuper2_fixup", run_super2_fixup},
    {"_objc_msgSendSuper2_stret_fixup", run_super2_stret_fixup},
    {"__objc_msgForward", run_forward},
    {"__objc_msgForward_stret", run_forward_stret},
    {"_class_addMethod", run_add_method},
    {"_class_replaceMethod", run_replace_method},
    {"_class_getMethodImplementation", run_class_code},
    {"_class_getMethodImplementation_stret", run_class_code},
    {"_method_setImplementation", run_set_code},
    {"_method_getImplementation", run_get_code},
    {"_imp_implementationWithBlock", run_block_code},
    {"_objc_disposeClassPair", run_dispose_class},
    {"_objc_readClassPair", run_read_class},
    {"_objc_copyImageNames", run_image_names},
    {"_objc_copyClassNamesForImage", run_class_names},
    {"_objc_autoreleaseReturnValue", run_give_result},
    {"_objc_retainAutoreleaseReturnValue", run_give_retained_result},
    {"_objc_retainAutoreleasedReturnValue", run_take_result},
    {"_objc_claimAutoreleasedReturnValue", run_take_result},
    {"_objc_unsafeClaimAutoreleasedReturnValue", run_claim_result},
    {"__Block_copy", x64_run_block_copy},
    {"_objc_retainBlock", x64_run_block_copy},
    {"__Block_object_assign", x64_run_block_assign},
    {"_objc_exception_throw", x64_run_throw},
    {"_objc_exception_rethrow", x64_run_rethrow},
    {"_objc_begin_catch", x64_run_begin_catch},
    {"_objc_end_catch", x64_run_end_catch},
    {"_objc_terminate", x64_run_terminate},
    {"___objc_personality_v0", x64_run_personality},
    {"x64 end of the program's frames", x64_run_boundary},
    {"x64 throws to the system", x64_run_leave},
    {NULL, NULL},
};
