/* LAPACK and the Fortran names of the BLAS. All they take are pointers to texts, 32-bit integers and floating point
   numbers, which are the same on both sides. */
#include "bridge.h"
#include "../gmem.h"
#include "lapack_names.h"

#include <dlfcn.h>
#include <stdlib.h>
#include <string.h>

enum { MOST = 30, KEPT = 256 };

typedef int (*plain_fn)(void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *,
                        void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *, void *);
typedef double (*double_fn)(void *, void *, void *, void *, void *, void *, void *, void *, void *, void *);

static void *function_of(struct gcall *c)
{
    static struct { _Atomic(uint32_t) id; _Atomic(void *) function; } kept[KEPT];
    const uint32_t slot = c->id % KEPT;
    void *function = kept[slot].function;
    if (function && kept[slot].id == c->id) return function;
    static void *library;
    if (!library) library = dlopen("/System/Library/Frameworks/Accelerate.framework/Accelerate", RTLD_LAZY);
    function = library ? dlsym(library, bridge_current_name(c) + 1) : NULL;
    if (!function) bridge_not_found(bridge_current_name(c));
    kept[slot].function = NULL;
    kept[slot].id = c->id;
    kept[slot].function = function;
    return function;
}

static void take(struct gcall *c, void *p[MOST])
{
    for (unsigned k = 0; k < MOST; ++k) p[k] = gmem_is_mapped(c->sp + 4 + 4 * k, 4) ? gp(A(c, k)) : NULL;
}

static void call_plain(struct gcall *c, int chooser);
BRIDGE(b_plain) { call_plain(c, -1); }
BRIDGE(b_select_2) { call_plain(c, 2); }
BRIDGE(b_select_3) { call_plain(c, 3); }
BRIDGE(b_double)
{
    double_fn function = (double_fn)function_of(c);
    void *p[MOST];
    take(c, p);
    RD(c, function ? function(p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7], p[8], p[9]) : 0);
}

/* the program's function that says which eigenvalues to move to the front */
static _Thread_local uint32_t chosen_by;
static int choose(void *a, void *b, void *third)
{
    /* they point into the program's arrays of eigenvalues */
    const uint32_t args[3] = {h_in_guest(a) ? h2g(a) : 0, h_in_guest(b) ? h2g(b) : 0, h_in_guest(third) ? h2g(third) : 0};
    return (int)(uint32_t)cpu_call(chosen_by, args, 3);
}

static void call_plain(struct gcall *c, int chooser)
{
    plain_fn function = (plain_fn)function_of(c);
    if (!function) {
        R32(c, 0);
        return;
    }
    void *p[MOST];
    take(c, p);
    const uint32_t before = chosen_by;
    if (chooser >= 0 && A(c, chooser)) {
        chosen_by = A(c, chooser);
        p[chooser] = (void *)choose;
    }
    R32(c, (uint32_t)function(p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7], p[8], p[9], p[10], p[11], p[12], p[13], p[14], p[15], p[16], p[17],
                              p[18], p[19], p[20], p[21], p[22], p[23], p[24], p[25], p[26], p[27], p[28], p[29]));
    chosen_by = before;
}

static const struct bridge_def defs[] = {
#define PLAIN(name) BFN("_" #name "_", b_plain),
#define DOUBLE(name) BFN("_" #name "_", b_double),
#define SELECT_2(name) BFN("_" #name "_", b_select_2),
#define SELECT_3(name) BFN("_" #name "_", b_select_3),
    LAPACK_PLAIN(PLAIN) LAPACK_DOUBLE(DOUBLE) LAPACK_SELECT_2(SELECT_2) LAPACK_SELECT_3(SELECT_3)
};

void bridge_lapack_register(void) { bridge_register(defs, sizeof(defs) / sizeof(defs[0])); }
