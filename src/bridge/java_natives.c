/* The program's functions as native methods, and its libraries that Java code loads. */
#include "java.h"
#include "../loader/loader.h"
#include "../log.h"

#include <dlfcn.h>
#include <ffi/ffi.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <mach/mach.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

enum { MAX_ARGUMENTS = 255 };

struct native {
    struct native *next;
    uint32_t guest;
    unsigned count;
    char result;
    ffi_cif cif;
    ffi_closure *closure;
    void *code;
    char types[];
};

static struct native *natives[1024];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

static ffi_type *type_of(char type)
{
    switch (type) {
    case 'Z': return &ffi_type_uint8;
    case 'B': return &ffi_type_sint8;
    case 'C': return &ffi_type_uint16;
    case 'S': return &ffi_type_sint16;
    case 'I': return &ffi_type_sint32;
    case 'J': return &ffi_type_sint64;
    case 'F': return &ffi_type_float;
    case 'D': return &ffi_type_double;
    case 'V': return &ffi_type_void;
    default: return &ffi_type_pointer;
    }
}

static unsigned convert(struct jthread *j, uint32_t *words, char type, const void *from)
{
    switch (type) {
    case 'Z': *words = *(const uint8_t *)from; return 1;
    case 'B': *words = (uint32_t)(int32_t)*(const int8_t *)from; return 1;
    case 'C': *words = *(const uint16_t *)from; return 1;
    case 'S': *words = (uint32_t)(int32_t)*(const int16_t *)from; return 1;
    case 'I': case 'F': memcpy(words, from, 4); return 1;
    case 'J': case 'D': memcpy(words, from, 8); return 2;
    default: *words = java_local(j, *(void *const *)from); return 1;
    }
}

/* Java runs this on whichever of its threads calls the method. */
static void native_called(ffi_cif *cif, void *out, void **args, void *opaque)
{
    (void)cif;
    const struct native *k = opaque;
    if (!gthread_current()) gthread_attach_sized(1 << 20);
    struct jthread *j = java_thread_for(*(jenv *)args[0]);
    uint32_t words[2 + 2 * MAX_ARGUMENTS], frame = java_frame_begin(j);
    unsigned n = 0;
    words[n++] = j->guest;
    words[n++] = java_local(j, *(void **)args[1]);
    for (unsigned a = 0; a < k->count; ++a) n += convert(j, words + n, k->types[a], args[2 + a]);
    java_floats_for_program(j);
    double real = 0;
    uint64_t whole = 0;
    if (k->result == 'F' || k->result == 'D') real = cpu_call_fp(k->guest, words, n);
    else whole = cpu_call(k->guest, words, n);
    java_floats_for_java(j);
    switch (k->result) {
    case 'V': break;
    case 'F': *(float *)out = (float)real; break;
    case 'D': *(double *)out = real; break;
    case 'J': *(uint64_t *)out = whole; break;
    case 'Z': *(ffi_arg *)out = (uint8_t)whole; break;
    case 'B': *(ffi_sarg *)out = (int8_t)whole; break;
    case 'C': *(ffi_arg *)out = (uint16_t)whole; break;
    case 'S': *(ffi_sarg *)out = (int16_t)whole; break;
    case 'I': *(ffi_sarg *)out = (int32_t)whole; break;
    default: *(void **)out = java_host((uint32_t)whole); break;
    }
    java_frame_end(j, frame);
    java_make_executable();
}

static void *native_for(uint32_t guest, const char *signature)
{
    char types[MAX_ARGUMENTS], result;
    unsigned count = java_parse(signature, types, sizeof(types), &result);
    struct native **bucket = &natives[(guest >> 2 ^ guest >> 12) % (sizeof(natives) / sizeof(natives[0]))];
    pthread_mutex_lock(&lock);
    struct native *k = *bucket;
    while (k && (k->guest != guest || k->count != count || k->result != result || memcmp(k->types, types, count))) k = k->next;
    if (!k && (k = calloc(1, sizeof(*k) + count))) {
        ffi_type **shape = calloc(2 + count, sizeof(*shape)); /* the cif keeps it */
        k->guest = guest;
        k->count = count;
        k->result = result;
        memcpy(k->types, types, count);
        for (unsigned a = 0; shape && a < 2 + count; ++a) shape[a] = a < 2 ? &ffi_type_pointer : type_of(types[a - 2]);
        k->closure = shape ? ffi_closure_alloc(sizeof(ffi_closure), &k->code) : NULL;
        if (!k->closure || ffi_prep_cif(&k->cif, FFI_DEFAULT_ABI, 2 + count, type_of(result), shape) != FFI_OK ||
            ffi_prep_closure_loc(k->closure, &k->cif, native_called, k, k->code) != FFI_OK)
            s32_fatal("cannot make a native method for Java");
        k->next = *bucket;
        *bucket = k;
    }
    pthread_mutex_unlock(&lock);
    return k ? k->code : NULL;
}

int java_register_natives(struct jthread *j, void *class, uint32_t methods, int count)
{
    enum { ENTRY = 12 };
    struct host_native {
        const char *name, *signature;
        void *function;
    } *list = calloc(count > 0 ? (size_t)count : 1, sizeof(*list));
    if (!list) return J_ERR;
    for (int k = 0; k < count; ++k) {
        uint32_t at = methods + ENTRY * (uint32_t)k, function = gr32(at + 8);
        list[k] = (struct host_native){gp(gr32(at)), gp(gr32(at + 4)), NULL};
        if (function && list[k].signature) list[k].function = native_for(function, list[k].signature);
    }
    int r = java_jni(j->env, RegisterNatives, int32_t, void *, const struct host_native *, int32_t)(j->env, class, list, count);
    free(list);
    return r;
}

/*
 * System.loadLibrary ends in three functions of the VM that libjava.dylib calls to open a library, to look something up
 * in it and to close it. Those calls come here first, and a library with an i386 part goes to the program's loader. The
 * address of a Java_ function goes back as it is; the VM announces each method that it binds to an address, with the
 * method's name and types, and there the address becomes one that it can call.
 */
typedef void ***jvmti;
enum {
    TI_VERSION = 0x30010000, TI_SetEventNotificationMode = 2, TI_Deallocate = 47, TI_GetMethodName = 64, TI_SetEventCallbacks = 122,
    TI_AddCapabilities = 142, TI_NATIVE_METHOD_BIND = 67, TI_FIRST_EVENT = 50, TI_EVENTS = 40, TI_CAN_SEE_BINDS = 30
};
#define java_ti(env, name, ...) ((int (*)(jvmti, ##__VA_ARGS__))(*(env))[TI_##name - 1])

static void *(*load_library)(const char *, uint8_t);
static void *(*find_entry)(void *, const char *);
static void (*unload_library)(void *);

static struct opened {
    struct opened *next;
    uint32_t handle;
} *opened;

static void method_bound(jvmti ti, jenv env, void *thread, void *method, void *address, void **replaced)
{
    (void)env;
    (void)thread;
    char *signature = NULL;
    if (!h_in_guest(address) || java_ti(ti, GetMethodName, void *, char **, char **, char **)(ti, method, NULL, &signature, NULL)) return;
    *replaced = native_for(h2g(address), signature);
    java_ti(ti, Deallocate, unsigned char *)(ti, (unsigned char *)signature);
}

static int watch_binds(void)
{
    static int watching;
    if (watching) return watching > 0;
    watching = -1;
    jvmti ti = NULL;
    void *callbacks[TI_EVENTS] = {NULL};
    uint32_t capabilities[4] = {1u << TI_CAN_SEE_BINDS};
    callbacks[TI_NATIVE_METHOD_BIND - TI_FIRST_EVENT] = (void *)method_bound;
    if (((int32_t (*)(jenv, void **, int32_t))(*java.host)[J_GetEnv])(java.host, (void **)&ti, TI_VERSION) == J_OK &&
        !java_ti(ti, AddCapabilities, const void *)(ti, capabilities) &&
        !java_ti(ti, SetEventCallbacks, const void *, int32_t)(ti, callbacks, (int32_t)sizeof(callbacks)) &&
        !java_ti(ti, SetEventNotificationMode, int, int, void *)(ti, 1, TI_NATIVE_METHOD_BIND, NULL))
        watching = 1;
    else
        s32_warn("this Java does not tell which native methods it binds; those in the program's libraries are missing");
    return watching > 0;
}

static uint32_t call_program(const char *name, uint32_t first, const char *text, uint32_t third)
{
    if (!gthread_current()) gthread_attach_sized(1 << 20);
    uint32_t string = text ? gstrdup(text) : 0;
    const uint32_t opening[] = {string, third}, looking[] = {first, string};
    uint32_t r = (uint32_t)(first ? cpu_call(bridge_lookup(name), looking, text ? 2 : 1) : cpu_call(bridge_lookup(name), opening, 2));
    if (string) gfree(string);
    java_make_executable();
    return r;
}

static void *open_for_java(const char *path, uint8_t throws)
{
    if (path && java.host && loader_file_has_i386(path) && watch_binds()) {
        uint32_t handle = call_program("_dlopen", 0, path, 1);
        struct opened *o = handle ? calloc(1, sizeof(*o)) : NULL;
        if (o) {
            s32_debug("java: %s goes to the program's loader", path);
            o->handle = handle;
            pthread_mutex_lock(&lock);
            o->next = opened;
            opened = o;
            pthread_mutex_unlock(&lock);
            return o;
        }
        const char *why = gp((uint32_t)cpu_call(bridge_lookup("_dlerror"), NULL, 0));
        s32_warn("Java code could not load %s: %s", path, why ? why : "");
    }
    return load_library(path, throws);
}

static struct opened *opened_for_java(void *handle, int forget)
{
    pthread_mutex_lock(&lock);
    struct opened **link = &opened, *o;
    while (*link && *link != handle) link = &(*link)->next;
    o = *link;
    if (o && forget) *link = o->next;
    pthread_mutex_unlock(&lock);
    return o;
}

static int32_t library_event(uint32_t function, int32_t otherwise)
{
    if (!gthread_current()) gthread_attach_sized(1 << 20);
    struct jthread *j = java_thread();
    if (!j) return otherwise;
    uint32_t frame = java_frame_begin(j);
    const uint32_t args[2] = {java.guest, 0};
    java_floats_for_program(j);
    int32_t r = (int32_t)cpu_call(function, args, 2);
    java_floats_for_java(j);
    java_frame_end(j, frame);
    java_make_executable();
    return r;
}

static void event_called(ffi_cif *cif, void *out, void **args, void *opaque)
{
    (void)cif;
    (void)args;
    int32_t r = library_event((uint32_t)(uintptr_t)opaque, J_VERSION);
    *(ffi_sarg *)out = r;
}

/* JNI_OnLoad and JNI_OnUnload */
static void *event_for(uint32_t function)
{
    static ffi_type *shape[2];
    static ffi_cif cif;
    void *code = NULL;
    shape[0] = shape[1] = &ffi_type_pointer;
    ffi_closure *closure = ffi_closure_alloc(sizeof(*closure), &code);
    if (!closure || ffi_prep_cif(&cif, FFI_DEFAULT_ABI, 2, &ffi_type_sint32, shape) != FFI_OK ||
        ffi_prep_closure_loc(closure, &cif, event_called, (void *)(uintptr_t)function, code) != FFI_OK)
        return NULL;
    return code;
}

static void *find_for_java(void *handle, const char *name)
{
    struct opened *o = name ? opened_for_java(handle, 0) : NULL;
    if (!o) return find_entry(handle, name);
    uint32_t function = call_program("_dlsym", o->handle, name, 0);
    if (!function) return NULL;
    return strncmp(name, "JNI_On", 6) ? g2h(function) : event_for(function);
}

static void close_for_java(void *handle)
{
    struct opened *o = opened_for_java(handle, 1);
    if (!o) {
        unload_library(handle);
        return;
    }
    call_program("_dlclose", o->handle, NULL, 0);
    free(o);
}

/* the places where a library keeps the address of a function of another one */
static int redirect(const struct mach_header_64 *mh, intptr_t slide, const char *symbol, void *function)
{
    const struct symtab_command *symbols = NULL;
    const struct dysymtab_command *indirect = NULL;
    const struct segment_command_64 *names = NULL;
    const struct load_command *lc = (const void *)(mh + 1);
    int found = 0;
    for (uint32_t k = 0; k < mh->ncmds; ++k, lc = (const void *)((const char *)lc + lc->cmdsize)) {
        if (lc->cmd == LC_SYMTAB) symbols = (const void *)lc;
        if (lc->cmd == LC_DYSYMTAB) indirect = (const void *)lc;
        if (lc->cmd == LC_SEGMENT_64 && !strcmp(((const struct segment_command_64 *)lc)->segname, SEG_LINKEDIT)) names = (const void *)lc;
    }
    if (!symbols || !indirect || !names) return 0;
    const char *base = (const char *)(names->vmaddr + (uint64_t)slide - names->fileoff);
    const struct nlist_64 *list = (const void *)(base + symbols->symoff);
    const uint32_t *table = (const void *)(base + indirect->indirectsymoff);
    lc = (const void *)(mh + 1);
    for (uint32_t k = 0; k < mh->ncmds; ++k, lc = (const void *)((const char *)lc + lc->cmdsize)) {
        const struct segment_command_64 *segment = (const void *)lc;
        const struct section_64 *section = (const void *)(segment + 1);
        for (uint32_t s = 0; lc->cmd == LC_SEGMENT_64 && s < segment->nsects; ++s, ++section) {
            uint32_t kind = section->flags & SECTION_TYPE;
            if (kind != S_NON_LAZY_SYMBOL_POINTERS && kind != S_LAZY_SYMBOL_POINTERS) continue;
            void **slots = (void **)(section->addr + (uint64_t)slide);
            for (uint64_t n = 0; n < section->size / sizeof(void *); ++n) {
                uint32_t index = table[section->reserved1 + n];
                if (index & (INDIRECT_SYMBOL_LOCAL | INDIRECT_SYMBOL_ABS) || index >= symbols->nsyms) continue;
                if (strcmp(base + symbols->stroff + list[index].n_un.n_strx, symbol)) continue;
                vm_address_t page = trunc_page((vm_address_t)&slots[n]);
                if (vm_protect(mach_task_self(), page, vm_page_size, 0, VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY)) continue;
                slots[n] = function;
                if (!strcmp(segment->segname, "__DATA_CONST")) vm_protect(mach_task_self(), page, vm_page_size, 0, VM_PROT_READ);
                ++found;
            }
        }
    }
    return found;
}

void java_follow_libraries(void)
{
    Dl_info vm;
    load_library = (void *(*)(const char *, uint8_t))dlsym(java.library, "JVM_LoadLibrary");
    find_entry = (void *(*)(void *, const char *))dlsym(java.library, "JVM_FindLibraryEntry");
    unload_library = (void (*)(void *))dlsym(java.library, "JVM_UnloadLibrary");
    if (!load_library || !find_entry || !unload_library || !dladdr((void *)load_library, &vm)) return;
    char copy[PATH_MAX], wanted[PATH_MAX]; /* lib/server/libjvm.dylib is beside lib/libjava.dylib */
    strlcpy(copy, vm.dli_fname, sizeof(copy));
    char *slash = strrchr(copy, '/');
    if (slash) *slash = 0;
    slash = strrchr(copy, '/');
    if (slash) *slash = 0;
    snprintf(wanted, sizeof(wanted), "%s/libjava.dylib", copy);
    int found = 0;
    for (uint32_t k = 0; k < _dyld_image_count() && !found; ++k) {
        const char *name = _dyld_get_image_name(k);
        if (!name || strcmp(name, wanted)) continue;
        const struct mach_header_64 *mh = (const void *)_dyld_get_image_header(k);
        intptr_t slide = _dyld_get_image_vmaddr_slide(k);
        found = redirect(mh, slide, "_JVM_FindLibraryEntry", (void *)find_for_java) &&
                redirect(mh, slide, "_JVM_UnloadLibrary", (void *)close_for_java) &&
                redirect(mh, slide, "_JVM_LoadLibrary", (void *)open_for_java);
    }
    if (!found) s32_debug("java: this version loads libraries in another way; the program's cannot be loaded by Java code");
}
