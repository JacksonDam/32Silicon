#import <Foundation/Foundation.h>
#import <objc/objc-exception.h>
#import <objc/runtime.h>

#include <string.h>

#include "../log.h"
#include "objc.h"

extern void *objc_ehtype_vtable[];
extern void *__cxa_allocate_exception(size_t size);
extern void __cxa_throw(void *object, void *type, void (*destroy)(void *)) __attribute__((noreturn));
extern char _ZTIPv;

/* An exception passes between the program's frames and the system's: here it changes from one unwinder to the other. The
   program has its libc++abi, whose exceptions lie behind this header. */

struct thrown {
    id object;
    struct {
        void *const *table;
        const char *name;
        Class class;
    } type;
};

struct unwind_header { /* struct _Unwind_Exception, the last part of __cxa_exception */
    uint64_t class, cleanup, private_1, private_2;
};

enum { TYPE_BEFORE_HEADER = 80, SEARCH = 1, CLEANUP = 2, HANDLER_HERE = 4, FORCED = 8, HANDLER_FOUND = 6, INSTALL = 7, GO_ON = 8 };

static uint64_t program_function(const char *name, uint64_t *known)
{
    if (!*known) {
        int weak = 0;
        *known = x64_symbol(name, &weak);
        if (!x64_is_code(*known)) s32_fatal("the program's libraries have no %s", name + 1);
    }
    return *known;
}
#define PROGRAM(name) ({ static uint64_t known_; program_function(name, &known_); })

static void release_thrown(void *thrown) { [((struct thrown *)thrown)->object release]; }

/* The program's unwinder needs a frame that catches everything where the system has called it. */
void x64_end_of_frames(void)
{
    static uint8_t table[96] __attribute__((aligned(8)));
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        uint8_t *p = table;
        uint64_t personality = (uint64_t)x64_run_boundary, start = X64_RETURN - 8, size = 16;
        uint32_t length = 36, zero = 0;
        memcpy(p, &length, 4);
        memcpy(p + 4, &zero, 4);
        static const uint8_t head[] = {1, 'z', 'P', 'L', 'R', 0, 1, 0x78, 16, 11, 0};
        memcpy(p + 8, head, sizeof(head));
        memcpy(p + 19, &personality, 8);
        static const uint8_t rest[] = {0, 0, 0x0c, 7, 8, 0x07, 16}; /* the frame is at rsp + 8, there is nothing above it */
        memcpy(p + 27, rest, sizeof(rest));
        p += 4 + length;
        uint32_t entry_length = 36, back = 4 + length + 4;
        memcpy(p, &entry_length, 4);
        memcpy(p + 4, &back, 4);
        memcpy(p + 8, &start, 8);
        memcpy(p + 16, &size, 8);
        p[24] = 8;
        memcpy(p + 25, &start, 8);
        uint64_t entry = (uint64_t)p;
        x64_call(PROGRAM("___register_frame"), 1, &entry);
    });
}

static int throw_object(struct x64_cpu *c, id object)
{
    uint64_t size = sizeof(struct thrown);
    struct thrown *t = (struct thrown *)x64_call(PROGRAM("___cxa_allocate_exception"), 1, &size);
    t->object = [object retain];
    t->type.table = objc_ehtype_vtable + 2;
    t->type.name = object_getClassName(object);
    t->type.class = object_getClass(object);
    c->r[X_RDI] = (uint64_t)t;
    c->r[X_RSI] = (uint64_t)&t->type;
    c->r[X_RDX] = (uint64_t)release_thrown;
    return x64_go(c, PROGRAM("___cxa_throw"));
}

static void restore(struct x64_cpu *c, const uint64_t r[16], uint32_t depth)
{
    static const uint8_t same[] = {X_RBX, X_RSP, X_RBP, X_R12, X_R13, X_R14, X_R15};
    for (size_t k = 0; k < sizeof(same); ++k) c->r[same[k]] = r[same[k]];
    c->depth = depth;
}

int x64_guarded(struct x64_cpu *c, void (*call)(void *), void *context)
{
    uint64_t r[16];
    uint32_t depth = c->depth;
    memcpy(r, c->r, sizeof(r));
    @try {
        call(context);
        restore(c, r, depth); /* the system may have caught what the program threw */
        return 0;
    } @catch (id object) {
        restore(c, r, depth);
        return throw_object(c, object);
    } @catch (...) {
        if (!c->passing) @throw;
        restore(c, r, depth);
        c->r[X_RDI] = c->passing;
        c->passing = 0;
        return x64_go(c, PROGRAM("__Unwind_RaiseException"));
    }
}

static void raise_again(void *exception)
{
    objc_begin_catch(exception);
    objc_exception_rethrow();
}

void x64_caught(struct x64_cpu *c, void *exception) { x64_guarded(c, raise_again, exception); }

static void throw_natively(void *object) { objc_exception_throw((id)object); }

int x64_run_throw(struct x64_cpu *c) { return x64_guarded(c, throw_natively, (void *)c->r[X_RDI]); }
int x64_run_rethrow(struct x64_cpu *c) { return x64_go(c, PROGRAM("___cxa_rethrow")); }
int x64_run_begin_catch(struct x64_cpu *c) { return x64_go(c, PROGRAM("___cxa_begin_catch")); }
int x64_run_end_catch(struct x64_cpu *c) { return x64_go(c, PROGRAM("___cxa_end_catch")); }
int x64_run_personality(struct x64_cpu *c) { return x64_go(c, PROGRAM("___gxx_personality_v0")); }
int x64_run_terminate(struct x64_cpu *c) { return x64_go(c, PROGRAM("__ZSt9terminatev")); }

int x64_run_boundary(struct x64_cpu *c)
{
    uint64_t actions = c->r[X_RSI], exception = c->r[X_RCX], context = c->r[X_R8];
    if (actions & FORCED) {
        c->r[X_RAX] = GO_ON;
    } else if (actions & SEARCH) {
        c->r[X_RAX] = HANDLER_FOUND;
    } else {
        x64_call(PROGRAM("__Unwind_SetGR"), 3, (uint64_t[]){context, 0, exception});
        x64_call(PROGRAM("__Unwind_SetIP"), 2, (uint64_t[]){context, (uint64_t)x64_run_leave});
        c->r[X_RAX] = INSTALL;
    }
    return 0;
}

int x64_run_leave(struct x64_cpu *c)
{
    uint64_t exception = c->r[X_RAX];
    int ours = ((struct unwind_header *)exception)->class >> 8 == 0x434c4e47432b2b; /* "CLNGC++" */
    void **type = ours ? *(void ***)(exception - TYPE_BEFORE_HEADER) : NULL;
    if (type && *type == objc_ehtype_vtable + 2) {
        id object = [[((struct thrown *)(exception + sizeof(struct unwind_header)))->object retain] autorelease];
        x64_call(PROGRAM("___cxa_begin_catch"), 1, &exception);
        x64_call(PROGRAM("___cxa_end_catch"), 0, NULL);
        objc_exception_throw(object);
    }
    c->passing = exception;
    void **thrown = __cxa_allocate_exception(sizeof(void *));
    *thrown = (void *)exception;
    __cxa_throw(thrown, &_ZTIPv, NULL);
}
