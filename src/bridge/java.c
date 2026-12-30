#include "java.h"
#include "iokit.h"
#include "../log.h"

#include <alloca.h>
#include <os/lock.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

/*
 * References. The host's are pointers, the program's are numbers: the place in this table, a count that tells an old
 * reference from the next one in the same place, and the kind. The local ones of a thread hang together in frames, one
 * for each native method that runs and for each PushLocalFrame, below which the first is that of the thread.
 */
enum { FRAME = 4, CHUNK = 4096, CHUNKS = 4096, TURNS = 64 };

struct ref {
    void *host;
    uint32_t next, previous;
    uint8_t kind, turn, pushed;
};

static struct ref *refs[CHUNKS];
static uint32_t refs_used = 1, refs_free;
static os_unfair_lock ref_lock = OS_UNFAIR_LOCK_INIT;

static struct ref *ref_at(uint32_t index)
{
    struct ref *chunk = index < CHUNK * CHUNKS ? __atomic_load_n(&refs[index / CHUNK], __ATOMIC_ACQUIRE) : NULL;
    return chunk ? &chunk[index % CHUNK] : NULL;
}

/* before: the frame it belongs to, or 0. With the lock held. */
static uint32_t ref_take(void *host, int kind, uint32_t frame)
{
    uint32_t index = refs_free;
    if (index) {
        refs_free = ref_at(index)->next;
    } else {
        index = refs_used;
        if (index == CHUNK * CHUNKS) s32_fatal("the program holds too many references to Java objects");
        if (!refs[index / CHUNK]) {
            struct ref *chunk = calloc(CHUNK, sizeof(*chunk));
            if (!chunk) s32_fatal("out of memory for references to Java objects");
            __atomic_store_n(&refs[index / CHUNK], chunk, __ATOMIC_RELEASE);
        }
        ++refs_used;
    }
    struct ref *r = ref_at(index);
    r->host = host;
    r->kind = (uint8_t)kind;
    r->next = r->previous = index;
    if (frame) {
        struct ref *f = ref_at(frame);
        r->next = f->next;
        r->previous = frame;
        ref_at(f->next)->previous = index;
        f->next = index;
    }
    return index;
}

static void ref_drop(uint32_t index)
{
    struct ref *r = ref_at(index);
    ref_at(r->previous)->next = r->next;
    ref_at(r->next)->previous = r->previous;
    r->host = NULL;
    r->kind = 0;
    r->turn = (r->turn + 1) % TURNS;
    r->next = refs_free;
    refs_free = index;
}

static uint32_t ref_make(void *host, int kind, uint32_t frame)
{
    if (!host) return 0;
    os_unfair_lock_lock(&ref_lock);
    uint32_t index = ref_take(host, kind, frame), guest = index << 8 | (uint32_t)ref_at(index)->turn << 2 | (uint32_t)kind;
    os_unfair_lock_unlock(&ref_lock);
    return guest;
}

uint32_t java_local(struct jthread *j, void *host) { return ref_make(host, JAVA_LOCAL, j->frame); }
uint32_t java_global(void *host, int kind) { return ref_make(host, kind, 0); }

static struct ref *ref_in(uint32_t guest)
{
    struct ref *r = ref_at(guest >> 8);
    return r && r->kind == (guest & 3) && r->turn == ((guest >> 2) & (TURNS - 1)) ? r : NULL;
}

void *java_host(uint32_t guest)
{
    if (!guest) return NULL;
    struct ref *r = ref_in(guest);
    static int told;
    if (!r && !__atomic_exchange_n(&told, 1, __ATOMIC_RELAXED))
        s32_warn("the program uses the Java reference 0x%08x, which it does not have (any more); it gets null", guest);
    return r ? r->host : NULL;
}

/* takes it out of the table and returns what it stood for */
static void *ref_release(uint32_t guest, int kind)
{
    os_unfair_lock_lock(&ref_lock);
    struct ref *r = guest ? ref_in(guest) : NULL;
    void *host = r && r->kind == kind ? r->host : NULL;
    if (host) ref_drop(guest >> 8);
    os_unfair_lock_unlock(&ref_lock);
    return host;
}

static uint32_t frame_begin(struct jthread *j, int pushed)
{
    os_unfair_lock_lock(&ref_lock);
    uint32_t frame = ref_take((void *)(uintptr_t)j->frame, FRAME, 0);
    ref_at(frame)->pushed = (uint8_t)pushed;
    os_unfair_lock_unlock(&ref_lock);
    return j->frame = frame;
}

uint32_t java_frame_begin(struct jthread *j) { return frame_begin(j, 0); }

/* also ends the frames inside it that were not popped */
void java_frame_end(struct jthread *j, uint32_t frame)
{
    os_unfair_lock_lock(&ref_lock);
    for (uint32_t f = j->frame, outer; f; f = outer) {
        struct ref *r = ref_at(f);
        outer = (uint32_t)(uintptr_t)r->host;
        while (r->next != f) ref_drop(r->next);
        ref_drop(f);
        j->frame = outer;
        if (f == frame) break;
    }
    os_unfair_lock_unlock(&ref_lock);
}

/* Methods and fields. The same one has the same number each time. */
enum { ID_CHUNK = 1024, ID_CHUNKS = 1024, ID_BUCKETS = 4096 };

static struct java_id **ids[ID_CHUNKS], *id_buckets[ID_BUCKETS];
static uint32_t id_count;
static pthread_mutex_t id_lock = PTHREAD_MUTEX_INITIALIZER;

/* "(ILjava/lang/String;[J)V" has the types ILL and the result V */
unsigned java_parse(const char *signature, char *types, unsigned room, char *result)
{
    unsigned count = 0;
    const char *p = signature && *signature == '(' ? signature + 1 : "";
    while (*p && *p != ')') {
        char type = *p == '[' ? 'L' : *p;
        while (*p == '[') ++p;
        if (*p == 'L') p = strchr(p, ';');
        if (!p || !*p) break;
        ++p;
        if (count < room) types[count++] = type;
    }
    if (result) *result = p && *p == ')' && p[1] ? (p[1] == '[' ? 'L' : p[1]) : 'V';
    return count;
}

static uint32_t id_out(void *host, int field, const char *types, unsigned count)
{
    if (!host) return 0;
    struct java_id **bucket = &id_buckets[((uintptr_t)host >> 3 ^ (uintptr_t)host >> 15) % ID_BUCKETS];
    pthread_mutex_lock(&id_lock);
    struct java_id *m = *bucket;
    while (m && (m->host != host || m->field != field)) m = m->next;
    if (!m && id_count < ID_CHUNK * ID_CHUNKS && (m = calloc(1, sizeof(*m) + count + 1))) {
        struct java_id ***chunk = &ids[id_count / ID_CHUNK];
        if (!*chunk) {
            struct java_id **made = calloc(ID_CHUNK, sizeof(*made));
            if (!made) s32_fatal("out of memory for Java methods");
            __atomic_store_n(chunk, made, __ATOMIC_RELEASE);
        }
        m->host = host;
        m->field = (uint8_t)field;
        m->count = count;
        if (count) memcpy(m->types, types, count);
        m->guest = (id_count + 1) << 4;
        m->next = *bucket;
        *bucket = m;
        __atomic_store_n(&(*chunk)[id_count % ID_CHUNK], m, __ATOMIC_RELEASE);
        ++id_count;
    }
    pthread_mutex_unlock(&id_lock);
    return m ? m->guest : 0;
}

static struct java_id *id_in(uint32_t guest)
{
    uint32_t index = (guest >> 4) - 1;
    if (!guest || guest & 15 || index >= ID_CHUNK * ID_CHUNKS) return NULL;
    struct java_id **chunk = __atomic_load_n(&ids[index / ID_CHUNK], __ATOMIC_ACQUIRE);
    return chunk ? __atomic_load_n(&chunk[index % ID_CHUNK], __ATOMIC_ACQUIRE) : NULL;
}

static void *id_host(uint32_t guest)
{
    const struct java_id *m = id_in(guest);
    return m ? m->host : NULL;
}

/* Threads. */
static __thread struct jthread *current;
static pthread_key_t thread_key;

static void thread_ended(void *opaque)
{
    struct jthread *j = opaque;
    java_frame_end(j, 0);
    gfree(j->guest);
    free(j);
}

__attribute__((constructor)) static void make_key(void) { pthread_key_create(&thread_key, thread_ended); }

struct jthread *java_thread_for(jenv env)
{
    struct jthread *j = current;
    if (!j) {
        j = calloc(1, sizeof(*j));
        if (!j) s32_fatal("out of memory for a thread that uses Java");
        j->guest = gcalloc(1, 64);
        gw32(j->guest, java_tables());
#if defined(__x86_64__)
        j->floats = (struct java_floats){0x1f80, 0x37f};
#endif
        pthread_setspecific(thread_key, j);
        current = j;
    }
    if (!j->frame) java_frame_begin(j);
    j->env = env;
    return j;
}

void java_thread_detached(void)
{
    struct jthread *j = current;
    if (!j) return;
    java_frame_end(j, 0);
    j->env = NULL;
}

/* The processor's rounding and precision are the program's to set on Intel, and Java needs the usual ones. On Apple
   silicon they exist only while translated code runs. */
void java_floats_for_java(struct jthread *j)
{
#if defined(__x86_64__)
    const struct java_floats usual = {0x1f80, 0x37f};
    __asm__ volatile("stmxcsr %0\n fnstcw %1" : "=m"(j->floats.mxcsr), "=m"(j->floats.control));
    __asm__ volatile("ldmxcsr %0\n fldcw %1" : : "m"(usual.mxcsr), "m"(usual.control));
#else
    (void)j;
#endif
}

void java_floats_for_program(struct jthread *j)
{
#if defined(__x86_64__)
    __asm__ volatile("ldmxcsr %0\n fldcw %1" : : "m"(j->floats.mxcsr), "m"(j->floats.control));
#else
    (void)j;
#endif
}

/* Calls. words is where the arguments begin: on the stack, as a va_list points to them, or in an array of jvalue. */
enum { FORM_LIST, FORM_VA, FORM_ARRAY };

static void arguments(const struct java_id *m, union jvalue *out, const uint32_t *words, int form)
{
    for (unsigned k = 0; k < m->count; ++k) {
        const uint32_t *at = words;
        char type = m->types[k];
        int wide = form == FORM_ARRAY || type == 'J' || type == 'D' || type == 'F';
        words += wide ? 2 : 1;
        out[k].j = 0;
        switch (type) {
        case 'F':
            if (form == FORM_ARRAY) {
                memcpy(&out[k].f, at, 4);
            } else {
                double d;
                memcpy(&d, at, 8);
                out[k].f = (float)d;
            }
            break;
        case 'J': case 'D': memcpy(&out[k], at, 8); break;
        case 'L': out[k].l = java_host(*at); break;
        case 'Z': out[k].z = (uint8_t)*at; break;
        case 'B': out[k].b = (int8_t)*at; break;
        case 'C': out[k].c = (uint16_t)*at; break;
        case 'S': out[k].s = (int16_t)*at; break;
        default: out[k].i = (int32_t)*at; break;
        }
    }
}

enum { T_OBJECT, T_BOOLEAN, T_BYTE, T_CHAR, T_SHORT, T_INT, T_LONG, T_FLOAT, T_DOUBLE, T_VOID };
static const uint8_t sizes[] = {8, 1, 1, 2, 2, 4, 8, 4, 8};

static void result(struct jthread *j, struct gcall *c, int type, union jvalue v)
{
    switch (type) {
    case T_OBJECT: R32(c, java_local(j, v.l)); break;
    case T_BOOLEAN: R32(c, v.z); break;
    case T_BYTE: R32(c, (uint32_t)(int32_t)v.b); break;
    case T_CHAR: R32(c, v.c); break;
    case T_SHORT: R32(c, (uint32_t)(int32_t)v.s); break;
    case T_INT: R32(c, (uint32_t)v.i); break;
    case T_LONG: R64(c, (uint64_t)v.j); break;
    case T_FLOAT: RD(c, v.f); break;
    case T_DOUBLE: RD(c, v.d); break;
    }
}

/* n: the place of a function whose first argument after the environment is target, and whose result has this type */
#define WITH_TYPE(v, type, call) \
    switch (type) { \
    case T_OBJECT: v.l = call(void *); break; \
    case T_BOOLEAN: v.z = call(uint8_t); break; \
    case T_BYTE: v.b = call(int8_t); break; \
    case T_CHAR: v.c = call(uint16_t); break; \
    case T_SHORT: v.s = call(int16_t); break; \
    case T_INT: v.i = call(int32_t); break; \
    case T_LONG: v.j = call(int64_t); break; \
    case T_FLOAT: v.f = call(float); break; \
    case T_DOUBLE: v.d = call(double); break; \
    default: call(void); break; \
    }

/* 1 when the program has one; without it Java would crash */
static int has_id(struct gcall *c, const struct java_id *m, int type)
{
    if (m) return 1;
    s32_warn("the program uses a Java method or field that it did not get, with %s; it gets 0", bridge_current_name(c) + strlen("JNIEnv."));
    result(NULL, c, type == T_OBJECT ? T_INT : type, (union jvalue){.j = 0});
    return 0;
}

static void call_method(struct jthread *j, struct gcall *c, unsigned n)
{
    int nonvirtual = n >= J_CallNonvirtualObjectMethod && n <= J_CallNonvirtualVoidMethodA, make = n >= J_NewObject && n <= J_NewObjectA;
    unsigned first = make                          ? J_NewObject
                     : nonvirtual                  ? J_CallNonvirtualObjectMethod
                     : n >= J_CallStaticObjectMethod ? J_CallStaticObjectMethod
                                                   : J_CallObjectMethod;
    int type = (int)(n - first) / 3, form = (int)(n - first) % 3;
    void *target = java_host(A(c, 1)), *class = nonvirtual ? java_host(A(c, 2)) : NULL, *function = (*j->env)[n - (unsigned)form + 2];
    unsigned at = nonvirtual ? 4 : 3;
    const struct java_id *m = id_in(A(c, at - 1));
    if (!has_id(c, m, type)) return;
    union jvalue *values = alloca((m->count + 1) * sizeof(*values)), v = {.j = 0};
    arguments(m, values, form == FORM_LIST ? c->args + at : AP(c, at), form);
    void *id = m->host;
#define CALL(T) \
    (nonvirtual ? ((T (*)(jenv, void *, void *, void *, const union jvalue *))function)(j->env, target, class, id, values) \
                : ((T (*)(jenv, void *, void *, const union jvalue *))function)(j->env, target, id, values))
    WITH_TYPE(v, type, CALL)
#undef CALL
    result(j, c, type, v);
}

static void get_field(struct jthread *j, struct gcall *c, unsigned n, int type)
{
    void *function = (*j->env)[n], *target = java_host(A(c, 1)), *id = id_host(A(c, 2));
    union jvalue v = {.j = 0};
    if (!has_id(c, id_in(A(c, 2)), type)) return;
#define CALL(T) ((T (*)(jenv, void *, void *))function)(j->env, target, id)
    WITH_TYPE(v, type, CALL)
#undef CALL
    result(j, c, type, v);
}

static void set_field(struct jthread *j, struct gcall *c, unsigned n, int type)
{
    void *function = (*j->env)[n], *target = java_host(A(c, 1)), *id = id_host(A(c, 2));
    if (!has_id(c, id_in(A(c, 2)), T_VOID)) return;
#define SET(T, value) ((void (*)(jenv, void *, void *, T))function)(j->env, target, id, value)
    switch (type) {
    case T_OBJECT: SET(void *, java_host(A(c, 3))); break;
    case T_BOOLEAN: SET(uint8_t, (uint8_t)A(c, 3)); break;
    case T_BYTE: SET(int8_t, (int8_t)A(c, 3)); break;
    case T_CHAR: SET(uint16_t, (uint16_t)A(c, 3)); break;
    case T_SHORT: SET(int16_t, (int16_t)A(c, 3)); break;
    case T_INT: SET(int32_t, (int32_t)A(c, 3)); break;
    case T_LONG: SET(int64_t, AQ(c, 3)); break;
    case T_FLOAT: SET(float, AF(c, 3)); break;
    case T_DOUBLE: SET(double, AD(c, 3)); break;
    }
#undef SET
}

/* Strings and arrays are always copied: Java's heap lies outside the memory the program can reach. Giving back is allowed
   while an exception waits, but the functions it takes here are not. */
static void *exception_hold(jenv env)
{
    if (!java_jni(env, ExceptionCheck, uint8_t)(env)) return NULL;
    void *exception = java_jni(env, ExceptionOccurred, void *)(env);
    java_jni(env, ExceptionClear, void)(env);
    return exception;
}

static void exception_let_go(jenv env, void *exception)
{
    if (!exception) return;
    java_jni(env, Throw, int32_t, void *)(env, exception);
    java_jni(env, DeleteLocalRef, void, void *)(env, exception);
}

static void array_region(jenv env, int set, int type, void *array, int32_t start, int32_t count, void *bytes)
{
    void *function = (*env)[(set ? J_SetBooleanArrayRegion : J_GetBooleanArrayRegion) + type - T_BOOLEAN];
    ((void (*)(jenv, void *, int32_t, int32_t, void *))function)(env, array, start, count, bytes);
}

/* What is in front of the elements: how many and of which type. */
struct elements {
    uint32_t mark, type;
    int32_t count;
    uint32_t spare;
};
enum { ELEMENTS = 0x4a617261 };

static uint32_t array_out(jenv env, void *array, int type, uint32_t copied)
{
    int32_t count = java_jni(env, GetArrayLength, int32_t, void *)(env, array);
    uint32_t block = gmalloc(sizeof(struct elements) + (size_t)count * sizes[type] + 1);
    if (!block) return 0;
    *(struct elements *)g2h(block) = (struct elements){ELEMENTS, (uint32_t)type, count, 0};
    block += sizeof(struct elements);
    if (count) array_region(env, 0, type, array, 0, count, g2h(block));
    if (copied) gw8(copied, 1);
    return block;
}

static void array_back(jenv env, void *array, uint32_t block, int mode)
{
    enum { COMMIT = 1 };
    if (!block) return;
    struct elements *e = g2h(block - (uint32_t)sizeof(*e));
    if (e->mark != ELEMENTS) {
        s32_warn("the program gives back 0x%08x, which are not the elements of a Java array", block);
        return;
    }
    if ((mode == 0 || mode == COMMIT) && e->count) {
        void *exception = exception_hold(env);
        array_region(env, 1, (int)e->type, array, 0, e->count, g2h(block));
        exception_let_go(env, exception);
    }
    if (mode == COMMIT) return;
    e->mark = 0;
    gfree(h2g(e));
}

static const char *const array_classes[] = {NULL, "[Z", "[B", "[C", "[S", "[I", "[J", "[F", "[D"};
static const char *const buffer_classes[] = {
    "java/nio/ByteBuffer", "java/nio/CharBuffer", "java/nio/ShortBuffer", "java/nio/IntBuffer", "java/nio/FloatBuffer",
    "java/nio/LongBuffer", "java/nio/DoubleBuffer"};
static const uint8_t buffer_sizes[] = {1, 2, 2, 4, 4, 8, 8};

static int is_instance(jenv env, void *object, void **kept, const char *name)
{
    void *class = __atomic_load_n(kept, __ATOMIC_ACQUIRE);
    if (!class) {
        void *local = java_jni(env, FindClass, void *, const char *)(env, name);
        if (!local) {
            java_jni(env, ExceptionClear, void)(env);
            return 0;
        }
        class = java_jni(env, NewGlobalRef, void *, void *)(env, local);
        java_jni(env, DeleteLocalRef, void, void *)(env, local);
        __atomic_store_n(kept, class, __ATOMIC_RELEASE);
    }
    return java_jni(env, IsInstanceOf, uint8_t, void *, void *)(env, object, class);
}

static int array_type(jenv env, void *array)
{
    static void *classes[T_DOUBLE + 1];
    static const uint8_t likely[] = {T_BYTE, T_INT, T_CHAR, T_FLOAT, T_DOUBLE, T_SHORT, T_LONG, T_BOOLEAN};
    for (unsigned k = 0; k < sizeof(likely); ++k)
        if (is_instance(env, array, &classes[likely[k]], array_classes[likely[k]])) return likely[k];
    return 0;
}

static uint32_t characters_out(jenv env, void *string, uint32_t copied)
{
    int32_t length = java_jni(env, GetStringLength, int32_t, void *)(env, string);
    uint32_t block = gmalloc(2 * ((size_t)length + 1));
    if (!block) return 0;
    if (length) java_jni(env, GetStringRegion, void, void *, int32_t, int32_t, void *)(env, string, 0, length, g2h(block));
    gw16(block + 2 * (uint32_t)length, 0);
    if (copied) gw8(copied, 1);
    return block;
}

static uint32_t utf_out(jenv env, void *string, uint32_t copied)
{
    const char *text = java_jni(env, GetStringUTFChars, const char *, void *, uint8_t *)(env, string, NULL);
    if (!text) return 0;
    uint32_t block = gstrdup(text);
    java_jni(env, ReleaseStringUTFChars, void, void *, const char *)(env, string, text);
    if (block && copied) gw8(copied, 1);
    return block;
}

/* Memory of a direct buffer that Java allocated: the program sees the same pages in its memory for as long as the
   buffer lives. */
struct shown_buffer {
    struct shown_buffer *next;
    void *weak;
    uint64_t host, size;
    uint32_t guest, start, span;
};
static struct shown_buffer *shown;
static pthread_mutex_t shown_lock = PTHREAD_MUTEX_INITIALIZER;

static uint32_t buffer_address(jenv env, void *buffer)
{
    static void *classes[sizeof(buffer_sizes)];
    void *host = java_jni(env, GetDirectBufferAddress, void *, void *)(env, buffer);
    if (!host || h_in_guest(host)) return h2g(host);
    uint64_t at = (uintptr_t)host, size = (uint64_t)java_jni(env, GetDirectBufferCapacity, int64_t, void *)(env, buffer);
    for (unsigned k = 0; k < sizeof(buffer_sizes); ++k) {
        if (!is_instance(env, buffer, &classes[k], buffer_classes[k])) continue;
        size *= buffer_sizes[k];
        break;
    }
    if (!size) size = 1;
    uint32_t guest = 0;
    pthread_mutex_lock(&shown_lock);
    for (struct shown_buffer **link = &shown, *s; (s = *link);) {
        int alive = !java_jni(env, IsSameObject, uint8_t, void *, void *)(env, s->weak, NULL);
        if (!alive) {
            *link = s->next;
            iokit_alias_release(s->start, s->span);
            java_jni(env, DeleteWeakGlobalRef, void, void *)(env, s->weak);
            free(s);
            continue;
        }
        if (!guest && at >= s->host && at + size <= s->host + s->size && java_jni(env, IsSameObject, uint8_t, void *, void *)(env, s->weak, buffer))
            guest = s->guest + (uint32_t)(at - s->host);
        link = &s->next;
    }
    struct shown_buffer *s = guest ? NULL : calloc(1, sizeof(*s));
    if (s) {
        *s = (struct shown_buffer){.next = shown, .host = at, .size = size};
        s->guest = guest = iokit_alias(at, size, 0, 0, GPROT_RW, &s->start, &s->span);
        if (guest) {
            s->weak = java_jni(env, NewWeakGlobalRef, void *, void *)(env, buffer);
            shown = s;
        } else {
            free(s);
            s32_warn("could not show the program %llu bytes of a Java buffer", (unsigned long long)size);
        }
    }
    pthread_mutex_unlock(&shown_lock);
    return guest;
}

/* what java_parse finds in a signature, from the method object */
static uint32_t reflected_method(jenv env, void *method)
{
    void *host = java_jni(env, FromReflectedMethod, void *, void *)(env, method);
    if (!host) return 0;
    char types[256];
    unsigned count = 0;
    const union jvalue none = {.j = 0};
    void *(*method_id)(jenv, void *, const char *, const char *) = java_jni(env, GetMethodID, void *, void *, const char *, const char *);
    void *(*call)(jenv, void *, void *, const union jvalue *) = java_jni(env, CallObjectMethodA, void *, void *, void *, const union jvalue *);
    void *class = java_jni(env, GetObjectClass, void *, void *)(env, method);
    void *classes = java_jni(env, FindClass, void *, const char *)(env, "java/lang/Class");
    void *parameters = method_id(env, class, "getParameterTypes", "()[Ljava/lang/Class;");
    void *name = classes ? method_id(env, classes, "getName", "()Ljava/lang/String;") : NULL;
    void *list = parameters && name ? call(env, method, parameters, &none) : NULL;
    int32_t length = list ? java_jni(env, GetArrayLength, int32_t, void *)(env, list) : 0;
    for (int32_t k = 0; k < length && count < sizeof(types); ++k) {
        static const struct { const char *name; char type; } primitive[] = {
            {"boolean", 'Z'}, {"byte", 'B'}, {"char", 'C'}, {"short", 'S'}, {"int", 'I'}, {"long", 'J'}, {"float", 'F'}, {"double", 'D'}};
        void *one = java_jni(env, GetObjectArrayElement, void *, void *, int32_t)(env, list, k);
        void *string = one ? call(env, one, name, &none) : NULL;
        const char *text = string ? java_jni(env, GetStringUTFChars, const char *, void *, uint8_t *)(env, string, NULL) : NULL;
        types[count] = 'L';
        for (unsigned p = 0; text && p < sizeof(primitive) / sizeof(primitive[0]); ++p)
            if (!strcmp(text, primitive[p].name)) types[count] = primitive[p].type;
        ++count;
        if (text) java_jni(env, ReleaseStringUTFChars, void, void *, const char *)(env, string, text);
        java_jni(env, DeleteLocalRef, void, void *)(env, string);
        java_jni(env, DeleteLocalRef, void, void *)(env, one);
    }
    java_jni(env, DeleteLocalRef, void, void *)(env, list);
    java_jni(env, DeleteLocalRef, void, void *)(env, classes);
    java_jni(env, DeleteLocalRef, void, void *)(env, class);
    return id_out(host, 0, types, count);
}

static uint32_t find_id(jenv env, struct gcall *c, unsigned n)
{
    int field = n == J_GetFieldID || n == J_GetStaticFieldID;
    void *host = ((void *(*)(jenv, void *, const char *, const char *))(*env)[n])(env, java_host(A(c, 1)), AS(c, 2), AS(c, 3));
    char types[256];
    return id_out(host, field, types, host && !field ? java_parse(AS(c, 3), types, sizeof(types), NULL) : 0);
}

static void run(struct jthread *j, struct gcall *c, unsigned n)
{
    const jenv env = j->env;
#define JNI(name, result, ...) java_jni(env, name, result, ##__VA_ARGS__)
#define OBJECT(k) java_host(A(c, k))
#define LOCAL(value) R32(c, java_local(j, value))
    switch (n) {
    case J_GetVersion: R32(c, J_VERSION); return;
    case J_DefineClass:
        LOCAL(JNI(DefineClass, void *, const char *, void *, const void *, int32_t)(env, AS(c, 1), OBJECT(2), AP(c, 3), (int32_t)A(c, 4)));
        return;
    case J_FindClass: LOCAL(JNI(FindClass, void *, const char *)(env, AS(c, 1))); return;
    case J_FromReflectedMethod: R32(c, reflected_method(env, OBJECT(1))); return;
    case J_FromReflectedField: R32(c, id_out(JNI(FromReflectedField, void *, void *)(env, OBJECT(1)), 1, NULL, 0)); return;
    case J_ToReflectedMethod: case J_ToReflectedField:
        LOCAL(((void *(*)(jenv, void *, void *, uint8_t))(*env)[n])(env, OBJECT(1), id_host(A(c, 2)), (uint8_t)A(c, 3)));
        return;
    case J_GetSuperclass: LOCAL(JNI(GetSuperclass, void *, void *)(env, OBJECT(1))); return;
    case J_IsAssignableFrom: R32(c, JNI(IsAssignableFrom, uint8_t, void *, void *)(env, OBJECT(1), OBJECT(2))); return;
    case J_Throw: R32(c, (uint32_t)JNI(Throw, int32_t, void *)(env, OBJECT(1))); return;
    case J_ThrowNew: R32(c, (uint32_t)JNI(ThrowNew, int32_t, void *, const char *)(env, OBJECT(1), AS(c, 2))); return;
    case J_ExceptionOccurred: LOCAL(JNI(ExceptionOccurred, void *)(env)); return;
    case J_ExceptionDescribe:
        fflush(stdout);
        JNI(ExceptionDescribe, void)(env);
        return;
    case J_ExceptionClear: JNI(ExceptionClear, void)(env); return;
    case J_FatalError:
        fflush(stdout);
        s32_error("the program ends itself through Java: %s", AS(c, 1) ? AS(c, 1) : "");
        cpu_report_current("FatalError");
        s32_guest_abort("FatalError", c->ret);
    case J_PushLocalFrame: {
        int32_t r = JNI(PushLocalFrame, int32_t, int32_t)(env, (int32_t)A(c, 1));
        if (r == J_OK) frame_begin(j, 1);
        R32(c, (uint32_t)r);
        return;
    }
    case J_PopLocalFrame: {
        void *kept = JNI(PopLocalFrame, void *, void *)(env, OBJECT(1));
        if (ref_at(j->frame)->pushed) java_frame_end(j, j->frame);
        LOCAL(kept);
        return;
    }
    case J_NewGlobalRef: R32(c, java_global(JNI(NewGlobalRef, void *, void *)(env, OBJECT(1)), JAVA_GLOBAL)); return;
    case J_NewWeakGlobalRef: R32(c, java_global(JNI(NewWeakGlobalRef, void *, void *)(env, OBJECT(1)), JAVA_WEAK)); return;
    case J_DeleteGlobalRef: JNI(DeleteGlobalRef, void, void *)(env, ref_release(A(c, 1), JAVA_GLOBAL)); return;
    case J_DeleteWeakGlobalRef: JNI(DeleteWeakGlobalRef, void, void *)(env, ref_release(A(c, 1), JAVA_WEAK)); return;
    case J_DeleteLocalRef: JNI(DeleteLocalRef, void, void *)(env, ref_release(A(c, 1), JAVA_LOCAL)); return;
    case J_IsSameObject: R32(c, JNI(IsSameObject, uint8_t, void *, void *)(env, OBJECT(1), OBJECT(2))); return;
    case J_NewLocalRef: LOCAL(JNI(NewLocalRef, void *, void *)(env, OBJECT(1))); return;
    case J_EnsureLocalCapacity: R32(c, (uint32_t)JNI(EnsureLocalCapacity, int32_t, int32_t)(env, (int32_t)A(c, 1))); return;
    case J_AllocObject: LOCAL(JNI(AllocObject, void *, void *)(env, OBJECT(1))); return;
    case J_GetObjectClass: LOCAL(JNI(GetObjectClass, void *, void *)(env, OBJECT(1))); return;
    case J_IsInstanceOf: R32(c, JNI(IsInstanceOf, uint8_t, void *, void *)(env, OBJECT(1), OBJECT(2))); return;
    case J_GetMethodID: case J_GetStaticMethodID: case J_GetFieldID: case J_GetStaticFieldID: R32(c, find_id(env, c, n)); return;
    case J_NewString: LOCAL(JNI(NewString, void *, const uint16_t *, int32_t)(env, AP(c, 1), (int32_t)A(c, 2))); return;
    case J_NewStringUTF: LOCAL(JNI(NewStringUTF, void *, const char *)(env, AS(c, 1))); return;
    case J_GetStringLength: R32(c, (uint32_t)JNI(GetStringLength, int32_t, void *)(env, OBJECT(1))); return;
    case J_GetStringUTFLength: R32(c, (uint32_t)JNI(GetStringUTFLength, int32_t, void *)(env, OBJECT(1))); return;
    case J_GetStringChars: case J_GetStringCritical: R32(c, characters_out(env, OBJECT(1), A(c, 2))); return;
    case J_GetStringUTFChars: R32(c, utf_out(env, OBJECT(1), A(c, 2))); return;
    case J_ReleaseStringChars: case J_ReleaseStringCritical: case J_ReleaseStringUTFChars: gfree(A(c, 2)); return;
    case J_GetStringRegion: case J_GetStringUTFRegion:
        ((void (*)(jenv, void *, int32_t, int32_t, void *))(*env)[n])(env, OBJECT(1), (int32_t)A(c, 2), (int32_t)A(c, 3), AP(c, 4));
        return;
    case J_GetArrayLength: R32(c, (uint32_t)JNI(GetArrayLength, int32_t, void *)(env, OBJECT(1))); return;
    case J_NewObjectArray:
        LOCAL(JNI(NewObjectArray, void *, int32_t, void *, void *)(env, (int32_t)A(c, 1), OBJECT(2), OBJECT(3)));
        return;
    case J_GetObjectArrayElement: LOCAL(JNI(GetObjectArrayElement, void *, void *, int32_t)(env, OBJECT(1), (int32_t)A(c, 2))); return;
    case J_SetObjectArrayElement: JNI(SetObjectArrayElement, void, void *, int32_t, void *)(env, OBJECT(1), (int32_t)A(c, 2), OBJECT(3)); return;
    case J_GetPrimitiveArrayCritical: {
        void *array = OBJECT(1);
        int type = array_type(env, array);
        R32(c, type ? array_out(env, array, type, A(c, 2)) : 0);
        return;
    }
    case J_ReleasePrimitiveArrayCritical: array_back(env, OBJECT(1), A(c, 2), (int)A(c, 3)); return;
    case J_RegisterNatives: R32(c, (uint32_t)java_register_natives(j, OBJECT(1), A(c, 2), (int)A(c, 3))); return;
    case J_UnregisterNatives: case J_MonitorEnter: case J_MonitorExit:
        R32(c, (uint32_t)((int32_t (*)(jenv, void *))(*env)[n])(env, OBJECT(1)));
        return;
    case J_GetJavaVM:
        gw32(A(c, 1), java.guest);
        R32(c, J_OK);
        return;
    case J_ExceptionCheck: R32(c, JNI(ExceptionCheck, uint8_t)(env)); return;
    case J_NewDirectByteBuffer:
        if (gmem_share_hook) gmem_share_hook();
        LOCAL(JNI(NewDirectByteBuffer, void *, void *, int64_t)(env, AP(c, 1), AQ(c, 2)));
        return;
    case J_GetDirectBufferAddress: R32(c, buffer_address(env, OBJECT(1))); return;
    case J_GetDirectBufferCapacity: R64(c, (uint64_t)JNI(GetDirectBufferCapacity, int64_t, void *)(env, OBJECT(1))); return;
    case J_GetObjectRefType: {
        const struct ref *r = A(c, 1) ? ref_in(A(c, 1)) : NULL;
        R32(c, r ? (uint32_t)JNI(GetObjectRefType, int32_t, void *)(env, r->host) : 0);
        return;
    }
    }
#undef JNI
#undef OBJECT
#undef LOCAL
#define IN(first, last) (n >= J_##first && n <= J_##last)
    if (IN(NewObject, NewObjectA) || IN(CallObjectMethod, CallNonvirtualVoidMethodA) || IN(CallStaticObjectMethod, CallStaticVoidMethodA))
        call_method(j, c, n);
    else if (IN(GetObjectField, GetDoubleField)) get_field(j, c, n, (int)(n - J_GetObjectField));
    else if (IN(GetStaticObjectField, GetStaticDoubleField)) get_field(j, c, n, (int)(n - J_GetStaticObjectField));
    else if (IN(SetObjectField, SetDoubleField)) set_field(j, c, n, (int)(n - J_SetObjectField));
    else if (IN(SetStaticObjectField, SetStaticDoubleField)) set_field(j, c, n, (int)(n - J_SetStaticObjectField));
    else if (IN(NewBooleanArray, NewDoubleArray)) R32(c, java_local(j, ((void *(*)(jenv, int32_t))(*env)[n])(env, (int32_t)A(c, 1))));
    else if (IN(GetBooleanArrayElements, GetDoubleArrayElements))
        R32(c, array_out(env, java_host(A(c, 1)), T_BOOLEAN + (int)(n - J_GetBooleanArrayElements), A(c, 2)));
    else if (IN(ReleaseBooleanArrayElements, ReleaseDoubleArrayElements)) array_back(env, java_host(A(c, 1)), A(c, 2), (int)A(c, 3));
    else if (IN(GetBooleanArrayRegion, GetDoubleArrayRegion))
        array_region(env, 0, T_BOOLEAN + (int)(n - J_GetBooleanArrayRegion), java_host(A(c, 1)), (int32_t)A(c, 2), (int32_t)A(c, 3), AP(c, 4));
    else if (IN(SetBooleanArrayRegion, SetDoubleArrayRegion))
        array_region(env, 1, T_BOOLEAN + (int)(n - J_SetBooleanArrayRegion), java_host(A(c, 1)), (int32_t)A(c, 2), (int32_t)A(c, 3), AP(c, 4));
#undef IN
}

/* The program's table. */
static uint8_t place[STUB_CAPACITY]; /* of a stub in it */

static int gives_float(unsigned n)
{
    return (n >= J_CallFloatMethod && n <= J_CallDoubleMethodA) || (n >= J_CallNonvirtualFloatMethod && n <= J_CallNonvirtualDoubleMethodA) ||
           (n >= J_CallStaticFloatMethod && n <= J_CallStaticDoubleMethodA) || n == J_GetFloatField || n == J_GetDoubleField ||
           n == J_GetStaticFloatField || n == J_GetStaticDoubleField;
}

static void enter(struct gcall *c)
{
    unsigned n = place[c->id];
    struct jthread *j = current && current->env && !java.ended ? current : java_thread();
    if (!j) {
        R64(c, 0);
        if (gives_float(n)) RD(c, 0);
        return;
    }
    java_floats_for_java(j);
    run(j, c, n);
    java_floats_for_program(j);
    if (__atomic_load_n(&java_messages, __ATOMIC_RELAXED)) java_tell();
}

uint32_t java_tables(void)
{
#define NAME(name) "JNIEnv." #name,
    static const char *const names[J_COUNT] = {NULL, NULL, NULL, NULL, J_FUNCTIONS(NAME)};
#undef NAME
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    static uint32_t table;
    pthread_mutex_lock(&lock);
    if (!table) {
        uint32_t made = gcalloc(J_COUNT, 4);
        for (unsigned n = 0; n < J_COUNT; ++n) {
            if (!names[n]) continue;
            uint32_t stub = bridge_callback(enter, names[n]);
            place[(stub - STUB_BASE) / STUB_SIZE] = (uint8_t)n;
            gw32(made + 4 * n, stub);
        }
        table = made;
    }
    pthread_mutex_unlock(&lock);
    return table;
}
