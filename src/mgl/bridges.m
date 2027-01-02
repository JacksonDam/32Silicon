#include "../bridge/bridge.h"
#import <QuartzCore/CAMetalLayer.h>
#include "fixed.h"
#include "api.h"
#include "encode.h"

#include <IOSurface/IOSurface.h>
#include <OpenGL/OpenGL.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "../log.h"

struct mgl_bridge {
    const char *name;
    bridge_fn fn;
    int deferred;
    bridge_leaf_fn leaf;
};

uint32_t s32_gl_guest_string(const char *text);
struct mgl_ctx *s32_cgl_mgl_for_host(CGLContextObj host);
struct cgl_ctx *s32_cgl_from_host(CGLContextObj host);
void s32_cgl_flush(struct cgl_ctx *ctx);
unsigned s32_cgl_generation(void);
uint64_t mgl_fence(struct mgl_ctx *ctx);
GLenum mgl_client_wait(struct mgl_ctx *ctx, uint64_t serial, GLbitfield flags, GLuint64 timeout);
int mgl_sync_done(struct mgl_ctx *ctx, uint64_t serial);
void mgl_shader_source(GLuint name, GLsizei count, const char *const *strings, const GLint *lengths);

static inline void *mgl_array_ptr(uint32_t a)
{
    struct mgl_ctx *ctx = mgl_current;
    if (ctx && ctx->array_buffer) return (void *)(uintptr_t)a;
    return a ? g2h(a) : NULL;
}

static inline void *mgl_element_ptr(uint32_t a)
{
    struct mgl_ctx *ctx = mgl_current;
    if (ctx && ctx->vao->elements) return (void *)(uintptr_t)a;
    return a ? g2h(a) : NULL;
}

static inline void *mgl_pack_ptr(uint32_t a)
{
    struct mgl_ctx *ctx = mgl_current;
    if (ctx && ctx->pack_buffer) return (void *)(uintptr_t)a;
    return a ? g2h(a) : NULL;
}

static inline void *mgl_unpack_ptr(uint32_t a)
{
    struct mgl_ctx *ctx = mgl_current;
    if (ctx && ctx->unpack_buffer) return (void *)(uintptr_t)a;
    return a ? g2h(a) : NULL;
}

static __thread struct {
    CGLContextObj host;
    unsigned generation;
    struct mgl_ctx **current; /* this thread's mgl_current */
} seen = {NULL, ~0u, NULL};

static void flush_tied(struct mgl_ctx *ctx)
{
    if (ctx->tied && ctx->imm_pending) mgl_imm_flush(ctx);
}

void *s32_mgl_sync(void)
{
    CGLContextObj host = CGLGetCurrentContext();
    unsigned generation = s32_cgl_generation();
    if (host != seen.host || generation != seen.generation) {
        if (mgl_current && __atomic_load_n(&mgl_ties, __ATOMIC_RELAXED) && s32_cgl_mgl_for_host(seen.host) == mgl_current) flush_tied(mgl_current);
        seen.host = host;
        seen.generation = generation;
        seen.current = &mgl_current;
        mgl_current = host ? s32_cgl_mgl_for_host(host) : NULL;
        mgl_imm_left();
        if (mgl_current && mgl_current->full_view) {
            mgl_w_drain(mgl_current);
            mgl_fill_view(mgl_current);
        }
    }
    return mgl_current;
}

/* Another thread may use or destroy the context as soon as this one has let go of it, so what still waits is drawn now. */
void s32_mgl_let_go(void)
{
    if (!mgl_current || !__atomic_load_n(&mgl_ties, __ATOMIC_RELAXED)) return;
    struct mgl_ctx *ctx = s32_mgl_sync();
    if (ctx) flush_tied(ctx);
    seen.host = NULL;
    mgl_current = NULL;
}

/* the context, if its calls go to a worker */
static inline struct mgl_ctx *leaf_context(void)
{
    typeof(seen) *s = &seen;
    if (__builtin_expect(CGLGetCurrentContext() != s->host || s32_cgl_generation() != s->generation, 0)) {
        if (__atomic_load_n(&mgl_ties, __ATOMIC_RELAXED)) return NULL; /* the long way may have to draw first */
        s32_mgl_sync();
    }
    struct mgl_ctx *ctx = s->current ? *s->current : NULL;
    return ctx && ctx->worker && !ctx->worker_off ? ctx : NULL;
}

#define LEAF_CALL                                                                                                      \
    struct gcall call;                                                                                                 \
    struct gcall *c = &call;                                                                                           \
    c->args = (uint32_t *)(uintptr_t)a;                                                                                \
    struct mgl_ctx *ctx = leaf_context();
#define LEAF_ELSE(name)                                                                                                \
    static uint32_t id;                                                                                                \
    return bridge_leaf_general(name, &id, a);

#include "bridges_generated.h"

BRIDGE(h_glShaderSource)
{
    mgl_imm_sync();
    GLsizei count = (GLsizei)A(c, 1);
    if (count < 0 || count > 4096) return;
    const char **strings = calloc((size_t)count + 1, sizeof(char *));
    GLint *lengths = A(c, 3) ? calloc((size_t)count + 1, sizeof(GLint)) : NULL;
    for (GLsizei k = 0; k < count; ++k) {
        uint32_t s = gr32(A(c, 2) + 4 * (uint32_t)k);
        strings[k] = s ? (const char *)g2h(s) : NULL;
        if (lengths) lengths[k] = (GLint)gr32(A(c, 3) + 4 * (uint32_t)k);
    }
    mgl_shader_source((GLuint)A(c, 0), count, strings, lengths);
    free(strings);
    free(lengths);
}

BRIDGE(h_glTransformFeedbackVaryings)
{
    mgl_imm_sync();
    GLsizei count = (GLsizei)A(c, 1);
    const char **names = count > 0 && count < 4096 ? calloc((size_t)count, sizeof(char *)) : NULL;
    for (GLsizei k = 0; names && k < count; ++k) names[k] = gp(gr32(A(c, 2) + 4 * (uint32_t)k));
    mgl_glTransformFeedbackVaryings((GLuint)A(c, 0), names ? count : count < 0 ? -1 : 0, names, (GLenum)A(c, 3));
    free(names);
}

BRIDGE(h_glTransformFeedbackVaryingsEXT) { h_glTransformFeedbackVaryings(c); }

BRIDGE(h_glShaderSourceARB) { h_glShaderSource(c); }

BRIDGE(h_glGetString)
{
    const GLubyte *s = mgl_glGetString((GLenum)A(c, 0));
    R32(c, s ? s32_gl_guest_string((const char *)s) : 0);
}

BRIDGE(h_glGetStringi)
{
    const GLubyte *s = mgl_glGetStringi((GLenum)A(c, 0), (GLuint)A(c, 1));
    R32(c, s ? s32_gl_guest_string((const char *)s) : 0);
}

struct refill {
    uint32_t target, usage;
    int64_t size;
    void *storage;
};

static void d_refill(struct gcall *c, const void *data)
{
    (void)c;
    struct refill r;
    memcpy(&r, data, sizeof(r));
    mgl_w_give_storage(mgl_current, r.target, (GLsizeiptr)r.size, r.usage, r.storage);
}

static void d_glBufferSubData(struct gcall *c, const void *data)
{
    mgl_imm_sync();
    mgl_glBufferSubData((GLenum)A(c, 0), (GLintptr)(int32_t)A(c, 1), (GLsizeiptr)(int32_t)A(c, 2), data);
}

struct mapping {
    uint32_t target, access;
    int32_t offset, length;
};

static void d_map(struct gcall *c, const void *data)
{
    (void)c;
    struct mapping m;
    memcpy(&m, data, sizeof(m));
    mgl_w_map(mgl_current, m.target, m.offset, m.length, m.access);
}

static void d_unmap(struct gcall *c, const void *data)
{
    (void)data;
    mgl_w_unmap(mgl_current, A(c, 0));
}

/* The program's side of a buffer whose calls run on a worker: it gets new memory for new contents, or the address of what it
   has, without waiting for anyone. usage 0 leaves the buffer's as it is. */
static int refill(struct mgl_ctx *ctx, struct mgl_buffer *b, uint32_t target, GLsizeiptr size, uint32_t usage)
{
    struct refill r = {target, usage, size, NULL};
    void *memory;
    if (!(r.storage = mgl_w_new_storage(ctx, size, &memory))) return 0;
    struct gcall none = {0};
    mgl_w_put_in(ctx, d_refill, &none, 0, &r, sizeof(r));
    b->told.memory = memory;
    b->told.size = size;
    b->told.at = mgl_w_written(ctx);
    b->told.mapped = 0;
    return 1;
}

static uint32_t map(struct mgl_ctx *ctx, struct mgl_buffer *b, struct mapping m)
{
    struct gcall none = {0};
    mgl_w_put_in(ctx, d_map, &none, 0, &m, sizeof(m));
    b->told.mapped = 1;
    return h2g(b->told.memory + m.offset);
}

static uint32_t l_glGenBuffers(const uint32_t *a)
{
    struct mgl_ctx *ctx = leaf_context();
    if (ctx && (int32_t)a[0] > 0 && a[1]) {
        GLuint *names = gp(a[1]);
        pthread_mutex_lock(&ctx->share->lock);
        for (uint32_t k = 0; k < a[0]; ++k) names[k] = mgl_names_gen(&ctx->share->buffers);
        pthread_mutex_unlock(&ctx->share->lock);
        return 0;
    }
    static uint32_t id;
    return bridge_leaf_general("_glGenBuffers", &id, a);
}

static uint32_t l_glGenTextures(const uint32_t *a)
{
    struct mgl_ctx *ctx = leaf_context();
    if (ctx && (int32_t)a[0] > 0 && a[1]) {
        GLuint *names = gp(a[1]);
        pthread_mutex_lock(&ctx->share->lock);
        for (uint32_t k = 0; k < a[0]; ++k) names[k] = mgl_names_gen(&ctx->share->textures);
        pthread_mutex_unlock(&ctx->share->lock);
        return 0;
    }
    static uint32_t id;
    return bridge_leaf_general("_glGenTextures", &id, a);
}

static void d_glDeleteBuffers(struct gcall *c, const void *data)
{
    mgl_glDeleteBuffers((GLsizei)A(c, 0), data);
    mgl_w_buffers_left(mgl_current, A(c, 0), data);
}

static uint32_t l_glDeleteBuffers(const uint32_t *a)
{
    struct mgl_ctx *ctx = leaf_context();
    if (ctx && a[0] - 1 < 65536 && a[1]) {
        struct gcall c = {.args = (uint32_t *)(uintptr_t)a};
        mgl_w_forget_buffers(ctx, a[0], gp(a[1]));
        mgl_w_put_in(ctx, d_glDeleteBuffers, &c, 1, gp(a[1]), a[0] * sizeof(GLuint));
        mgl_w_kick(ctx);
        return 0;
    }
    static uint32_t id;
    return bridge_leaf_general("_glDeleteBuffers", &id, a);
}

static uint32_t l_glBufferData(const uint32_t *a)
{
    struct mgl_ctx *ctx = leaf_context();
    int32_t size = (int32_t)a[1];
    struct mgl_buffer *b = ctx && size > 0 ? mgl_w_buffer(ctx, a[0]) : NULL;
    if (b && refill(ctx, b, a[0], size, a[3])) {
        if (a[2]) memcpy(b->told.memory, gp(a[2]), (size_t)size);
        return 0;
    }
    static uint32_t id;
    return bridge_leaf_general("_glBufferData", &id, a);
}

static uint32_t l_glBufferSubData(const uint32_t *a)
{
    struct mgl_ctx *ctx = leaf_context();
    int32_t offset = (int32_t)a[1], size = (int32_t)a[2];
    struct mgl_buffer *b = ctx && a[3] && offset >= 0 && size > 0 ? mgl_w_buffer(ctx, a[0]) : NULL;
    if (b && b->told.memory && !b->told.mapped && (int64_t)offset + size <= b->told.size) {
        if (b->told.at == mgl_w_written(ctx)) {
            memcpy(b->told.memory + offset, gp(a[3]), (size_t)size);
            return 0;
        }
        if (size == b->told.size && refill(ctx, b, a[0], size, 0)) {
            memcpy(b->told.memory, gp(a[3]), (size_t)size);
            return 0;
        }
        struct gcall c = {.args = (uint32_t *)(uintptr_t)a};
        mgl_w_put_in(ctx, d_glBufferSubData, &c, 4, gp(a[3]), (size_t)size);
        return 0;
    }
    static uint32_t id;
    return bridge_leaf_general("_glBufferSubData", &id, a);
}

static uint32_t l_glMapBuffer(const uint32_t *a)
{
    struct mgl_ctx *ctx = leaf_context();
    struct mgl_buffer *b = ctx && a[1] == GL_WRITE_ONLY ? mgl_w_buffer(ctx, a[0]) : NULL;
    if (b && b->told.memory && !b->told.mapped && (b->told.unserialized || b->told.at == mgl_w_written(ctx)))
        return map(ctx, b, (struct mapping){a[0], GL_MAP_WRITE_BIT, 0, (int32_t)b->told.size});
    static uint32_t id;
    return bridge_leaf_general("_glMapBuffer", &id, a);
}

static uint32_t l_glMapBufferRange(const uint32_t *a)
{
    struct mgl_ctx *ctx = leaf_context();
    int32_t offset = (int32_t)a[1], length = (int32_t)a[2];
    uint32_t access = a[3];
    struct mgl_buffer *b = ctx && (access & (GL_MAP_WRITE_BIT | GL_MAP_READ_BIT)) == GL_MAP_WRITE_BIT && offset >= 0 && length > 0
                               ? mgl_w_buffer(ctx, a[0]) : NULL;
    if (b && b->told.memory && !b->told.mapped && (int64_t)offset + length <= b->told.size) {
        int whole = (access & GL_MAP_INVALIDATE_BUFFER_BIT) || ((access & GL_MAP_INVALIDATE_RANGE_BIT) && length == b->told.size);
        if (b->told.at == mgl_w_written(ctx) || (whole ? refill(ctx, b, a[0], b->told.size, 0) : (access & GL_MAP_UNSYNCHRONIZED_BIT) || b->told.unserialized))
            return map(ctx, b, (struct mapping){a[0], access, offset, length});
    }
    static uint32_t id;
    return bridge_leaf_general("_glMapBufferRange", &id, a);
}

static uint32_t l_glUnmapBuffer(const uint32_t *a)
{
    struct mgl_ctx *ctx = leaf_context();
    struct mgl_buffer *b = ctx ? mgl_w_buffer(ctx, a[0]) : NULL;
    if (b && b->told.mapped) {
        struct gcall c = {.args = (uint32_t *)(uintptr_t)a};
        mgl_w_put_in(ctx, d_unmap, &c, 1, NULL, 0);
        b->told.mapped = 0;
        return GL_TRUE;
    }
    static uint32_t id;
    return bridge_leaf_general("_glUnmapBuffer", &id, a);
}

BRIDGE(h_glBufferSubData)
{
    mgl_imm_sync();
    mgl_glBufferSubData((GLenum)A(c, 0), (GLintptr)(int32_t)A(c, 1), (GLsizeiptr)(int32_t)A(c, 2), gp(A(c, 3)));
}

BRIDGE(h_glMapBuffer)
{
    mgl_imm_sync();
    void *p = mgl_glMapBuffer((GLenum)A(c, 0), (GLenum)A(c, 1));
    R32(c, p ? h2g(p) : 0);
}

BRIDGE(h_glMapBufferARB) { h_glMapBuffer(c); }

BRIDGE(h_glMapBufferRange)
{
    mgl_imm_sync();
    void *p = mgl_glMapBufferRange((GLenum)A(c, 0), (GLintptr)(int32_t)A(c, 1), (GLsizeiptr)(int32_t)A(c, 2), (GLbitfield)A(c, 3));
    R32(c, p ? h2g(p) : 0);
}

BRIDGE(h_glGetBufferPointerv)
{
    struct mgl_ctx *ctx = mgl_current;
    struct mgl_buffer *b = ctx ? mgl_bound_buffer(ctx, (GLenum)A(c, 0)) : NULL;
    uint32_t value = b && b->mapped && b->data ? h2g(b->data + b->map_offset) : 0;
    if (A(c, 2)) gw32(A(c, 2), value);
}

BRIDGE(h_glGetVertexAttribPointerv)
{
    GLvoid *p = NULL;
    GLuint index = (GLuint)A(c, 0);
    mgl_glGetVertexAttribPointerv(index, (GLenum)A(c, 1), &p);
    struct mgl_ctx *ctx = mgl_current;
    int client = ctx && index < MGL_ATTRIBS && !mgl_vao_kept(ctx->vao, index, 0)->buffer && p;
    if (A(c, 2)) gw32(A(c, 2), client ? h2g(p) : (uint32_t)(uintptr_t)p);
}

void mgl_uniform_indices(GLuint program, GLsizei n, const GLchar *const *names, GLuint *out);

BRIDGE(h_glGetUniformIndices)
{
    mgl_imm_sync();
    GLsizei n = (GLsizei)A(c, 1);
    if (n <= 0 || n > 65536 || !A(c, 3)) return;
    const GLchar **names = calloc((size_t)n, sizeof(*names));
    for (GLsizei k = 0; A(c, 2) && k < n; ++k) {
        uint32_t s = gr32(A(c, 2) + 4 * (uint32_t)k);
        names[k] = s ? (const GLchar *)g2h(s) : NULL;
    }
    mgl_uniform_indices((GLuint)A(c, 0), n, A(c, 2) ? names : NULL, g2h(A(c, 3)));
    free(names);
}

BRIDGE(h_ignored) { (void)c; }

void *mgl_ffp_pointer(GLenum pname);
int mgl_ffp_pointer_is_offset(GLenum pname);

BRIDGE(h_glGetPointerv)
{
    GLenum pname = (GLenum)A(c, 0);
    void *p = mgl_ffp_pointer(pname);
    uint32_t value = mgl_ffp_pointer_is_offset(pname) ? (uint32_t)(uintptr_t)p : p ? h2g(p) : 0;
    if (A(c, 1)) gw32(A(c, 1), value);
}

BRIDGE(h_glGetTexParameterPointervAPPLE)
{
    GLvoid *p = NULL;
    mgl_imm_sync();
    mgl_glGetTexParameterPointervAPPLE((GLenum)A(c, 0), (GLenum)A(c, 1), &p);
    if (A(c, 2)) gw32(A(c, 2), p ? h2g(p) : 0);
}

BRIDGE(h_glGetAttachedObjectsARB)
{
    GLsizei max = (GLsizei)A(c, 1), count = 0;
    if (max < 0) return;
    GLuint *names = calloc((size_t)max + 1, sizeof(GLuint));
    mgl_glGetAttachedShaders((GLuint)A(c, 0), max, &count, names);
    if (A(c, 2)) gw32(A(c, 2), (uint32_t)count);
    for (GLsizei k = 0; k < count && A(c, 3); ++k) gw32(A(c, 3) + 4 * (uint32_t)k, names[k]);
    free(names);
}

/* A point in a context's commands. While the call that sets it is still queued for the worker, serial says so; the number tells
   the worker whether the fence it was asked to set is still the one in that place. */
struct fence {
    _Atomic uint64_t serial;
    id<MTLSharedEvent> event;
    uint8_t used, asked;
};

enum { MAX_SYNCS = 4096, MAX_FENCES = 4096 };
static struct fence syncs[MAX_SYNCS], fences[MAX_FENCES];
static uint32_t sync_next = 1;
static pthread_mutex_t sync_lock = PTHREAD_MUTEX_INITIALIZER;
static const uint64_t FENCE_QUEUED = 1ull << 63;

struct fence_order {
    struct fence *fence;
    uint64_t queued;
};

static void d_fence(struct gcall *c, const void *data)
{
    (void)c;
    struct fence_order o;
    memcpy(&o, data, sizeof(o));
    mgl_imm_sync();
    atomic_compare_exchange_strong(&o.fence->serial, &o.queued, mgl_fence(mgl_current));
}

static void d_fence_flush(struct gcall *c, const void *data)
{
    (void)c;
    struct fence *f;
    memcpy(&f, data, sizeof(f));
    struct mgl_ctx *ctx = mgl_current;
    if (ctx->cmd && atomic_load(&f->serial) >= ctx->serial) mgl_flush(ctx);
}

static void fence_put(struct mgl_ctx *ctx, struct fence *f, int queue)
{
    static _Atomic uint64_t number;
    struct fence_order o = {f, FENCE_QUEUED | ++number};
    if (f->event != ctx->event) {
        [f->event release];
        f->event = [ctx->event retain];
    }
    f->asked = 0;
    f->used = 1;
    atomic_store(&f->serial, queue ? o.queued : mgl_fence(ctx));
    struct gcall none = {0};
    if (queue) mgl_w_put_in(ctx, d_fence, &none, 0, &o, sizeof(o));
}

static int fence_done(struct fence *f)
{
    uint64_t serial = atomic_load(&f->serial);
    return !(serial & FENCE_QUEUED) && f->event.signaledValue >= serial;
}

/* asks without waiting for the worker, and sees to it that the fence is reached some time */
static int fence_poll(struct mgl_ctx *ctx, struct fence *f, int flush)
{
    if (fence_done(f)) return 1;
    if (!f->asked && f->event == ctx->event) {
        struct gcall none = {0};
        f->asked = 1;
        if (flush) mgl_w_put_in(ctx, d_fence_flush, &none, 0, &f, sizeof(f));
        mgl_w_kick(ctx);
    }
    return 0;
}

static GLenum fence_wait(struct mgl_ctx *ctx, struct fence *f, GLbitfield flags, GLuint64 timeout)
{
    if (f->event == ctx->event) return mgl_client_wait(ctx, atomic_load(&f->serial), flags, timeout);
    if (fence_done(f)) return GL_ALREADY_SIGNALED;
    uint64_t start = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    while (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - start < timeout) {
        usleep(50);
        if (fence_done(f)) return GL_CONDITION_SATISFIED;
    }
    return GL_TIMEOUT_EXPIRED;
}

static uint32_t sync_new(struct mgl_ctx *ctx, int queue)
{
    pthread_mutex_lock(&sync_lock);
    uint32_t id = 0;
    for (uint32_t k = 0; k < MAX_SYNCS && !id; ++k) {
        uint32_t i = (sync_next + k) % MAX_SYNCS;
        if (!i || syncs[i].used) continue;
        id = i;
        sync_next = i + 1;
        fence_put(ctx, &syncs[i], queue);
    }
    pthread_mutex_unlock(&sync_lock);
    return id ? 0x5e000000u | id : 0;
}

static struct fence *sync_get(uint32_t handle)
{
    uint32_t i = handle & 0xffffff;
    return (handle & 0xff000000u) == 0x5e000000u && i < MAX_SYNCS && syncs[i].used ? &syncs[i] : NULL;
}

static void sync_delete(uint32_t handle)
{
    struct fence *f = sync_get(handle);
    if (!f) return;
    pthread_mutex_lock(&sync_lock);
    f->used = 0;
    pthread_mutex_unlock(&sync_lock);
}

BRIDGE(h_glFenceSync)
{
    mgl_imm_sync();
    struct mgl_ctx *ctx = mgl_current;
    R32(c, ctx ? sync_new(ctx, 0) : 0);
}

static uint32_t l_glFenceSync(const uint32_t *a)
{
    struct mgl_ctx *ctx = leaf_context();
    if (ctx) return sync_new(ctx, 1);
    static uint32_t id;
    return bridge_leaf_general("_glFenceSync", &id, a);
}

BRIDGE(h_glClientWaitSync)
{
    mgl_imm_sync();
    struct mgl_ctx *ctx = mgl_current;
    struct fence *f = sync_get(A(c, 0));
    R32(c, ctx && f ? fence_wait(ctx, f, (GLbitfield)A(c, 1), (GLuint64)AQ(c, 2)) : GL_WAIT_FAILED);
}

static uint32_t l_glClientWaitSync(const uint32_t *a)
{
    struct mgl_ctx *ctx = leaf_context();
    struct fence *f = ctx ? sync_get(a[0]) : NULL;
    if (f && fence_done(f)) return GL_ALREADY_SIGNALED;
    if (f && !(a[2] | a[3])) return fence_poll(ctx, f, a[1] & GL_SYNC_FLUSH_COMMANDS_BIT) ? GL_ALREADY_SIGNALED : GL_TIMEOUT_EXPIRED;
    static uint32_t id;
    return bridge_leaf_general("_glClientWaitSync", &id, a);
}

BRIDGE(h_glWaitSync) { (void)c; }

BRIDGE(h_glDeleteSync) { sync_delete(A(c, 0)); }

static uint32_t l_glDeleteSync(const uint32_t *a)
{
    if (leaf_context()) {
        sync_delete(a[0]);
        return 0;
    }
    static uint32_t id;
    return bridge_leaf_general("_glDeleteSync", &id, a);
}

BRIDGE(h_glIsSync) { R32(c, sync_get(A(c, 0)) != NULL); }

BRIDGE(h_glGetSynciv)
{
    struct fence *f = sync_get(A(c, 0));
    if (!mgl_current || !f) return;
    GLint value = 0;
    switch ((GLenum)A(c, 1)) {
    case GL_OBJECT_TYPE: value = GL_SYNC_FENCE; break;
    case GL_SYNC_STATUS: value = fence_done(f) ? GL_SIGNALED : GL_UNSIGNALED; break;
    case GL_SYNC_CONDITION: value = GL_SYNC_GPU_COMMANDS_COMPLETE; break;
    default: value = 0; break;
    }
    if (A(c, 4) && (GLsizei)A(c, 2) > 0) gw32(A(c, 4), (uint32_t)value);
    if (A(c, 3)) gw32(A(c, 3), 1);
}

BRIDGE(h_glGenFencesAPPLE)
{
    static uint32_t next = 1;
    for (uint32_t k = 0; k < A(c, 0); ++k) {
        uint32_t id = next++ % MAX_FENCES;
        if (!id) id = next++ % MAX_FENCES;
        fences[id].used = 0;
        gw32(A(c, 1) + 4 * k, id);
    }
}

BRIDGE(h_glDeleteFencesAPPLE)
{
    for (uint32_t k = 0; k < A(c, 0) && A(c, 1); ++k) fences[gr32(A(c, 1) + 4 * k) % MAX_FENCES].used = 0;
}

BRIDGE(h_glSetFenceAPPLE)
{
    mgl_imm_sync();
    if (mgl_current) fence_put(mgl_current, &fences[A(c, 0) % MAX_FENCES], 0);
}

static uint32_t l_glSetFenceAPPLE(const uint32_t *a)
{
    struct mgl_ctx *ctx = leaf_context();
    if (ctx) {
        fence_put(ctx, &fences[a[0] % MAX_FENCES], 1);
        return 0;
    }
    static uint32_t id;
    return bridge_leaf_general("_glSetFenceAPPLE", &id, a);
}

BRIDGE(h_glIsFenceAPPLE) { R32(c, A(c, 0) && A(c, 0) < MAX_FENCES && fences[A(c, 0)].used); }

BRIDGE(h_glTestFenceAPPLE)
{
    mgl_imm_sync();
    struct fence *f = &fences[A(c, 0) % MAX_FENCES];
    R32(c, !mgl_current || !f->used || fence_wait(mgl_current, f, GL_SYNC_FLUSH_COMMANDS_BIT, 0) != GL_TIMEOUT_EXPIRED);
}

static uint32_t l_glTestFenceAPPLE(const uint32_t *a)
{
    struct mgl_ctx *ctx = leaf_context();
    struct fence *f = &fences[a[0] % MAX_FENCES];
    if (ctx) return (uint32_t)(!f->used || fence_poll(ctx, f, 1));
    static uint32_t id;
    return bridge_leaf_general("_glTestFenceAPPLE", &id, a);
}

BRIDGE(h_glFinishFenceAPPLE)
{
    mgl_imm_sync();
    struct fence *f = &fences[A(c, 0) % MAX_FENCES];
    if (mgl_current && f->used) fence_wait(mgl_current, f, GL_SYNC_FLUSH_COMMANDS_BIT, ~(GLuint64)0);
}

static uint64_t object_serial(struct mgl_ctx *ctx, GLenum object, GLuint name)
{
    if (object == GL_BUFFER_OBJECT_APPLE || object == 0x9151) {
        pthread_mutex_lock(&ctx->share->lock);
        struct mgl_buffer *b = mgl_names_get(&ctx->share->buffers, name);
        pthread_mutex_unlock(&ctx->share->lock);
        return b ? b->used_serial : 0;
    }
    if (object == GL_TEXTURE) {
        pthread_mutex_lock(&ctx->share->lock);
        struct mgl_texture *t = mgl_names_get(&ctx->share->textures, name);
        pthread_mutex_unlock(&ctx->share->lock);
        return t ? t->used_serial : 0;
    }
    return ctx->serial;
}

BRIDGE(h_glTestObjectAPPLE)
{
    mgl_imm_sync();
    struct mgl_ctx *ctx = mgl_current;
    if (!ctx) {
        R32(c, 1);
        return;
    }
    uint64_t serial = object_serial(ctx, (GLenum)A(c, 0), (GLuint)A(c, 1));
    R32(c, (uint32_t)(!serial || mgl_sync_done(ctx, serial)));
}

BRIDGE(h_glFinishObjectAPPLE)
{
    mgl_imm_sync();
    struct mgl_ctx *ctx = mgl_current;
    if (!ctx) return;
    uint64_t serial = object_serial(ctx, (GLenum)A(c, 0), (GLuint)A(c, 1));
    if (serial) mgl_client_wait(ctx, serial, GL_SYNC_FLUSH_COMMANDS_BIT, ~(GLuint64)0);
}

BRIDGE(h_glMultiDrawElements)
{
    mgl_draw_sync();
    GLsizei draws = (GLsizei)A(c, 4);
    const void **indices = draws > 0 ? malloc((size_t)draws * sizeof(*indices)) : NULL;
    if (!indices) return;
    for (GLsizei k = 0; k < draws; ++k) indices[k] = mgl_element_ptr(gr32(A(c, 3) + 4 * (uint32_t)k));
    mgl_multi_draw_elements((GLenum)A(c, 0), gp(A(c, 1)), (GLenum)A(c, 2), indices, draws);
    free(indices);
}

BRIDGE(h_glMultiDrawElementsBaseVertex)
{
    mgl_imm_sync();
    const GLsizei *count = gp(A(c, 1));
    const GLint *base = gp(A(c, 5));
    for (GLsizei k = 0; k < (GLsizei)A(c, 4); ++k)
        if (count[k] > 0)
            mgl_glDrawElementsBaseVertex((GLenum)A(c, 0), count[k], (GLenum)A(c, 2),
                                         mgl_element_ptr(gr32(A(c, 3) + 4 * (uint32_t)k)), base[k]);
}

/* GL_APPLE_element_array: the indices come from a pointer set beforehand, like the vertices. */
BRIDGE(h_glElementPointerAPPLE)
{
    struct mgl_ctx *ctx = mgl_current;
    if (!ctx->ffp) return;
    ctx->ffp->elements_type = A(c, 0);
    ctx->ffp->elements = A(c, 1);
}

static void draw_from_pointer(GLenum mode, GLint first, GLsizei count)
{
    struct mgl_ffp *f = mgl_current->ffp;
    if (!f || !f->elements_on || count <= 0) return;
    uint32_t size = f->elements_type == GL_UNSIGNED_INT ? 4 : f->elements_type == GL_UNSIGNED_SHORT ? 2 : 1;
    mgl_imm_sync();
    mgl_glDrawElements(mode, count, f->elements_type, mgl_element_ptr(f->elements + (uint32_t)first * size));
}

BRIDGE(h_glDrawElementArrayAPPLE) { draw_from_pointer(A(c, 0), (GLint)A(c, 1), (GLsizei)A(c, 2)); }
BRIDGE(h_glDrawRangeElementArrayAPPLE) { draw_from_pointer(A(c, 0), (GLint)A(c, 3), (GLsizei)A(c, 4)); }

BRIDGE(h_glMultiDrawElementArrayAPPLE)
{
    const GLint *first = gp(A(c, 1));
    const GLsizei *count = gp(A(c, 2));
    for (GLsizei k = 0; k < (GLsizei)A(c, 3); ++k) draw_from_pointer(A(c, 0), first[k], count[k]);
}

BRIDGE(h_glMultiDrawRangeElementArrayAPPLE)
{
    const GLint *first = gp(A(c, 3));
    const GLsizei *count = gp(A(c, 4));
    for (GLsizei k = 0; k < (GLsizei)A(c, 5); ++k) draw_from_pointer(A(c, 0), first[k], count[k]);
}

BRIDGE(h_glSwapAPPLE) { s32_cgl_flush(s32_cgl_from_host(CGLGetCurrentContext())); }

struct mgl_hand {
    const char *name;
    bridge_fn fn;
};

static const struct mgl_hand handwritten[] = {
    {"_glShaderSource", h_glShaderSource},
    {"_glCreateShaderProgramv", s32_gl_one_stage_program},
    {"_glTransformFeedbackVaryings", h_glTransformFeedbackVaryings},
    {"_glTransformFeedbackVaryingsEXT", h_glTransformFeedbackVaryingsEXT},
    {"_glShaderSourceARB", h_glShaderSourceARB},
    {"_glGetAttachedObjectsARB", h_glGetAttachedObjectsARB},
    {"_glGetString", h_glGetString},
    {"_glGetStringi", h_glGetStringi},
    {"_glMapBuffer", h_glMapBuffer},
    {"_glMapBufferARB", h_glMapBufferARB},
    {"_glMapBufferRange", h_glMapBufferRange},
    {"_glBufferSubData", h_glBufferSubData},
    {"_glBufferSubDataARB", h_glBufferSubData},
    {"_glGetBufferPointerv", h_glGetBufferPointerv},
    {"_glGetVertexAttribPointerv", h_glGetVertexAttribPointerv},
    {"_glGetVertexAttribPointervARB", h_glGetVertexAttribPointerv},
    {"_glGetPointerv", h_glGetPointerv},
    {"_glGetTexParameterPointervAPPLE", h_glGetTexParameterPointervAPPLE},
    {"_glGetUniformIndices", h_glGetUniformIndices},
    {"_glMultiDrawElements", h_glMultiDrawElements},
    {"_glMultiDrawElementsBaseVertex", h_glMultiDrawElementsBaseVertex},
    {"_glElementPointerAPPLE", h_glElementPointerAPPLE},
    {"_glDrawElementArrayAPPLE", h_glDrawElementArrayAPPLE},
    {"_glDrawRangeElementArrayAPPLE", h_glDrawRangeElementArrayAPPLE},
    {"_glMultiDrawElementArrayAPPLE", h_glMultiDrawElementArrayAPPLE},
    {"_glMultiDrawRangeElementArrayAPPLE", h_glMultiDrawRangeElementArrayAPPLE},
    {"_glSwapAPPLE", h_glSwapAPPLE},
    {"_glLockArraysEXT", h_ignored},
    {"_glUnlockArraysEXT", h_ignored},
    {"_glPNTrianglesiATI", h_ignored},
    {"_glPNTrianglesfATI", h_ignored},
    {"_glPNTrianglesiATIX", h_ignored},
    {"_glPNTrianglesfATIX", h_ignored},
    {"_glCombinerInputNV", h_ignored},
    {"_glCombinerOutputNV", h_ignored},
    {"_glCombinerParameterfNV", h_ignored},
    {"_glCombinerParameterfvNV", h_ignored},
    {"_glCombinerParameteriNV", h_ignored},
    {"_glCombinerParameterivNV", h_ignored},
    {"_glCombinerStageParameterfvNV", h_ignored},
    {"_glFinalCombinerInputNV", h_ignored},
    {"_glGetCombinerInputParameterfvNV", h_ignored},
    {"_glGetCombinerInputParameterivNV", h_ignored},
    {"_glGetCombinerOutputParameterfvNV", h_ignored},
    {"_glGetCombinerOutputParameterivNV", h_ignored},
    {"_glGetCombinerStageParameterfvNV", h_ignored},
    {"_glGetFinalCombinerInputParameterfvNV", h_ignored},
    {"_glGetFinalCombinerInputParameterivNV", h_ignored},
    {"_glSamplePass", h_ignored},
    {"_glSamplePassARB", h_ignored},
    {"_glGetPointervEXT", h_glGetPointerv},
    {"_glFenceSync", h_glFenceSync},
    {"_glClientWaitSync", h_glClientWaitSync},
    {"_glWaitSync", h_glWaitSync},
    {"_glDeleteSync", h_glDeleteSync},
    {"_glIsSync", h_glIsSync},
    {"_glGetSynciv", h_glGetSynciv},
    {"_glGenFencesAPPLE", h_glGenFencesAPPLE},
    {"_glDeleteFencesAPPLE", h_glDeleteFencesAPPLE},
    {"_glSetFenceAPPLE", h_glSetFenceAPPLE},
    {"_glIsFenceAPPLE", h_glIsFenceAPPLE},
    {"_glTestFenceAPPLE", h_glTestFenceAPPLE},
    {"_glFinishFenceAPPLE", h_glFinishFenceAPPLE},
    {"_glTestObjectAPPLE", h_glTestObjectAPPLE},
    {"_glFinishObjectAPPLE", h_glFinishObjectAPPLE},
};

bridge_leaf_fn mgl_w_leaf(const char *name)
{
    if (!strcmp(name, "_glBufferData") || !strcmp(name, "_glBufferDataARB")) return l_glBufferData;
    if (!strcmp(name, "_glBufferSubData") || !strcmp(name, "_glBufferSubDataARB")) return l_glBufferSubData;
    if (!strcmp(name, "_glMapBufferRange")) return l_glMapBufferRange;
    if (!strcmp(name, "_glMapBuffer") || !strcmp(name, "_glMapBufferARB")) return l_glMapBuffer;
    static const struct {
        const char *name;
        bridge_leaf_fn leaf;
    } own[] = {{"_glFenceSync", l_glFenceSync},         {"_glClientWaitSync", l_glClientWaitSync}, {"_glDeleteSync", l_glDeleteSync},
               {"_glSetFenceAPPLE", l_glSetFenceAPPLE}, {"_glTestFenceAPPLE", l_glTestFenceAPPLE}, {"_glGenBuffers", l_glGenBuffers},
               {"_glGenBuffersARB", l_glGenBuffers},    {"_glDeleteBuffers", l_glDeleteBuffers},   {"_glDeleteBuffersARB", l_glDeleteBuffers},
               {"_glGenTextures", l_glGenTextures},     {"_glGenTexturesEXT", l_glGenTextures}};
    for (size_t k = 0; k < sizeof(own) / sizeof(own[0]); ++k)
        if (!strcmp(name, own[k].name)) return own[k].leaf;
    if (!strcmp(name, "_glUnmapBuffer") || !strcmp(name, "_glUnmapBufferARB")) return l_glUnmapBuffer;
    for (size_t k = 0; k < sizeof(handwritten) / sizeof(handwritten[0]); ++k)
        if (!strcmp(handwritten[k].name, name)) return NULL;
    for (size_t k = 0; k < sizeof(mgl_generated) / sizeof(mgl_generated[0]); ++k)
        if (!strcmp(mgl_generated[k].name, name)) return mgl_generated[k].leaf;
    return NULL;
}

static bridge_fn named_bridge(const char *name, int *deferred)
{
    *deferred = 0;
    for (size_t k = 0; k < sizeof(handwritten) / sizeof(handwritten[0]); ++k)
        if (!strcmp(handwritten[k].name, name)) return handwritten[k].fn;
    for (size_t k = 0; k < sizeof(mgl_generated) / sizeof(mgl_generated[0]); ++k)
        if (!strcmp(mgl_generated[k].name, name)) {
            *deferred = mgl_generated[k].deferred;
            return mgl_generated[k].fn;
        }
    return NULL;
}

/* A function that src/mgl has under one name also answers to its core, EXT, ARB, APPLE and ATI names. */
bridge_fn s32_mgl_bridge(const char *name, int *deferred)
{
    static const char *const suffixes[] = {"EXT", "ARB", "APPLE", "ATI"};
    bridge_fn fn = named_bridge(name, deferred);
    char other[128];
    size_t length = strlen(name);
    if (length + 6 > sizeof(other)) return fn;
    for (size_t k = 0; !fn && k < 4; ++k) {
        size_t end = strlen(suffixes[k]);
        if (length <= end || strcmp(name + length - end, suffixes[k])) continue;
        snprintf(other, sizeof(other), "%.*s", (int)(length - end), name);
        return named_bridge(other, deferred);
    }
    if (fn) return fn;
    snprintf(other, sizeof(other), "%sARB", name);
    return named_bridge(other, deferred);
}

extern int s32_mgl_enabled;

__attribute__((constructor)) static void read_switch(void)
{
    const char *text = getenv("S32_MGL");
    s32_mgl_enabled = text ? (atoi(text) > 0 ? atoi(text) : 0) : 2;
}

void s32_mgl_missing(struct gcall *c)
{
    const char *name = bridge_current_name(c);
    static const char *seen[256];
    static int nseen;
    for (int k = 0; k < nseen; ++k)
        if (seen[k] == name) {
            c->eax = 0;
            return;
        }
    if (nseen < 256) seen[nseen++] = name;
    mgl_log("%s is not implemented", name);
    c->eax = 0;
}

void *s32_mgl_create(void *share, int core) { return mgl_context_create(share, core); }
void s32_mgl_destroy(void *ctx) { mgl_context_destroy(ctx); }
void s32_mgl_drain(void *ctx) { mgl_w_drain(ctx); }

void s32_mgl_threads(void *opaque)
{
    struct mgl_ctx *ctx = opaque;
    const char *text = getenv("S32_MGL_THREADED");
    if (ctx->tied || (ctx->exec && ctx->exec != ctx->ahead_exec) || ctx->worker || (text && atoi(text) == 0) || getenv("S32_MGL_PASS_DUMP")) return;
    if (ctx->imm_pending) mgl_imm_flush(ctx);
    mgl_finish(ctx);
    if (text && atoi(text) == 1) ctx->exec = mgl_exec_create(ctx->share->queue);
    else mgl_w_start(ctx);
    mgl_log("the context asked for the multithreaded gl engine; %s", ctx->worker ? "gl calls run on a worker" : "metal commands are encoded on a worker");
}
void s32_mgl_capture(int core) { mgl_capture_limits(core); }

void s32_mgl_attach_offscreen(void *ctx, int width, int height, int depth, int stencil, int samples)
{
    struct mgl_ctx *previous = mgl_current;
    struct mgl_ctx *metal = ctx;
    mgl_w_drain(metal);
    mgl_attach_offscreen(metal, width, height, depth, stencil, samples);
    metal->surface_pending = metal->surface_w = metal->surface_h = metal->presented_later = 0;
    mgl_current = previous;
}

void s32_mgl_leave_offscreen(void *opaque)
{
    mgl_w_drain(opaque);
    ((struct mgl_ctx *)opaque)->fb0_drawn = 0;
}

/* the picture of a pixel buffer that is drawn into again: bytes of RGBA, or depths as floats */
void s32_mgl_fill_offscreen(void *opaque, int width, int height, int depth, const void *pixels)
{
    struct mgl_ctx *previous = mgl_current, *ctx = opaque;
    mgl_w_drain(ctx);
    mgl_current = ctx;
    mgl_imm_sync();
    mgl_fill_offscreen(ctx, width, height, depth ? NULL : pixels, depth ? pixels : NULL);
    mgl_current = previous;
}

void s32_mgl_present(void *ctx)
{
    mgl_tied_swap(ctx);
    mgl_w_drain(ctx);
    mgl_w_frame(ctx);
    @autoreleasepool {
        mgl_present(ctx);
    }
}

int s32_mgl_read_frame(void *ctx, int width, int height, uint8_t *rgba)
{
    mgl_w_drain(ctx);
    return mgl_read_fb0(ctx, 0, 0, width, height, rgba);
}

int s32_mgl_dump_texture(void *opaque, unsigned name, const char *path)
{
    struct mgl_ctx *ctx = opaque;
    mgl_w_drain(ctx);
    struct mgl_texture *t = mgl_texture_lookup(ctx, name);
    if (!t || !t->mtl || t->mtl.sampleCount > 1) return 0;
    id<MTLTexture> m = t->mtl;
    NSUInteger size = (NSUInteger)mgl_debug_bytes(m.pixelFormat), faces = m.textureType == MTLTextureTypeCube ? 6 : 1, all = 0, at = 0;
    for (NSUInteger l = 0; l < m.mipmapLevelCount; ++l) all += MAX(m.width >> l, 1) * MAX(m.height >> l, 1) * faces * size;
    id<MTLBuffer> b = [ctx->device newBufferWithLength:all options:MTLResourceStorageModeShared];
    for (NSUInteger l = 0; l < m.mipmapLevelCount; ++l)
        for (NSUInteger face = 0; face < faces; ++face) {
            NSUInteger w = MAX(m.width >> l, 1), h = MAX(m.height >> l, 1);
            [mgl_blit_encoder(ctx) copyFromTexture:m sourceSlice:face sourceLevel:l sourceOrigin:MTLOriginMake(0, 0, 0)
                                        sourceSize:MTLSizeMake(w, h, 1) toBuffer:b destinationOffset:at
                            destinationBytesPerRow:w * size destinationBytesPerImage:w * h * size];
            at += w * h * size;
        }
    mgl_finish(ctx);
    FILE *f = fopen(path, "wb");
    if (f) {
        for (NSUInteger k = 0; k < all; k += size) {
            float color[4];
            mgl_debug_decode(m.pixelFormat, (const uint8_t *)b.contents + k, color);
            fwrite(color, 4, 4, f);
        }
        fclose(f);
    }
    fprintf(stderr, "32silicon: dumped texture %u %lux%lu format %lu to %s\n", name, (unsigned long)m.width, (unsigned long)m.height,
            (unsigned long)m.pixelFormat, path);
    [b release];
    return 1;
}

int s32_mgl_read_buffer(void *opaque, GLenum buffer, GLenum format, GLenum type, int width, int height, void *pixels)
{
    struct mgl_ctx *previous = mgl_current, *ctx = opaque;
    mgl_w_drain(ctx);
    mgl_current = ctx;
    mgl_imm_sync();
    GLint alignment = ctx->pack_alignment, row = ctx->pack_row_length, rows = ctx->pack_skip_rows, left = ctx->pack_skip_pixels;
    GLboolean swap = ctx->pack_swap;
    struct mgl_buffer *pack = ctx->pack_buffer;
    struct mgl_framebuffer *read = ctx->read_fb;
    GLenum from = ctx->default_fb.read_buffer, error = ctx->error;
    int transfer = ctx->transfer_touched;
    ctx->transfer_touched = 0;
    ctx->pack_alignment = 1;
    ctx->pack_row_length = ctx->pack_skip_rows = ctx->pack_skip_pixels = 0;
    ctx->pack_swap = 0;
    ctx->pack_buffer = NULL;
    ctx->read_fb = &ctx->default_fb;
    ctx->default_fb.read_buffer = buffer;
    ctx->error = 0;
    mgl_glReadPixels(0, 0, width, height, format, type, pixels);
    int done = !ctx->error;
    ctx->pack_alignment = alignment;
    ctx->pack_row_length = row;
    ctx->pack_skip_rows = rows;
    ctx->pack_skip_pixels = left;
    ctx->pack_swap = swap;
    ctx->transfer_touched = transfer;
    ctx->pack_buffer = pack;
    ctx->read_fb = read;
    ctx->default_fb.read_buffer = from;
    ctx->error = error;
    mgl_current = previous;
    return done;
}

void s32_mgl_tex_image(void *opaque, GLenum target, int level, GLenum internal, int width, int height, GLenum format, GLenum type,
                       const void *data)
{
    struct mgl_ctx *previous = mgl_current, *ctx = opaque;
    mgl_w_others(ctx);
    mgl_w_drain(ctx);
    mgl_current = ctx;
    GLint alignment = ctx->unpack_alignment, row = ctx->unpack_row_length, rows = ctx->unpack_skip_rows,
          pixels = ctx->unpack_skip_pixels;
    GLboolean swap = ctx->unpack_swap;
    int transfer = ctx->transfer_touched;
    ctx->transfer_touched = 0;
    struct mgl_buffer *unpack = ctx->unpack_buffer;
    ctx->unpack_alignment = 1;
    ctx->unpack_row_length = ctx->unpack_skip_rows = ctx->unpack_skip_pixels = 0;
    ctx->unpack_swap = 0;
    ctx->unpack_buffer = NULL;
    mgl_imm_sync();
    mgl_glTexImage2D(target, level, (GLint)internal, width, height, 0, format, type, data);
    ctx->unpack_alignment = alignment;
    ctx->unpack_row_length = row;
    ctx->unpack_skip_rows = rows;
    ctx->unpack_skip_pixels = pixels;
    ctx->unpack_swap = swap;
    ctx->transfer_touched = transfer;
    ctx->unpack_buffer = unpack;
    mgl_current = previous;
}

int s32_mgl_surface_texture(void *opaque, GLenum target, GLenum internal, void *surface)
{
    struct mgl_ctx *previous = mgl_current, *ctx = opaque;
    mgl_w_drain(ctx);
    mgl_current = ctx;
    mgl_imm_sync();
    int made = mgl_surface_texture(ctx, target, internal, surface);
    mgl_current = previous;
    return made;
}

/* a single-buffered surface shows what is drawn at the next glFlush */
void s32_mgl_show(void *opaque)
{
    struct mgl_ctx *ctx = opaque;
    if (!ctx->shown) return;
    @autoreleasepool {
        if (ctx->imm_pending) mgl_imm_flush(ctx);
        mgl_shown_draw(ctx);
        mgl_flush(ctx);
        mgl_shown_ready(ctx);
    }
}

int mgl_surface_image(struct mgl_ctx *ctx, GLenum target, GLenum internal, GLsizei w, GLsizei h, IOSurfaceRef surface, GLuint plane);

int s32_mgl_surface_image(void *opaque, GLenum target, GLenum internal, int width, int height, IOSurfaceRef surface, GLuint plane)
{
    struct mgl_ctx *previous = mgl_current, *ctx = opaque;
    mgl_w_others(ctx);
    mgl_w_drain(ctx);
    mgl_current = ctx;
    mgl_imm_sync();
    int made = mgl_surface_image(ctx, target, internal, width, height, surface, plane);
    mgl_current = previous;
    return made;
}

void mgl_present_layer(struct mgl_ctx *ctx, CAMetalLayer *layer, int width, int height, int sync);

static void present_queued(struct gcall *c, const void *data)
{
    (void)c;
    struct mgl_ctx *ctx = mgl_current;
    CAMetalLayer *layer;
    int size[3];
    memcpy(&layer, data, sizeof(layer));
    memcpy(size, (const char *)data + sizeof(layer), sizeof(size));
    mgl_present_layer(ctx, layer, size[0], size[1], size[2]);
    [layer release];
    atomic_fetch_add(&ctx->w_presents_done, 1);
}

/* A context whose calls run on a worker shows its frames from there as well, one frame behind the program at the most. What changes
   the layer or its size happens in step. */
void s32_mgl_present_layer(void *opaque, void *layer, int width, int height, int sync)
{
    struct mgl_ctx *ctx = opaque;
    mgl_tied_swap(ctx);
    mgl_w_frame(ctx);
    int size[3] = {width, height, sync};
    if (mgl_current == ctx && mgl_w_on() && ctx->w_layer == layer && !memcmp(size, ctx->w_size, sizeof(size))) {
        char data[sizeof(void *) + sizeof(size)];
        [(CAMetalLayer *)layer retain];
        memcpy(data, &layer, sizeof(layer));
        memcpy(data + sizeof(layer), size, sizeof(size));
        struct gcall none = {0};
        mgl_w_wait(ctx, &ctx->w_presents_done, ctx->w_presents);
        ++ctx->w_presents;
        mgl_w_put(present_queued, &none, 0, data, sizeof(data));
        mgl_w_kick(ctx);
        return;
    }
    mgl_w_drain(ctx);
    ctx->w_layer = layer;
    memcpy(ctx->w_size, size, sizeof(size));
    mgl_present_layer(ctx, layer, width, height, sync);
}

/* glFlush after drawing in the front buffer shows it, without the next picture that the back buffer may have by now */
int s32_mgl_front_drawn(void *opaque) { return ((struct mgl_ctx *)opaque)->front_drawn; }

void s32_mgl_present_front(void *opaque, void *layer, int width, int height)
{
    struct mgl_ctx *ctx = opaque;
    ctx->front_shown = 1;
    mgl_present_layer(ctx, layer, width, height, 0);
    ctx->front_shown = 0;
}

/* programs ask for these before they have a window to draw in */
void s32_mgl_format(void *opaque, int depth, int stencil, int accumulation, int auxiliary)
{
    struct mgl_ctx *ctx = opaque;
    ctx->fb0_has_depth = depth > 0;
    ctx->fb0_has_stencil = stencil > 0;
    ctx->accum.bits = accumulation > 0 ? 32 : 0;
    ctx->aux_buffers = auxiliary < 0 ? 0 : auxiliary > 4 ? 4 : auxiliary;
}

void s32_mgl_single_buffered(void *opaque)
{
    struct mgl_ctx *ctx = opaque;
    mgl_w_drain(ctx);
    ctx->single_buffered = 1;
    ctx->default_fb.draw_buffers[0] = GL_FRONT;
    ctx->default_fb.read_buffer = GL_FRONT;
}

void *s32_mgl_device(void *ctx)
{
    return ((struct mgl_ctx *)ctx)->device;
}

void s32_mgl_set_pixels(void *opaque, int width, int height)
{
    struct mgl_ctx *ctx = opaque;
    ctx->fine_limit[0] = width;
    ctx->fine_limit[1] = height;
}

/* A program that draws for a display of this size has a surface of the same width that is only cut_height high. */
void s32_mgl_set_whole(void *opaque, int width, int height, int cut_height)
{
    struct mgl_ctx *ctx = opaque;
    ctx->whole[0] = width;
    ctx->whole[1] = height;
    ctx->cut_height = cut_height;
    if (!height) __atomic_store_n(&ctx->draws_whole, 0, __ATOMIC_RELEASE);
}

int s32_mgl_draws_whole(void *opaque)
{
    return __atomic_load_n(&((struct mgl_ctx *)opaque)->draws_whole, __ATOMIC_ACQUIRE);
}

void s32_mgl_set_surface(void *opaque, int width, int height, int depth, int stencil, int samples)
{
    struct mgl_ctx *ctx = opaque;
    int drawing_here = s32_mgl_sync() == ctx; /* else AppKit resized a view another thread may be in the middle of drawing */
    int same = ctx->surface_w == width && ctx->surface_h == height && ctx->fb0_color;
    if (drawing_here && __atomic_load_n(&ctx->surface_pending, __ATOMIC_ACQUIRE)) same = 0;
    if (same) return;
    if (drawing_here) mgl_w_drain(ctx);
    ctx->surface_w = width;
    ctx->surface_h = height;
    ctx->surface_depth = depth;
    ctx->surface_stencil = stencil;
    ctx->surface_samples = samples;
    if (!ctx->viewport[2]) {
        ctx->viewport[2] = ctx->scissor[2] = width;
        ctx->viewport[3] = ctx->scissor[3] = height;
    }
    __atomic_store_n(&ctx->surface_pending, 1, __ATOMIC_RELEASE);
    if (!drawing_here) return;
    ctx->fb0_drawn = 0;
    ctx->pass_dirty = 1;
}

/* A context that comes to another view gets a viewport of the view's size, whatever the program had set. */
void s32_mgl_fill_view(void *opaque)
{
    struct mgl_ctx *ctx = opaque;
    mgl_w_drain(ctx);
    __atomic_store_n(&ctx->full_view, 1, __ATOMIC_RELEASE);
    if (s32_mgl_sync() == ctx) mgl_fill_view(ctx);
}
