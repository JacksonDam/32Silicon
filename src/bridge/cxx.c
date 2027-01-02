#include "bridge.h"
#include "../loader/loader.h"
#include "../log.h"
#include "../ending.h"
#include "../record.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

BRIDGE(b_new)
{
    uint32_t p = s32_program_malloc(A(c, 0) ? A(c, 0) : 1);
    if (!p) s32_fatal("operator new(%u) failed: out of guest memory", A(c, 0));
    R32(c, p);
}
BRIDGE(b_new_nothrow) { R32(c, s32_program_malloc(A(c, 0) ? A(c, 0) : 1)); }
BRIDGE(b_delete) { gfree(A(c, 0)); }

static pthread_mutex_t guard_lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;

BRIDGE(b_guard_acquire)
{
    uint8_t *guard = g2h(A(c, 0));
    if (__atomic_load_n(guard, __ATOMIC_ACQUIRE)) {
        R32(c, 0);
        return;
    }
    pthread_mutex_lock(&guard_lock);
    if (*guard) {
        pthread_mutex_unlock(&guard_lock);
        R32(c, 0);
        return;
    }
    R32(c, 1);
}
BRIDGE(b_guard_release)
{
    __atomic_store_n((uint8_t *)g2h(A(c, 0)), 1, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&guard_lock);
}
BRIDGE(b_guard_abort) { (void)c; pthread_mutex_unlock(&guard_lock); }

static void fatal_from(struct gcall *c, const char *what)
{
    uint32_t offset = 0;
    const char *caller = loader_symbol_for(c->ret, &offset);
    fflush(stdout);
    s32_error("%s (from 0x%08x %s+0x%x)", what, c->ret, caller ? caller : "?", offset);
    fflush(stderr);
    _exit(134);
}

BRIDGE(b_pure_virtual) { fatal_from(c, "pure virtual function called"); }
BRIDGE(b_terminate) { fatal_from(c, "std::terminate called"); }
BRIDGE(b_throw) { fatal_from(c, "the guest threw a C++ exception; guest C++ exception unwinding is not implemented yet"); }
BRIDGE(b_unwind_resume) { fatal_from(c, "_Unwind_Resume called; guest C++ exception unwinding is not implemented yet"); }
/* type names as they are in the program: St13runtime_error, 7Failure, N3foo3barE */
static void type_name(uint32_t type, char *out, size_t size)
{
    char name[128];
    uint32_t text = type && gmem_is_mapped(type, 8) ? gr32(type + 4) : 0;
    snprintf(out, size, "?");
    if (!text || !gmem_is_mapped(text, 1)) return;
    snprintf(name, sizeof(name), "%s", (const char *)g2h(text));
    const char *at = name;
    size_t n = 0;
    if (!strncmp(at, "St", 2)) n = (size_t)snprintf(out, size, "std::"), at += 2;
    else if (*at == 'N') ++at;
    for (int more = 0; *at >= '1' && *at <= '9' && n < size; more = 1) {
        char *end;
        size_t length = strtoul(at, &end, 10);
        if (length > strlen(end)) break;
        n += (size_t)snprintf(out + n, size - n, "%s%.*s", more ? "::" : "", (int)length, end);
        at = end + length;
    }
    if (*at && strcmp(at, "E")) snprintf(out, size, "%s", name);
}

/* libc++abi's __cxa_exception ends with the _Unwind_Exception that it raises, and the object thrown follows */
BRIDGE(b_note_exception)
{
    uint32_t raised = A(c, 0), object = raised + 32;
    if (!gmem_is_mapped(raised - 48, 48 + 32 + 8)) return;
    char name[256], base[256], text[300] = "";
    uint32_t type = gr32(raised - 48), message = 0, offset;
    type_name(type, name, sizeof(name));
    if (!strcmp(name, "PKc") || !strcmp(name, "Pc")) {
        message = gr32(object);
        snprintf(name, sizeof(name), "const char *");
    }
    static const char *const with_text[] = {"logic_error", "domain_error", "invalid_argument", "length_error", "out_of_range",
                                            "runtime_error", "range_error", "overflow_error", "underflow_error"};
    for (int depth = 0; !message && depth < 8 && type && gmem_is_mapped(type, 12); ++depth, type = gr32(type + 8)) {
        type_name(type, base, sizeof(base));
        for (size_t k = 0; !strncmp(base, "std::", 5) && k < sizeof(with_text) / sizeof(with_text[0]); ++k)
            if (!strcmp(base + 5, with_text[k])) message = gr32(object + 4);
        const char *kind = loader_symbol_for(gr32(type), &offset);
        if (!kind || !strstr(kind, "__si_class_type_info")) break;
    }
    if (message && gmem_is_mapped(message, 1)) snprintf(text, sizeof(text), ": %s", (const char *)g2h(message));
    s32_record_note("threw the C++ exception %s%s", name, text);
    s32_end_thrown("the C++ exception %s%s", name, text);
}

BRIDGE(b_allocate_exception) { R32(c, gcalloc(1, A(c, 0) + 64) + 64); }
BRIDGE(b_free_exception) { gfree(A(c, 0) - 64); }
BRIDGE(b_personality) { R32(c, 8); }

static const struct bridge_def defs[] = {
    BFN("__Znwm", b_new),
    BFN("__Znam", b_new),
    BFN("__Znwj", b_new),
    BFN("__Znaj", b_new),
    BFN("__ZnwmRKSt9nothrow_t", b_new_nothrow),
    BFN("__ZnamRKSt9nothrow_t", b_new_nothrow),
    BFN("__ZdlPv", b_delete),
    BFN("__ZdaPv", b_delete),
    BFN("__ZdlPvRKSt9nothrow_t", b_delete),
    BFN("__ZdaPvRKSt9nothrow_t", b_delete),
    BFN("___cxa_guard_acquire", b_guard_acquire),
    BFN("___cxa_guard_release", b_guard_release),
    BFN("___cxa_guard_abort", b_guard_abort),
    BFN("___cxa_pure_virtual", b_pure_virtual),
    BFN("___cxa_deleted_virtual", b_pure_virtual),
    BFN("__ZSt9terminatev", b_terminate),
    BFN("___cxa_throw", b_throw),
    BFN("___cxa_rethrow", b_throw),
    BFN("__Unwind_Resume", b_unwind_resume),
    BFN("_s32_note_exception", b_note_exception),
    BFN("___cxa_allocate_exception", b_allocate_exception),
    BFN("___cxa_free_exception", b_free_exception),
    BFN("___gxx_personality_v0", b_personality),
};

void bridge_cxx_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
