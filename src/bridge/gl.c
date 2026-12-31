#define GL_SILENCE_DEPRECATION
#include "bridge.h"
#include "glcontext.h"
#include "surface_texture.h"
#include "handles.h"
#include "../log.h"

#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <OpenGL/glu.h>
#include <mach/mach.h>
#include <time.h>
#include <mach/mach_vm.h>
#include <os/lock.h>
#include <math.h>
#include <pthread.h>
#include <stdlib.h>

#ifndef GL_UNIFORM_BUFFER
#define GL_UNIFORM_BUFFER 0x8A11
#define GL_UNIFORM_BUFFER_BINDING 0x8A28
#endif
#ifndef GL_UNIFORM_BUFFER_START
#define GL_UNIFORM_BUFFER_START 0x8A29
#define GL_UNIFORM_BUFFER_SIZE 0x8A2A
#define GL_MAX_UNIFORM_BUFFER_BINDINGS 0x8A2F
#define GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT 0x8A34
#endif
#ifndef GL_COPY_WRITE_BUFFER
#define GL_COPY_WRITE_BUFFER 0x8F37
#define GL_COPY_WRITE_BUFFER_BINDING 0x8F37
#endif
#ifndef GL_MAP_WRITE_BIT
#define GL_MAP_WRITE_BIT 0x0002
#define GL_MAP_INVALIDATE_RANGE_BIT 0x0004
#define GL_MAP_UNSYNCHRONIZED_BIT 0x0020
#endif

enum { BIND_ARRAY, BIND_ELEMENT, BIND_PACK, BIND_UNPACK, BIND_UNIFORM, BIND_COUNT };

static const GLenum binding_query[BIND_COUNT] = {
    GL_ARRAY_BUFFER_BINDING, GL_ELEMENT_ARRAY_BUFFER_BINDING,
    GL_PIXEL_PACK_BUFFER_BINDING_ARB, GL_PIXEL_UNPACK_BUFFER_BINDING_ARB, GL_UNIFORM_BUFFER_BINDING,
};

enum { VAO_SLOTS = 4096, FB_SHADOW = 64, FB_POINTS = 6, MIP_LEARNED = 8, TEX_UNITS = 32, TEX_TARGETS = 3, BLIT_MEMORY = 8 };

enum { FBP_UNKNOWN, FBP_NONE, FBP_TEXTURE, FBP_RENDERBUFFER };

struct fb_point {
    GLuint name;
    GLenum target;
    GLint level;
    uint8_t kind;
};

struct mip_chain {
    GLuint texture, renderbuffer;
    GLenum target;
    GLint level, width, height;
    int stage, absorb;
};

/* a blit and everything it reads or writes through, to recognise the same blit again */
struct blit_state {
    uint32_t args[10];
    GLint read_fb, draw_fb;
    GLenum read_mode, draw_mode;
    struct fb_point read_points[FB_POINTS], draw_points[FB_POINTS];
    signed char scissor, srgb;
    uint8_t valid;
};

struct binding_cache {
    CGLContextObj context;
    unsigned generation;
    unsigned known;
    GLint value[BIND_COUNT];
    GLint draw_fb, read_fb;
    unsigned fb_known;
    GLuint vao;
    GLuint vao_element[VAO_SLOTS];
    uint8_t vao_known[VAO_SLOTS];
    unsigned deletes;
    struct fb_point fb[FB_SHADOW][FB_POINTS];
    struct mip_chain chain;
    GLuint learned[MIP_LEARNED][2];
    unsigned learned_next;
    GLuint scratch_fb[2];
    signed char scissor, srgb;
    uint8_t tex_unit_known, in_begin, compiling;
    unsigned tex_unit, tex_deletes;
    GLint tex_units;
    uint8_t tex_known[TEX_UNITS];
    GLuint tex_bound[TEX_UNITS][TEX_TARGETS];
    GLenum read_mode[FB_SHADOW], draw_mode[FB_SHADOW];
    struct blit_state blits[BLIT_MEMORY];
    uint64_t blit_epoch;
    unsigned blit_gen, blit_next;
    GLint memo_fb;
    unsigned memo_gen;
    struct fb_point memo_points[FB_POINTS];
};

enum { GT_SEGMENTS = 256, GT_PENDING = 8192 };

static struct {
    double interval, window;
    CGLContextObj context;
    int active, dirty;
    unsigned index;
    GLuint pending_query[GT_PENDING];
    unsigned pending_index[GT_PENDING], head, tail;
    char label[GT_SEGMENTS][80];
    double total[GT_SEGMENTS];
    unsigned long count[GT_SEGMENTS], frames;
} gt;
static int gt_on = -1;

enum { CONTEXT_CACHES = 32 };

static struct binding_cache *context_caches[CONTEXT_CACHES];
static pthread_mutex_t context_caches_lock = PTHREAD_MUTEX_INITIALIZER;
static __thread struct binding_cache *thread_cache;
static __thread struct binding_cache *overflow_cache;
static unsigned binding_generation;
enum { DELETE_RING = 1024 };

struct deleted_object {
    GLuint name;
    uint8_t kind;
};

static struct deleted_object delete_ring[DELETE_RING];
static unsigned object_deletes;
static unsigned texture_deletes;
static pthread_mutex_t delete_lock = PTHREAD_MUTEX_INITIALIZER;
static int mip_chains_open;

void s32_gl_forget_bindings(void)
{
    __atomic_add_fetch(&binding_generation, 1, __ATOMIC_RELAXED);
}

/* before a thread gets another context, or none */
void s32_gl_forget_thread_bindings(void)
{
    thread_cache = NULL;
#ifdef S32_MGL
    s32_mgl_let_go();
#endif
}

void s32_gl_forget_context(CGLContextObj context)
{
    pthread_mutex_lock(&context_caches_lock);
    for (int k = 0; k < CONTEXT_CACHES; ++k) {
        if (context_caches[k] && context_caches[k]->context == context) context_caches[k]->context = NULL;
    }
    pthread_mutex_unlock(&context_caches_lock);
    if (thread_cache && !thread_cache->context) thread_cache = NULL;
}

static void reset_bindings(struct binding_cache *cache, CGLContextObj context, unsigned generation)
{
    if (cache->context != context) cache->scratch_fb[0] = cache->scratch_fb[1] = 0;
    cache->context = context;
    cache->generation = generation;
    cache->known = 0;
    cache->fb_known = 0;
    cache->vao = 0;
    memset(cache->vao_known, 0, sizeof(cache->vao_known));
    cache->deletes = __atomic_load_n(&object_deletes, __ATOMIC_ACQUIRE);
    memset(cache->fb, 0, sizeof(cache->fb));
    if (cache->chain.stage) __atomic_sub_fetch(&mip_chains_open, 1, __ATOMIC_RELAXED);
    memset(&cache->chain, 0, sizeof(cache->chain));
    memset(cache->learned, 0, sizeof(cache->learned));
    cache->scissor = cache->srgb = -1;
    cache->tex_unit_known = cache->in_begin = cache->compiling = 0;
    cache->tex_units = 0;
    cache->tex_deletes = __atomic_load_n(&texture_deletes, __ATOMIC_ACQUIRE);
    memset(cache->tex_known, 0, sizeof(cache->tex_known));
    memset(cache->read_mode, 0xff, sizeof(cache->read_mode));
    memset(cache->draw_mode, 0xff, sizeof(cache->draw_mode));
    memset(cache->blits, 0, sizeof(cache->blits));
    cache->blit_gen = cache->blit_next = 0;
    cache->memo_fb = -1;
}

static struct binding_cache *cache_for_context(CGLContextObj context, unsigned generation)
{
    struct binding_cache *found = NULL;
    pthread_mutex_lock(&context_caches_lock);
    int empty = -1;
    for (int k = 0; k < CONTEXT_CACHES && !found; ++k) {
        if (context_caches[k] && context_caches[k]->context == context) found = context_caches[k];
        else if (empty < 0 && (!context_caches[k] || !context_caches[k]->context)) empty = k;
    }
    if (!found && context && empty >= 0) {
        if (!context_caches[empty]) context_caches[empty] = calloc(1, sizeof(struct binding_cache));
        found = context_caches[empty];
        reset_bindings(found, context, generation);
    }
    pthread_mutex_unlock(&context_caches_lock);
    if (found) return found;
    if (!overflow_cache) overflow_cache = calloc(1, sizeof(struct binding_cache));
    reset_bindings(overflow_cache, context, generation);
    return overflow_cache;
}

static struct binding_cache *current_bindings(void)
{
    CGLContextObj context = CGLGetCurrentContext();
    unsigned generation = __atomic_load_n(&binding_generation, __ATOMIC_RELAXED);
    struct binding_cache *cache = thread_cache;
    if (!cache || cache->context != context) cache = thread_cache = cache_for_context(context, generation);
    if (cache->generation != generation) reset_bindings(cache, context, generation);
    return cache;
}

static GLint bound_buffer(int which)
{
    struct binding_cache *cache = current_bindings();
    if (!(cache->known & (1u << which))) {
        GLint value = 0;
        glGetIntegerv(binding_query[which], &value);
        cache->value[which] = value;
        cache->known |= 1u << which;
    }
    return cache->value[which];
}

static int binding_slot(GLenum target)
{
    switch (target) {
    case GL_ARRAY_BUFFER: return BIND_ARRAY;
    case GL_ELEMENT_ARRAY_BUFFER: return BIND_ELEMENT;
    case GL_PIXEL_PACK_BUFFER_ARB: return BIND_PACK;
    case GL_PIXEL_UNPACK_BUFFER_ARB: return BIND_UNPACK;
    case GL_UNIFORM_BUFFER: return BIND_UNIFORM;
    default: return -1;
    }
}

static inline void *offset_or_pointer(uint32_t address, int which)
{
    if (!address) return NULL;
    if (!gmem_base || bound_buffer(which)) return (void *)(uintptr_t)address;
    return g2h(address);
}

static inline void *gl_array_ptr(uint32_t a) { return offset_or_pointer(a, BIND_ARRAY); }
static inline void *gl_element_ptr(uint32_t a) { return offset_or_pointer(a, BIND_ELEMENT); }
static inline void *gl_pack_ptr(uint32_t a) { return offset_or_pointer(a, BIND_PACK); }
static inline void *gl_unpack_ptr(uint32_t a) { return offset_or_pointer(a, BIND_UNPACK); }

static uint32_t guest_pointer_value(const void *pointer)
{
    if (!pointer) return 0;
    if (h_in_guest(pointer)) return h2g(pointer);
    return (uint32_t)(uintptr_t)pointer;
}

enum {
    S32_MAP_READ = 0x1, S32_MAP_WRITE = 0x2, S32_MAP_INVALIDATE_RANGE = 0x4, S32_MAP_INVALIDATE_BUFFER = 0x8,
    S32_MAP_FLUSH_EXPLICIT = 0x10, S32_MAP_UNSYNCHRONIZED = 0x20,
};

extern const GLubyte *glGetStringi(GLenum name, GLuint index);
extern GLvoid *glMapBufferRange(GLenum target, GLintptr offset, GLsizeiptr length, GLbitfield access);

#include "gl_generated.h"

unsigned s32_gl_dispatch_slots(void)
{
    return GL_DISPATCH_SLOTS;
}

const char *s32_gl_dispatch_name(unsigned slot)
{
    return slot < GL_DISPATCH_SLOTS ? gl_dispatch_names[slot] : NULL;
}

struct interned {
    char *text;
    uint32_t guest;
    struct interned *next;
};

static struct interned *strings;
static pthread_mutex_t strings_lock = PTHREAD_MUTEX_INITIALIZER;

uint32_t s32_gl_guest_string(const char *text)
{
    if (!text) return 0;
    pthread_mutex_lock(&strings_lock);
    for (struct interned *s = strings; s; s = s->next) {
        if (!strcmp(s->text, text)) {
            pthread_mutex_unlock(&strings_lock);
            return s->guest;
        }
    }
    struct interned *s = malloc(sizeof(*s));
    s->text = strdup(text);
    s->guest = gstrdup(text);
    s->next = strings;
    strings = s;
    pthread_mutex_unlock(&strings_lock);
    return s->guest;
}

BRIDGE(b_glGetString) { R32(c, s32_gl_guest_string((const char *)glGetString((GLenum)A(c, 0)))); }
BRIDGE(b_gluErrorString) { R32(c, s32_gl_guest_string((const char *)gluErrorString((GLenum)A(c, 0)))); }
BRIDGE(b_gluGetString) { R32(c, s32_gl_guest_string((const char *)gluGetString((GLenum)A(c, 0)))); }

BRIDGE(b_glGetPointerv)
{
    void *value = NULL;
    glGetPointerv((GLenum)A(c, 0), &value);
    if (A(c, 1)) gw32(A(c, 1), guest_pointer_value(value));
}

BRIDGE(b_glGetVertexAttribPointerv)
{
    void *value = NULL;
    glGetVertexAttribPointerv((GLuint)A(c, 0), (GLenum)A(c, 1), &value);
    if (A(c, 2)) gw32(A(c, 2), guest_pointer_value(value));
}

BRIDGE(b_glGetTexParameterPointervAPPLE)
{
    void *value = NULL;
    glGetTexParameterPointervAPPLE((GLenum)A(c, 0), (GLenum)A(c, 1), &value);
    if (A(c, 2)) gw32(A(c, 2), guest_pointer_value(value));
}

struct mapping {
    CGLShareGroupObj group;
    GLuint buffer;
    uint32_t shadow;
    uint32_t capacity;
    uint32_t guest;
    uint32_t region;
    uint32_t span;
    uint32_t kept_region;
    uint32_t kept_span;
    void *host;
    uint32_t size;
    uintptr_t base;
    uint32_t base_size;
    uint32_t base_guest;
    GLint store_size;
    GLenum store_usage;
    int store_known;
    int skipped;
    GLenum access;
    int mapped;
    int explicit_flush;
    int range_flush;
    struct mapping *next;
};

enum { MAPPING_BUCKETS = 1024 };
static struct mapping *mappings[MAPPING_BUCKETS];
static pthread_mutex_t mappings_lock = PTHREAD_MUTEX_INITIALIZER;

static unsigned mapping_bucket(CGLShareGroupObj group, GLuint buffer)
{
    uintptr_t g = (uintptr_t)group;
    return (unsigned)((buffer * 2654435761u) ^ (uint32_t)(g >> 4) ^ (uint32_t)(g >> 20)) & (MAPPING_BUCKETS - 1);
}

static CGLShareGroupObj current_group(void)
{
    static __thread CGLContextObj last_context;
    static __thread CGLShareGroupObj last_group;
    CGLContextObj context = CGLGetCurrentContext();
    if (context != last_context) {
        last_context = context;
        last_group = context ? CGLGetShareGroup(context) : NULL;
    }
    return last_group;
}

static GLuint buffer_for_target(GLenum target)
{
    int slot = binding_slot(target);
    if (slot >= 0) return (GLuint)bound_buffer(slot);
    return 0;
}

static struct mapping *find_mapping(CGLShareGroupObj group, GLuint buffer, int create)
{
    unsigned b = mapping_bucket(group, buffer);
    for (struct mapping *m = mappings[b]; m; m = m->next) {
        if (m->group == group && m->buffer == buffer) return m;
    }
    if (!create || !buffer) return NULL;
    struct mapping *m = calloc(1, sizeof(*m));
    m->group = group;
    m->buffer = buffer;
    m->next = mappings[b];
    mappings[b] = m;
    return m;
}

static void drop_remap(struct mapping *m);
static void ubo_release(GLuint buffer, int materialize, int ban);
static void release_kept(struct mapping *m);

static void forget_mapping(CGLShareGroupObj group, GLuint buffer)
{
    for (struct mapping **link = &mappings[mapping_bucket(group, buffer)]; *link; link = &(*link)->next) {
        struct mapping *m = *link;
        if (m->group == group && m->buffer == buffer) {
            *link = m->next;
            drop_remap(m);
            release_kept(m);
            if (m->shadow) gfree(m->shadow);
            free(m);
            return;
        }
    }
}

static uint32_t remap_host(void *host, uint32_t length, uint32_t *region_out, uint32_t *span_out)
{
    static int copy = -1;
    if (copy < 0) copy = getenv("S32_GL_MAP_COPY") != NULL;
    if (copy || !length) return 0;
    uint32_t page = (uint32_t)gmem_host_page();
    uintptr_t base = (uintptr_t)host & ~(uintptr_t)(page - 1);
    uint32_t delta = (uint32_t)((uintptr_t)host - base);
    uint32_t span = (length + delta + page - 1) & ~(page - 1);
    uint32_t region = gmem_reserve(0, span, page, GPROT_NONE, 0);
    if (!region) return 0;
    gmem_forget(region, span);
    if (gmem_map(region, span, GPROT_RW, 1) != region) return 0;
    mach_vm_address_t target = (mach_vm_address_t)(uintptr_t)g2h(region);
    vm_prot_t current = 0, maximum = 0;
    kern_return_t r = mach_vm_remap(mach_task_self(), &target, span, 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE,
                                    mach_task_self(), base, FALSE, &current, &maximum, VM_INHERIT_NONE);
    if (r != KERN_SUCCESS || target != (mach_vm_address_t)(uintptr_t)g2h(region)) {
        gmem_unmap(region, span);
        return 0;
    }
    *region_out = region;
    *span_out = span;
    return region + delta;
}

static void release_kept(struct mapping *m)
{
    if (m->kept_region) gmem_unmap(m->kept_region, m->kept_span);
    m->kept_region = m->kept_span = 0;
}

static void drop_remap(struct mapping *m)
{
    if (m->region) {
        release_kept(m);
        m->kept_region = m->region;
        m->kept_span = m->span;
    }
    m->region = m->span = 0;
    m->base = 0;
}

static uint32_t remap_kept(struct mapping *m, void *host, uint32_t length)
{
    if (!m->kept_region || !length) return 0;
    uint32_t page = (uint32_t)gmem_host_page();
    uintptr_t base = (uintptr_t)host & ~(uintptr_t)(page - 1);
    uint32_t delta = (uint32_t)((uintptr_t)host - base);
    uint32_t span = (length + delta + page - 1) & ~(page - 1);
    if (span > m->kept_span) {
        release_kept(m);
        return 0;
    }
    mach_vm_address_t target = (mach_vm_address_t)(uintptr_t)g2h(m->kept_region);
    vm_prot_t current = 0, maximum = 0;
    kern_return_t r = mach_vm_remap(mach_task_self(), &target, span, 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE,
                                    mach_task_self(), base, FALSE, &current, &maximum, VM_INHERIT_NONE);
    if (r != KERN_SUCCESS || target != (mach_vm_address_t)(uintptr_t)g2h(m->kept_region)) {
        release_kept(m);
        return 0;
    }
    m->region = m->kept_region;
    m->span = m->kept_span;
    m->kept_region = m->kept_span = 0;
    return m->region + delta;
}

static uint32_t expose(struct mapping *m, GLenum target, void *host, uint32_t offset, uint32_t size, int fresh, int copy_in)
{
    m->host = host;
    m->size = size;
    m->mapped = 1;
    uintptr_t base = (uintptr_t)host - offset;
    if (m->region && !fresh && m->base == base && (uint64_t)offset + size <= m->base_size) {
        m->guest = m->base_guest + offset;
        return m->guest;
    }
    drop_remap(m);
    GLint whole = 0;
    if (m->store_known) whole = m->store_size;
    else glGetBufferParameteriv(target, GL_BUFFER_SIZE, &whole);
    if (whole > 0 && (uint64_t)offset + size <= (uint64_t)whole) {
        uint32_t guest = remap_kept(m, (void *)base, (uint32_t)whole);
        if (!guest) guest = remap_host((void *)base, (uint32_t)whole, &m->region, &m->span);
        if (guest) {
            m->base = base;
            m->base_size = (uint32_t)whole;
            m->base_guest = guest;
            m->guest = guest + offset;
            return m->guest;
        }
    }
    m->region = m->span = 0;
    if (size > m->capacity || !m->shadow) {
        if (m->shadow) gfree(m->shadow);
        m->shadow = gmemalign(64, size ? (size_t)size : 1);
        m->capacity = size;
    }
    if (size && copy_in) memcpy(g2h(m->shadow), host, (size_t)size);
    m->guest = m->shadow;
    return m->guest;
}

static void conceal(struct mapping *m, int copy_out)
{
    if (!m->region && copy_out && m->size) {
        memcpy(m->host, g2h(m->shadow), m->size);
    }
    m->mapped = 0;
    m->host = NULL;
    m->guest = 0;
}

static void flush_range(struct mapping *m, uint32_t offset, uint32_t size)
{
    if (m && m->mapped && !m->region && m->access != GL_READ_ONLY && offset <= m->size && size <= m->size - offset)
        memcpy((uint8_t *)m->host + offset, (uint8_t *)g2h(m->shadow) + offset, size);
}

static void map_buffer(struct gcall *c)
{
    GLenum target = (GLenum)A(c, 0);
    GLenum access = (GLenum)A(c, 1);
    if (target == GL_UNIFORM_BUFFER) ubo_release(buffer_for_target(target), 1, 1);
    void *host = glMapBuffer(target, access);
    if (!host) {
        R32(c, 0);
        return;
    }
    GLint size = 0;
    pthread_mutex_lock(&mappings_lock);
    struct mapping *m = find_mapping(current_group(), buffer_for_target(target), 1);
    if (m && m->store_known) size = m->store_size;
    else glGetBufferParameteriv(target, GL_BUFFER_SIZE, &size);
    if (!m || size < 0) {
        pthread_mutex_unlock(&mappings_lock);
        glUnmapBuffer(target);
        R32(c, 0);
        return;
    }
    m->access = access;
    m->range_flush = 0;
    uint32_t guest = expose(m, target, host, 0, (uint32_t)size, 0, !(access == GL_WRITE_ONLY && m->explicit_flush));
    pthread_mutex_unlock(&mappings_lock);
    R32(c, guest);
}

static void unmap_buffer(struct gcall *c)
{
    GLenum target = (GLenum)A(c, 0);
    pthread_mutex_lock(&mappings_lock);
    struct mapping *m = find_mapping(current_group(), buffer_for_target(target), 0);
    int skipped = m && m->mapped && m->skipped;
    if (m && m->mapped) conceal(m, m->access != GL_READ_ONLY && !m->explicit_flush && !m->range_flush);
    if (m) m->skipped = 0;
    pthread_mutex_unlock(&mappings_lock);
    R32(c, skipped ? GL_TRUE : glUnmapBuffer(target));
}

BRIDGE(b_glMapBufferRange)
{
    GLenum target = (GLenum)A(c, 0);
    if (target == GL_UNIFORM_BUFFER) ubo_release(buffer_for_target(target), 1, 1);
    GLintptr offset = (GLintptr)(int32_t)A(c, 1);
    GLsizeiptr length = (GLsizeiptr)(int32_t)A(c, 2);
    GLbitfield access = (GLbitfield)A(c, 3);
    static int direct = -1;
    if (direct < 0) direct = getenv("S32_GL_MAP_DIRECT") != NULL;
    if (!direct && (access & S32_MAP_UNSYNCHRONIZED) && !(access & S32_MAP_INVALIDATE_BUFFER) && offset >= 0 && length > 0) {
        pthread_mutex_lock(&mappings_lock);
        struct mapping *m = find_mapping(current_group(), buffer_for_target(target), 0);
        if (m && m->region && !m->mapped && (uint64_t)offset + (uint64_t)length <= m->base_size) {
            m->mapped = 1;
            m->skipped = 1;
            m->host = (void *)(m->base + (uintptr_t)offset);
            m->size = (uint32_t)length;
            m->guest = m->base_guest + (uint32_t)offset;
            m->access = !(access & S32_MAP_WRITE) ? GL_READ_ONLY : (access & S32_MAP_READ) ? GL_READ_WRITE : GL_WRITE_ONLY;
            m->range_flush = (access & S32_MAP_FLUSH_EXPLICIT) != 0;
            uint32_t guest = m->guest;
            pthread_mutex_unlock(&mappings_lock);
            R32(c, guest);
            return;
        }
        pthread_mutex_unlock(&mappings_lock);
    }
    void *host = glMapBufferRange(target, offset, length, access);
    if (!host) {
        R32(c, 0);
        return;
    }
    pthread_mutex_lock(&mappings_lock);
    struct mapping *m = find_mapping(current_group(), buffer_for_target(target), 1);
    if (!m || length < 0) {
        pthread_mutex_unlock(&mappings_lock);
        glUnmapBuffer(target);
        R32(c, 0);
        return;
    }
    m->access = !(access & S32_MAP_WRITE) ? GL_READ_ONLY : (access & S32_MAP_READ) ? GL_READ_WRITE : GL_WRITE_ONLY;
    m->range_flush = (access & S32_MAP_FLUSH_EXPLICIT) != 0;
    uint32_t guest = expose(m, target, host, (uint32_t)offset, (uint32_t)length, (access & S32_MAP_INVALIDATE_BUFFER) != 0,
                            !(access & (S32_MAP_INVALIDATE_RANGE | S32_MAP_INVALIDATE_BUFFER)));
    pthread_mutex_unlock(&mappings_lock);
    R32(c, guest);
}

BRIDGE(b_glFlushMappedBufferRange)
{
    GLenum target = (GLenum)A(c, 0);
    uint32_t offset = A(c, 1);
    uint32_t size = A(c, 2);
    pthread_mutex_lock(&mappings_lock);
    struct mapping *m = find_mapping(current_group(), buffer_for_target(target), 0);
    int skipped = m && m->mapped && m->skipped;
    flush_range(m, offset, size);
    pthread_mutex_unlock(&mappings_lock);
    if (!skipped) glFlushMappedBufferRange(target, (GLintptr)(int32_t)offset, (GLsizeiptr)(int32_t)size);
}

BRIDGE(b_glGetStringi) { R32(c, s32_gl_guest_string((const char *)glGetStringi((GLenum)A(c, 0), (GLuint)A(c, 1)))); }

BRIDGE(b_glMapBuffer) { map_buffer(c); }
BRIDGE(b_glUnmapBuffer) { unmap_buffer(c); }

BRIDGE(b_glFlushMappedBufferRangeAPPLE)
{
    GLenum target = (GLenum)A(c, 0);
    uint32_t offset = A(c, 1);
    uint32_t size = A(c, 2);
    pthread_mutex_lock(&mappings_lock);
    flush_range(find_mapping(current_group(), buffer_for_target(target), 0), offset, size);
    pthread_mutex_unlock(&mappings_lock);
    glFlushMappedBufferRangeAPPLE(target, (GLintptr)(int32_t)offset, (GLsizeiptr)(int32_t)size);
}

BRIDGE(b_glBufferParameteriAPPLE)
{
    GLenum target = (GLenum)A(c, 0);
    if ((GLenum)A(c, 1) == GL_BUFFER_FLUSHING_UNMAP_APPLE) {
        pthread_mutex_lock(&mappings_lock);
        struct mapping *m = find_mapping(current_group(), buffer_for_target(target), 1);
        if (m) m->explicit_flush = A(c, 2) == 0;
        pthread_mutex_unlock(&mappings_lock);
    }
    glBufferParameteriAPPLE(target, (GLenum)A(c, 1), (GLint)A(c, 2));
}

BRIDGE(b_glGetBufferPointerv)
{
    GLenum target = (GLenum)A(c, 0);
    uint32_t value = 0;
    if ((GLenum)A(c, 1) == GL_BUFFER_MAP_POINTER) {
        pthread_mutex_lock(&mappings_lock);
        struct mapping *m = find_mapping(current_group(), buffer_for_target(target), 0);
        if (m && m->mapped) value = m->guest;
        pthread_mutex_unlock(&mappings_lock);
    } else {
        void *pointer = NULL;
        glGetBufferPointerv(target, (GLenum)A(c, 1), &pointer);
        value = guest_pointer_value(pointer);
    }
    if (A(c, 2)) gw32(A(c, 2), value);
}

static void note_binding(GLenum target, GLuint buffer);

enum { UBO_SEGMENTS = 16, UBO_SEGMENT = 4 << 20, UBO_LAG = 8, UBO_POINTS = 64, UBO_SLOTS = 8192, UBO_LARGEST = 65536 };

struct ubo_slot {
    GLuint name;
    uint8_t live, banned, respecified;
    uint32_t size, at;
    uint64_t points;
    uint8_t *shadow;
};

struct ubo_point {
    GLuint buffer;
    uint32_t offset, size;
    uint8_t whole, ring;
    uint32_t bound_at, bound_size;
};

static struct {
    CGLContextObj owner;
    GLuint ring;
    GLint align;
    uint32_t head;
    unsigned segment;
    int failed;
    GLsync entered[UBO_SEGMENTS];
    struct ubo_point point[UBO_POINTS];
    struct ubo_slot slot[UBO_SLOTS];
    unsigned slots_used;
} ubo;
static os_unfair_lock ubo_lock = OS_UNFAIR_LOCK_INIT;
static int ubo_any;
static unsigned long ubo_writes, ubo_relocations, ubo_drops;

static int ubo_enabled(void)
{
    static int enabled = -1;
    if (enabled < 0) {
        const char *text = getenv("S32_GL_UBO_RING");
        enabled = !text || atoi(text) != 0;
    }
    return enabled;
}

static struct ubo_slot *ubo_find(GLuint name, int create)
{
    if (!name) return NULL;
    unsigned h = (name * 2654435761u) & (UBO_SLOTS - 1);
    for (unsigned n = 0; n < UBO_SLOTS; ++n, h = (h + 1) & (UBO_SLOTS - 1)) {
        struct ubo_slot *s = &ubo.slot[h];
        if (s->name == name) return s;
        if (!s->name) {
            if (!create || ubo.slots_used >= UBO_SLOTS / 2) return NULL;
            ++ubo.slots_used;
            s->name = name;
            return s;
        }
    }
    return NULL;
}

static void ubo_bind_real(unsigned i)
{
    struct ubo_point *p = &ubo.point[i];
    if (p->whole) glBindBufferBase(GL_UNIFORM_BUFFER, i, p->buffer);
    else glBindBufferRange(GL_UNIFORM_BUFFER, i, p->buffer, (GLintptr)p->offset, (GLsizeiptr)p->size);
    p->ring = 0;
}

static void ubo_bind_slice(unsigned i, const struct ubo_slot *s)
{
    struct ubo_point *p = &ubo.point[i];
    uint32_t size = p->whole ? s->size : p->size;
    if (p->offset >= s->size) size = 0;
    else if (size > s->size - p->offset) size = s->size - p->offset;
    if (!size) {
        ubo_bind_real(i);
        return;
    }
    uint32_t at = s->at + p->offset;
    if (p->ring && p->bound_at == at && p->bound_size == size) return;
    glBindBufferRange(GL_UNIFORM_BUFFER, i, ubo.ring, (GLintptr)at, (GLsizeiptr)size);
    p->ring = 1;
    p->bound_at = at;
    p->bound_size = size;
}

static void ubo_storage_written(GLuint buffer);

static void ubo_materialize(struct ubo_slot *s)
{
    GLint old = 0, usage = GL_DYNAMIC_DRAW;
    glGetIntegerv(GL_COPY_WRITE_BUFFER_BINDING, &old);
    glBindBuffer(GL_COPY_WRITE_BUFFER, s->name);
    glGetBufferParameteriv(GL_COPY_WRITE_BUFFER, GL_BUFFER_USAGE, &usage);
    glBufferData(GL_COPY_WRITE_BUFFER, s->size, s->shadow, (GLenum)usage);
    glBindBuffer(GL_COPY_WRITE_BUFFER, (GLuint)old);
    ubo_storage_written(s->name);
}

static void ubo_unbind_slot(struct ubo_slot *s, GLuint generic)
{
    int any = 0;
    for (uint64_t m = s->points; m; m &= m - 1) {
        unsigned i = (unsigned)__builtin_ctzll(m);
        if (ubo.point[i].ring) {
            ubo_bind_real(i);
            any = 1;
        }
    }
    if (any) glBindBuffer(GL_UNIFORM_BUFFER, generic);
}

static void ubo_finish(struct ubo_slot *s, GLuint generic)
{
    ubo_unbind_slot(s, generic);
    s->live = 0;
    free(s->shadow);
    s->shadow = NULL;
}

/* Gives a ringed buffer's contents back to its own storage. In the ring's own context the binding points that show
   the ring go back to the buffer; another context leaves them for the ring's context to move at its next update or
   bind of the buffer, and the slice stays in the ring until then. */
static void ubo_drop(struct ubo_slot *s, int materialize, int ban)
{
    if (!s || !s->live) return;
    if (materialize && !s->banned) ubo_materialize(s);
    ++ubo_drops;
    if (CGLGetCurrentContext() == ubo.owner) {
        ubo_finish(s, (GLuint)bound_buffer(BIND_UNIFORM));
        s->banned = (uint8_t)ban;
    } else {
        s->banned = 1;
    }
}

static void ubo_wait(GLsync *f)
{
    if (!*f) return;
    glClientWaitSync(*f, GL_SYNC_FLUSH_COMMANDS_BIT, 1000000000ull);
    glDeleteSync(*f);
    *f = NULL;
}

static int ubo_write(struct ubo_slot *s);

static void ubo_enter(unsigned k)
{
    ubo.segment = k;
    ubo_wait(&ubo.entered[(k + UBO_SEGMENTS - UBO_LAG + 1) % UBO_SEGMENTS]);
    if (ubo.entered[k]) glDeleteSync(ubo.entered[k]);
    ubo.entered[k] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    unsigned old = (k + UBO_LAG) % UBO_SEGMENTS;
    for (unsigned n = 0; n < UBO_SLOTS; ++n) {
        struct ubo_slot *s = &ubo.slot[n];
        if (s->name && s->live && s->at / UBO_SEGMENT == old) {
            ++ubo_relocations;
            ubo_write(s);
        }
    }
}

static uint32_t ubo_alloc(uint32_t size)
{
    uint32_t need = (size + (uint32_t)ubo.align - 1) & ~((uint32_t)ubo.align - 1);
    uint32_t at = ubo.head;
    if (at / UBO_SEGMENT != (at + need - 1) / UBO_SEGMENT) at = (at / UBO_SEGMENT + 1) * UBO_SEGMENT;
    if (at + need > UBO_SEGMENT * UBO_SEGMENTS) at = 0;
    ubo.head = at + need;
    unsigned target = at / UBO_SEGMENT;
    while (ubo.segment != target) ubo_enter((ubo.segment + 1) % UBO_SEGMENTS);
    return at;
}

static int ubo_write(struct ubo_slot *s)
{
    uint32_t at = ubo_alloc(s->size);
    glBindBuffer(GL_UNIFORM_BUFFER, ubo.ring);
    void *p = glMapBufferRange(GL_UNIFORM_BUFFER, (GLintptr)at, (GLsizeiptr)s->size,
                               GL_MAP_WRITE_BIT | GL_MAP_UNSYNCHRONIZED_BIT | GL_MAP_INVALIDATE_RANGE_BIT);
    if (!p) return 0;
    memcpy(p, s->shadow, s->size);
    glUnmapBuffer(GL_UNIFORM_BUFFER);
    s->at = at;
    s->live = 1;
    ++ubo_writes;
    for (uint64_t m = s->points; m; m &= m - 1) ubo_bind_slice((unsigned)__builtin_ctzll(m), s);
    return 1;
}

static int ubo_start(GLuint generic)
{
    if (ubo.ring) return 1;
    if (ubo.failed) return 0;
    while (glGetError() != GL_NO_ERROR) {
    }
    GLint align = 0;
    glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &align);
    ubo.align = align > 0 && align <= 4096 && !(align & (align - 1)) ? align : 256;
    GLint points = 0;
    glGetIntegerv(GL_MAX_UNIFORM_BUFFER_BINDINGS, &points);
    for (GLint i = 0; i < points && i < UBO_POINTS; ++i) {
        GLint buffer = 0;
        GLint64 start = 0, size = 0;
        glGetIntegeri_v(GL_UNIFORM_BUFFER_BINDING, (GLuint)i, &buffer);
        glGetInteger64i_v(GL_UNIFORM_BUFFER_START, (GLuint)i, &start);
        glGetInteger64i_v(GL_UNIFORM_BUFFER_SIZE, (GLuint)i, &size);
        ubo.point[i] = (struct ubo_point){(GLuint)buffer, (uint32_t)start, (uint32_t)size, size == 0, 0, 0, 0};
    }
    for (GLint i = points > 0 ? points : 0; i < UBO_POINTS; ++i) ubo.point[i] = (struct ubo_point){0, 0, 0, 1, 0, 0, 0};
    glGenBuffers(1, &ubo.ring);
    glBindBuffer(GL_UNIFORM_BUFFER, ubo.ring);
    glBufferData(GL_UNIFORM_BUFFER, UBO_SEGMENT * UBO_SEGMENTS, NULL, GL_STREAM_DRAW);
    glBindBuffer(GL_UNIFORM_BUFFER, generic);
    if (glGetError() != GL_NO_ERROR || !ubo.ring) {
        ubo.failed = 1;
        return 0;
    }
    s32_debug("gl: uniform buffer updates go to a %u MB ring", (UBO_SEGMENT * UBO_SEGMENTS) >> 20);
    return 1;
}

/* An update of the buffer bound to GL_UNIFORM_BUFFER: whole (whole is its size) or, for a buffer already in the ring,
   part of it (whole is -1). Returns 1 when the ring took it. */
static int ubo_update(GLuint name, uint32_t offset, uint32_t size, const void *data, GLint whole, int mapped)
{
    if (!ubo_enabled() || !name || !size) return 0;
    CGLContextObj context = CGLGetCurrentContext();
    int full = offset == 0 && (GLint)size == whole && !mapped && whole <= UBO_LARGEST;
    if (!full && !__atomic_load_n(&ubo_any, __ATOMIC_ACQUIRE)) return 0;
    os_unfair_lock_lock(&ubo_lock);
    if (!ubo.owner && full && context) {
        ubo.owner = context;
        __atomic_store_n(&ubo_any, 1, __ATOMIC_RELEASE);
    }
    int done = 0;
    if (context != ubo.owner) {
        ubo_drop(ubo_find(name, 0), 1, 1);
        os_unfair_lock_unlock(&ubo_lock);
        return 0;
    }
    struct ubo_slot *s = ubo_find(name, full);
    if (s && s->banned) {
        if (s->live) ubo_finish(s, name);
    } else if (s && (full || (s->live && offset < s->size && size <= s->size - offset)) && ubo_start(name)) {
        if (full && (!s->shadow || s->size != size)) {
            if (!s->live) {
                s->points = 0;
                for (unsigned i = 0; i < UBO_POINTS; ++i)
                    if (ubo.point[i].buffer == name) s->points |= 1ull << i;
            }
            free(s->shadow);
            s->shadow = malloc(size);
            s->size = size;
            s->live = 0;
        }
        if (s->shadow) {
            memcpy(s->shadow + offset, data, size);
            done = ubo_write(s);
            glBindBuffer(GL_UNIFORM_BUFFER, name);
            if (!done) {
                ubo.failed = 1;
                s->banned = 1;
                if (s->live) ubo_finish(s, name);
            }
        }
    } else if (s && s->live) {
        ubo_drop(s, 1, 0);
    }
    os_unfair_lock_unlock(&ubo_lock);
    return done;
}

/* The guest's glBindBufferBase/Range on GL_UNIFORM_BUFFER. Returns 1 when the ring answered it. */
static int ubo_bind_point(GLuint index, GLuint buffer, uint32_t offset, uint32_t size, int whole)
{
    if (!__atomic_load_n(&ubo_any, __ATOMIC_ACQUIRE)) return 0;
    CGLContextObj context = CGLGetCurrentContext();
    os_unfair_lock_lock(&ubo_lock);
    int done = 0;
    if (context != ubo.owner || index >= UBO_POINTS) {
        ubo_drop(ubo_find(buffer, 0), 1, context != ubo.owner);
    } else {
        struct ubo_point *p = &ubo.point[index];
        struct ubo_slot *old = p->buffer != buffer ? ubo_find(p->buffer, 0) : NULL;
        if (old) old->points &= ~(1ull << index);
        p->buffer = buffer;
        p->offset = whole ? 0 : offset;
        p->size = whole ? 0 : size;
        p->whole = (uint8_t)whole;
        struct ubo_slot *s = ubo_find(buffer, 0);
        if (s) {
            s->points |= 1ull << index;
            if (s->banned && s->live) ubo_finish(s, (GLuint)bound_buffer(BIND_UNIFORM));
        }
        if (s && s->live) {
            ubo_bind_slice(index, s);
            struct binding_cache *cache = current_bindings();
            if (!(cache->known & (1u << BIND_UNIFORM)) || cache->value[BIND_UNIFORM] != (GLint)buffer)
                glBindBuffer(GL_UNIFORM_BUFFER, buffer);
            done = 1;
        } else {
            p->ring = 0;
        }
    }
    os_unfair_lock_unlock(&ubo_lock);
    return done;
}

/* A ringed buffer is about to be used another way (bound to another target, mapped, read, copied, used as a texture
   buffer or respecified): its contents go back into its own storage first, unless they are about to be replaced. */
static void ubo_release(GLuint buffer, int materialize, int ban)
{
    if (!__atomic_load_n(&ubo_any, __ATOMIC_ACQUIRE) || !buffer) return;
    os_unfair_lock_lock(&ubo_lock);
    struct ubo_slot *s = ubo_find(buffer, 0);
    if (s && s->live && !materialize && ++s->respecified > 8) ban = 1;
    ubo_drop(s, materialize, ban);
    os_unfair_lock_unlock(&ubo_lock);
}

static void ubo_deleted(GLsizei count, const GLuint *names)
{
    if (!__atomic_load_n(&ubo_any, __ATOMIC_ACQUIRE) || count <= 0 || !names) return;
    CGLContextObj context = CGLGetCurrentContext();
    os_unfair_lock_lock(&ubo_lock);
    GLuint generic = context == ubo.owner ? (GLuint)bound_buffer(BIND_UNIFORM) : 0;
    for (GLsizei k = 0; k < count; ++k) {
        struct ubo_slot *s = ubo_find(names[k], 0);
        if (!s) continue;
        if (context == ubo.owner) {
            if (s->live) ubo_finish(s, generic);
            s->banned = 0;
            s->points = 0;
            for (unsigned i = 0; i < UBO_POINTS; ++i)
                if (ubo.point[i].buffer == names[k]) ubo.point[i] = (struct ubo_point){0, 0, 0, 1, 0, 0, 0};
        } else if (s->live) {
            s->banned = 1;
        }
    }
    os_unfair_lock_unlock(&ubo_lock);
}

static int ubo_point_query(GLenum pname, GLuint index, GLint64 *value)
{
    if (!__atomic_load_n(&ubo_any, __ATOMIC_ACQUIRE) || index >= UBO_POINTS || CGLGetCurrentContext() != ubo.owner)
        return 0;
    if (pname != GL_UNIFORM_BUFFER_BINDING && pname != GL_UNIFORM_BUFFER_START && pname != GL_UNIFORM_BUFFER_SIZE)
        return 0;
    os_unfair_lock_lock(&ubo_lock);
    struct ubo_point *p = &ubo.point[index];
    int ring = p->ring;
    if (ring) *value = pname == GL_UNIFORM_BUFFER_BINDING ? p->buffer : pname == GL_UNIFORM_BUFFER_START ? p->offset : p->size;
    os_unfair_lock_unlock(&ubo_lock);
    return ring;
}

/* The ring's context is going away: its buffers get their contents back while it can still run commands, and the
   next whole update in any context starts a new ring. A context that is no longer alive loses them. */
void s32_gl_context_dying(CGLContextObj context, int alive)
{
    if (!__atomic_load_n(&ubo_any, __ATOMIC_ACQUIRE) || !context) return;
    os_unfair_lock_lock(&ubo_lock);
    if (context == ubo.owner) {
        CGLContextObj previous = CGLGetCurrentContext();
        if (alive && previous != context) CGLSetCurrentContext(context);
        for (unsigned n = 0; n < UBO_SLOTS; ++n) {
            struct ubo_slot *s = &ubo.slot[n];
            if (alive && s->name && s->live && !s->banned) ubo_materialize(s);
            free(s->shadow);
        }
        if (alive && ubo.ring) glDeleteBuffers(1, &ubo.ring);
        for (unsigned k = 0; alive && k < UBO_SEGMENTS; ++k)
            if (ubo.entered[k]) glDeleteSync(ubo.entered[k]);
        if (alive && previous != context) CGLSetCurrentContext(previous);
        memset(&ubo, 0, sizeof(ubo));
    }
    os_unfair_lock_unlock(&ubo_lock);
}

static void buffer_data_replaced(GLenum target, GLsizeiptr size, GLenum usage)
{
    pthread_mutex_lock(&mappings_lock);
    struct mapping *m = find_mapping(current_group(), buffer_for_target(target), usage != 0);
    if (m) {
        m->mapped = 0;
        m->skipped = 0;
        m->host = NULL;
        drop_remap(m);
        m->store_known = usage != 0 && size >= 0;
        m->store_size = (GLint)size;
        m->store_usage = usage;
    }
    pthread_mutex_unlock(&mappings_lock);
}

static void ubo_storage_written(GLuint buffer)
{
    pthread_mutex_lock(&mappings_lock);
    struct mapping *m = find_mapping(current_group(), buffer, 0);
    if (m) {
        m->mapped = 0;
        m->skipped = 0;
        m->host = NULL;
        drop_remap(m);
    }
    pthread_mutex_unlock(&mappings_lock);
}

BRIDGE(b_glBufferData)
{
    GLenum target = (GLenum)A(c, 0);
    GLsizeiptr size = (GLsizeiptr)(int32_t)A(c, 1);
    GLenum usage = (GLenum)A(c, 3);
    if (target == GL_UNIFORM_BUFFER && size > 0 && A(c, 2)) {
        GLuint name = buffer_for_target(target);
        int same = 0;
        pthread_mutex_lock(&mappings_lock);
        struct mapping *m = find_mapping(current_group(), name, 0);
        if (m && m->store_known && m->store_size == (GLint)size && m->store_usage == usage && !m->mapped) same = 1;
        pthread_mutex_unlock(&mappings_lock);
        if (same && ubo_update(name, 0, (uint32_t)size, gp(A(c, 2)), (GLint)size, 0)) return;
    }
    if (target == GL_UNIFORM_BUFFER) ubo_release(buffer_for_target(target), 0, 0);
    buffer_data_replaced(target, size, binding_slot(target) >= 0 ? usage : 0);
    glBufferData(target, size, gp(A(c, 2)), usage);
}

BRIDGE(b_glBufferSubData)
{
    GLenum target = (GLenum)A(c, 0);
    GLintptr offset = (GLintptr)(int32_t)A(c, 1);
    GLsizeiptr size = (GLsizeiptr)(int32_t)A(c, 2);
    static int orphan = -1;
    if (orphan < 0) orphan = !getenv("S32_GL_SUBDATA_DIRECT");
    if (orphan && offset == 0 && size > 0) {
        GLint whole = -1, usage = 0, mapped = 0;
        int known = 0;
        if (binding_slot(target) >= 0) {
            pthread_mutex_lock(&mappings_lock);
            struct mapping *m = find_mapping(current_group(), buffer_for_target(target), 0);
            if (m && m->store_known) {
                known = 1;
                whole = m->store_size;
                usage = (GLint)m->store_usage;
                mapped = m->mapped;
            }
            pthread_mutex_unlock(&mappings_lock);
        }
        if (!known) {
            glGetBufferParameteriv(target, GL_BUFFER_SIZE, &whole);
            if (whole == size) {
                glGetBufferParameteriv(target, GL_BUFFER_MAPPED, &mapped);
                glGetBufferParameteriv(target, GL_BUFFER_USAGE, &usage);
            }
        }
        if (target == GL_UNIFORM_BUFFER &&
            ubo_update(buffer_for_target(target), 0, (uint32_t)size, gp(A(c, 3)), whole, mapped))
            return;
        if (whole == size && !mapped && usage) {
            buffer_data_replaced(target, size, binding_slot(target) >= 0 ? (GLenum)usage : 0);
            glBufferData(target, size, gp(A(c, 3)), (GLenum)usage);
            return;
        }
    }
    if (target == GL_UNIFORM_BUFFER && offset >= 0 && size > 0 &&
        ubo_update(buffer_for_target(target), (uint32_t)offset, (uint32_t)size, gp(A(c, 3)), -1, 0))
        return;
    glBufferSubData(target, offset, size, gp(A(c, 3)));
}

static void note_binding(GLenum target, GLuint buffer)
{
    int slot = binding_slot(target);
    if (slot < 0) return;
    struct binding_cache *cache = current_bindings();
    cache->value[slot] = (GLint)buffer;
    cache->known |= 1u << slot;
    if (slot == BIND_ELEMENT && cache->vao < VAO_SLOTS) {
        cache->vao_element[cache->vao] = buffer;
        cache->vao_known[cache->vao] = 1;
    }
}

BRIDGE(b_glBindBuffer)
{
    GLenum target = (GLenum)A(c, 0);
    GLuint buffer = (GLuint)A(c, 1);
    if (target != GL_UNIFORM_BUFFER) ubo_release(buffer, 1, 1);
    glBindBuffer(target, buffer);
    note_binding(target, buffer);
}

BRIDGE(b_glBindBufferBase)
{
    GLenum target = (GLenum)A(c, 0);
    if (target != GL_UNIFORM_BUFFER) ubo_release((GLuint)A(c, 2), 1, 1);
    else if (ubo_bind_point((GLuint)A(c, 1), (GLuint)A(c, 2), 0, 0, 1)) {
        note_binding(target, (GLuint)A(c, 2));
        return;
    }
    glBindBufferBase(target, (GLuint)A(c, 1), (GLuint)A(c, 2));
    if (target == GL_UNIFORM_BUFFER) note_binding(target, (GLuint)A(c, 2));
}

BRIDGE(b_glBindBufferRange)
{
    GLenum target = (GLenum)A(c, 0);
    if (target != GL_UNIFORM_BUFFER) ubo_release((GLuint)A(c, 2), 1, 1);
    else if ((int32_t)A(c, 3) >= 0 && (int32_t)A(c, 4) > 0 &&
             ubo_bind_point((GLuint)A(c, 1), (GLuint)A(c, 2), A(c, 3), A(c, 4), 0)) {
        note_binding(target, (GLuint)A(c, 2));
        return;
    }
    glBindBufferRange(target, (GLuint)A(c, 1), (GLuint)A(c, 2), (GLintptr)(int32_t)A(c, 3), (GLsizeiptr)(int32_t)A(c, 4));
    if (target == GL_UNIFORM_BUFFER) note_binding(target, (GLuint)A(c, 2));
}

BRIDGE(b_glBindBufferBaseEXT)
{
    ubo_release((GLuint)A(c, 2), 1, 1);
    g_glBindBufferBaseEXT(c);
}

BRIDGE(b_glBindBufferRangeEXT)
{
    ubo_release((GLuint)A(c, 2), 1, 1);
    g_glBindBufferRangeEXT(c);
}

BRIDGE(b_glBindBufferOffsetEXT)
{
    ubo_release((GLuint)A(c, 2), 1, 1);
    g_glBindBufferOffsetEXT(c);
}

BRIDGE(b_glTexBuffer)
{
    ubo_release((GLuint)A(c, 2), 1, 1);
    g_glTexBuffer(c);
}

BRIDGE(b_glGetBufferSubData)
{
    if ((GLenum)A(c, 0) == GL_UNIFORM_BUFFER) ubo_release(buffer_for_target(GL_UNIFORM_BUFFER), 1, 0);
    g_glGetBufferSubData(c);
}

BRIDGE(b_glCopyBufferSubData)
{
    if ((GLenum)A(c, 0) == GL_UNIFORM_BUFFER) ubo_release(buffer_for_target(GL_UNIFORM_BUFFER), 1, 0);
    if ((GLenum)A(c, 1) == GL_UNIFORM_BUFFER) ubo_release(buffer_for_target(GL_UNIFORM_BUFFER), 1, 1);
    g_glCopyBufferSubData(c);
}

BRIDGE(b_glGetIntegeri_v)
{
    GLint64 value;
    if (A(c, 2) && ubo_point_query((GLenum)A(c, 0), (GLuint)A(c, 1), &value)) {
        gw32(A(c, 2), (uint32_t)value);
        return;
    }
    g_glGetIntegeri_v(c);
}

BRIDGE(b_glGetInteger64i_v)
{
    GLint64 value;
    if (A(c, 2) && ubo_point_query((GLenum)A(c, 0), (GLuint)A(c, 1), &value)) {
        gw64(A(c, 2), (uint64_t)value);
        return;
    }
    g_glGetInteger64i_v(c);
}

static void vao_bound(GLuint vao)
{
    struct binding_cache *cache = current_bindings();
    cache->vao = vao;
    if (vao < VAO_SLOTS && cache->vao_known[vao]) {
        cache->value[BIND_ELEMENT] = (GLint)cache->vao_element[vao];
        cache->known |= 1u << BIND_ELEMENT;
    } else {
        cache->known &= ~(1u << BIND_ELEMENT);
    }
}

static void vaos_deleted(GLsizei count, const GLuint *names)
{
    struct binding_cache *cache = current_bindings();
    for (GLsizei k = 0; names && k < count; ++k) {
        if (names[k] < VAO_SLOTS) cache->vao_known[names[k]] = 0;
        if (names[k] == cache->vao) vao_bound(0);
    }
}

BRIDGE(b_glDeleteBuffers)
{
    GLsizei count = (GLsizei)A(c, 0);
    const GLuint *names = AP(c, 1);
    if (count > 0 && names) {
        CGLShareGroupObj group = current_group();
        pthread_mutex_lock(&mappings_lock);
        for (GLsizei k = 0; k < count; ++k) forget_mapping(group, names[k]);
        pthread_mutex_unlock(&mappings_lock);
    }
    ubo_deleted(count, names);
    glDeleteBuffers(count, names);
    current_bindings()->known = 0;
}

BRIDGE(b_glBindVertexArrayAPPLE)
{
    glBindVertexArrayAPPLE((GLuint)A(c, 0));
    current_bindings()->known = 0;
    current_bindings()->vao = VAO_SLOTS;
}

BRIDGE(b_glBindVertexArray)
{
    glBindVertexArray((GLuint)A(c, 0));
    vao_bound((GLuint)A(c, 0));
}

BRIDGE(b_glDeleteVertexArrays)
{
    glDeleteVertexArrays((GLsizei)A(c, 0), AP(c, 1));
    vaos_deleted((GLsizei)A(c, 0), AP(c, 1));
}

BRIDGE(b_glDeleteVertexArraysAPPLE)
{
    glDeleteVertexArraysAPPLE((GLsizei)A(c, 0), AP(c, 1));
    current_bindings()->known = 0;
}

BRIDGE(b_glPopClientAttrib)
{
    glPopClientAttrib();
    current_bindings()->known = 0;
}

static const GLchar **guest_string_array(uint32_t array, GLsizei count, const GLchar **small, unsigned small_count)
{
    const GLchar **out = (unsigned)count <= small_count ? small : malloc(sizeof(*out) * (size_t)count);
    for (GLsizei k = 0; k < count; ++k) out[k] = gp(gr32(array + 4 * (uint32_t)k));
    return out;
}

static char *joined_source(const GLchar **sources, GLsizei count, uint32_t lengths)
{
    size_t total = 0;
    for (GLsizei k = 0; k < count; ++k) {
        int32_t n = lengths ? (int32_t)gr32(lengths + 4 * (uint32_t)k) : -1;
        total += n < 0 ? strlen(sources[k]) : (size_t)n;
    }
    char *text = malloc(total + 1), *at = text;
    for (GLsizei k = 0; k < count; ++k) {
        int32_t n = lengths ? (int32_t)gr32(lengths + 4 * (uint32_t)k) : -1;
        size_t len = n < 0 ? strlen(sources[k]) : (size_t)n;
        memcpy(at, sources[k], len);
        at += len;
    }
    *at = 0;
    return text;
}

char *s32_gl_invariant_position(const char *text)
{
    if (strstr(text, "invariant gl_Position") || !strstr(text, "gl_Position") || strstr(text, "gl_PerVertex")) return NULL;
    const char *version = strstr(text, "#version");
    if (!version || atoi(version + 8) < 120) return NULL;
    const char *at = strchr(version, '\n');
    if (!at) return NULL;
    for (const char *p = version + 8; p < at; ++p)
        if (p[0] == 'e' && p[1] == 's' && (p[2] == ' ' || p[2] == '\r' || p + 2 == at)) return NULL;
    ++at;
    for (;;) {
        const char *line = at;
        while (*line == ' ' || *line == '\t') ++line;
        int skip = *line == '\n' || *line == '\r' || !strncmp(line, "#extension", 10) || !strncmp(line, "//", 2);
        const char *end = strchr(at, '\n');
        if (!skip || !end) break;
        at = end + 1;
    }
    static const char declaration[] = "invariant gl_Position;\n";
    size_t head = (size_t)(at - text), tail = strlen(at);
    char *out = malloc(head + sizeof(declaration) + tail);
    memcpy(out, text, head);
    memcpy(out + head, declaration, sizeof(declaration) - 1);
    memcpy(out + head + sizeof(declaration) - 1, at, tail + 1);
    return out;
}

struct text_out {
    char *data;
    size_t size, capacity;
};

static void put_text(struct text_out *o, const char *text, size_t n)
{
    if (o->size + n + 1 > o->capacity) {
        o->capacity = (o->size + n + 1) * 2;
        o->data = realloc(o->data, o->capacity);
    }
    memcpy(o->data + o->size, text, n);
    o->size += n;
    o->data[o->size] = 0;
}

static void put_format(struct text_out *o, const char *format, int k)
{
    char line[160];
    int n = snprintf(line, sizeof(line), format, k, k, k, k);
    put_text(o, line, (size_t)n);
}

static char *located_control_points(const char *text)
{
    static const char *const declarations[] = {"\nin vec4 vControlPoint[][", "\nout vec4 vControlPoint["};
    struct text_out o = {0};
    const char *at = text;
    for (;;) {
        const char *next = NULL;
        for (unsigned k = 0; k < 2; ++k) {
            const char *found = strstr(at, declarations[k]);
            if (found && (!next || found < next)) next = found;
        }
        if (!next) break;
        put_text(&o, at, (size_t)(next - at) + 1);
        const char *line = next + 1, *end = strchr(line, '\n');
        if (!end) end = line + strlen(line);
        if (!strncmp(line, "in vec4 vControlPoint[][];", 26)) {
            at = *end ? end + 1 : end;
            continue;
        }
        put_text(&o, "layout(location = 0) ", 21);
        at = line;
        put_text(&o, at, (size_t)(end - at));
        at = end;
    }
    if (!o.data) return NULL;
    put_text(&o, at, strlen(at));
    return o.data;
}

enum { CONTROL_POINT_VALUES = 16 };

static char *extra_control_points(const char *text, const char *after, int first, int passthrough)
{
    const char *body = strstr(text, "\nvoid main()\n{\n");
    if (!body || !after || after > body || first >= CONTROL_POINT_VALUES) return NULL;
    struct text_out o = {0};
    put_text(&o, text, (size_t)(after - text) + 1);
    for (int k = first; k < CONTROL_POINT_VALUES; ++k) {
        if (passthrough) put_format(&o, "layout(location = %d) in vec4 s32_passed_in%d[];\nlayout(location = %d) out vec4 s32_passed%d[];\n", k);
        else put_format(&o, "layout(location = %d) out vec4 s32_unwritten%d[];\n", k);
    }
    const char *open = body + strlen("\nvoid main()\n{\n");
    put_text(&o, after + 1, (size_t)(open - after - 1));
    for (int k = first; k < CONTROL_POINT_VALUES; ++k) {
        if (passthrough) put_format(&o, "\ts32_passed%d[gl_InvocationID] = s32_passed_in%d[gl_InvocationID];\n", k);
        else put_format(&o, "\ts32_unwritten%d[gl_InvocationID] = vec4(0.0);\n", k);
    }
    put_text(&o, open, strlen(open));
    return o.data;
}

static char *tessellation_control_points(const char *text, GLint type)
{
    if (type == 0x8E87) return strstr(text, "\n// ds_5_0") ? located_control_points(text) : NULL;
    if (!strstr(text, "\n// hs_5_0")) return NULL;
    if (!strstr(text, "vControlPoint")) {
        const char *vertices = strstr(text, "\nlayout(vertices = ");
        if (!vertices || !strstr(text, "\nvoid HSControlPointPhase() {}\n")) return NULL;
        return extra_control_points(text, strchr(vertices + 1, '\n'), 0, 1);
    }
    char *located = located_control_points(text);
    const char *source = located ? located : text;
    const char *line = strstr(source, "out vec4 vControlPoint[");
    const char *inner = line ? strstr(line, "][") : NULL;
    char *padded = inner ? extra_control_points(source, strchr(line, '\n'), atoi(inner + 2), 0) : NULL;
    if (!padded) return located;
    free(located);
    return padded;
}

static const char *shader_dump_dir(void)
{
    static int loaded;
    static const char *dir;
    if (!loaded) {
        dir = getenv("S32_GL_SHADER_DUMP");
        loaded = 1;
    }
    return dir;
}

static void shader_dump(const char *kind, unsigned name, const char *extension, const char *text, size_t size)
{
    static unsigned serial;
    char path[1024];
    snprintf(path, sizeof(path), "%s/%05u-%s-%u.%s", shader_dump_dir(), __atomic_add_fetch(&serial, 1, __ATOMIC_RELAXED),
             kind, name, extension);
    FILE *f = fopen(path, "w");
    if (f) {
        fwrite(text, 1, size, f);
        fclose(f);
    }
}

static const char *shader_kind(GLint type)
{
    return type == GL_VERTEX_SHADER ? "vs" : type == GL_FRAGMENT_SHADER ? "fs" : type == 0x8DD9 ? "gs"
         : type == 0x8E88 ? "tcs" : type == 0x8E87 ? "tes" : "other";
}

BRIDGE(b_glShaderSource)
{
    GLsizei count = (GLsizei)A(c, 1);
    if (count < 0 || !A(c, 2)) {
        glShaderSource((GLuint)A(c, 0), count, NULL, AP(c, 3));
        return;
    }
    const GLchar *small[16];
    const GLchar **sources = guest_string_array(A(c, 2), count, small, 16);
    static int invariant = -1, control_points;
    static const char *dump;
    if (invariant < 0) {
        const char *text = getenv("S32_GL_INVARIANT");
        invariant = !text || atoi(text) != 0;
        text = getenv("S32_GL_CONTROL_POINTS");
        control_points = !text || atoi(text) != 0;
        dump = shader_dump_dir();
    }
    GLuint shader = (GLuint)A(c, 0);
    GLint type = 0;
    if (invariant || control_points || dump) glGetShaderiv(shader, GL_SHADER_TYPE, &type);
    int tessellation = control_points && (type == 0x8E88 || type == 0x8E87);
    char *text = NULL, *changed = NULL;
    if ((invariant && type == GL_VERTEX_SHADER) || tessellation || dump) text = joined_source(sources, count, A(c, 3));
    if (invariant && type == GL_VERTEX_SHADER) changed = s32_gl_invariant_position(text);
    if (tessellation) changed = tessellation_control_points(text, type);
    if (dump) shader_dump(shader_kind(type), shader, "glsl", changed ? changed : text, strlen(changed ? changed : text));
    if (changed) {
        const GLchar *one = changed;
        glShaderSource(shader, 1, &one, NULL);
    } else {
        glShaderSource(shader, count, sources, AP(c, 3));
    }
    free(changed);
    free(text);
    if (sources != small) free(sources);
}

/* OpenGL describes this one by the calls it stands for, which may be ours or the Metal layer's */
static uint32_t gl_step(const char *name, uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
    const uint32_t args[] = {a, b, c, d};
    return (uint32_t)cpu_call(bridge_lookup(name), args, 4);
}

void s32_gl_one_stage_program(struct gcall *c)
{
    uint32_t count = A(c, 1), strings = A(c, 2), shader = gl_step("_glCreateShader", A(c, 0), 0, 0, 0), program = 0;
    if (shader) {
        gl_step("_glShaderSource", shader, count, strings, 0);
        gl_step("_glCompileShader", shader, 0, 0, 0);
        program = gl_step("_glCreateProgram", 0, 0, 0, 0);
        if (program) {
            gl_step("_glProgramParameteri", program, 0x8258 /* GL_PROGRAM_SEPARABLE */, 1, 0);
            gl_step("_glAttachShader", program, shader, 0, 0);
            gl_step("_glLinkProgram", program, 0, 0, 0);
            gl_step("_glDetachShader", program, shader, 0, 0);
        }
        gl_step("_glDeleteShader", shader, 0, 0, 0);
    }
    R32(c, program);
}

extern void glTransformFeedbackVaryings(GLuint program, GLsizei count, const GLchar *const *names, GLenum mode);

BRIDGE(b_glTransformFeedbackVaryings)
{
    GLsizei count = (GLsizei)A(c, 1);
    const GLchar *small[16];
    const GLchar **names = count > 0 && A(c, 2) ? guest_string_array(A(c, 2), count, small, 16) : NULL;
    glTransformFeedbackVaryings((GLuint)A(c, 0), count, names, (GLenum)A(c, 3));
    if (names != small) free(names);
}

BRIDGE(b_glShaderSourceARB)
{
    GLsizei count = (GLsizei)A(c, 1);
    if (count < 0 || !A(c, 2)) {
        glShaderSourceARB((GLhandleARB)(uintptr_t)A(c, 0), count, NULL, AP(c, 3));
        return;
    }
    const GLchar *small[16];
    const GLchar **sources = guest_string_array(A(c, 2), count, small, 16);
    if (shader_dump_dir()) {
        GLint type = 0;
        glGetObjectParameterivARB((GLhandleARB)(uintptr_t)A(c, 0), GL_OBJECT_SUBTYPE_ARB, &type);
        char *text = joined_source(sources, count, A(c, 3));
        shader_dump(shader_kind(type), A(c, 0), "glsl", text, strlen(text));
        free(text);
    }
    glShaderSourceARB((GLhandleARB)(uintptr_t)A(c, 0), count, sources, AP(c, 3));
    if (sources != small) free(sources);
}

BRIDGE(b_glTransformFeedbackVaryingsEXT)
{
    GLsizei count = (GLsizei)A(c, 1);
    const GLchar *small[16];
    const GLchar **names = count > 0 && A(c, 2) ? guest_string_array(A(c, 2), count, small, 16) : NULL;
    glTransformFeedbackVaryingsEXT((GLuint)A(c, 0), count, names, (GLenum)A(c, 3));
    if (names && names != small) free((void *)names);
}

static const GLvoid **guest_index_array(uint32_t array, GLsizei count, const GLvoid **small, unsigned small_count)
{
    const GLvoid **out = (unsigned)count <= small_count ? small : malloc(sizeof(*out) * (size_t)count);
    for (GLsizei k = 0; k < count; ++k) out[k] = gl_element_ptr(gr32(array + 4 * (uint32_t)k));
    return out;
}

BRIDGE(b_glMultiDrawElements)
{
    GLsizei count = (GLsizei)A(c, 4);
    if (count <= 0 || !A(c, 3)) return;
    const GLvoid *small[32];
    const GLvoid **indices = guest_index_array(A(c, 3), count, small, 32);
    glMultiDrawElements((GLenum)A(c, 0), AP(c, 1), (GLenum)A(c, 2), indices, count);
    if (indices != small) free(indices);
}

BRIDGE(b_glMultiDrawElementsBaseVertex)
{
    GLsizei count = (GLsizei)A(c, 4);
    if (count <= 0 || !A(c, 3)) return;
    const GLvoid *small[32];
    const GLvoid **indices = guest_index_array(A(c, 3), count, small, 32);
    glMultiDrawElementsBaseVertex((GLenum)A(c, 0), AP(c, 1), (GLenum)A(c, 2), indices, count, AP(c, 5));
    if (indices != small) free(indices);
}

BRIDGE(b_glGetAttachedObjectsARB)
{
    GLsizei capacity = (GLsizei)A(c, 1);
    GLsizei count = 0;
    GLhandleARB small[16];
    GLhandleARB *objects = capacity <= 16 ? small : malloc(sizeof(*objects) * (size_t)(capacity > 0 ? capacity : 1));
    glGetAttachedObjectsARB((GLhandleARB)(uintptr_t)A(c, 0), capacity > 0 ? capacity : 0, &count, objects);
    if (A(c, 2)) gw32(A(c, 2), (uint32_t)count);
    if (A(c, 3)) {
        for (GLsizei k = 0; k < count; ++k) gw32(A(c, 3) + 4 * (uint32_t)k, (uint32_t)(uintptr_t)objects[k]);
    }
    if (objects != small) free(objects);
}

static GLenum default_buffer_mode(GLenum mode)
{
    switch (mode) {
    case GL_FRONT: case GL_BACK: case GL_LEFT: case GL_FRONT_LEFT: case GL_BACK_LEFT: case GL_FRONT_AND_BACK:
        return GL_COLOR_ATTACHMENT0_EXT;
    default:
        return mode;
    }
}

static GLint framebuffer_binding(GLenum pname)
{
    struct binding_cache *cache = current_bindings();
    unsigned bit = pname == GL_READ_FRAMEBUFFER_BINDING_EXT ? 2u : 1u;
    GLint *slot = bit == 2u ? &cache->read_fb : &cache->draw_fb;
    if (!(cache->fb_known & bit)) {
        glGetIntegerv(pname, slot);
        cache->fb_known |= bit;
    }
    return *slot;
}

void s32_gl_pass_mark(const char *what)
{
    static double last;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    double now = (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
    if (last) fprintf(stderr, "32silicon: pass ends after %.3f ms (%s)\n", (now - last) * 1000, what);
    last = now;
}

static unsigned long draws_since_dump;

static void dump_pass(void)
{
    if (!draws_since_dump) return;
    draws_since_dump = 0;
    static const char *dir;
    static int checked;
    static unsigned index;
    if (!checked) {
        checked = 1;
        dir = getenv("S32_GL_PASS_DUMP");
    }
    if (!dir) return;
    GLint draw = framebuffer_binding(GL_DRAW_FRAMEBUFFER_BINDING_EXT);
    GLint read = framebuffer_binding(GL_READ_FRAMEBUFFER_BINDING_EXT);
    GLint pack = 0, alignment = 4, row_length = 0, read_buffer = 0, texture2d = 0;
    glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING_ARB, &pack);
    glGetIntegerv(GL_PACK_ALIGNMENT, &alignment);
    glGetIntegerv(GL_PACK_ROW_LENGTH, &row_length);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture2d);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)draw);
    glGetIntegerv(GL_READ_BUFFER, &read_buffer);
    glBindBuffer(GL_PIXEL_PACK_BUFFER_ARB, 0);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glPixelStorei(GL_PACK_ROW_LENGTH, 0);
    ++index;
    for (int k = -1; k < 4; ++k) {
        GLenum point = k < 0 ? GL_DEPTH_ATTACHMENT : (GLenum)(GL_COLOR_ATTACHMENT0 + k);
        GLint type = 0, name = 0;
        glGetFramebufferAttachmentParameteriv(GL_READ_FRAMEBUFFER, point, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &type);
        if (type != GL_TEXTURE) continue;
        glGetFramebufferAttachmentParameteriv(GL_READ_FRAMEBUFFER, point, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &name);
        GLint w = 0, h = 0;
        glBindTexture(GL_TEXTURE_2D, (GLuint)name);
        glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &w);
        glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &h);
        if (w <= 0 || h <= 0 || w > 8192 || h > 8192) continue;
        uint8_t *pixels = malloc((size_t)w * (size_t)h * 4);
        if (k < 0) {
            float *depth = malloc((size_t)w * (size_t)h * sizeof(float));
            glReadPixels(0, 0, w, h, GL_DEPTH_COMPONENT, GL_FLOAT, depth);
            for (size_t i = 0; i < (size_t)w * (size_t)h; ++i) {
                float d = depth[i];
                uint8_t v = (uint8_t)(d >= 1 ? 255 : d <= 0 ? 0 : 255.0f * (1 - powf(1 - d, 0.05f)));
                pixels[i * 4] = pixels[i * 4 + 1] = pixels[i * 4 + 2] = v;
                pixels[i * 4 + 3] = 255;
            }
            free(depth);
        } else {
            glReadBuffer(point);
            glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        }
        char path[1024];
        snprintf(path, sizeof(path), "%s/p%03u-fb%d-%s%d-tex%d.png", dir, index, draw, k < 0 ? "depth" : "c", k < 0 ? 0 : k,
                 name);
        s32_gl_write_png(path, w, h, pixels);
        free(pixels);
    }
    glBindTexture(GL_TEXTURE_2D, (GLuint)texture2d);
    glReadBuffer((GLenum)read_buffer);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)read);
    glPixelStorei(GL_PACK_ALIGNMENT, alignment);
    glPixelStorei(GL_PACK_ROW_LENGTH, row_length);
    glBindBuffer(GL_PIXEL_PACK_BUFFER_ARB, (GLuint)pack);
}

static void framebuffer_sync(GLenum target, GLuint name)
{
    static int mode = -1, timed = -1;
    if (mode < 0) {
        const char *text = getenv("S32_GL_FB_SYNC");
        mode = text ? atoi(text) : 0;
        timed = getenv("S32_GL_PASS_TIMES") != NULL;
    }
    if (target == GL_READ_FRAMEBUFFER_EXT) return;
    if (!mode && !(timed && s32_trace_gate && getenv("S32_TRACE_AT"))) return;
    struct binding_cache *cache = current_bindings();
    if ((cache->fb_known & 1u) && cache->draw_fb == (GLint)name) return;
    if (mode == 1) {
        glFlush();
        return;
    }
    if (timed && s32_trace_gate) {
        dump_pass();
        struct timespec a, b;
        clock_gettime(CLOCK_MONOTONIC, &a);
        glFinish();
        clock_gettime(CLOCK_MONOTONIC, &b);
        char what[64];
        snprintf(what, sizeof(what), "framebuffer change to %u, finish %.3f ms", name,
                 (double)(b.tv_sec - a.tv_sec) * 1e3 + (double)(b.tv_nsec - a.tv_nsec) * 1e-6);
        s32_gl_pass_mark(what);
        return;
    }
    glFinish();
}

static void framebuffer_bound(GLenum target, GLuint name)
{
    struct binding_cache *cache = current_bindings();
    if (target != GL_READ_FRAMEBUFFER_EXT) gt.dirty = 1;
    if (target == GL_FRAMEBUFFER_EXT || target == GL_DRAW_FRAMEBUFFER_EXT) {
        cache->draw_fb = (GLint)name;
        cache->fb_known |= 1u;
    }
    if (target == GL_FRAMEBUFFER_EXT || target == GL_READ_FRAMEBUFFER_EXT) {
        cache->read_fb = (GLint)name;
        cache->fb_known |= 2u;
    }
}

static unsigned long mip_chains_replaced;

static void forget_deleted(struct fb_point *p, size_t count, const struct deleted_object *d)
{
    for (size_t k = 0; k < count; ++k) {
        if (p[k].kind == d->kind && p[k].name == d->name) p[k].kind = FBP_UNKNOWN;
    }
}

static struct binding_cache *shadow_bindings(void)
{
    struct binding_cache *cache = current_bindings();
    if (cache->deletes == __atomic_load_n(&object_deletes, __ATOMIC_ACQUIRE)) return cache;
    pthread_mutex_lock(&delete_lock);
    unsigned seq = object_deletes;
    if (seq - cache->deletes > DELETE_RING) {
        memset(cache->fb, 0, sizeof(cache->fb));
    } else {
        for (unsigned k = cache->deletes; k != seq; ++k) {
            const struct deleted_object *d = &delete_ring[k % DELETE_RING];
            forget_deleted(&cache->fb[0][0], (size_t)FB_SHADOW * FB_POINTS, d);
        }
    }
    cache->deletes = seq;
    pthread_mutex_unlock(&delete_lock);
    return cache;
}

static void note_attachment(GLenum target, GLenum attachment, int kind, GLuint name, GLenum textarget, GLint level)
{
    struct binding_cache *cache = shadow_bindings();
    if (target != GL_READ_FRAMEBUFFER_EXT) gt.dirty = 1;
    unsigned bit = target == GL_READ_FRAMEBUFFER_EXT ? 2u : 1u;
    if (!(cache->fb_known & bit)) {
        memset(cache->fb, 0, sizeof(cache->fb));
        return;
    }
    GLint fb = bit == 2u ? cache->read_fb : cache->draw_fb;
    if (fb <= 0 || fb >= FB_SHADOW) return;
    struct fb_point v = {name, textarget, level, (uint8_t)(name ? kind : FBP_NONE)};
    if (attachment == GL_DEPTH_STENCIL_ATTACHMENT) {
        cache->fb[fb][4] = cache->fb[fb][5] = v;
    } else if (attachment >= GL_COLOR_ATTACHMENT0_EXT && attachment <= GL_COLOR_ATTACHMENT3_EXT) {
        cache->fb[fb][attachment - GL_COLOR_ATTACHMENT0_EXT] = v;
    } else if (attachment == GL_DEPTH_ATTACHMENT_EXT || attachment == GL_STENCIL_ATTACHMENT_EXT) {
        cache->fb[fb][attachment == GL_DEPTH_ATTACHMENT_EXT ? 4 : 5] = v;
    }
}

static unsigned long attachments_skipped, blits_repeated;

static int attachment_cache_enabled(void)
{
    static int enabled = -1;
    if (enabled < 0) {
        const char *text = getenv("S32_GL_ATTACH_CACHE");
        enabled = !text || atoi(text) != 0;
    }
    return enabled;
}

static int same_point(const struct fb_point *p, int kind, GLuint name, GLenum textarget, GLint level)
{
    if (!name) return p->kind == FBP_NONE;
    if (p->kind != kind || p->name != name) return 0;
    return kind != FBP_TEXTURE || (p->target == textarget && p->level == level);
}

static int attachment_unchanged(GLenum target, GLenum attachment, int kind, GLuint name, GLenum textarget, GLint level)
{
    if (!attachment_cache_enabled()) return 0;
    struct binding_cache *cache = shadow_bindings();
    unsigned bit = target == GL_READ_FRAMEBUFFER_EXT ? 2u : 1u;
    if (!(cache->fb_known & bit)) return 0;
    GLint fb = bit == 2u ? cache->read_fb : cache->draw_fb;
    if (fb <= 0 || fb >= FB_SHADOW) return 0;
    const struct fb_point *p = cache->fb[fb];
    int same;
    if (attachment == GL_DEPTH_STENCIL_ATTACHMENT)
        same = same_point(&p[4], kind, name, textarget, level) && same_point(&p[5], kind, name, textarget, level);
    else if (attachment >= GL_COLOR_ATTACHMENT0_EXT && attachment <= GL_COLOR_ATTACHMENT3_EXT)
        same = same_point(&p[attachment - GL_COLOR_ATTACHMENT0_EXT], kind, name, textarget, level);
    else if (attachment == GL_DEPTH_ATTACHMENT_EXT || attachment == GL_STENCIL_ATTACHMENT_EXT)
        same = same_point(&p[attachment == GL_DEPTH_ATTACHMENT_EXT ? 4 : 5], kind, name, textarget, level);
    else
        same = 0;
    if (same) ++attachments_skipped;
    return same;
}

static void forget_framebuffer_shadow(GLuint fb)
{
    struct binding_cache *cache = current_bindings();
    if (fb > 0 && fb < FB_SHADOW) {
        memset(cache->fb[fb], 0, sizeof(cache->fb[fb]));
        cache->read_mode[fb] = cache->draw_mode[fb] = 0xffffffffu;
    }
}

static void note_deleted(int kind, struct gcall *c)
{
    GLsizei count = (GLsizei)A(c, 0);
    const GLuint *names = AP(c, 1);
    if (count <= 0 || !names) return;
    pthread_mutex_lock(&delete_lock);
    unsigned seq = object_deletes;
    for (GLsizei k = 0; k < count; ++k) {
        if (!names[k]) continue;
        delete_ring[seq % DELETE_RING] = (struct deleted_object){names[k], (uint8_t)kind};
        ++seq;
    }
    __atomic_store_n(&object_deletes, seq, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&delete_lock);
}

static int mip_chains_enabled(void)
{
    static int enabled = -1;
    if (enabled < 0) {
        const char *text = getenv("S32_GL_MIP_CHAINS");
        enabled = !text || atoi(text) != 0;
    }
    return enabled;
}

static int mip_target(GLenum textarget)
{
    return textarget == GL_TEXTURE_2D ||
           (textarget >= GL_TEXTURE_CUBE_MAP_POSITIVE_X && textarget <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z);
}

static void attach_point(GLenum target, const struct fb_point *p)
{
    if (p->kind == FBP_TEXTURE)
        glFramebufferTexture2D(target, GL_COLOR_ATTACHMENT0, p->target, p->name, p->level);
    else
        glFramebufferRenderbuffer(target, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, p->name);
}

static void scratch_blit(struct binding_cache *cache, const struct fb_point *from, const struct fb_point *to, GLint sw,
                         GLint sh, GLint dw, GLint dh, GLenum filter)
{
    if (!cache->scratch_fb[0]) glGenFramebuffers(2, cache->scratch_fb);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, cache->scratch_fb[0]);
    attach_point(GL_READ_FRAMEBUFFER, from);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, cache->scratch_fb[1]);
    attach_point(GL_DRAW_FRAMEBUFFER, to);
    glBlitFramebuffer(0, 0, sw, sh, 0, 0, dw, dh, GL_COLOR_BUFFER_BIT, filter);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)cache->read_fb);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)cache->draw_fb);
}

static void end_mip_chain(struct binding_cache *cache)
{
    struct mip_chain *m = &cache->chain;
    if (!m->stage) return;
    if (m->absorb && m->stage == 1 && (cache->fb_known & 3u) == 3u) {
        struct fb_point from = {m->texture, m->target, m->level + 1, FBP_TEXTURE};
        struct fb_point to = {m->renderbuffer, 0, 0, FBP_RENDERBUFFER};
        scratch_blit(cache, &from, &to, m->width, m->height, m->width, m->height, GL_NEAREST);
    }
    memset(m, 0, sizeof(*m));
    __atomic_sub_fetch(&mip_chains_open, 1, __ATOMIC_RELAXED);
}

static inline void mip_chain_break(void)
{
    if (__atomic_load_n(&mip_chains_open, __ATOMIC_RELAXED)) end_mip_chain(current_bindings());
}

static int mip_learned(struct binding_cache *cache, GLuint texture, GLuint renderbuffer)
{
    for (int k = 0; k < MIP_LEARNED; ++k) {
        if (cache->learned[k][0] == texture && cache->learned[k][1] == renderbuffer) return 1;
    }
    return 0;
}

static int only_color0(const struct fb_point *p)
{
    return p[1].kind == FBP_NONE && p[2].kind == FBP_NONE && p[3].kind == FBP_NONE;
}

static int mip_chain_blit(struct gcall *c)
{
    if (!mip_chains_enabled()) return 0;
    GLint sx0 = (GLint)A(c, 0), sy0 = (GLint)A(c, 1), sx1 = (GLint)A(c, 2), sy1 = (GLint)A(c, 3);
    GLint dx0 = (GLint)A(c, 4), dy0 = (GLint)A(c, 5), dx1 = (GLint)A(c, 6), dy1 = (GLint)A(c, 7);
    GLbitfield mask = (GLbitfield)A(c, 8);
    GLenum filter = (GLenum)A(c, 9);
    struct binding_cache *cache = shadow_bindings();
    struct mip_chain *m = &cache->chain;
    GLint rf = cache->read_fb, df = cache->draw_fb;
    if (mask != GL_COLOR_BUFFER_BIT || sx0 || sy0 || dx0 || dy0 || (cache->fb_known & 3u) != 3u || rf <= 0 ||
        rf >= FB_SHADOW || df <= 0 || df >= FB_SHADOW || !only_color0(cache->fb[rf]) || !only_color0(cache->fb[df])) {
        end_mip_chain(cache);
        return 0;
    }
    const struct fb_point *r = &cache->fb[rf][0], *d = &cache->fb[df][0];
    if (r->kind == FBP_TEXTURE && d->kind == FBP_RENDERBUFFER && filter == GL_LINEAR && (sx1 > 1 || sy1 > 1) &&
        dx1 == (sx1 > 1 ? sx1 / 2 : 1) && dy1 == (sy1 > 1 ? sy1 / 2 : 1)) {
        if (r->level == 0 && mip_target(r->target)) {
            end_mip_chain(cache);
            *m = (struct mip_chain){r->name, d->name, r->target, 0, dx1, dy1, 1, mip_learned(cache, r->name, d->name)};
            __atomic_add_fetch(&mip_chains_open, 1, __ATOMIC_RELAXED);
            if (!m->absorb) return 0;
            ++mip_chains_replaced;
        } else if (m->stage == 2 && m->texture == r->name && m->target == r->target && m->renderbuffer == d->name &&
                   m->level == r->level && sx1 == m->width && sy1 == m->height) {
            m->stage = 1;
            m->width = dx1;
            m->height = dy1;
            if (!m->absorb) return 0;
        } else {
            end_mip_chain(cache);
            return 0;
        }
        struct fb_point next = *r;
        next.level += 1;
        scratch_blit(cache, r, &next, sx1, sy1, dx1, dy1, GL_LINEAR);
        return 1;
    } else if (r->kind == FBP_RENDERBUFFER && d->kind == FBP_TEXTURE && m->stage == 1 && m->renderbuffer == r->name &&
               m->texture == d->name && m->target == d->target && d->level == m->level + 1 && sx1 == m->width &&
               sy1 == m->height && dx1 == m->width && dy1 == m->height) {
        m->stage = 2;
        m->level += 1;
        if (!m->absorb && m->level == 1) {
            cache->learned[cache->learned_next % MIP_LEARNED][0] = m->texture;
            cache->learned[cache->learned_next % MIP_LEARNED][1] = m->renderbuffer;
            ++cache->learned_next;
        }
        return m->absorb;
    }
    end_mip_chain(cache);
    return 0;
}

static int vdf_override(GLenum pname, GLint *value)
{
    if (!__atomic_load_n(&s32_gl_vdf_live, __ATOMIC_RELAXED)) return 0;
    switch (pname) {
    case GL_DRAW_FRAMEBUFFER_BINDING_EXT: case GL_READ_FRAMEBUFFER_BINDING_EXT: case GL_DRAW_BUFFER:
    case GL_READ_BUFFER: case GL_DRAW_BUFFER0_ARB: case GL_DOUBLEBUFFER: case GL_STEREO:
        break;
    default:
        return 0;
    }
    struct s32_vdf *v = s32_gl_vdf_current();
    if (!v) return 0;
    GLint draw = framebuffer_binding(GL_DRAW_FRAMEBUFFER_BINDING_EXT);
    GLint read = framebuffer_binding(GL_READ_FRAMEBUFFER_BINDING_EXT);
    switch (pname) {
    case GL_DRAW_FRAMEBUFFER_BINDING_EXT: *value = draw == (GLint)v->fbo ? 0 : draw; return 1;
    case GL_READ_FRAMEBUFFER_BINDING_EXT: *value = read == (GLint)v->fbo ? 0 : read; return 1;
    case GL_DRAW_BUFFER: case GL_DRAW_BUFFER0_ARB:
        if (draw != (GLint)v->fbo) return 0;
        *value = (GLint)v->draw_mode;
        return 1;
    case GL_READ_BUFFER:
        if (read != (GLint)v->fbo) return 0;
        *value = (GLint)v->read_mode;
        return 1;
    case GL_DOUBLEBUFFER:
        if (draw != (GLint)v->fbo) return 0;
        *value = v->double_buffer;
        return 1;
    case GL_STEREO:
        if (draw != (GLint)v->fbo) return 0;
        *value = 0;
        return 1;
    }
    return 0;
}

BRIDGE(b_glGetIntegerv)
{
    GLenum pname = (GLenum)A(c, 0);
    GLint *out = AP(c, 1);
    glGetIntegerv(pname, out);
    GLint value;
    if (out && vdf_override(pname, &value)) *out = value;
}

BRIDGE(b_glGetBooleanv)
{
    GLenum pname = (GLenum)A(c, 0);
    GLboolean *out = AP(c, 1);
    glGetBooleanv(pname, out);
    GLint value;
    if (out && vdf_override(pname, &value)) *out = value != 0;
}

BRIDGE(b_glGetFloatv)
{
    GLenum pname = (GLenum)A(c, 0);
    GLfloat *out = AP(c, 1);
    glGetFloatv(pname, out);
    GLint value;
    if (out && vdf_override(pname, &value)) *out = (GLfloat)value;
}

BRIDGE(b_glGetDoublev)
{
    GLenum pname = (GLenum)A(c, 0);
    GLdouble *out = AP(c, 1);
    glGetDoublev(pname, out);
    GLint value;
    if (out && vdf_override(pname, &value)) {
        GLdouble d = (GLdouble)value;
        memcpy(out, &d, sizeof(d));
    }
}

static GLuint vdf_framebuffer(GLuint framebuffer)
{
    if (framebuffer || !__atomic_load_n(&s32_gl_vdf_live, __ATOMIC_RELAXED)) return framebuffer;
    struct s32_vdf *v = s32_gl_vdf_current();
    return v ? v->fbo : 0;
}

static void depth_hazards(void);

BRIDGE(b_glBindFramebufferEXT)
{
    GLuint name = vdf_framebuffer((GLuint)A(c, 1));
    framebuffer_sync((GLenum)A(c, 0), name);
    glBindFramebufferEXT((GLenum)A(c, 0), name);
    framebuffer_bound((GLenum)A(c, 0), name);
    if ((GLenum)A(c, 0) != GL_READ_FRAMEBUFFER_EXT) depth_hazards();
}

BRIDGE(b_glBindFramebuffer)
{
    GLuint name = vdf_framebuffer((GLuint)A(c, 1));
    framebuffer_sync((GLenum)A(c, 0), name);
    glBindFramebuffer((GLenum)A(c, 0), name);
    framebuffer_bound((GLenum)A(c, 0), name);
    if ((GLenum)A(c, 0) != GL_READ_FRAMEBUFFER_EXT) depth_hazards();
}

enum { DEPTH_SLOTS = 32, TEXTURE_UNITS = 32, UNIT_CONTEXTS = 4 };

struct depth_attachment {
    CGLContextObj context;
    GLuint framebuffer;
    GLuint texture;
};

struct depth_twin {
    CGLContextObj context;
    GLuint texture, twin, source_fb, twin_fb;
    GLint width, height, format;
    int stale;
};

struct texture_units {
    CGLContextObj context;
    unsigned active;
    GLuint bound[TEXTURE_UNITS];
    GLuint shown[TEXTURE_UNITS];
    GLuint depth;
    struct depth_twin *attached;
    int hazard, pending, depth_mask, depth_test;
};

static unsigned long twin_fills, twin_draws;

static struct depth_attachment depth_attachments[DEPTH_SLOTS];
static struct depth_twin depth_twins[DEPTH_SLOTS];
static pthread_mutex_t depth_lock = PTHREAD_MUTEX_INITIALIZER;
static __thread struct texture_units unit_sets[UNIT_CONTEXTS];
static __thread struct texture_units *units;

static int depth_twins_enabled(void)
{
    static int enabled = -1;
    if (enabled < 0) {
        const char *text = getenv("S32_GL_DEPTH_TWIN");
        enabled = text && atoi(text) != 0;
    }
    return enabled;
}

static struct texture_units *texture_units(void)
{
    CGLContextObj context = CGLGetCurrentContext();
    if (units && units->context == context) return units;
    struct texture_units *spare = NULL;
    for (int k = 0; k < UNIT_CONTEXTS; ++k) {
        if (unit_sets[k].context == context) return units = &unit_sets[k];
        if (!spare && !unit_sets[k].context) spare = &unit_sets[k];
    }
    if (!spare) spare = &unit_sets[0];
    memset(spare, 0, sizeof(*spare));
    spare->context = context;
    spare->depth_mask = spare->depth_test = 1;
    return units = spare;
}

static GLuint depth_attached(GLuint fb)
{
    CGLContextObj context = CGLGetCurrentContext();
    GLuint texture = 0;
    pthread_mutex_lock(&depth_lock);
    for (int k = 0; k < DEPTH_SLOTS && !texture; ++k) {
        if (depth_attachments[k].context == context && depth_attachments[k].framebuffer == fb)
            texture = depth_attachments[k].texture;
    }
    pthread_mutex_unlock(&depth_lock);
    return texture;
}

static struct depth_twin *twin_slot(GLuint texture)
{
    CGLContextObj context = CGLGetCurrentContext();
    struct depth_twin *free_slot = NULL;
    for (int k = 0; k < DEPTH_SLOTS; ++k) {
        struct depth_twin *t = &depth_twins[k];
        if (t->context == context && t->texture == texture) return t;
        if (!free_slot && !t->context) free_slot = t;
    }
    if (!free_slot) return NULL;
    *free_slot = (struct depth_twin){.context = context, .texture = texture, .stale = 1};
    glGenTextures(1, &free_slot->twin);
    return free_slot;
}

static void fill_twin(struct depth_twin *t)
{
    pthread_mutex_lock(&depth_lock);
    GLuint texture = t->texture;
    ++twin_fills;
    GLint width = 0, height = 0, format = 0;
    glBindTexture(GL_TEXTURE_2D, texture);
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &width);
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &height);
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT, &format);
    GLint params[8];
    static const GLenum names[8] = {GL_TEXTURE_MIN_FILTER, GL_TEXTURE_MAG_FILTER, GL_TEXTURE_WRAP_S,
                                    GL_TEXTURE_WRAP_T, GL_TEXTURE_COMPARE_MODE, GL_TEXTURE_COMPARE_FUNC,
                                    GL_TEXTURE_BASE_LEVEL, GL_TEXTURE_MAX_LEVEL};
    for (int k = 0; k < 8; ++k) glGetTexParameteriv(GL_TEXTURE_2D, names[k], &params[k]);
    if (width <= 0 || height <= 0) {
        pthread_mutex_unlock(&depth_lock);
        return;
    }
    int stencil = format == GL_DEPTH24_STENCIL8 || format == GL_DEPTH32F_STENCIL8;
    glBindTexture(GL_TEXTURE_2D, t->twin);
    if (t->width != width || t->height != height || t->format != format) {
        GLenum type = format == GL_DEPTH32F_STENCIL8    ? GL_FLOAT_32_UNSIGNED_INT_24_8_REV
                      : format == GL_DEPTH24_STENCIL8   ? GL_UNSIGNED_INT_24_8
                      : format == GL_DEPTH_COMPONENT32F ? GL_FLOAT
                                                        : GL_UNSIGNED_INT;
        glTexImage2D(GL_TEXTURE_2D, 0, format, width, height, 0, stencil ? GL_DEPTH_STENCIL : GL_DEPTH_COMPONENT, type,
                     NULL);
        s32_debug("gl: depth texture %u is sampled while attached; those draws sample a %dx%d copy (format %#x)",
                  texture, width, height, format);
        t->width = width;
        t->height = height;
        t->format = format;
    }
    for (int k = 0; k < 8; ++k) glTexParameteri(GL_TEXTURE_2D, names[k], params[k]);
    GLint draw = framebuffer_binding(GL_DRAW_FRAMEBUFFER_BINDING_EXT);
    GLint read = framebuffer_binding(GL_READ_FRAMEBUFFER_BINDING_EXT);
    GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST), depth_mask = GL_TRUE;
    GLint stencil_mask = 0;
    glGetBooleanv(GL_DEPTH_WRITEMASK, &depth_mask);
    glGetIntegerv(GL_STENCIL_WRITEMASK, &stencil_mask);
    if (!t->source_fb) glGenFramebuffers(1, &t->source_fb);
    if (!t->twin_fb) glGenFramebuffers(1, &t->twin_fb);
    GLenum point = stencil ? GL_DEPTH_STENCIL_ATTACHMENT : GL_DEPTH_ATTACHMENT;
    glBindFramebuffer(GL_READ_FRAMEBUFFER, t->source_fb);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, point, GL_TEXTURE_2D, texture, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, t->twin_fb);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, point, GL_TEXTURE_2D, t->twin, 0);
    if (scissor) glDisable(GL_SCISSOR_TEST);
    glDepthMask(GL_TRUE);
    glStencilMask(0xff);
    glBlitFramebuffer(0, 0, width, height, 0, 0, width, height,
                      GL_DEPTH_BUFFER_BIT | (stencil ? GL_STENCIL_BUFFER_BIT : 0), GL_NEAREST);
    glStencilMask((GLuint)stencil_mask);
    glDepthMask(depth_mask);
    if (scissor) glEnable(GL_SCISSOR_TEST);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)read);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)draw);
    t->stale = 0;
    pthread_mutex_unlock(&depth_lock);
}

static void show_unit(struct texture_units *u, unsigned k, GLuint texture, int *switched)
{
    if (!*switched || u->active != k) glActiveTexture(GL_TEXTURE0 + k);
    *switched = 1;
    glBindTexture(GL_TEXTURE_2D, texture);
}

static void depth_hazards(void)
{
    if (!depth_twins_enabled()) return;
    struct texture_units *u = texture_units();
    GLuint fb = (GLuint)framebuffer_binding(GL_DRAW_FRAMEBUFFER_BINDING_EXT);
    GLuint depth = fb ? depth_attached(fb) : 0;
    if (depth != u->depth) {
        u->depth = depth;
        pthread_mutex_lock(&depth_lock);
        u->attached = depth ? twin_slot(depth) : NULL;
        pthread_mutex_unlock(&depth_lock);
    }
    int switched = 0, hazard = 0;
    for (unsigned k = 0; k < TEXTURE_UNITS; ++k) {
        if (u->shown[k] && u->bound[k] != u->depth) {
            show_unit(u, k, u->bound[k], &switched);
            u->shown[k] = 0;
        } else if (u->depth && u->bound[k] == u->depth && u->attached) {
            if (!u->shown[k]) {
                u->shown[k] = u->attached->twin;
                show_unit(u, k, u->shown[k], &switched);
                u->pending = 1;
            }
            hazard = 1;
        }
    }
    u->hazard = hazard;
    if (switched) glActiveTexture(GL_TEXTURE0 + u->active);
}

static void depth_written(void)
{
    struct texture_units *u = units;
    if (u && u->attached) u->attached->stale = 1;
}

static inline void before_draw(void)
{
    ++draws_since_dump;
    mip_chain_break();
    struct texture_units *u = units;
    if (!u || !u->attached) return;
    if (u->depth_mask && u->depth_test) {
        u->attached->stale = 1;
        if (u->hazard) u->pending = 1;
        return;
    }
    if (!u->pending) return;
    u->pending = 0;
    ++twin_draws;
    if (!u->attached->stale) return;
    fill_twin(u->attached);
    unsigned k = u->active < TEXTURE_UNITS ? u->active : 0;
    glBindTexture(GL_TEXTURE_2D, u->shown[k] ? u->shown[k] : u->bound[k]);
}

static void before_attachment_change(GLenum target)
{
    static int dumping = -1;
    if (dumping < 0) dumping = getenv("S32_TRACE_AT") && getenv("S32_GL_PASS_DUMP");
    if (dumping && target != GL_READ_FRAMEBUFFER_EXT && s32_trace_gate) dump_pass();
}

static void note_depth_attachment(GLenum target, GLenum attachment, GLuint texture)
{
    if (attachment != GL_DEPTH_ATTACHMENT_EXT && attachment != GL_DEPTH_STENCIL_ATTACHMENT) return;
    GLuint fb = (GLuint)framebuffer_binding(target == GL_READ_FRAMEBUFFER_EXT ? GL_READ_FRAMEBUFFER_BINDING_EXT
                                                                               : GL_DRAW_FRAMEBUFFER_BINDING_EXT);
    CGLContextObj context = CGLGetCurrentContext();
    pthread_mutex_lock(&depth_lock);
    struct depth_attachment *slot = NULL, *free_slot = NULL;
    for (int k = 0; k < DEPTH_SLOTS && !slot; ++k) {
        struct depth_attachment *a = &depth_attachments[k];
        if (a->context == context && a->framebuffer == fb) slot = a;
        else if (!free_slot && !a->texture) free_slot = a;
    }
    if (slot) slot->texture = texture;
    else if (free_slot && texture) *free_slot = (struct depth_attachment){context, fb, texture};
    pthread_mutex_unlock(&depth_lock);
    if (target != GL_READ_FRAMEBUFFER_EXT) depth_hazards();
}

static void forget_depth_framebuffer(GLuint fb)
{
    CGLContextObj context = CGLGetCurrentContext();
    pthread_mutex_lock(&depth_lock);
    for (int k = 0; k < DEPTH_SLOTS; ++k) {
        if (depth_attachments[k].context == context && depth_attachments[k].framebuffer == fb)
            depth_attachments[k].texture = 0;
    }
    pthread_mutex_unlock(&depth_lock);
}

static int bind_skipping(void)
{
    static int enabled = -1;
    if (enabled < 0) {
        const char *text = getenv("S32_GL_BIND_CACHE");
        enabled = (!text || atoi(text) != 0) && !depth_twins_enabled();
    }
    return enabled;
}

static void forget_texture_bindings(struct binding_cache *cache)
{
    cache->tex_unit_known = 0;
    memset(cache->tex_known, 0, sizeof(cache->tex_known));
}

static struct binding_cache *texture_bindings(void)
{
    struct binding_cache *cache = current_bindings();
    unsigned deletes = __atomic_load_n(&texture_deletes, __ATOMIC_ACQUIRE);
    if (cache->tex_deletes != deletes) {
        memset(cache->tex_known, 0, sizeof(cache->tex_known));
        cache->tex_deletes = deletes;
    }
    return cache;
}

static int host_textures;

/* CoreVideo has made a texture, or deleted one: a name can mean another texture than before */
void s32_gl_forget_textures(void)
{
    __atomic_store_n(&host_textures, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&texture_deletes, 1, __ATOMIC_RELEASE);
}

BRIDGE(b_glGenTextures)
{
    g_glGenTextures(c);
    if (__atomic_load_n(&host_textures, __ATOMIC_RELAXED)) s32_gl_forget_textures();
}

static int texture_target_slot(GLenum target)
{
    return target == GL_TEXTURE_2D ? 0 : target == GL_TEXTURE_RECTANGLE_ARB ? 1 : target == GL_TEXTURE_CUBE_MAP ? 2 : -1;
}

BRIDGE(b_glActiveTexture)
{
    GLenum unit = (GLenum)A(c, 0);
    texture_units()->active = unit - GL_TEXTURE0;
    glActiveTexture(unit);
    if (!bind_skipping()) return;
    struct binding_cache *cache = current_bindings();
    if (cache->in_begin || cache->compiling) return;
    if (!cache->tex_units) {
        GLint units = 0;
        glGetIntegerv(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, &units);
        cache->tex_units = units > 0 ? units : 1;
    }
    unsigned k = unit - GL_TEXTURE0;
    cache->tex_unit_known = k < TEX_UNITS && k < (unsigned)cache->tex_units;
    cache->tex_unit = k;
}

static unsigned long binds_skipped;

BRIDGE(b_glBindTexture)
{
    GLenum target = (GLenum)A(c, 0);
    GLuint texture = (GLuint)A(c, 1);
    struct binding_cache *cache = NULL;
    int slot = -1;
    if (bind_skipping()) {
        cache = texture_bindings();
        slot = texture_target_slot(target);
        if (cache->in_begin || cache->compiling) slot = -1;
        if (slot >= 0 && !cache->tex_unit_known) {
            GLint active = GL_TEXTURE0;
            glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
            cache->tex_unit = (unsigned)(active - GL_TEXTURE0);
            cache->tex_unit_known = cache->tex_unit < TEX_UNITS;
            if (!cache->tex_unit_known) slot = -1;
        }
        if (slot >= 0 && (cache->tex_known[cache->tex_unit] & (1u << slot)) &&
            cache->tex_bound[cache->tex_unit][slot] == texture) {
            ++binds_skipped;
            return;
        }
    }
    if (target == GL_TEXTURE_2D) {
        struct texture_units *u = texture_units();
        if (u->active < TEXTURE_UNITS) {
            u->bound[u->active] = texture;
            u->shown[u->active] = 0;
            if (texture && texture == u->depth && u->attached && depth_twins_enabled()) {
                u->shown[u->active] = u->attached->twin;
                u->pending = 1;
                u->hazard = 1;
                texture = u->attached->twin;
            }
        }
    }
    glBindTexture(target, texture);
    if (slot >= 0) {
        cache->tex_bound[cache->tex_unit][slot] = texture;
        cache->tex_known[cache->tex_unit] |= (uint8_t)(1u << slot);
    }
}

static void texture_state_changed(void)
{
    if (bind_skipping()) forget_texture_bindings(current_bindings());
}

BRIDGE(b_glBegin)
{
    if (bind_skipping()) current_bindings()->in_begin = 1;
    glBegin((GLenum)A(c, 0));
}

BRIDGE(b_glEnd)
{
    glEnd();
    if (bind_skipping()) current_bindings()->in_begin = 0;
}

BRIDGE(b_glNewList)
{
    glNewList((GLuint)A(c, 0), (GLenum)A(c, 1));
    if (bind_skipping()) {
        struct binding_cache *cache = current_bindings();
        cache->compiling = 1;
        forget_texture_bindings(cache);
    }
}

BRIDGE(b_glEndList)
{
    glEndList();
    if (bind_skipping()) {
        struct binding_cache *cache = current_bindings();
        cache->compiling = 0;
        forget_texture_bindings(cache);
    }
}

BRIDGE(b_glCallList)
{
    glCallList((GLuint)A(c, 0));
    texture_state_changed();
}

BRIDGE(b_glCallLists)
{
    glCallLists((GLsizei)A(c, 0), (GLenum)A(c, 1), gp(A(c, 2)));
    texture_state_changed();
}

BRIDGE(b_glPopAttrib)
{
    glPopAttrib();
    texture_state_changed();
    struct binding_cache *cache = current_bindings();
    cache->scissor = cache->srgb = -1;
    memset(cache->read_mode, 0xff, sizeof(cache->read_mode));
    memset(cache->draw_mode, 0xff, sizeof(cache->draw_mode));
}

BRIDGE(b_glFramebufferTexture2D)
{
    before_attachment_change((GLenum)A(c, 0));
    if (attachment_unchanged((GLenum)A(c, 0), (GLenum)A(c, 1), FBP_TEXTURE, (GLuint)A(c, 3), (GLenum)A(c, 2), (GLint)A(c, 4)))
        return;
    glFramebufferTexture2D((GLenum)A(c, 0), (GLenum)A(c, 1), (GLenum)A(c, 2), (GLuint)A(c, 3), (GLint)A(c, 4));
    note_attachment((GLenum)A(c, 0), (GLenum)A(c, 1), FBP_TEXTURE, (GLuint)A(c, 3), (GLenum)A(c, 2), (GLint)A(c, 4));
    note_depth_attachment((GLenum)A(c, 0), (GLenum)A(c, 1), (GLenum)A(c, 2) == GL_TEXTURE_2D ? (GLuint)A(c, 3) : 0);
}

BRIDGE(b_glFramebufferTexture2DEXT)
{
    before_attachment_change((GLenum)A(c, 0));
    if (attachment_unchanged((GLenum)A(c, 0), (GLenum)A(c, 1), FBP_TEXTURE, (GLuint)A(c, 3), (GLenum)A(c, 2), (GLint)A(c, 4)))
        return;
    glFramebufferTexture2DEXT((GLenum)A(c, 0), (GLenum)A(c, 1), (GLenum)A(c, 2), (GLuint)A(c, 3), (GLint)A(c, 4));
    note_attachment((GLenum)A(c, 0), (GLenum)A(c, 1), FBP_TEXTURE, (GLuint)A(c, 3), (GLenum)A(c, 2), (GLint)A(c, 4));
    note_depth_attachment((GLenum)A(c, 0), (GLenum)A(c, 1), (GLenum)A(c, 2) == GL_TEXTURE_2D ? (GLuint)A(c, 3) : 0);
}

BRIDGE(b_glFramebufferTexture)
{
    before_attachment_change((GLenum)A(c, 0));
    glFramebufferTexture((GLenum)A(c, 0), (GLenum)A(c, 1), (GLuint)A(c, 2), (GLint)A(c, 3));
    note_attachment((GLenum)A(c, 0), (GLenum)A(c, 1), FBP_UNKNOWN, (GLuint)A(c, 2), 0, 0);
    note_depth_attachment((GLenum)A(c, 0), (GLenum)A(c, 1), 0);
}

BRIDGE(b_glFramebufferRenderbuffer)
{
    before_attachment_change((GLenum)A(c, 0));
    if (attachment_unchanged((GLenum)A(c, 0), (GLenum)A(c, 1), FBP_RENDERBUFFER, (GLuint)A(c, 3), 0, 0)) return;
    glFramebufferRenderbuffer((GLenum)A(c, 0), (GLenum)A(c, 1), (GLenum)A(c, 2), (GLuint)A(c, 3));
    note_attachment((GLenum)A(c, 0), (GLenum)A(c, 1), FBP_RENDERBUFFER, (GLuint)A(c, 3), 0, 0);
    note_depth_attachment((GLenum)A(c, 0), (GLenum)A(c, 1), 0);
}

BRIDGE(b_glFramebufferRenderbufferEXT)
{
    before_attachment_change((GLenum)A(c, 0));
    if (attachment_unchanged((GLenum)A(c, 0), (GLenum)A(c, 1), FBP_RENDERBUFFER, (GLuint)A(c, 3), 0, 0)) return;
    glFramebufferRenderbufferEXT((GLenum)A(c, 0), (GLenum)A(c, 1), (GLenum)A(c, 2), (GLuint)A(c, 3));
    note_attachment((GLenum)A(c, 0), (GLenum)A(c, 1), FBP_RENDERBUFFER, (GLuint)A(c, 3), 0, 0);
    note_depth_attachment((GLenum)A(c, 0), (GLenum)A(c, 1), 0);
}

BRIDGE(b_glFramebufferTexture1D)
{
    g_glFramebufferTexture1D(c);
    note_attachment((GLenum)A(c, 0), (GLenum)A(c, 1), FBP_UNKNOWN, (GLuint)A(c, 3), 0, 0);
}

BRIDGE(b_glFramebufferTexture3D)
{
    g_glFramebufferTexture3D(c);
    note_attachment((GLenum)A(c, 0), (GLenum)A(c, 1), FBP_UNKNOWN, (GLuint)A(c, 3), 0, 0);
}

BRIDGE(b_glFramebufferTexture1DEXT)
{
    g_glFramebufferTexture1DEXT(c);
    note_attachment((GLenum)A(c, 0), (GLenum)A(c, 1), FBP_UNKNOWN, (GLuint)A(c, 3), 0, 0);
}

BRIDGE(b_glFramebufferTexture3DEXT)
{
    g_glFramebufferTexture3DEXT(c);
    note_attachment((GLenum)A(c, 0), (GLenum)A(c, 1), FBP_UNKNOWN, (GLuint)A(c, 3), 0, 0);
}

BRIDGE(b_glFramebufferTextureLayer)
{
    g_glFramebufferTextureLayer(c);
    note_attachment((GLenum)A(c, 0), (GLenum)A(c, 1), FBP_UNKNOWN, (GLuint)A(c, 2), 0, 0);
}

BRIDGE(b_glFramebufferTextureLayerEXT)
{
    g_glFramebufferTextureLayerEXT(c);
    note_attachment((GLenum)A(c, 0), (GLenum)A(c, 1), FBP_UNKNOWN, (GLuint)A(c, 2), 0, 0);
}

BRIDGE(b_glFramebufferTextureEXT)
{
    g_glFramebufferTextureEXT(c);
    note_attachment((GLenum)A(c, 0), (GLenum)A(c, 1), FBP_UNKNOWN, (GLuint)A(c, 2), 0, 0);
}

BRIDGE(b_glFramebufferTextureFaceEXT)
{
    g_glFramebufferTextureFaceEXT(c);
    note_attachment((GLenum)A(c, 0), (GLenum)A(c, 1), FBP_UNKNOWN, (GLuint)A(c, 2), 0, 0);
}

static void framebuffers_created(struct gcall *c)
{
    GLsizei count = (GLsizei)A(c, 0);
    const GLuint *names = AP(c, 1);
    if (count <= 0 || !names) return;
    struct binding_cache *cache = shadow_bindings();
    for (GLsizei k = 0; k < count; ++k) {
        if (names[k] > 0 && names[k] < FB_SHADOW) {
            for (int point = 0; point < FB_POINTS; ++point) cache->fb[names[k]][point] = (struct fb_point){0, 0, 0, FBP_NONE};
            cache->read_mode[names[k]] = cache->draw_mode[names[k]] = 0;
        }
    }
}

BRIDGE(b_glGenFramebuffers)
{
    g_glGenFramebuffers(c);
    framebuffers_created(c);
}

BRIDGE(b_glGenFramebuffersEXT)
{
    g_glGenFramebuffersEXT(c);
    framebuffers_created(c);
}

BRIDGE(b_glDeleteTextures)
{
    mip_chain_break();
    note_deleted(FBP_TEXTURE, c);
    if (A(c, 1)) s32_surface_texture_deleted((GLsizei)A(c, 0), AP(c, 1));
    g_glDeleteTextures(c);
    __atomic_add_fetch(&texture_deletes, 1, __ATOMIC_RELEASE);
}

BRIDGE(b_glTexImage2D)
{
    if (s32_surface_textures) s32_surface_texture_defined((GLenum)A(c, 0));
    g_glTexImage2D(c);
}

BRIDGE(b_glCopyTexImage2D)
{
    if (s32_surface_textures) s32_surface_texture_defined((GLenum)A(c, 0));
    g_glCopyTexImage2D(c);
}

BRIDGE(b_glCompressedTexImage2D)
{
    if (s32_surface_textures) s32_surface_texture_defined((GLenum)A(c, 0));
    g_glCompressedTexImage2D(c);
}

BRIDGE(b_glTexStorage2D)
{
    if (s32_surface_textures) s32_surface_texture_defined((GLenum)A(c, 0));
    g_glTexStorage2D(c);
}

BRIDGE(b_glDeleteRenderbuffers)
{
    mip_chain_break();
    note_deleted(FBP_RENDERBUFFER, c);
    g_glDeleteRenderbuffers(c);
}

BRIDGE(b_glDeleteRenderbuffersEXT)
{
    mip_chain_break();
    note_deleted(FBP_RENDERBUFFER, c);
    g_glDeleteRenderbuffersEXT(c);
}

BRIDGE(b_glDepthMask)
{
    texture_units()->depth_mask = (GLboolean)A(c, 0) != 0;
    glDepthMask((GLboolean)A(c, 0));
}

/* glEnable and glDisable change pixels a blit writes only through the scissor test and sRGB conversion, which every
   remembered blit records */
static void enable_changes(GLenum cap, int on)
{
    (void)on;
    switch (cap) {
    case GL_BLEND: case GL_CULL_FACE: case GL_ALPHA_TEST: case GL_DEPTH_TEST: case GL_STENCIL_TEST:
    case GL_POLYGON_OFFSET_FILL: case GL_POLYGON_OFFSET_LINE: case GL_POLYGON_OFFSET_POINT: case GL_VERTEX_PROGRAM_ARB:
    case GL_FRAGMENT_PROGRAM_ARB: case GL_CLIP_PLANE0: case GL_CLIP_PLANE1: case GL_CLIP_PLANE2: case GL_CLIP_PLANE3:
    case GL_CLIP_PLANE4: case GL_CLIP_PLANE5: case GL_TEXTURE_2D: case GL_LIGHTING: case GL_FOG: case GL_SCISSOR_TEST:
    case GL_FRAMEBUFFER_SRGB:
        return;
    default:
        break;
    }
    s32_gl_changed();
}

static void note_enable(GLenum cap, int on)
{
    if (cap == GL_DEPTH_TEST) texture_units()->depth_test = on;
    else if (cap == GL_SCISSOR_TEST) current_bindings()->scissor = (signed char)on;
    else if (cap == GL_FRAMEBUFFER_SRGB) current_bindings()->srgb = (signed char)on;
}

BRIDGE(b_glEnable)
{
    enable_changes((GLenum)A(c, 0), 1);
    note_enable((GLenum)A(c, 0), 1);
    glEnable((GLenum)A(c, 0));
}

BRIDGE(b_glDisable)
{
    enable_changes((GLenum)A(c, 0), 0);
    note_enable((GLenum)A(c, 0), 0);
    glDisable((GLenum)A(c, 0));
}

BRIDGE(b_glEnablei)
{
    if ((GLenum)A(c, 0) != GL_BLEND) s32_gl_changed();
    if ((GLenum)A(c, 0) == GL_SCISSOR_TEST) current_bindings()->scissor = -1;
    g_glEnablei(c);
}

BRIDGE(b_glDisablei)
{
    if ((GLenum)A(c, 0) != GL_BLEND) s32_gl_changed();
    if ((GLenum)A(c, 0) == GL_SCISSOR_TEST) current_bindings()->scissor = -1;
    g_glDisablei(c);
}

BRIDGE(b_glEnableIndexedEXT)
{
    if ((GLenum)A(c, 0) != GL_BLEND) s32_gl_changed();
    if ((GLenum)A(c, 0) == GL_SCISSOR_TEST) current_bindings()->scissor = -1;
    g_glEnableIndexedEXT(c);
}

BRIDGE(b_glDisableIndexedEXT)
{
    if ((GLenum)A(c, 0) != GL_BLEND) s32_gl_changed();
    if ((GLenum)A(c, 0) == GL_SCISSOR_TEST) current_bindings()->scissor = -1;
    g_glDisableIndexedEXT(c);
}

static int enabled_state(signed char *known, GLenum cap)
{
    if (*known < 0) *known = glIsEnabled(cap) ? 1 : 0;
    return *known;
}

void s32_gl_present_scaled(GLuint fbo, int width, int height, int shown_width, int shown_height, GLint guest[2])
{
    struct binding_cache *cache = current_bindings();
    guest[0] = framebuffer_binding(GL_READ_FRAMEBUFFER_BINDING_EXT);
    guest[1] = framebuffer_binding(GL_DRAW_FRAMEBUFFER_BINDING_EXT);
    int scissor = enabled_state(&cache->scissor, GL_SCISSOR_TEST);
    int srgb = enabled_state(&cache->srgb, GL_FRAMEBUFFER_SRGB);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    cache->read_fb = (GLint)fbo;
    cache->draw_fb = 0;
    if (scissor) glDisable(GL_SCISSOR_TEST);
    if (srgb) glDisable(GL_FRAMEBUFFER_SRGB);
    glBlitFramebuffer(0, 0, width, height, 0, 0, shown_width, shown_height, GL_COLOR_BUFFER_BIT, GL_LINEAR);
    if (srgb) glEnable(GL_FRAMEBUFFER_SRGB);
    if (scissor) glEnable(GL_SCISSOR_TEST);
}

void s32_gl_present_scaled_done(const GLint guest[2])
{
    struct binding_cache *cache = current_bindings();
    glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)guest[0]);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)guest[1]);
    cache->read_fb = guest[0];
    cache->draw_fb = guest[1];
}

BRIDGE(b_glClear)
{
    if ((GLbitfield)A(c, 0) & (GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT)) depth_written();
    before_draw();
    glClear((GLbitfield)A(c, 0));
}

BRIDGE(b_glClearBufferfv)
{
    ++draws_since_dump;
    mip_chain_break();
    if ((GLenum)A(c, 0) == GL_DEPTH) depth_written();
    g_glClearBufferfv(c);
}

BRIDGE(b_glClearBufferfi)
{
    mip_chain_break();
    depth_written();
    g_glClearBufferfi(c);
}

int s32_gl_iosurface_textures;

static int attachment_index(GLenum mode)
{
    if (!mode) return 0;
    if (mode >= GL_COLOR_ATTACHMENT0_EXT && mode <= GL_COLOR_ATTACHMENT3_EXT) return (int)(mode - GL_COLOR_ATTACHMENT0_EXT);
    return -1;
}

static int same_object(const struct fb_point *a, const struct fb_point *b)
{
    return a->kind == b->kind && a->kind != FBP_NONE && a->name == b->name;
}

/* S32_GL_GPU_TIMES=seconds: each render pass (the draws and clears into one set of attachments) and each blit of one
   context is timed on the GPU with GL_TIME_ELAPSED queries, read back frames later, and every interval prints the GPU
   time a frame spends in each, by position in the frame */

static int gt_enabled(void)
{
    if (gt_on < 0) {
        const char *text = getenv("S32_GL_GPU_TIMES");
        gt.interval = text ? atof(text) : 0;
        if (text && gt.interval <= 0) gt.interval = 5;
        gt_on = gt.interval > 0;
    }
    return gt_on;
}

static void gt_describe(char *out, size_t size, GLint fb, const struct fb_point *p)
{
    static const char *const names[FB_POINTS] = {"c0", "c1", "c2", "c3", "d", "s"};
    int n = snprintf(out, size, "fb%d", fb);
    for (int k = 0; k < FB_POINTS && p && n > 0 && (size_t)n < size; ++k) {
        if (k == 5 && !memcmp(&p[4], &p[5], sizeof(p[4]))) break;
        if (p[k].kind == FBP_TEXTURE) n += snprintf(out + n, size - (size_t)n, " %s=t%x", names[k], p[k].name);
        else if (p[k].kind == FBP_RENDERBUFFER) n += snprintf(out + n, size - (size_t)n, " %s=rb%x", names[k], p[k].name);
        else if (p[k].kind == FBP_UNKNOWN) n += snprintf(out + n, size - (size_t)n, " %s=?", names[k]);
    }
}

static void gt_end(void)
{
    if (!gt.active) return;
    glEndQueryARB(GL_TIME_ELAPSED_EXT);
    gt.active = 0;
}

static void gt_segment(const char *label)
{
    if (CGLGetCurrentContext() != gt.context || !gt.context) return;
    gt_end();
    if (gt.head - gt.tail >= GT_PENDING || gt.index >= GT_SEGMENTS) return;
    GLuint query = 0;
    glGenQueriesARB(1, &query);
    glBeginQueryARB(GL_TIME_ELAPSED_EXT, query);
    gt.active = 1;
    gt.pending_query[gt.head % GT_PENDING] = query;
    gt.pending_index[gt.head % GT_PENDING] = gt.index;
    ++gt.head;
    snprintf(gt.label[gt.index], sizeof(gt.label[0]), "%s", label);
    ++gt.index;
}

static void gt_pass(void)
{
    gt.dirty = 0;
    if (CGLGetCurrentContext() != gt.context || !gt.context) return;
    struct binding_cache *cache = shadow_bindings();
    char label[80];
    if ((cache->fb_known & 1u) && cache->draw_fb > 0 && cache->draw_fb < FB_SHADOW)
        gt_describe(label, sizeof(label), cache->draw_fb, cache->fb[cache->draw_fb]);
    else
        gt_describe(label, sizeof(label), (cache->fb_known & 1u) ? cache->draw_fb : -1, NULL);
    gt_segment(label);
}

static void gt_blit(struct gcall *c)
{
    if (CGLGetCurrentContext() != gt.context || !gt.context) return;
    struct binding_cache *cache = shadow_bindings();
    char from[40] = "?", to[40] = "?", label[80];
    if ((cache->fb_known & 2u) && cache->read_fb > 0 && cache->read_fb < FB_SHADOW)
        gt_describe(from, sizeof(from), cache->read_fb, cache->fb[cache->read_fb]);
    else if (cache->fb_known & 2u) snprintf(from, sizeof(from), "fb%d", cache->read_fb);
    if ((cache->fb_known & 1u) && cache->draw_fb > 0 && cache->draw_fb < FB_SHADOW)
        gt_describe(to, sizeof(to), cache->draw_fb, cache->fb[cache->draw_fb]);
    else if (cache->fb_known & 1u) snprintf(to, sizeof(to), "fb%d", cache->draw_fb);
    snprintf(label, sizeof(label), "blit %dx%d %s -> %s", (int)A(c, 2) - (int)A(c, 0), (int)A(c, 3) - (int)A(c, 1), from, to);
    gt_segment(label);
    gt.dirty = 1;
}

void s32_gl_gpu_frame(void)
{
    if (!gt_enabled()) return;
    CGLContextObj context = CGLGetCurrentContext();
    if (!gt.context) gt.context = context;
    if (context != gt.context) return;
    gt_end();
    gt.index = 0;
    gt.dirty = 1;
    ++gt.frames;
    while (gt.tail != gt.head) {
        GLuint query = gt.pending_query[gt.tail % GT_PENDING];
        GLuint available = 0;
        glGetQueryObjectuivARB(query, GL_QUERY_RESULT_AVAILABLE_ARB, &available);
        if (!available) break;
        GLuint64EXT ns = 0;
        glGetQueryObjectui64vEXT(query, GL_QUERY_RESULT_ARB, &ns);
        glDeleteQueriesARB(1, &query);
        unsigned index = gt.pending_index[gt.tail % GT_PENDING];
        gt.total[index] += (double)ns * 1e-6;
        ++gt.count[index];
        ++gt.tail;
    }
    struct timespec clock;
    clock_gettime(CLOCK_MONOTONIC, &clock);
    double now = (double)clock.tv_sec + (double)clock.tv_nsec * 1e-9;
    if (!gt.window) gt.window = now;
    if (now - gt.window < gt.interval || !gt.frames) return;
    double sum = 0;
    unsigned order[GT_SEGMENTS], n = 0;
    for (unsigned k = 0; k < GT_SEGMENTS; ++k) {
        if (!gt.count[k]) continue;
        sum += gt.total[k];
        order[n++] = k;
    }
    for (unsigned a = 1; a < n; ++a)
        for (unsigned b = a; b > 0 && gt.total[order[b]] > gt.total[order[b - 1]]; --b) {
            unsigned t = order[b];
            order[b] = order[b - 1];
            order[b - 1] = t;
        }
    fprintf(stderr, "32silicon: gpu %.2f ms a frame over %lu frames in %u segments\n", sum / (double)gt.frames, gt.frames, n);
    for (unsigned k = 0; k < n && k < 40; ++k)
        fprintf(stderr, "32silicon: gpu %3u %6.3f ms %s\n", order[k], gt.total[order[k]] / (double)gt.frames, gt.label[order[k]]);
    memset(gt.total, 0, sizeof(gt.total));
    memset(gt.count, 0, sizeof(gt.count));
    gt.frames = 0;
    gt.window = now;
}

static int blit_reads(const struct blit_state *b, const struct fb_point *p)
{
    GLbitfield mask = (GLbitfield)b->args[8];
    int ri = attachment_index(b->read_mode);
    if ((mask & GL_COLOR_BUFFER_BIT) && ri >= 0 && same_object(&b->read_points[ri], p)) return 1;
    if ((mask & GL_DEPTH_BUFFER_BIT) && same_object(&b->read_points[4], p)) return 1;
    return (mask & GL_STENCIL_BUFFER_BIT) && same_object(&b->read_points[5], p);
}

static void forget_blits_touching(struct binding_cache *cache, const struct fb_point *p)
{
    for (int k = 0; k < BLIT_MEMORY; ++k) {
        struct blit_state *b = &cache->blits[k];
        if (!b->valid) continue;
        int touched = blit_reads(b, p);
        for (int point = 0; point < FB_POINTS && !touched; ++point) touched = same_object(&b->draw_points[point], p);
        if (touched) b->valid = 0;
    }
}

static struct binding_cache *blit_owner;

/* something wrote whatever is attached to framebuffer fb */
static void framebuffer_written(struct binding_cache *cache, GLint fb)
{
    if (!(cache->fb_known & 1u) || fb < 0 || fb >= FB_SHADOW) {
        s32_gl_changed();
        return;
    }
    if (fb == 0) return;
    const struct fb_point *p = cache->fb[fb];
    if (cache->memo_fb == fb && cache->memo_gen == cache->blit_gen && !memcmp(cache->memo_points, p, sizeof(cache->memo_points)))
        return;
    for (int k = 0; k < FB_POINTS; ++k) {
        if (p[k].kind == FBP_UNKNOWN) {
            s32_gl_changed();
            return;
        }
    }
    for (int k = 0; k < FB_POINTS; ++k)
        if (p[k].kind != FBP_NONE) forget_blits_touching(cache, &p[k]);
    cache->memo_fb = fb;
    cache->memo_gen = cache->blit_gen;
    memcpy(cache->memo_points, p, sizeof(cache->memo_points));
}

void s32_gl_drawn(void)
{
    if (__builtin_expect(gt_on > 0, 0) && gt.dirty) gt_pass();
    struct binding_cache *owner = __atomic_load_n(&blit_owner, __ATOMIC_ACQUIRE);
    if (!owner || __atomic_load_n(&owner->blit_epoch, __ATOMIC_RELAXED) != __atomic_load_n(&s32_gl_epoch, __ATOMIC_RELAXED))
        return;
    struct binding_cache *cache = shadow_bindings();
    if (cache != owner) {
        s32_gl_changed();
        return;
    }
    framebuffer_written(cache, cache->draw_fb);
}

/* A blit is skipped when an identical one ran before with nothing since then that could have changed what either
   reads or writes: draws, clears and blits are followed to the textures and renderbuffers they write, and any other
   call that may write one (s32_gl_changed) forgets every blit. BioShock Infinite copies its frame into the same
   texture twice in a row with unrelated draws in between, Source twice with nothing in between. */
static int blit_repeats(struct gcall *c)
{
    static int enabled = -1;
    if (enabled < 0) enabled = !getenv("S32_GL_BLIT_REPEAT") || atoi(getenv("S32_GL_BLIT_REPEAT")) != 0;
    if (!enabled) return 0;
    struct binding_cache *cache = shadow_bindings();
    uint64_t epoch = __atomic_load_n(&s32_gl_epoch, __ATOMIC_RELAXED);
    if (cache->blit_epoch != epoch) {
        for (int k = 0; k < BLIT_MEMORY; ++k) cache->blits[k].valid = 0;
        __atomic_store_n(&cache->blit_epoch, epoch, __ATOMIC_RELAXED);
    }
    struct blit_state now;
    memset(&now, 0, sizeof(now));
    for (int k = 0; k < 10; ++k) now.args[k] = A(c, k);
    now.read_fb = cache->read_fb;
    now.draw_fb = cache->draw_fb;
    int usable = !s32_gl_iosurface_textures && (cache->fb_known & 3u) == 3u && now.read_fb > 0 &&
                 now.read_fb < FB_SHADOW && now.draw_fb > 0 && now.draw_fb < FB_SHADOW && now.read_fb != now.draw_fb;
    if (usable) {
        now.read_mode = cache->read_mode[now.read_fb];
        now.draw_mode = cache->draw_mode[now.draw_fb];
        memcpy(now.read_points, cache->fb[now.read_fb], sizeof(now.read_points));
        memcpy(now.draw_points, cache->fb[now.draw_fb], sizeof(now.draw_points));
        now.scissor = cache->scissor;
        now.srgb = cache->srgb;
        for (int k = 0; k < FB_POINTS && usable; ++k)
            usable = now.read_points[k].kind != FBP_UNKNOWN && now.draw_points[k].kind != FBP_UNKNOWN;
        int ri = attachment_index(now.read_mode), di = attachment_index(now.draw_mode);
        GLbitfield mask = (GLbitfield)now.args[8];
        if ((mask & GL_COLOR_BUFFER_BIT) && (ri < 0 || di < 0 || same_object(&now.read_points[ri], &now.draw_points[di])))
            usable = 0;
        if ((mask & GL_DEPTH_BUFFER_BIT) && same_object(&now.read_points[4], &now.draw_points[4])) usable = 0;
        if ((mask & GL_STENCIL_BUFFER_BIT) && same_object(&now.read_points[5], &now.draw_points[5])) usable = 0;
    }
    if (!usable) {
        struct binding_cache *owner = __atomic_load_n(&blit_owner, __ATOMIC_RELAXED);
        if (owner && owner != cache) s32_gl_changed();
        else framebuffer_written(cache, cache->draw_fb);
        return 0;
    }
    if (__atomic_load_n(&blit_owner, __ATOMIC_RELAXED) != cache) {
        if (__atomic_load_n(&blit_owner, __ATOMIC_RELAXED)) s32_gl_changed();
        for (int k = 0; k < BLIT_MEMORY; ++k) cache->blits[k].valid = 0;
        __atomic_store_n(&cache->blit_epoch, __atomic_load_n(&s32_gl_epoch, __ATOMIC_RELAXED), __ATOMIC_RELAXED);
        __atomic_store_n(&blit_owner, cache, __ATOMIC_RELEASE);
    }
    now.valid = 1;
    int slot = -1;
    for (int k = 0; k < BLIT_MEMORY; ++k) {
        struct blit_state *b = &cache->blits[k];
        if (b->valid && !memcmp(&now, b, sizeof(now))) {
            ++blits_repeated;
            return 1;
        }
        if (slot < 0 && !b->valid) {
            now.valid = 0;
            if (!memcmp(&now, b, sizeof(now))) slot = k;
            now.valid = 1;
        }
    }
    framebuffer_written(cache, now.draw_fb);
    if (slot < 0) {
        slot = (int)(cache->blit_next % BLIT_MEMORY);
        ++cache->blit_next;
    }
    cache->blits[slot] = now;
    ++cache->blit_gen;
    return 0;
}

BRIDGE(b_glBlitFramebuffer)
{
    ++draws_since_dump;
    if (blit_repeats(c)) return;
    if (__builtin_expect(gt_on > 0, 0)) gt_blit(c);
    if (mip_chain_blit(c)) {
        s32_gl_changed();
        return;
    }
    if ((GLbitfield)A(c, 8) & (GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT)) depth_written();
    g_glBlitFramebuffer(c);
}

BRIDGE(b_glBlitFramebufferEXT)
{
    if (blit_repeats(c)) return;
    if (__builtin_expect(gt_on > 0, 0)) gt_blit(c);
    if (mip_chain_blit(c)) {
        s32_gl_changed();
        return;
    }
    if ((GLbitfield)A(c, 8) & (GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT)) depth_written();
    g_glBlitFramebufferEXT(c);
}

void s32_gl_twin_stats(void)
{
    if (!s32_verbose) return;
    static unsigned long fills, draws;
    if (twin_fills != fills || twin_draws != draws)
        s32_debug("gl: depth copies %lu, read-only draws starting %lu", twin_fills - fills, twin_draws - draws);
    fills = twin_fills;
    draws = twin_draws;
    static unsigned long chains, skipped, binds;
    if (binds_skipped != binds) s32_debug("gl: texture binds of the bound texture skipped %lu", binds_skipped - binds);
    binds = binds_skipped;
    static unsigned long writes, relocations, drops;
    if (ubo_writes != writes || ubo_drops != drops)
        s32_debug("gl: uniform ring writes %lu, relocations %lu, buffers given back %lu", ubo_writes - writes,
                  ubo_relocations - relocations, ubo_drops - drops);
    writes = ubo_writes;
    relocations = ubo_relocations;
    drops = ubo_drops;
    if (attachments_skipped != skipped) s32_debug("gl: unchanged attachments skipped %lu", attachments_skipped - skipped);
    skipped = attachments_skipped;
    if (mip_chains_replaced != chains) s32_debug("gl: mipmap chains copied level to level %lu", mip_chains_replaced - chains);
    chains = mip_chains_replaced;
    static unsigned long repeats;
    if (blits_repeated != repeats) s32_debug("gl: repeated blits skipped %lu", blits_repeated - repeats);
    repeats = blits_repeated;
}

BRIDGE(b_glDrawArrays) { before_draw(); g_glDrawArrays(c); }
BRIDGE(b_glDrawArraysInstanced) { before_draw(); g_glDrawArraysInstanced(c); }
BRIDGE(b_glDrawArraysInstancedARB) { before_draw(); g_glDrawArraysInstancedARB(c); }
BRIDGE(b_glDrawElements) { before_draw(); g_glDrawElements(c); }
BRIDGE(b_glDrawElementsBaseVertex) { before_draw(); g_glDrawElementsBaseVertex(c); }
BRIDGE(b_glDrawElementsInstanced) { before_draw(); g_glDrawElementsInstanced(c); }
BRIDGE(b_glDrawElementsInstancedARB) { before_draw(); g_glDrawElementsInstancedARB(c); }
BRIDGE(b_glDrawElementsInstancedBaseVertex) { before_draw(); g_glDrawElementsInstancedBaseVertex(c); }
BRIDGE(b_glDrawRangeElements) { before_draw(); g_glDrawRangeElements(c); }
BRIDGE(b_glDrawRangeElementsEXT) { before_draw(); g_glDrawRangeElementsEXT(c); }
BRIDGE(b_glDrawRangeElementsBaseVertex) { before_draw(); g_glDrawRangeElementsBaseVertex(c); }

static void delete_framebuffers(struct gcall *c, int ext)
{
    GLsizei count = (GLsizei)A(c, 0);
    const GLuint *names = AP(c, 1);
    struct s32_vdf *v = __atomic_load_n(&s32_gl_vdf_live, __ATOMIC_RELAXED) ? s32_gl_vdf_current() : NULL;
    if (count <= 0 || !names) return;
    GLuint small[16];
    GLuint *kept = count <= 16 ? small : malloc(sizeof(*kept) * (size_t)count);
    GLsizei n = 0;
    mip_chain_break();
    for (GLsizei k = 0; k < count; ++k) {
        if (!v || names[k] != v->fbo) kept[n++] = names[k];
        forget_depth_framebuffer(names[k]);
        forget_framebuffer_shadow(names[k]);
    }
    if (ext) glDeleteFramebuffersEXT(n, kept);
    else glDeleteFramebuffers(n, kept);
    if (kept != small) free(kept);
    current_bindings()->fb_known = 0;
    if (v) {
        if (!framebuffer_binding(GL_DRAW_FRAMEBUFFER_BINDING_EXT)) glBindFramebufferEXT(GL_DRAW_FRAMEBUFFER_EXT, v->fbo);
        if (!framebuffer_binding(GL_READ_FRAMEBUFFER_BINDING_EXT)) glBindFramebufferEXT(GL_READ_FRAMEBUFFER_EXT, v->fbo);
        current_bindings()->fb_known = 0;
    }
    depth_hazards();
}

BRIDGE(b_glDeleteFramebuffersEXT) { delete_framebuffers(c, 1); }
BRIDGE(b_glDeleteFramebuffers) { delete_framebuffers(c, 0); }

static void note_buffer_mode(int read, GLenum mode)
{
    struct binding_cache *cache = current_bindings();
    if (!(cache->fb_known & (read ? 2u : 1u))) {
        memset(read ? cache->read_mode : cache->draw_mode, 0xff, sizeof(cache->read_mode));
        s32_gl_changed();
        return;
    }
    GLint fb = read ? cache->read_fb : cache->draw_fb;
    if (fb > 0 && fb < FB_SHADOW) (read ? cache->read_mode : cache->draw_mode)[fb] = mode;
}

BRIDGE(b_glDrawBuffer)
{
    GLenum mode = (GLenum)A(c, 0);
    note_buffer_mode(0, mode);
    struct s32_vdf *v = __atomic_load_n(&s32_gl_vdf_live, __ATOMIC_RELAXED) ? s32_gl_vdf_current() : NULL;
    if (v && framebuffer_binding(GL_DRAW_FRAMEBUFFER_BINDING_EXT) == (GLint)v->fbo) {
        v->draw_mode = mode;
        mode = default_buffer_mode(mode);
    }
    glDrawBuffer(mode);
}

BRIDGE(b_glReadBuffer)
{
    GLenum mode = (GLenum)A(c, 0);
    note_buffer_mode(1, mode);
    struct s32_vdf *v = __atomic_load_n(&s32_gl_vdf_live, __ATOMIC_RELAXED) ? s32_gl_vdf_current() : NULL;
    if (v && framebuffer_binding(GL_READ_FRAMEBUFFER_BINDING_EXT) == (GLint)v->fbo) {
        v->read_mode = mode;
        mode = default_buffer_mode(mode);
    }
    glReadBuffer(mode);
}

static void draw_buffers(struct gcall *c, int arb)
{
    GLsizei count = (GLsizei)A(c, 0);
    const GLenum *modes = AP(c, 1);
    note_buffer_mode(0, count == 1 && modes ? modes[0] : 0xffffffffu);
    struct s32_vdf *v = __atomic_load_n(&s32_gl_vdf_live, __ATOMIC_RELAXED) ? s32_gl_vdf_current() : NULL;
    GLenum mapped[16];
    if (v && modes && count > 0 && count <= 16 &&
        framebuffer_binding(GL_DRAW_FRAMEBUFFER_BINDING_EXT) == (GLint)v->fbo) {
        v->draw_mode = modes[0];
        for (GLsizei k = 0; k < count; ++k) mapped[k] = default_buffer_mode(modes[k]);
        modes = mapped;
    }
    if (arb) glDrawBuffersARB(count, modes);
    else glDrawBuffers(count, modes);
}

BRIDGE(b_glDrawBuffers) { draw_buffers(c, 0); }
BRIDGE(b_glDrawBuffersARB) { draw_buffers(c, 1); }

/* With one buffer glFlush and glFinish also show the window's picture, and crash in Apple's OpenGL when the context had a window
   and draws into a buffer without one now. */
BRIDGE(b_glFlush)
{
    int live = __atomic_load_n(&s32_gl_vdf_live, __ATOMIC_RELAXED);
    if (live && s32_gl_offscreen_current()) glFlushRenderAPPLE();
    else glFlush();
    if (live || s32_surface_textures) s32_gl_flushed();
}

BRIDGE(b_glFinish)
{
    int live = __atomic_load_n(&s32_gl_vdf_live, __ATOMIC_RELAXED);
    if (live && s32_gl_offscreen_current()) glFinishRenderAPPLE();
    else glFinish();
    if (live || s32_surface_textures) s32_gl_flushed();
}

/* Programs are made safe for Apple's processors only. The drivers of the others are those the games were made with. */
static int arb_guards_enabled(void)
{
    static int enabled = -1;
    if (enabled < 0) {
        const char *vendor = (const char *)glGetString(GL_VENDOR);
        if (!vendor) return 0;
        enabled = !strncmp(vendor, "Apple", 5) && !getenv("S32_GL_RAW_ARB_PROGRAMS");
    }
    return enabled;
}

BRIDGE(b_glProgramStringARB)
{
    GLenum target = (GLenum)A(c, 0);
    GLenum format = (GLenum)A(c, 1);
    GLsizei size = (GLsizei)A(c, 2);
    const char *source = AP(c, 3);
    char *plain = NULL, *guarded = NULL;
    if (shader_dump_dir() && source && size > 0) {
        GLint name = 0;
        glGetProgramivARB(target, GL_PROGRAM_BINDING_ARB, &name);
        shader_dump(target == GL_FRAGMENT_PROGRAM_ARB ? "arbfp" : "arbvp", (unsigned)name, "arb", source, (size_t)size);
    }
    if (source && size > 0 && format == GL_PROGRAM_FORMAT_ASCII_ARB && arb_guards_enabled()) {
        const char *text = source;
        size_t length = (size_t)size;
        if (target == GL_FRAGMENT_PROGRAM_ARB && (plain = s32_arb_plain_shadow_targets(text, length, &length))) text = plain;
        if ((guarded = s32_arb_guard_math(text, length, &length))) text = guarded;
        if (text != source) {
            GLint wrong = -1;
            glProgramStringARB(target, format, (GLsizei)length, text);
            glGetIntegerv(GL_PROGRAM_ERROR_POSITION_ARB, &wrong);
            free(guarded);
            free(plain);
            if (wrong == -1) return;
            GLenum error = glGetError();
            if (error == GL_INVALID_ENUM) glEnable(0); /* one that waited before stays */
            if (error == GL_INVALID_VALUE) glClear(1);
        }
    }
    glProgramStringARB(target, format, size, source);
}

static const GLfloat *finite_parameters(const GLfloat *values, GLsizei count, GLfloat *scratch, size_t capacity)
{
    if (!values || count <= 0 || !arb_guards_enabled()) return values;
    size_t n = (size_t)count * 4;
    size_t k = 0;
    while (k < n && isfinite(values[k])) ++k;
    if (k == n) return values;
    GLfloat *copy = n <= capacity ? scratch : malloc(n * sizeof(GLfloat));
    memcpy(copy, values, n * sizeof(GLfloat));
    for (; k < n; ++k) {
        if (!isfinite(copy[k])) copy[k] = 0.0f;
    }
    return copy;
}

static void release_parameters(const GLfloat *used, const GLfloat *original, const GLfloat *scratch)
{
    if (used != original && used != scratch) free((void *)used);
}

static GLfloat finite_value(GLfloat value)
{
    return isfinite(value) || !arb_guards_enabled() ? value : 0.0f;
}

BRIDGE(b_glProgramEnvParameter4fvARB)
{
    GLfloat scratch[4];
    const GLfloat *values = AP(c, 2);
    const GLfloat *used = finite_parameters(values, 1, scratch, 4);
    glProgramEnvParameter4fvARB((GLenum)A(c, 0), (GLuint)A(c, 1), used);
}

BRIDGE(b_glProgramLocalParameter4fvARB)
{
    GLfloat scratch[4];
    const GLfloat *values = AP(c, 2);
    const GLfloat *used = finite_parameters(values, 1, scratch, 4);
    glProgramLocalParameter4fvARB((GLenum)A(c, 0), (GLuint)A(c, 1), used);
}

BRIDGE(b_glProgramEnvParameters4fvEXT)
{
    GLfloat scratch[256];
    const GLfloat *values = AP(c, 3);
    const GLfloat *used = finite_parameters(values, (GLsizei)A(c, 2), scratch, 256);
    glProgramEnvParameters4fvEXT((GLenum)A(c, 0), (GLuint)A(c, 1), (GLsizei)A(c, 2), used);
    release_parameters(used, values, scratch);
}

BRIDGE(b_glProgramLocalParameters4fvEXT)
{
    GLfloat scratch[256];
    const GLfloat *values = AP(c, 3);
    const GLfloat *used = finite_parameters(values, (GLsizei)A(c, 2), scratch, 256);
    glProgramLocalParameters4fvEXT((GLenum)A(c, 0), (GLuint)A(c, 1), (GLsizei)A(c, 2), used);
    release_parameters(used, values, scratch);
}

BRIDGE(b_glProgramEnvParameter4fARB)
{
    glProgramEnvParameter4fARB((GLenum)A(c, 0), (GLuint)A(c, 1), finite_value(AF(c, 2)), finite_value(AF(c, 3)),
                               finite_value(AF(c, 4)), finite_value(AF(c, 5)));
}

BRIDGE(b_glProgramLocalParameter4fARB)
{
    glProgramLocalParameter4fARB((GLenum)A(c, 0), (GLuint)A(c, 1), finite_value(AF(c, 2)), finite_value(AF(c, 3)),
                                 finite_value(AF(c, 4)), finite_value(AF(c, 5)));
}

#define PROJECTIVE(m, a, b, c) ((m) && ((m)[a] != 0 || (m)[b] != 0 || (m)[c] != 0))

BRIDGE(b_glFrustum)
{
    s32_gl_note_perspective();
    glFrustum(AD(c, 0), AD(c, 2), AD(c, 4), AD(c, 6), AD(c, 8), AD(c, 10));
}

BRIDGE(b_gluPerspective)
{
    s32_gl_note_perspective();
    gluPerspective(AD(c, 0), AD(c, 2), AD(c, 4), AD(c, 6));
}

#define MATRIX_BRIDGE(name, type, a, b, c3)                    \
    BRIDGE(b_##name)                                          \
    {                                                         \
        const type *m = gp(A(c, 0));                          \
        if (PROJECTIVE(m, a, b, c3)) s32_gl_note_perspective(); \
        name(m);                                              \
    }

MATRIX_BRIDGE(glLoadMatrixf, GLfloat, 3, 7, 11)
MATRIX_BRIDGE(glLoadMatrixd, GLdouble, 3, 7, 11)
MATRIX_BRIDGE(glMultMatrixf, GLfloat, 3, 7, 11)
MATRIX_BRIDGE(glMultMatrixd, GLdouble, 3, 7, 11)
MATRIX_BRIDGE(glLoadTransposeMatrixf, GLfloat, 12, 13, 14)
MATRIX_BRIDGE(glLoadTransposeMatrixd, GLdouble, 12, 13, 14)
MATRIX_BRIDGE(glMultTransposeMatrixf, GLfloat, 12, 13, 14)
MATRIX_BRIDGE(glMultTransposeMatrixd, GLdouble, 12, 13, 14)

BRIDGE(b_glTestFenceAPPLE) { R32(c, CGLGetCurrentContext() ? (uint32_t)glTestFenceAPPLE((GLuint)A(c, 0)) : GL_TRUE); }

BRIDGE(b_glTestObjectAPPLE)
{
    R32(c, CGLGetCurrentContext() ? (uint32_t)glTestObjectAPPLE((GLenum)A(c, 0), (GLuint)A(c, 1)) : GL_TRUE);
}

static const struct bridge_def gl_defs[] = {
    BFN("_glTestFenceAPPLE", b_glTestFenceAPPLE),
    BFN("_glTestObjectAPPLE", b_glTestObjectAPPLE),
    BFN("_glFrustum", b_glFrustum),
    BFN("_gluPerspective", b_gluPerspective),
    BFN("_glLoadMatrixf", b_glLoadMatrixf),
    BFN("_glLoadMatrixd", b_glLoadMatrixd),
    BFN("_glMultMatrixf", b_glMultMatrixf),
    BFN("_glMultMatrixd", b_glMultMatrixd),
    BFN("_glLoadTransposeMatrixf", b_glLoadTransposeMatrixf),
    BFN("_glLoadTransposeMatrixfARB", b_glLoadTransposeMatrixf),
    BFN("_glLoadTransposeMatrixd", b_glLoadTransposeMatrixd),
    BFN("_glLoadTransposeMatrixdARB", b_glLoadTransposeMatrixd),
    BFN("_glMultTransposeMatrixf", b_glMultTransposeMatrixf),
    BFN("_glMultTransposeMatrixfARB", b_glMultTransposeMatrixf),
    BFN("_glMultTransposeMatrixd", b_glMultTransposeMatrixd),
    BFN("_glMultTransposeMatrixdARB", b_glMultTransposeMatrixd),
    BFN("_glGetString", b_glGetString),
    BFN("_gluErrorString", b_gluErrorString),
    BFN("_gluGetString", b_gluGetString),
    BFN("_glGetPointerv", b_glGetPointerv),
    BFN("_glGetPointervEXT", b_glGetPointerv),
    BFN("_glGetVertexAttribPointerv", b_glGetVertexAttribPointerv),
    BFN("_glGetVertexAttribPointervARB", b_glGetVertexAttribPointerv),
    BFN("_glGetTexParameterPointervAPPLE", b_glGetTexParameterPointervAPPLE),
    BFN("_glMapBuffer", b_glMapBuffer),
    BFN("_glMapBufferARB", b_glMapBuffer),
    BFN("_glUnmapBuffer", b_glUnmapBuffer),
    BFN("_glUnmapBufferARB", b_glUnmapBuffer),
    BFN("_glFlushMappedBufferRangeAPPLE", b_glFlushMappedBufferRangeAPPLE),
    BFN("_glBufferParameteriAPPLE", b_glBufferParameteriAPPLE),
    BFN("_glGetBufferPointerv", b_glGetBufferPointerv),
    BFN("_glGetBufferPointervARB", b_glGetBufferPointerv),
    BFN("_glBufferData", b_glBufferData),
    BFN("_glBufferDataARB", b_glBufferData),
    BFN("_glBufferSubData", b_glBufferSubData),
    BFN("_glBufferSubDataARB", b_glBufferSubData),
    BFN("_glBindBuffer", b_glBindBuffer),
    BFN("_glBindBufferBase", b_glBindBufferBase),
    BFN("_glBindBufferRange", b_glBindBufferRange),
    BFN("_glBindBufferBaseEXT", b_glBindBufferBaseEXT),
    BFN("_glBindBufferRangeEXT", b_glBindBufferRangeEXT),
    BFN("_glBindBufferOffsetEXT", b_glBindBufferOffsetEXT),
    BFN("_glTexBuffer", b_glTexBuffer),
    BFN("_glGetBufferSubData", b_glGetBufferSubData),
    BFN("_glCopyBufferSubData", b_glCopyBufferSubData),
    BFN("_glGetIntegeri_v", b_glGetIntegeri_v),
    BFN("_glGetInteger64i_v", b_glGetInteger64i_v),
    BFN("_glBindBufferARB", b_glBindBuffer),
    BFN("_glDeleteBuffers", b_glDeleteBuffers),
    BFN("_glDeleteBuffersARB", b_glDeleteBuffers),
    BFN("_glBindVertexArrayAPPLE", b_glBindVertexArrayAPPLE),
    BFN("_glBindVertexArray", b_glBindVertexArray),
    BFN("_glDeleteVertexArrays", b_glDeleteVertexArrays),
    BFN("_glMapBufferRange", b_glMapBufferRange),
    BFN("_glFlushMappedBufferRange", b_glFlushMappedBufferRange),
    BFN("_glGetStringi", b_glGetStringi),
    BFN("_glDeleteVertexArraysAPPLE", b_glDeleteVertexArraysAPPLE),
    BFN("_glPopClientAttrib", b_glPopClientAttrib),
    BFN("_glShaderSource", b_glShaderSource),
    BFN("_glCreateShaderProgramv", s32_gl_one_stage_program),
    BFN("_glTransformFeedbackVaryings", b_glTransformFeedbackVaryings),
    BFN("_glTransformFeedbackVaryingsEXT", b_glTransformFeedbackVaryings),
    BFN("_glShaderSourceARB", b_glShaderSourceARB),
    BFN("_glTransformFeedbackVaryingsEXT", b_glTransformFeedbackVaryingsEXT),
    BFN("_glMultiDrawElements", b_glMultiDrawElements),
    BFN("_glMultiDrawElementsEXT", b_glMultiDrawElements),
    BFN("_glMultiDrawElementsBaseVertex", b_glMultiDrawElementsBaseVertex),
    BFN("_glGetAttachedObjectsARB", b_glGetAttachedObjectsARB),
    BFN("_glGetIntegerv", b_glGetIntegerv),
    BFN("_glGetBooleanv", b_glGetBooleanv),
    BFN("_glGetFloatv", b_glGetFloatv),
    BFN("_glGetDoublev", b_glGetDoublev),
    BFN("_glBindFramebufferEXT", b_glBindFramebufferEXT),
    BFN("_glBindFramebuffer", b_glBindFramebuffer),
    BFN("_glBindTexture", b_glBindTexture),
    BFN("_glGenTextures", b_glGenTextures),
    BFN("_glGenTexturesEXT", b_glGenTextures),
    BFN("_glActiveTexture", b_glActiveTexture),
    BFN("_glDepthMask", b_glDepthMask),
    BFN("_glEnable", b_glEnable),
    BFN("_glDisable", b_glDisable),
    BFN("_glEnablei", b_glEnablei),
    BFN("_glDisablei", b_glDisablei),
    BFN("_glEnableIndexedEXT", b_glEnableIndexedEXT),
    BFN("_glDisableIndexedEXT", b_glDisableIndexedEXT),
    BFN("_glClear", b_glClear),
    BFN("_glClearBufferfv", b_glClearBufferfv),
    BFN("_glClearBufferfi", b_glClearBufferfi),
    BFN("_glBlitFramebuffer", b_glBlitFramebuffer),
    BFN("_glBlitFramebufferEXT", b_glBlitFramebufferEXT),
    BFN("_glActiveTextureARB", b_glActiveTexture),
    BFN("_glDrawArrays", b_glDrawArrays),
    BFN("_glDrawArraysEXT", b_glDrawArrays),
    BFN("_glDrawArraysInstanced", b_glDrawArraysInstanced),
    BFN("_glDrawArraysInstancedARB", b_glDrawArraysInstancedARB),
    BFN("_glDrawElements", b_glDrawElements),
    BFN("_glDrawElementsBaseVertex", b_glDrawElementsBaseVertex),
    BFN("_glDrawElementsInstanced", b_glDrawElementsInstanced),
    BFN("_glDrawElementsInstancedARB", b_glDrawElementsInstancedARB),
    BFN("_glDrawElementsInstancedBaseVertex", b_glDrawElementsInstancedBaseVertex),
    BFN("_glDrawRangeElements", b_glDrawRangeElements),
    BFN("_glDrawRangeElementsEXT", b_glDrawRangeElementsEXT),
    BFN("_glDrawRangeElementsBaseVertex", b_glDrawRangeElementsBaseVertex),
    BFN("_glBindTextureEXT", b_glBindTexture),
    BFN("_glFramebufferTexture2D", b_glFramebufferTexture2D),
    BFN("_glFramebufferTexture2DEXT", b_glFramebufferTexture2DEXT),
    BFN("_glFramebufferTexture", b_glFramebufferTexture),
    BFN("_glFramebufferRenderbuffer", b_glFramebufferRenderbuffer),
    BFN("_glFramebufferRenderbufferEXT", b_glFramebufferRenderbufferEXT),
    BFN("_glFramebufferTexture1D", b_glFramebufferTexture1D),
    BFN("_glFramebufferTexture1DEXT", b_glFramebufferTexture1DEXT),
    BFN("_glFramebufferTexture3D", b_glFramebufferTexture3D),
    BFN("_glFramebufferTexture3DEXT", b_glFramebufferTexture3DEXT),
    BFN("_glFramebufferTextureLayer", b_glFramebufferTextureLayer),
    BFN("_glFramebufferTextureLayerEXT", b_glFramebufferTextureLayerEXT),
    BFN("_glFramebufferTextureEXT", b_glFramebufferTextureEXT),
    BFN("_glFramebufferTextureFaceEXT", b_glFramebufferTextureFaceEXT),
    BFN("_glGenFramebuffers", b_glGenFramebuffers),
    BFN("_glGenFramebuffersEXT", b_glGenFramebuffersEXT),
    BFN("_glDeleteTextures", b_glDeleteTextures),
    BFN("_glDeleteTexturesEXT", b_glDeleteTextures),
    BFN("_glTexImage2D", b_glTexImage2D),
    BFN("_glCopyTexImage2D", b_glCopyTexImage2D),
    BFN("_glCopyTexImage2DEXT", b_glCopyTexImage2D),
    BFN("_glCompressedTexImage2D", b_glCompressedTexImage2D),
    BFN("_glCompressedTexImage2DARB", b_glCompressedTexImage2D),
    BFN("_glTexStorage2D", b_glTexStorage2D),
    BFN("_glBegin", b_glBegin),
    BFN("_glEnd", b_glEnd),
    BFN("_glNewList", b_glNewList),
    BFN("_glEndList", b_glEndList),
    BFN("_glCallList", b_glCallList),
    BFN("_glCallLists", b_glCallLists),
    BFN("_glPopAttrib", b_glPopAttrib),
    BFN("_glDeleteRenderbuffers", b_glDeleteRenderbuffers),
    BFN("_glDeleteRenderbuffersEXT", b_glDeleteRenderbuffersEXT),
    BFN("_glDeleteFramebuffersEXT", b_glDeleteFramebuffersEXT),
    BFN("_glDeleteFramebuffers", b_glDeleteFramebuffers),
    BFN("_glDrawBuffer", b_glDrawBuffer),
    BFN("_glReadBuffer", b_glReadBuffer),
    BFN("_glDrawBuffers", b_glDrawBuffers),
    BFN("_glDrawBuffersARB", b_glDrawBuffersARB),
    BFN("_glFlush", b_glFlush),
    BFN("_glFinish", b_glFinish),
    BFN("_glProgramStringARB", b_glProgramStringARB),
    BFN("_glProgramEnvParameter4fvARB", b_glProgramEnvParameter4fvARB),
    BFN("_glProgramLocalParameter4fvARB", b_glProgramLocalParameter4fvARB),
    BFN("_glProgramEnvParameters4fvEXT", b_glProgramEnvParameters4fvEXT),
    BFN("_glProgramLocalParameters4fvEXT", b_glProgramLocalParameters4fvEXT),
    BFN("_glProgramEnvParameter4fARB", b_glProgramEnvParameter4fARB),
    BFN("_glProgramLocalParameter4fARB", b_glProgramLocalParameter4fARB),
};

#define GL_LEAVES(X) \
    X(g_glAlphaFunc) X(g_glBindProgramARB) X(g_glBindRenderbuffer) X(g_glBindSampler) X(g_glBlendEquation) \
    X(g_glBlendFunc) X(g_glBlendFuncSeparate) X(g_glClearColor) X(g_glClearDepth) X(g_glClientActiveTexture) X(g_glClientActiveTextureARB) \
    X(g_glColor3f) X(g_glColor3ub) X(g_glColor4f) X(g_glColor4fv) X(g_glColor4ub) X(g_glColor4ubv) \
    X(g_glColorMask) X(g_glColorPointer) X(g_glCullFace) X(g_glDepthFunc) X(g_glDepthRange) X(g_glDisableClientState) \
    X(g_glDisableVertexAttribArray) X(g_glEnableClientState) X(g_glEnableVertexAttribArray) X(g_glFrontFace) X(g_glGetError) \
    X(g_glGetUniformLocation) X(g_glGetUniformLocationARB) X(g_glIsEnabled) X(g_glLineWidth) X(g_glLoadIdentity) X(g_glMatrixMode) \
    X(g_glMultiTexCoord2f) X(g_glMultiTexCoord2fARB) X(g_glMultiTexCoord3f) X(g_glMultiTexCoord3fARB) X(g_glMultiTexCoord4fARB) X(g_glNormal3f) \
    X(g_glNormal3fv) X(g_glNormalPointer) X(g_glPixelStorei) X(g_glPointSize) X(g_glPolygonOffset) \
    X(g_glPopMatrix) X(g_glPushAttrib) X(g_glPushMatrix) X(g_glRotatef) X(g_glSamplerParameteri) X(g_glScalef) \
    X(g_glScissor) X(g_glStencilFunc) X(g_glStencilMask) X(g_glStencilOp) X(g_glTexCoord2f) X(g_glTexCoord2fv) \
    X(g_glTexCoordPointer) X(g_glTexEnvf) X(g_glTexEnvi) X(g_glTexGenfv) X(g_glTexGeni) X(g_glTexParameterf) \
    X(g_glTexParameteri) X(g_glTexSubImage2D) X(g_glTranslatef) X(g_glUniform1f) X(g_glUniform1fARB) X(g_glUniform1fv) \
    X(g_glUniform1i) X(g_glUniform1iARB) X(g_glUniform1iv) X(g_glUniform2f) X(g_glUniform2fv) X(g_glUniform3f) \
    X(g_glUniform3fv) X(g_glUniform4f) X(g_glUniform4fv) X(g_glUniform4fvARB) X(g_glUniform4iv) X(g_glUniformMatrix3fv) \
    X(g_glUniformMatrix4fv) X(g_glUniformMatrix4fvARB) X(g_glUseProgram) X(g_glUseProgramObjectARB) X(g_glVertex2f) X(g_glVertex2i) \
    X(g_glVertex3f) X(g_glVertex3fv) X(g_glVertexAttrib4f) X(g_glVertexAttrib4fv) X(g_glVertexAttribPointer) X(g_glVertexPointer) \
    X(g_glViewport) X(b_glDisable) X(b_glEnable) X(b_glActiveTexture) X(b_glBindTexture) X(b_glDepthMask) \
    X(b_glLoadMatrixf) X(b_glMultMatrixf) X(b_glBindBuffer) X(b_glBindBufferBase) X(b_glBindBufferRange) X(b_glBufferSubData) \
    X(b_glDrawArrays) X(b_glDrawElements) X(b_glDrawRangeElements) X(b_glDrawElementsBaseVertex) X(b_glDrawElementsInstanced) X(b_glDrawArraysInstanced) \
    X(b_glBindVertexArray) X(b_glBindVertexArrayAPPLE) X(b_glClear) X(b_glBegin) X(b_glEnd) X(b_glPopAttrib)

/* the same classes as gl_class in bridge.c gives these calls */
#define GL_LEAF_DRAWS(fn)                                                                                          \
    ((bridge_fn)(fn) == (bridge_fn)b_glDrawArrays || (bridge_fn)(fn) == (bridge_fn)b_glDrawElements ||              \
     (bridge_fn)(fn) == (bridge_fn)b_glDrawRangeElements || (bridge_fn)(fn) == (bridge_fn)b_glDrawElementsBaseVertex || \
     (bridge_fn)(fn) == (bridge_fn)b_glDrawElementsInstanced || (bridge_fn)(fn) == (bridge_fn)b_glDrawArraysInstanced || \
     (bridge_fn)(fn) == (bridge_fn)b_glClear || (bridge_fn)(fn) == (bridge_fn)b_glBegin)
#define GL_LEAF_CHANGES(fn)                                                                                        \
    ((bridge_fn)(fn) == (bridge_fn)g_glTexSubImage2D || (bridge_fn)(fn) == (bridge_fn)g_glTexParameterf ||           \
     (bridge_fn)(fn) == (bridge_fn)g_glTexParameteri || (bridge_fn)(fn) == (bridge_fn)g_glScissor ||                 \
     (bridge_fn)(fn) == (bridge_fn)b_glPopAttrib)
#define GL_LEAF_FN(fn)                                \
    static uint32_t l_##fn(const uint32_t *a)         \
    {                                                 \
        struct gcall c;                               \
        c.args = (uint32_t *)(uintptr_t)a;            \
        c.eax = 0;                                    \
        if (GL_LEAF_DRAWS(fn)) s32_gl_drawn();        \
        else if (GL_LEAF_CHANGES(fn)) s32_gl_changed(); \
        fn(&c);                                       \
        return c.eax;                                 \
    }
#define GL_LEAF_ENTRY(fn) {fn, l_##fn},

GL_LEAVES(GL_LEAF_FN)

const struct bridge_leaf bridge_gl_leaves[] = {GL_LEAVES(GL_LEAF_ENTRY)};
const unsigned bridge_gl_leaf_count = sizeof(bridge_gl_leaves) / sizeof(bridge_gl_leaves[0]);

void bridge_gl_register(void)
{
    bridge_register(gl_generated_defs, sizeof(gl_generated_defs) / sizeof(gl_generated_defs[0]));
    bridge_register(gl_defs, sizeof(gl_defs) / sizeof(gl_defs[0]));
}

void bridge_graphics_register(void)
{
    bridge_gl_register();
    bridge_cgl_register();
    bridge_agl_register();
    bridge_cgdisplay_register();
    bridge_cgimage_register();
}
