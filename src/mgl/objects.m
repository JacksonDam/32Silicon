#include <stdatomic.h>
#include "fixed.h"

#include <IOSurface/IOSurface.h>

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#include "../footprint.h"
#include "../gmem.h"
#include "../log.h"
#include "transfer.h"

#define CTX                                                                                                            \
    struct mgl_ctx *ctx = mgl_current;                                                                                 \
    if (!ctx) return
#define CTXV(v)                                                                                                        \
    struct mgl_ctx *ctx = mgl_current;                                                                                 \
    if (!ctx) return v

enum { HOST_PAGE = 16384 };
enum { GL_LUMINANCE = 0x1909, GL_TEXTURE_PRIORITY = 0x8066, GL_TEXTURE_RESIDENT = 0x8067, GL_DEPTH_TEXTURE_MODE = 0x884B };

struct dead_storage {
    uint64_t serial;
    unsigned frame;
    id<MTLBuffer> mtl;
    uint32_t guest, reserved;
    struct dead_storage *next;
};

enum { STORAGE_CLASSES = 18, STORAGE_TRIES = 8 };
enum { MOST_DEAD = 512 << 20, MOST_WAITING = 256 << 20, MOST_HANDED = 128 << 20 };

/* What buffers had before they got new memory: in the order of that while the GPU may still use it, by size after it. */
struct mgl_storage {
    struct dead_storage *oldest, *newest, *ready[STORAGE_CLASSES];
    struct dead_storage *foreign; /* last used by another context, whose serials are ahead of this one's */
    size_t waiting;        /* bytes from oldest to newest */
    _Atomic size_t handed; /* bytes the program's thread took that the worker hasn't come to */
    uint32_t last;         /* where the buffer was that got new memory; its contents may still have to be copied */
    pthread_mutex_t lock; /* ready: with a gl worker, the program's thread takes from there as well */
};

static size_t dead_bytes;

static void free_storage_now(id<MTLBuffer> mtl, uint32_t guest, uint32_t reserved)
{
    [mtl release];
    if (guest && reserved) gmem_unmap(guest, reserved);
}

static void free_dead(struct dead_storage *d)
{
    __atomic_fetch_sub(&dead_bytes, d->reserved, __ATOMIC_RELAXED);
    free_storage_now(d->mtl, d->guest, d->reserved);
    free(d);
}

static int storage_class(uint32_t reserved)
{
    int k = 31 - __builtin_clz(reserved / HOST_PAGE | 1);
    return MIN(k, STORAGE_CLASSES - 1);
}

static void storage_ready(struct mgl_storage *s, struct dead_storage *d)
{
    struct dead_storage **ready = &s->ready[storage_class(d->reserved)];
    pthread_mutex_lock(&s->lock);
    d->next = *ready;
    *ready = d;
    pthread_mutex_unlock(&s->lock);
}

static void settle_storage(struct mgl_ctx *ctx, struct mgl_storage *s)
{
    while (s->oldest && mgl_serial_done(ctx, s->oldest->serial)) {
        struct dead_storage *d = s->oldest;
        s->oldest = d->next;
        if (!s->oldest) s->newest = NULL;
        s->waiting -= d->reserved;
        storage_ready(s, d);
    }
    for (struct dead_storage **p = &s->foreign; *p;) {
        struct dead_storage *d = *p;
        if (!mgl_serial_done(ctx, d->serial)) {
            p = &d->next;
            continue;
        }
        *p = d->next;
        storage_ready(s, d);
    }
}

static void free_ready(struct mgl_ctx *ctx, struct mgl_storage *s, unsigned frames, size_t most)
{
    pthread_mutex_lock(&s->lock);
    for (int k = 0; k < STORAGE_CLASSES; ++k)
        for (struct dead_storage **p = &s->ready[k]; *p;) {
            struct dead_storage *d = *p;
            if (d->guest != s->last && (ctx->frames - d->frame > frames || __atomic_load_n(&dead_bytes, __ATOMIC_RELAXED) > most)) {
                *p = d->next;
                free_dead(d);
            } else {
                p = &d->next;
            }
        }
    pthread_mutex_unlock(&s->lock);
}

void mgl_collect_storage(struct mgl_ctx *ctx)
{
    struct mgl_storage *s = ctx->storage;
    if (!s) return;
    settle_storage(ctx, s);
    free_ready(ctx, s, 120, MOST_DEAD);
}

/* A program that refills a large buffer for every draw would have all of its memory waiting for the GPU. */
static void limit_storage(struct mgl_ctx *ctx, struct mgl_storage *s)
{
    settle_storage(ctx, s);
    if (s->waiting > MOST_WAITING)
        while (s->oldest && s->waiting > MOST_WAITING / 2) {
            mgl_wait_serial(ctx, s->oldest->serial);
            settle_storage(ctx, s);
        }
    if (__atomic_load_n(&dead_bytes, __ATOMIC_RELAXED) > MOST_DEAD) free_ready(ctx, s, 120, MOST_DEAD);
}

void mgl_drop_storage(struct mgl_ctx *ctx)
{
    struct mgl_storage *s = ctx->storage;
    if (!s) return;
    for (int k = -2; k < STORAGE_CLASSES; ++k)
        for (struct dead_storage *d = k == -2 ? s->foreign : k < 0 ? s->oldest : s->ready[k], *next; d; d = next) {
            next = d->next;
            free_dead(d);
        }
    pthread_mutex_destroy(&s->lock);
    free(s);
    ctx->storage = NULL;
}

static struct dead_storage *take_ready(struct mgl_storage *s, uint32_t reserved)
{
    uint64_t most = (uint64_t)reserved * 2 + 65536;
    int last = storage_class((uint32_t)MIN(most, UINT32_MAX));
    struct dead_storage *found = NULL;
    pthread_mutex_lock(&s->lock);
    for (int k = storage_class(reserved); k <= last && !found; ++k) {
        int tries = STORAGE_TRIES;
        for (struct dead_storage **p = &s->ready[k]; *p && tries; p = &(*p)->next, --tries) {
            struct dead_storage *d = *p;
            if (d->reserved < reserved || d->reserved > most) continue;
            *p = d->next;
            found = d;
            break;
        }
    }
    pthread_mutex_unlock(&s->lock);
    if (found) __atomic_fetch_sub(&dead_bytes, found->reserved, __ATOMIC_RELAXED);
    return found;
}

static void put_storage(struct mgl_buffer *b, struct dead_storage *d)
{
    b->mtl = d->mtl;
    b->guest = d->guest;
    b->reserved = d->reserved;
    b->data = g2h(d->guest);
    free(d);
}

static void storage_begin(struct mgl_ctx *ctx)
{
    if (ctx->storage) return;
    struct mgl_storage *s = calloc(1, sizeof(*s));
    pthread_mutex_init(&s->lock, NULL);
    ctx->storage = s;
}

static void retire_storage(struct mgl_ctx *ctx, struct mgl_buffer *b)
{
    if (!b->mtl) return;
    storage_begin(ctx);
    struct mgl_storage *s = ctx->storage;
    struct dead_storage *d = calloc(1, sizeof(*d));
    d->serial = b->used_serial;
    d->frame = ctx->frames;
    d->mtl = b->mtl;
    d->guest = b->guest;
    d->reserved = b->reserved;
    s->last = d->guest;
    __atomic_fetch_add(&dead_bytes, d->reserved, __ATOMIC_RELAXED);
    if (mgl_serial_done(ctx, d->serial)) {
        storage_ready(s, d);
    } else if (d->serial > ctx->serial) {
        d->next = s->foreign;
        s->foreign = d;
    } else {
        if (s->newest) s->newest->next = d;
        else s->oldest = d;
        s->newest = d;
        s->waiting += d->reserved;
    }
    b->mtl = nil;
    b->data = NULL;
    b->guest = b->reserved = 0;
    b->used_serial = 0;
    b->gpu_write_serial = 0;
}

uint32_t mgl_guest_pointer(const void *host)
{
    return h2g(host);
}

static struct dead_storage *find_storage(struct mgl_ctx *ctx, GLsizeiptr size)
{
    uint32_t reserved = (uint32_t)(((size_t)(size ? size : 1) + HOST_PAGE - 1) & ~(size_t)(HOST_PAGE - 1));
    struct dead_storage *d = ctx->storage ? take_ready(ctx->storage, reserved) : NULL;
    if (d) return d;
    uint32_t guest = gmem_reserve(0, reserved, HOST_PAGE, PROT_READ | PROT_WRITE, 0);
    void *host = guest ? g2h(guest) : NULL;
    if (host && mmap(host, reserved, PROT_READ | PROT_WRITE, MAP_FIXED | MAP_PRIVATE | MAP_ANON, S32_VM(S32_VM_GL_BUFFERS), 0) == MAP_FAILED) {
        gmem_forget(guest, reserved);
        host = NULL;
    }
    if (!host) return NULL;
    gmem_note(guest, reserved, GKIND_GL);
    d = calloc(1, sizeof(*d));
    d->mtl = [ctx->device newBufferWithBytesNoCopy:host length:reserved options:MTLResourceStorageModeShared deallocator:nil];
    d->guest = guest;
    d->reserved = reserved;
    return d;
}

static void tell(struct mgl_buffer *b)
{
    b->told.memory = b->data;
    b->told.size = b->size;
    b->told.at = SIZE_MAX;
    b->told.mapped = b->mapped;
}

void mgl_buffer_storage(struct mgl_ctx *ctx, struct mgl_buffer *b, GLsizeiptr size)
{
    mgl_buffer_resolve(ctx, b, 0);
    retire_storage(ctx, b);
    b->size = size;
    if (ctx->storage) limit_storage(ctx, ctx->storage);
    struct dead_storage *d = find_storage(ctx, size);
    if (!d && ctx->storage) {
        mgl_finish(ctx);
        settle_storage(ctx, ctx->storage);
        free_ready(ctx, ctx->storage, 0, 0);
        d = find_storage(ctx, size);
    }
    if (d) {
        put_storage(b, d);
        tell(b);
        return;
    }
    tell(b);
    mgl_log("out of guest memory for a %ld-byte buffer", (long)size);
    mgl_error(ctx, GL_OUT_OF_MEMORY);
}

/* Refilling a buffer while its context's calls run on a worker: the program's thread finds the memory for the new contents,
   fills it, and the worker gives it to the buffer when it gets there. */
void mgl_w_storage(struct mgl_ctx *ctx) { storage_begin(ctx); }

void *mgl_w_new_storage(struct mgl_ctx *ctx, GLsizeiptr size, void **memory)
{
    if (atomic_load(&ctx->storage->handed) > MOST_HANDED) return NULL;
    struct dead_storage *d = find_storage(ctx, size);
    if (d) atomic_fetch_add(&ctx->storage->handed, d->reserved);
    *memory = d ? g2h(d->guest) : NULL;
    return d;
}

void mgl_w_give_storage(struct mgl_ctx *ctx, GLenum target, GLsizeiptr size, GLenum usage, void *storage)
{
    struct mgl_buffer *b = mgl_bound_buffer(ctx, target);
    atomic_fetch_sub(&ctx->storage->handed, ((struct dead_storage *)storage)->reserved);
    if (!b) {
        storage_ready(ctx->storage, storage);
        __atomic_fetch_add(&dead_bytes, ((struct dead_storage *)storage)->reserved, __ATOMIC_RELAXED);
        mgl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    mgl_buffer_resolve(ctx, b, 0);
    retire_storage(ctx, b);
    limit_storage(ctx, ctx->storage);
    put_storage(b, storage);
    b->size = size;
    b->mapped = 0;
    ++b->version;
    if (usage) b->usage = usage;
    ctx->dirty |= MGL_DIRTY_VERTEX | MGL_DIRTY_UNIFORMS;
    if (b->bindable) ctx->dirty |= MGL_DIRTY_PIPELINE;
}

void mgl_w_map(struct mgl_ctx *ctx, GLenum target, GLintptr offset, GLsizeiptr length, GLbitfield access)
{
    struct mgl_buffer *b = mgl_bound_buffer(ctx, target);
    if (!b) return;
    ++b->version;
    b->map_access = access;
    b->map_offset = offset;
    b->map_length = length;
    b->mapped = 1;
}

void mgl_w_unmap(struct mgl_ctx *ctx, GLenum target)
{
    struct mgl_buffer *b = mgl_bound_buffer(ctx, target);
    if (b) b->mapped = 0;
}

static int busy(struct mgl_ctx *ctx, struct mgl_buffer *b)
{
    return b->used_serial && !mgl_serial_done(ctx, b->used_serial);
}

void mgl_note_buffer_use(struct mgl_ctx *ctx, struct mgl_buffer *b)
{
    b->used_serial = mgl_command_buffer(ctx) ? ctx->serial : 0;
}

static struct mgl_buffer **binding(struct mgl_ctx *ctx, GLenum target)
{
    switch (target) {
    case GL_ARRAY_BUFFER: return &ctx->array_buffer;
    case GL_ELEMENT_ARRAY_BUFFER: return &ctx->vao->elements;
    case GL_UNIFORM_BUFFER: return &ctx->uniform_buffer;
    case GL_PIXEL_PACK_BUFFER: return &ctx->pack_buffer;
    case GL_PIXEL_UNPACK_BUFFER: return &ctx->unpack_buffer;
    case GL_COPY_READ_BUFFER: return &ctx->copy_read;
    case GL_COPY_WRITE_BUFFER: return &ctx->copy_write;
    case GL_TEXTURE_BUFFER: return &ctx->texture_buffer;
    case GL_TRANSFORM_FEEDBACK_BUFFER: return &ctx->transform.buffer;
    case GL_UNIFORM_BUFFER_EXT: return &ctx->bindable_buffer;
    default: return NULL;
    }
}

struct mgl_buffer *mgl_bound_buffer(struct mgl_ctx *ctx, GLenum target)
{
    struct mgl_buffer **b = binding(ctx, target);
    return b ? *b : NULL;
}

static struct mgl_buffer *buffer_object(struct mgl_ctx *ctx, GLuint name, int create)
{
    if (!name) return NULL;
    struct mgl_share *s = ctx->share;
    pthread_mutex_lock(&s->lock);
    struct mgl_buffer *b = mgl_names_get(&s->buffers, name);
    if (!b && create) {
        b = calloc(1, sizeof(*b));
        b->name = name;
        b->usage = GL_STATIC_DRAW;
        mgl_names_put(&s->buffers, name, b);
    }
    pthread_mutex_unlock(&s->lock);
    return b;
}

struct mgl_buffer *mgl_buffer_named(struct mgl_ctx *ctx, GLuint name) { return buffer_object(ctx, name, 0); }
struct mgl_buffer *mgl_buffer_made(struct mgl_ctx *ctx, GLuint name) { return buffer_object(ctx, name, 1); }

void mgl_glGenBuffers(GLsizei n, GLuint *names)
{
    CTX;
    pthread_mutex_lock(&ctx->share->lock);
    for (GLsizei k = 0; k < n; ++k) names[k] = mgl_names_gen(&ctx->share->buffers);
    pthread_mutex_unlock(&ctx->share->lock);
}

void mgl_glBindBuffer(GLenum target, GLuint name)
{
    CTX;
    struct mgl_buffer **slot = binding(ctx, target);
    if (!slot) {
        mgl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    struct mgl_buffer *b = buffer_object(ctx, name, 1);
    if (b) b->created = 1;
    *slot = b;
    if (target == GL_ARRAY_BUFFER || target == GL_ELEMENT_ARRAY_BUFFER) ctx->dirty |= MGL_DIRTY_VERTEX;
}

void mgl_glBindBufferRange(GLenum target, GLuint index, GLuint name, GLintptr offset, GLsizeiptr size)
{
    CTX;
    if (target == GL_TRANSFORM_FEEDBACK_BUFFER) {
        mgl_transform_bind(ctx, index, buffer_object(ctx, name, 1), offset, size);
        return;
    }
    if (target != GL_UNIFORM_BUFFER) {
        mgl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if (index >= MGL_UNIFORM_BINDINGS) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    struct mgl_buffer *b = buffer_object(ctx, name, 1);
    ctx->ubo[index].buffer = b;
    ctx->ubo[index].offset = offset;
    ctx->ubo[index].size = size;
    ctx->uniform_buffer = b;
    ctx->dirty |= MGL_DIRTY_UNIFORMS;
}

void mgl_glBindBufferBase(GLenum target, GLuint index, GLuint name) { mgl_glBindBufferRange(target, index, name, 0, -1); }
void mgl_glBindBufferBaseEXT(GLenum target, GLuint index, GLuint name) { mgl_glBindBufferRange(target, index, name, 0, -1); }

void mgl_glBindBufferOffsetEXT(GLenum target, GLuint index, GLuint name, GLintptr offset)
{
    CTX;
    if (target != GL_TRANSFORM_FEEDBACK_BUFFER) {
        mgl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    struct mgl_buffer *b = buffer_object(ctx, name, 1);
    mgl_transform_bind(ctx, index, b, offset, b && b->size > offset ? b->size - offset : -1);
}

void mgl_glBufferData(GLenum target, GLsizeiptr size, const GLvoid *data, GLenum usage)
{
    CTX;
    struct mgl_buffer *b = mgl_bound_buffer(ctx, target);
    if (!b) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    if (size < 0) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    b->mapped = 0;
    ++b->version;
    b->usage = usage;
    if (!b->mtl || size > (GLsizeiptr)b->reserved || busy(ctx, b) || (b->used_serial && b->used_serial >= ctx->serial && ctx->cmd))
        mgl_buffer_storage(ctx, b, size);
    else
        b->size = size;
    if (data && b->data) memcpy(b->data, data, (size_t)size);
    tell(b);
    ctx->dirty |= MGL_DIRTY_VERTEX | MGL_DIRTY_UNIFORMS;
    if (b->bindable) ctx->dirty |= MGL_DIRTY_PIPELINE;
}

void mgl_glBufferDataARB(GLenum target, GLsizeiptr size, const GLvoid *data, GLenum usage) { mgl_glBufferData(target, size, data, usage); }

int mgl_gpu_writing(struct mgl_ctx *ctx, struct mgl_buffer *b)
{
    if (!b->gpu_write_serial) return 0;
    if (ctx->cmd && b->gpu_write_serial >= ctx->serial) return 1;
    return !mgl_serial_done(ctx, b->gpu_write_serial);
}

/* Waits until the processor can read what others write into a buffer. A serial of another context means nothing here. */
void mgl_buffer_readable(struct mgl_ctx *ctx, struct mgl_buffer *b)
{
    if (b->readbacks) mgl_buffer_resolve(ctx, b, 1);
    if (b->gpu_write_serial) mgl_wait_serial(ctx, MIN(b->gpu_write_serial, ctx->serial));
}

GLsizei mgl_indices_left(const struct mgl_buffer *b, uintptr_t offset, GLenum type)
{
    uintptr_t left = offset < (uintptr_t)b->size ? (uintptr_t)b->size - offset : 0;
    return (GLsizei)MIN(left / (type == GL_UNSIGNED_INT ? 4 : type == GL_UNSIGNED_SHORT ? 2 : 1), (uintptr_t)INT32_MAX);
}

static int used_by_gpu(struct mgl_ctx *ctx, struct mgl_buffer *b)
{
    if (!b->used_serial) return 0;
    if (ctx->cmd && b->used_serial >= ctx->serial) return 1;
    return busy(ctx, b);
}

void mgl_glBufferSubData(GLenum target, GLintptr offset, GLsizeiptr size, const GLvoid *data)
{
    CTX;
    struct mgl_buffer *b = mgl_bound_buffer(ctx, target);
    if (!b || !b->data) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    if (offset < 0 || size < 0 || offset + size > b->size) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    if (!data || !size) return;
    ++b->version;
    if (b->readbacks) mgl_buffer_resolve(ctx, b, 1);
    if (!used_by_gpu(ctx, b)) {
        memcpy(b->data + offset, data, (size_t)size);
        return;
    }
    if (offset == 0 && size == b->size && (!ctx->worker || ctx->worker_off)) { /* no worker takes away what the program was told */
        mgl_buffer_storage(ctx, b, size);
        memcpy(b->data, data, (size_t)size);
        ctx->dirty |= MGL_DIRTY_VERTEX | MGL_DIRTY_UNIFORMS;
        return;
    }
    id<MTLBuffer> staging = [ctx->device newBufferWithBytes:data length:(NSUInteger)size options:MTLResourceStorageModeShared];
    id<MTLBlitCommandEncoder> blit = mgl_blit_encoder(ctx);
    [blit copyFromBuffer:staging sourceOffset:0 toBuffer:b->mtl destinationOffset:(NSUInteger)offset size:(NSUInteger)size];
    [staging release];
    mgl_note_buffer_use(ctx, b);
    b->gpu_write_serial = b->used_serial;
    mgl_hand_over(ctx);
}

void mgl_glBufferSubDataARB(GLenum target, GLintptr offset, GLsizeiptr size, const GLvoid *data) { mgl_glBufferSubData(target, offset, size, data); }

void *mgl_glMapBufferRange(GLenum target, GLintptr offset, GLsizeiptr length, GLbitfield access)
{
    CTXV(NULL);
    struct mgl_buffer *b = mgl_bound_buffer(ctx, target);
    if (!b || b->mapped || !b->data) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return NULL;
    }
    if (offset < 0 || length < 0 || offset + length > b->size) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return NULL;
    }
    if (b->readbacks) mgl_buffer_resolve(ctx, b, !(access & GL_MAP_INVALIDATE_BUFFER_BIT));
    if (!(access & GL_MAP_UNSYNCHRONIZED_BIT) && !b->unserialized && used_by_gpu(ctx, b)) {
        if ((access & GL_MAP_INVALIDATE_BUFFER_BIT) && !(access & GL_MAP_READ_BIT)) {
            mgl_buffer_storage(ctx, b, b->size);
            ctx->dirty |= MGL_DIRTY_VERTEX | MGL_DIRTY_UNIFORMS;
        } else if (mgl_gpu_writing(ctx, b)) {
            mgl_wait_serial(ctx, b->used_serial);
        } else if (access & GL_MAP_WRITE_BIT) {
            if (b->size <= (64 << 20)) {
                const uint8_t *old = b->data;
                GLsizeiptr size = b->size;
                mgl_buffer_storage(ctx, b, size);
                if (b->data && old) memcpy(b->data, old, (size_t)size);
                ctx->dirty |= MGL_DIRTY_VERTEX | MGL_DIRTY_UNIFORMS;
            } else {
                mgl_wait_serial(ctx, b->used_serial);
            }
        }
    }
    b->mapped = 1;
    ++b->version;
    b->map_access = access;
    b->map_offset = offset;
    b->map_length = length;
    tell(b);
    return b->data + offset;
}

void *mgl_glMapBuffer(GLenum target, GLenum access)
{
    CTXV(NULL);
    struct mgl_buffer *b = mgl_bound_buffer(ctx, target);
    if (!b) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return NULL;
    }
    GLbitfield bits = access == GL_READ_ONLY ? GL_MAP_READ_BIT : access == GL_WRITE_ONLY ? GL_MAP_WRITE_BIT : GL_MAP_READ_BIT | GL_MAP_WRITE_BIT;
    return mgl_glMapBufferRange(target, 0, b->size, bits);
}

void *mgl_glMapBufferARB(GLenum target, GLenum access) { return mgl_glMapBuffer(target, access); }

GLboolean mgl_glUnmapBuffer(GLenum target)
{
    CTXV(GL_FALSE);
    struct mgl_buffer *b = mgl_bound_buffer(ctx, target);
    if (!b || !b->mapped) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return GL_FALSE;
    }
    b->mapped = b->told.mapped = 0;
    return GL_TRUE;
}

GLboolean mgl_glUnmapBufferARB(GLenum target) { return mgl_glUnmapBuffer(target); }

void mgl_glFlushMappedBufferRange(GLenum target, GLintptr offset, GLsizeiptr length)
{
    (void)target;
    (void)offset;
    (void)length;
}

void mgl_glFlushMappedBufferRangeAPPLE(GLenum target, GLintptr offset, GLsizeiptr size)
{
    (void)target;
    (void)offset;
    (void)size;
}

void mgl_glBufferParameteriAPPLE(GLenum target, GLenum pname, GLint param)
{
    CTX;
    struct mgl_buffer *b = mgl_bound_buffer(ctx, target);
    if (!b) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    if (pname == GL_BUFFER_SERIALIZED_MODIFY_APPLE) b->unserialized = !param;
    else if (pname != 0x8A13) mgl_error(ctx, GL_INVALID_ENUM);
}

void mgl_glGetBufferParameteriv(GLenum target, GLenum pname, GLint *out)
{
    CTX;
    struct mgl_buffer *b = mgl_bound_buffer(ctx, target);
    if (!b) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    switch (pname) {
    case GL_BUFFER_SIZE: *out = (GLint)b->size; break;
    case GL_BUFFER_USAGE: *out = (GLint)b->usage; break;
    case GL_BUFFER_MAPPED: *out = b->mapped; break;
    case GL_BUFFER_ACCESS: *out = b->map_access & GL_MAP_READ_BIT ? (b->map_access & GL_MAP_WRITE_BIT ? GL_READ_WRITE : GL_READ_ONLY) : GL_WRITE_ONLY; break;
    case GL_BUFFER_ACCESS_FLAGS: *out = (GLint)b->map_access; break;
    case GL_BUFFER_MAP_OFFSET: *out = (GLint)b->map_offset; break;
    case GL_BUFFER_MAP_LENGTH: *out = (GLint)b->map_length; break;
    default: mgl_error(ctx, GL_INVALID_ENUM); break;
    }
}

void mgl_glGetBufferSubData(GLenum target, GLintptr offset, GLsizeiptr size, GLvoid *data)
{
    CTX;
    struct mgl_buffer *b = mgl_bound_buffer(ctx, target);
    if (!b || !b->data || offset < 0 || offset + size > b->size) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    mgl_buffer_resolve(ctx, b, 1);
    if (used_by_gpu(ctx, b)) mgl_wait_serial(ctx, b->used_serial);
    memcpy(data, b->data + offset, (size_t)size);
}

void mgl_glCopyBufferSubData(GLenum rt, GLenum wt, GLintptr ro, GLintptr wo, GLsizeiptr size)
{
    CTX;
    struct mgl_buffer *r = mgl_bound_buffer(ctx, rt), *w = mgl_bound_buffer(ctx, wt);
    if (!r || !w || !r->mtl || !w->mtl) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    id<MTLBlitCommandEncoder> blit = mgl_blit_encoder(ctx);
    [blit copyFromBuffer:r->mtl sourceOffset:(NSUInteger)ro toBuffer:w->mtl destinationOffset:(NSUInteger)wo size:(NSUInteger)size];
    mgl_note_buffer_use(ctx, r);
    mgl_note_buffer_use(ctx, w);
    w->gpu_write_serial = w->used_serial;
    mgl_hand_over(ctx);
}

GLboolean mgl_glIsBuffer(GLuint name)
{
    CTXV(GL_FALSE);
    struct mgl_buffer *b = buffer_object(ctx, name, 0);
    return (GLboolean)(b && b->created);
}

static void unbind_buffer(struct mgl_ctx *ctx, struct mgl_buffer *b)
{
    if (b->bindable) ctx->dirty |= MGL_DIRTY_PIPELINE;
    struct mgl_buffer **all[] = {&ctx->array_buffer, &ctx->uniform_buffer, &ctx->pack_buffer, &ctx->unpack_buffer,
                                 &ctx->copy_read, &ctx->copy_write, &ctx->texture_buffer, &ctx->vao->elements,
                                 &ctx->transform.buffer, &ctx->bindable_buffer};
    for (size_t k = 0; k < sizeof(all) / sizeof(all[0]); ++k)
        if (*all[k] == b) *all[k] = NULL;
    for (int k = 0; k < MGL_UNIFORM_BINDINGS; ++k)
        if (ctx->ubo[k].buffer == b) ctx->ubo[k].buffer = NULL;
    for (int k = 0; k < MGL_TRANSFORM_BINDINGS; ++k)
        if (ctx->transform.bindings[k].buffer == b) ctx->transform.bindings[k].buffer = NULL;
    for (int k = 0; k < MGL_ATTRIBS; ++k)
        if (ctx->vao->attribs[k].buffer == b) ctx->vao->attribs[k].buffer = NULL;
    for (int k = 0; ctx->vao->others && k < MGL_ATTRIBS; ++k)
        if (ctx->vao->others[k].buffer == b) ctx->vao->others[k].buffer = NULL;
    if (ctx->ffp) mgl_forget_buffer(ctx->ffp, b);
}

void mgl_glDeleteBuffers(GLsizei n, const GLuint *names)
{
    CTX;
    for (GLsizei k = 0; k < n; ++k) {
        if (!names[k]) continue;
        pthread_mutex_lock(&ctx->share->lock);
        struct mgl_buffer *b = mgl_names_remove(&ctx->share->buffers, names[k]);
        pthread_mutex_unlock(&ctx->share->lock);
        if (!b) continue;
        atomic_fetch_add(&ctx->share->buffer_deletes, 1);
        unbind_buffer(ctx, b);
        mgl_buffer_resolve(ctx, b, 0);
        retire_storage(ctx, b);
        free(b);
    }
    ctx->dirty |= MGL_DIRTY_VERTEX | MGL_DIRTY_UNIFORMS;
}

void mgl_glGenBuffersARB(GLsizei n, GLuint *names) { mgl_glGenBuffers(n, names); }
void mgl_glBindBufferARB(GLenum target, GLuint name) { mgl_glBindBuffer(target, name); }
void mgl_glDeleteBuffersARB(GLsizei n, const GLuint *names) { mgl_glDeleteBuffers(n, names); }

void mgl_glGenVertexArrays(GLsizei n, GLuint *names)
{
    CTX;
    for (GLsizei k = 0; k < n; ++k) {
        names[k] = mgl_names_gen(&ctx->vaos);
        struct mgl_vao *v = calloc(1, sizeof(*v));
        v->name = names[k];
        mgl_names_put(&ctx->vaos, names[k], v);
    }
}

void mgl_glBindVertexArray(GLuint name)
{
    CTX;
    struct mgl_vao *v = name ? mgl_names_get(&ctx->vaos, name) : &ctx->default_vao;
    if (!v) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    if (v != ctx->vao) {
        ctx->vao = v;
        ctx->dirty |= MGL_DIRTY_VERTEX | MGL_DIRTY_PIPELINE;
    }
}

void mgl_glDeleteVertexArrays(GLsizei n, const GLuint *names)
{
    CTX;
    for (GLsizei k = 0; k < n; ++k) {
        struct mgl_vao *v = mgl_names_remove(&ctx->vaos, names[k]);
        if (!v) continue;
        if (ctx->vao == v) ctx->vao = &ctx->default_vao;
        free(v->others);
        free(v);
    }
}

GLboolean mgl_glIsVertexArray(GLuint name)
{
    CTXV(GL_FALSE);
    return (GLboolean)(mgl_names_get(&ctx->vaos, name) != NULL);
}

struct mgl_attrib *mgl_vao_array(struct mgl_vao *v, unsigned index, int fixed)
{
    if (!v->used) {
        v->used = 1;
        v->fixed = fixed ? 0xffff : 0;
    }
    if ((v->fixed >> index & 1) == fixed) return &v->attribs[index];
    if (!v->others) v->others = calloc(MGL_ATTRIBS, sizeof(*v->others));
    return &v->others[index];
}

const struct mgl_attrib *mgl_vao_kept(const struct mgl_vao *v, unsigned index, int fixed)
{
    static const struct mgl_attrib none;
    if (!v->used || (v->fixed >> index & 1) == fixed) return &v->attribs[index];
    return v->others ? &v->others[index] : &none;
}

static void arrays_of(struct mgl_program *p)
{
    p->arrays_read = p->arrays_fixed = 0;
    for (int k = 0; k < p->sl.nattributes; ++k) {
        const struct mgl_sl_attribute *a = &p->sl.attributes[k];
        if (a->location < 0 || a->location >= MGL_ATTRIBS) continue;
        p->arrays_read |= (uint16_t)(1u << a->location);
        if (!strncmp(a->name, "mgl_", 4) && strncmp(a->name, "mgl_Attrib", 10)) p->arrays_fixed |= (uint16_t)(1u << a->location);
    }
    p->arrays_serial = p->serial + 1;
}

unsigned mgl_arrays_read(struct mgl_ctx *ctx)
{
    struct mgl_program *p = mgl_vertex_translated(ctx);
    if (p && p->arrays_serial != p->serial + 1) arrays_of(p);
    return p ? p->arrays_read : 0;
}

/* Puts the arrays that the vertex program reads into attribs. Positions may come from either kind, weights too. */
void mgl_vao_choose(struct mgl_ctx *ctx)
{
    struct mgl_vao *v = ctx->vao;
    struct mgl_program *p = mgl_vertex_translated(ctx);
    if (p && p->arrays_serial != p->serial + 1) arrays_of(p);
    unsigned read = p ? p->arrays_read : 0, flip = 0;
    for (unsigned k = 0; k < MGL_ATTRIBS; ++k) {
        const struct mgl_attrib *here = &v->attribs[k], *there = &v->others[k];
        int fixed = v->fixed >> k & 1, want = p ? p->arrays_fixed >> k & 1 : fixed;
        if (!(read >> k & 1)) flip |= (unsigned)(ctx->listing && !here->enabled && there->enabled) << k;
        else if (k == MGL_ATTRIB_VERTEX || (k == MGL_ATTRIB_WEIGHT && !want)) flip |= (unsigned)(want == fixed ? !here->enabled && there->enabled : there->enabled || !here->enabled) << k;
        else flip |= (unsigned)(want != fixed) << k;
    }
    if (!flip) return;
    for (unsigned k = 0; k < MGL_ATTRIBS; ++k) {
        if (!(flip >> k & 1)) continue;
        struct mgl_attrib a = v->attribs[k];
        v->attribs[k] = v->others[k];
        v->others[k] = a;
    }
    v->fixed ^= (uint16_t)flip;
    ctx->dirty |= MGL_DIRTY_VERTEX | MGL_DIRTY_PIPELINE;
}

void mgl_glEnableVertexAttribArray(GLuint index)
{
    CTX;
    if (index >= MGL_ATTRIBS) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    mgl_vao_array(ctx->vao, index, 0)->enabled = 1;
    ctx->dirty |= MGL_DIRTY_VERTEX | MGL_DIRTY_PIPELINE;
}

void mgl_glDisableVertexAttribArray(GLuint index)
{
    CTX;
    if (index >= MGL_ATTRIBS) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    if (!mgl_vao_kept(ctx->vao, index, 0)->enabled) return;
    mgl_vao_array(ctx->vao, index, 0)->enabled = 0;
    ctx->dirty |= MGL_DIRTY_VERTEX | MGL_DIRTY_PIPELINE;
}

void mgl_glEnableVertexAttribArrayARB(GLuint index) { mgl_glEnableVertexAttribArray(index); }
void mgl_glDisableVertexAttribArrayARB(GLuint index) { mgl_glDisableVertexAttribArray(index); }

static void attrib_pointer(GLuint index, GLint size, GLenum type, GLboolean normalized, GLboolean integer, GLsizei stride,
                           const GLvoid *pointer)
{
    CTX;
    if (index >= MGL_ATTRIBS) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    struct mgl_attrib *a = mgl_vao_array(ctx->vao, index, 0);
    a->buffer = ctx->array_buffer;
    a->size = size;
    a->type = type;
    a->normalized = normalized;
    a->integer = integer;
    a->stride = stride;
    a->offset = (uintptr_t)pointer;
    ctx->dirty |= MGL_DIRTY_VERTEX | MGL_DIRTY_PIPELINE;
}

void mgl_glVertexAttribPointer(GLuint index, GLint size, GLenum type, GLboolean normalized, GLsizei stride, const GLvoid *pointer)
{
    attrib_pointer(index, size, type, normalized, GL_FALSE, stride, pointer);
}

void mgl_glVertexAttribPointerARB(GLuint index, GLint size, GLenum type, GLboolean normalized, GLsizei stride, const GLvoid *pointer)
{
    attrib_pointer(index, size, type, normalized, GL_FALSE, stride, pointer);
}

void mgl_glVertexAttribIPointer(GLuint index, GLint size, GLenum type, GLsizei stride, const GLvoid *pointer)
{
    attrib_pointer(index, size, type, GL_FALSE, GL_TRUE, stride, pointer);
}

void mgl_glVertexAttribDivisor(GLuint index, GLuint divisor)
{
    CTX;
    if (index >= MGL_ATTRIBS) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    if (mgl_vao_kept(ctx->vao, index, 0)->divisor == divisor) return;
    mgl_vao_array(ctx->vao, index, 0)->divisor = divisor;
    ctx->dirty |= MGL_DIRTY_VERTEX | MGL_DIRTY_PIPELINE;
}

void mgl_glVertexAttribDivisorARB(GLuint index, GLuint divisor) { mgl_glVertexAttribDivisor(index, divisor); }

void mgl_glVertexAttrib4f(GLuint index, GLfloat x, GLfloat y, GLfloat z, GLfloat w)
{
    CTX;
    if (index >= MGL_ATTRIBS) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    if (ctx->listing) {
        GLfloat a[5] = {(GLfloat)index, x, y, z, w};
        if (mgl_list_record(ctx, MGL_OP_GENERIC, a, 5)) return;
    }
    if (!index && ctx->ffp && ctx->ffp->imm.active) {
        mgl_imm_vertex(ctx, x, y, z, w);
        return;
    }
    ctx->current_attrib[index][0] = x;
    ctx->current_attrib[index][1] = y;
    ctx->current_attrib[index][2] = z;
    ctx->current_attrib[index][3] = w;
    ctx->dirty |= MGL_DIRTY_CURRENT;
}

void mgl_glVertexAttrib4fv(GLuint index, const GLfloat *v) { mgl_glVertexAttrib4f(index, v[0], v[1], v[2], v[3]); }
void mgl_glVertexAttrib3f(GLuint index, GLfloat x, GLfloat y, GLfloat z) { mgl_glVertexAttrib4f(index, x, y, z, 1); }
void mgl_glVertexAttrib3fv(GLuint index, const GLfloat *v) { mgl_glVertexAttrib4f(index, v[0], v[1], v[2], 1); }
void mgl_glVertexAttrib2f(GLuint index, GLfloat x, GLfloat y) { mgl_glVertexAttrib4f(index, x, y, 0, 1); }
void mgl_glVertexAttrib2fv(GLuint index, const GLfloat *v) { mgl_glVertexAttrib4f(index, v[0], v[1], 0, 1); }
void mgl_glVertexAttrib1f(GLuint index, GLfloat x) { mgl_glVertexAttrib4f(index, x, 0, 0, 1); }
void mgl_glVertexAttrib1fv(GLuint index, const GLfloat *v) { mgl_glVertexAttrib4f(index, v[0], 0, 0, 1); }

void mgl_glGetVertexAttribiv(GLuint index, GLenum pname, GLint *out)
{
    CTX;
    if (index >= MGL_ATTRIBS) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    const struct mgl_attrib *a = mgl_vao_kept(ctx->vao, index, 0);
    switch (pname) {
    case GL_VERTEX_ATTRIB_ARRAY_ENABLED: *out = a->enabled; break;
    case GL_VERTEX_ATTRIB_ARRAY_SIZE: *out = a->size ? a->size : 4; break;
    case GL_VERTEX_ATTRIB_ARRAY_STRIDE: *out = a->stride; break;
    case GL_VERTEX_ATTRIB_ARRAY_TYPE: *out = a->type ? (GLint)a->type : GL_FLOAT; break;
    case GL_VERTEX_ATTRIB_ARRAY_NORMALIZED: *out = a->normalized; break;
    case GL_VERTEX_ATTRIB_ARRAY_INTEGER: *out = a->integer; break;
    case GL_VERTEX_ATTRIB_ARRAY_DIVISOR: *out = (GLint)a->divisor; break;
    case GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING: *out = a->buffer ? (GLint)a->buffer->name : 0; break;
    case GL_CURRENT_VERTEX_ATTRIB:
        for (int k = 0; k < 4; ++k) out[k] = (GLint)ctx->current_attrib[index][k];
        break;
    default: {
        GLfloat *v = malloc(sizeof(GLfloat) * 4 * 30 * 30);
        int n = mgl_attrib_map_get(ctx, index, pname, v);
        for (int k = 0; k < n; ++k) out[k] = (GLint)lroundf(v[k]);
        free(v);
        if (!n) mgl_error(ctx, GL_INVALID_ENUM);
        break;
    }
    }
}

void mgl_glGetVertexAttribfv(GLuint index, GLenum pname, GLfloat *out)
{
    CTX;
    if (pname == GL_CURRENT_VERTEX_ATTRIB && index < MGL_ATTRIBS) {
        memcpy(out, ctx->current_attrib[index], sizeof(GLfloat) * 4);
        return;
    }
    if (index < MGL_ATTRIBS && mgl_attrib_map_get(ctx, index, pname, out)) return;
    GLint v = (GLint)*out;
    mgl_glGetVertexAttribiv(index, pname, &v);
    if (index < MGL_ATTRIBS) *out = (GLfloat)v;
}

void mgl_glGetVertexAttribPointerv(GLuint index, GLenum pname, GLvoid **out)
{
    CTX;
    if (index >= MGL_ATTRIBS || pname != GL_VERTEX_ATTRIB_ARRAY_POINTER) {
        mgl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    *out = (GLvoid *)mgl_vao_kept(ctx->vao, index, 0)->offset;
}

/* integer attributes: the bits of the integers in the place of the floats */

static void attrib_integer(GLuint index, GLint x, GLint y, GLint z, GLint w)
{
    CTX;
    if (index >= MGL_ATTRIBS) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    GLint v[4] = {x, y, z, w};
    GLfloat bits[4];
    memcpy(bits, v, sizeof(bits));
    mgl_glVertexAttrib4f(index, bits[0], bits[1], bits[2], bits[3]);
}

void mgl_glVertexAttribI1i(GLuint index, GLint x) { attrib_integer(index, x, 0, 0, 1); }
void mgl_glVertexAttribI1iv(GLuint index, const GLint *v) { attrib_integer(index, v[0], 0, 0, 1); }
void mgl_glVertexAttribI2i(GLuint index, GLint x, GLint y) { attrib_integer(index, x, y, 0, 1); }
void mgl_glVertexAttribI2iv(GLuint index, const GLint *v) { attrib_integer(index, v[0], v[1], 0, 1); }
void mgl_glVertexAttribI3i(GLuint index, GLint x, GLint y, GLint z) { attrib_integer(index, x, y, z, 1); }
void mgl_glVertexAttribI3iv(GLuint index, const GLint *v) { attrib_integer(index, v[0], v[1], v[2], 1); }
void mgl_glVertexAttribI4i(GLuint index, GLint x, GLint y, GLint z, GLint w) { attrib_integer(index, x, y, z, w); }
void mgl_glVertexAttribI4iv(GLuint index, const GLint *v) { attrib_integer(index, v[0], v[1], v[2], v[3]); }
void mgl_glVertexAttribI1ui(GLuint index, GLuint x) { attrib_integer(index, (GLint)x, 0, 0, 1); }
void mgl_glVertexAttribI1uiv(GLuint index, const GLuint *v) { attrib_integer(index, (GLint)v[0], 0, 0, 1); }
void mgl_glVertexAttribI2ui(GLuint index, GLuint x, GLuint y) { attrib_integer(index, (GLint)x, (GLint)y, 0, 1); }
void mgl_glVertexAttribI2uiv(GLuint index, const GLuint *v) { attrib_integer(index, (GLint)v[0], (GLint)v[1], 0, 1); }
void mgl_glVertexAttribI3ui(GLuint index, GLuint x, GLuint y, GLuint z) { attrib_integer(index, (GLint)x, (GLint)y, (GLint)z, 1); }
void mgl_glVertexAttribI3uiv(GLuint index, const GLuint *v) { attrib_integer(index, (GLint)v[0], (GLint)v[1], (GLint)v[2], 1); }
void mgl_glVertexAttribI4ui(GLuint index, GLuint x, GLuint y, GLuint z, GLuint w) { attrib_integer(index, (GLint)x, (GLint)y, (GLint)z, (GLint)w); }
void mgl_glVertexAttribI4uiv(GLuint index, const GLuint *v) { attrib_integer(index, (GLint)v[0], (GLint)v[1], (GLint)v[2], (GLint)v[3]); }
void mgl_glVertexAttribI4bv(GLuint index, const GLbyte *v) { attrib_integer(index, v[0], v[1], v[2], v[3]); }
void mgl_glVertexAttribI4sv(GLuint index, const GLshort *v) { attrib_integer(index, v[0], v[1], v[2], v[3]); }
void mgl_glVertexAttribI4ubv(GLuint index, const GLubyte *v) { attrib_integer(index, v[0], v[1], v[2], v[3]); }
void mgl_glVertexAttribI4usv(GLuint index, const GLushort *v) { attrib_integer(index, v[0], v[1], v[2], v[3]); }

void mgl_glGetVertexAttribIiv(GLuint index, GLenum pname, GLint *out)
{
    CTX;
    if (pname == GL_CURRENT_VERTEX_ATTRIB && index < MGL_ATTRIBS) memcpy(out, ctx->current_attrib[index], sizeof(GLint) * 4);
    else mgl_glGetVertexAttribiv(index, pname, out);
}

void mgl_glGetVertexAttribIuiv(GLuint index, GLenum pname, GLuint *out) { mgl_glGetVertexAttribIiv(index, pname, (GLint *)out); }

/* textures */

MTLPixelFormat mgl_pixel_format(GLenum f)
{
    switch (f) {
    case GL_RGBA8: case GL_RGBA: case 4: case GL_RGB8: case GL_RGB: case 3: case GL_RGB5: case GL_RGBA4: case GL_RGB5_A1:
    case GL_RGBA2: case GL_R3_G3_B2: case GL_RGB4: case GL_COMPRESSED_RGB: case GL_COMPRESSED_RGBA:
        return MTLPixelFormatRGBA8Unorm;
    case GL_SRGB8_ALPHA8: case GL_SRGB_ALPHA: case GL_SRGB8: case GL_SRGB: case GL_COMPRESSED_SRGB: case GL_COMPRESSED_SRGB_ALPHA:
        return MTLPixelFormatRGBA8Unorm_sRGB;
    case GL_RGBA16F: case GL_RGB16F: return MTLPixelFormatRGBA16Float;
    case GL_RGBA32F: case GL_RGB32F: return MTLPixelFormatRGBA32Float;
    case GL_RG16F: return MTLPixelFormatRG16Float;
    case GL_R16F: return MTLPixelFormatR16Float;
    case GL_R32F: return MTLPixelFormatR32Float;
    case GL_RG32F: return MTLPixelFormatRG32Float;
    case GL_R8: case GL_RED: case 1: return MTLPixelFormatR8Unorm;
    case GL_RG8: case GL_RG: case 2: return MTLPixelFormatRG8Unorm;
    case GL_R16: return MTLPixelFormatR16Unorm;
    case GL_RG16: return MTLPixelFormatRG16Unorm;
    case GL_RGBA16: case GL_RGB16: return MTLPixelFormatRGBA16Unorm;
    case GL_R8_SNORM: return MTLPixelFormatR8Snorm;
    case GL_RG8_SNORM: return MTLPixelFormatRG8Snorm;
    case GL_RGBA8_SNORM: case GL_RGB8_SNORM: return MTLPixelFormatRGBA8Snorm;
    case GL_RGB10_A2: return MTLPixelFormatRGB10A2Unorm;
    case GL_RGB10_A2UI: return MTLPixelFormatRGB10A2Uint;
    case GL_R11F_G11F_B10F: return MTLPixelFormatRG11B10Float;
    case GL_RGB9_E5: return MTLPixelFormatRGB9E5Float;
    case GL_R8UI: return MTLPixelFormatR8Uint;
    case GL_R8I: return MTLPixelFormatR8Sint;
    case GL_R16UI: return MTLPixelFormatR16Uint;
    case GL_R16I: return MTLPixelFormatR16Sint;
    case GL_R32UI: return MTLPixelFormatR32Uint;
    case GL_R32I: return MTLPixelFormatR32Sint;
    case GL_RG8UI: return MTLPixelFormatRG8Uint;
    case GL_RG8I: return MTLPixelFormatRG8Sint;
    case GL_RG16UI: return MTLPixelFormatRG16Uint;
    case GL_RG16I: return MTLPixelFormatRG16Sint;
    case GL_RG32UI: return MTLPixelFormatRG32Uint;
    case GL_RG32I: return MTLPixelFormatRG32Sint;
    case GL_RGBA8UI: case GL_RGB8UI: return MTLPixelFormatRGBA8Uint;
    case GL_RGBA8I: case GL_RGB8I: return MTLPixelFormatRGBA8Sint;
    case GL_RGBA16UI: case GL_RGB16UI: return MTLPixelFormatRGBA16Uint;
    case GL_RGBA16I: case GL_RGB16I: return MTLPixelFormatRGBA16Sint;
    case GL_RGBA32UI: case GL_RGB32UI: return MTLPixelFormatRGBA32Uint;
    case GL_RGBA32I: case GL_RGB32I: return MTLPixelFormatRGBA32Sint;
    case GL_DEPTH_COMPONENT16: return MTLPixelFormatDepth16Unorm;
    case GL_DEPTH_COMPONENT: case GL_DEPTH_COMPONENT24: case GL_DEPTH_COMPONENT32: case GL_DEPTH_COMPONENT32F:
        return MTLPixelFormatDepth32Float;
    case GL_DEPTH_STENCIL: case GL_DEPTH24_STENCIL8: case GL_DEPTH32F_STENCIL8:
        return MTLPixelFormatDepth32Float_Stencil8;
    case GL_STENCIL_INDEX8: case GL_STENCIL_INDEX: return MTLPixelFormatStencil8;
    case GL_COMPRESSED_RGB_S3TC_DXT1_EXT: case GL_COMPRESSED_RGBA_S3TC_DXT1_EXT: return MTLPixelFormatBC1_RGBA;
    case GL_COMPRESSED_RGBA_S3TC_DXT3_EXT: return MTLPixelFormatBC2_RGBA;
    case GL_COMPRESSED_RGBA_S3TC_DXT5_EXT: return MTLPixelFormatBC3_RGBA;
    case 0x8C4C: case 0x8C4D: return MTLPixelFormatBC1_RGBA_sRGB;
    case 0x8C4E: return MTLPixelFormatBC2_RGBA_sRGB;
    case 0x8C4F: return MTLPixelFormatBC3_RGBA_sRGB;
    case GL_COMPRESSED_RED_RGTC1: return MTLPixelFormatBC4_RUnorm;
    case GL_COMPRESSED_SIGNED_RED_RGTC1: return MTLPixelFormatBC4_RSnorm;
    case GL_COMPRESSED_RG_RGTC2: return MTLPixelFormatBC5_RGUnorm;
    case GL_COMPRESSED_SIGNED_RG_RGTC2: return MTLPixelFormatBC5_RGSnorm;
    case 0x8E8C: return MTLPixelFormatBC7_RGBAUnorm;
    case 0x8E8D: return MTLPixelFormatBC7_RGBAUnorm_sRGB;
    case 0x8E8E: return MTLPixelFormatBC6H_RGBFloat;
    case 0x8E8F: return MTLPixelFormatBC6H_RGBUfloat;
    case 0x8040: case 0x1909: case 0x803F: case 0x84EA: return MTLPixelFormatR8Unorm;
    case 0x8045: case 0x190A: case 0x8043: case 0x8044: case 0x84EB:
        return MTLPixelFormatRG8Unorm;
    case 0x803C: case 0x1906: case 0x803B: case 0x84E9: return MTLPixelFormatR8Unorm;
    case 0x804B: case 0x8049: case 0x804A: case 0x84EC: return MTLPixelFormatR8Unorm;
    case 0x8041: case 0x8042: case 0x803D: case 0x803E: case 0x804C: case 0x804D: return MTLPixelFormatR16Unorm;
    case 0x8046: case 0x8047: case 0x8048: return MTLPixelFormatRG16Unorm;
    case GL_COMPRESSED_RED: return MTLPixelFormatBC4_RUnorm;
    case GL_COMPRESSED_RG: case 0x8837 /* GL_COMPRESSED_LUMINANCE_ALPHA_3DC_ATI */: return MTLPixelFormatBC5_RGUnorm;
    case 0x8D72: case 0x8D73: case 0x8D74: return MTLPixelFormatR32Uint;
    case 0x8D78: case 0x8D79: case 0x8D7A: return MTLPixelFormatR16Uint;
    case 0x8D7E: case 0x8D7F: case 0x8D80: return MTLPixelFormatR8Uint;
    case 0x8D84: case 0x8D85: case 0x8D86: return MTLPixelFormatR32Sint;
    case 0x8D8A: case 0x8D8B: case 0x8D8C: return MTLPixelFormatR16Sint;
    case 0x8D90: case 0x8D91: case 0x8D92: return MTLPixelFormatR8Sint;
    case 0x8D75: return MTLPixelFormatRG32Uint;
    case 0x8D7B: return MTLPixelFormatRG16Uint;
    case 0x8D81: return MTLPixelFormatRG8Uint;
    case 0x8D87: return MTLPixelFormatRG32Sint;
    case 0x8D8D: return MTLPixelFormatRG16Sint;
    case 0x8D93: return MTLPixelFormatRG8Sint;
    case GL_RGB10: return MTLPixelFormatRGB10A2Unorm;
    case GL_RGB12: case GL_RGBA12: return MTLPixelFormatRGBA16Unorm;
    case 0x8816: case 0x8817: case 0x8818: return MTLPixelFormatR32Float;
    case 0x8819: return MTLPixelFormatRG32Float;
    case 0x881C: case 0x881D: case 0x881E: return MTLPixelFormatR16Float;
    case 0x881F: return MTLPixelFormatRG16Float;
    case 0x8C46: case 0x8C47: case 0x8C4A: return MTLPixelFormatR8Unorm_sRGB;
    case 0x8C44: case 0x8C45: case 0x8C4B: return MTLPixelFormatRGBA8Unorm_sRGB;
    case 0x8D62 /* GL_RGB565 */: case 0x80E1 /* GL_BGRA */: case 0x80E0 /* GL_BGR */: return MTLPixelFormatRGBA8Unorm;
    default: return MTLPixelFormatInvalid;
    }
}

int mgl_format_is_depth(MTLPixelFormat f)
{
    return f == MTLPixelFormatDepth16Unorm || f == MTLPixelFormatDepth32Float || f == MTLPixelFormatDepth32Float_Stencil8 ||
           f == MTLPixelFormatStencil8;
}

int mgl_format_has_stencil(MTLPixelFormat f)
{
    return f == MTLPixelFormatDepth32Float_Stencil8 || f == MTLPixelFormatStencil8;
}

static int compressed(MTLPixelFormat f)
{
    return (f >= MTLPixelFormatBC1_RGBA && f <= MTLPixelFormatBC7_RGBAUnorm_sRGB);
}

int mgl_format_compressed(MTLPixelFormat f) { return compressed(f); }

static int block_bytes(MTLPixelFormat f)
{
    switch (f) {
    case MTLPixelFormatBC1_RGBA: case MTLPixelFormatBC1_RGBA_sRGB: case MTLPixelFormatBC4_RUnorm: case MTLPixelFormatBC4_RSnorm:
        return 8;
    default:
        return 16;
    }
}

static int texel_bytes(MTLPixelFormat f)
{
    switch (f) {
    case MTLPixelFormatR8Unorm: case MTLPixelFormatR8Snorm: case MTLPixelFormatR8Uint: case MTLPixelFormatR8Sint:
    case MTLPixelFormatStencil8: case MTLPixelFormatA8Unorm: case MTLPixelFormatR8Unorm_sRGB:
        return 1;
    case MTLPixelFormatRG8Unorm: case MTLPixelFormatRG8Snorm: case MTLPixelFormatRG8Uint: case MTLPixelFormatRG8Sint:
    case MTLPixelFormatR16Float: case MTLPixelFormatR16Unorm: case MTLPixelFormatR16Uint: case MTLPixelFormatR16Sint:
    case MTLPixelFormatDepth16Unorm:
        return 2;
    case MTLPixelFormatRGBA16Float: case MTLPixelFormatRGBA16Unorm: case MTLPixelFormatRGBA16Uint: case MTLPixelFormatRGBA16Sint:
    case MTLPixelFormatRG32Float: case MTLPixelFormatRG32Uint: case MTLPixelFormatRG32Sint:
        return 8;
    case MTLPixelFormatRGBA32Float: case MTLPixelFormatRGBA32Uint: case MTLPixelFormatRGBA32Sint:
        return 16;
    case MTLPixelFormatDepth32Float_Stencil8:
        return 8;
    default:
        return 4;
    }
}

int mgl_texel_bytes(MTLPixelFormat f) { return compressed(f) ? block_bytes(f) : texel_bytes(f); }

static GLenum base_target(GLenum target)
{
    if (target >= GL_TEXTURE_CUBE_MAP_POSITIVE_X && target <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z) return GL_TEXTURE_CUBE_MAP;
    return target;
}

int mgl_target_slot(GLenum target)
{
    switch (base_target(target)) {
    case GL_TEXTURE_1D: return 0;
    case GL_TEXTURE_2D: return 1;
    case GL_TEXTURE_3D: return 2;
    case GL_TEXTURE_CUBE_MAP: return 3;
    case GL_TEXTURE_RECTANGLE: return 4;
    case GL_TEXTURE_2D_ARRAY: return 5;
    case GL_TEXTURE_BUFFER: return 6;
    case GL_TEXTURE_2D_MULTISAMPLE: return 7;
    default: return -1;
    }
}

void mgl_sampler_defaults(struct mgl_sampler_params *p, GLenum target)
{
    memset(p, 0, sizeof(*p));
    int rect = target == GL_TEXTURE_RECTANGLE;
    p->min_filter = rect ? GL_LINEAR : GL_NEAREST_MIPMAP_LINEAR;
    p->mag_filter = GL_LINEAR;
    p->wrap[0] = p->wrap[1] = p->wrap[2] = rect ? GL_CLAMP_TO_EDGE : GL_REPEAT;
    p->min_lod = -1000;
    p->max_lod = 1000;
    p->anisotropy = 1;
    p->compare_mode = GL_NONE;
    p->compare_func = GL_LEQUAL;
}

struct mgl_texture *mgl_new_texture(struct mgl_ctx *ctx, uint32_t name, GLenum target)
{
    (void)ctx;
    struct mgl_texture *t = calloc(1, sizeof(*t));
    t->name = name;
    t->target = target;
    t->max_level = 1000;
    t->refs = 1;
    t->priority = 1;
    t->depth_mode = GL_LUMINANCE;
    t->swizzle[0] = t->asked_swizzle[0] = GL_RED;
    t->swizzle[1] = t->asked_swizzle[1] = GL_GREEN;
    t->swizzle[2] = t->asked_swizzle[2] = GL_BLUE;
    t->swizzle[3] = t->asked_swizzle[3] = GL_ALPHA;
    mgl_sampler_defaults(&t->sampler, target);
    return t;
}

void mgl_texture_forget(struct mgl_texture *t)
{
    if (!t->kept) return;
    for (int k = 0; k < 16; ++k) free(t->kept->bytes[k]);
    free(t->kept);
    t->kept = NULL;
}

static void keep_upload(struct mgl_texture *t, int level, int x, int y, int w, int h, const uint8_t *in, size_t row)
{
    struct mgl_kept *kept = t->kept;
    uint8_t *to = kept->bytes[level];
    if (!to) return;
    size_t texel = (size_t)mgl_texel_bytes(t->format), wide = (size_t)kept->width[level] * texel;
    if (t->drawn || ++kept->unread > 64 || x < 0 || y < 0 || x + w > kept->width[level] || y + h > kept->height[level]) {
        mgl_texture_forget(t);
        return;
    }
    for (int r = 0; r < h; ++r) memcpy(to + (size_t)(y + r) * wide + (size_t)x * texel, in + (size_t)r * row, (size_t)w * texel);
}

void mgl_texture_retire_metal(struct mgl_ctx *ctx, struct mgl_texture *t)
{
    mgl_target_renewed(ctx, t);
    mgl_texture_forget(t);
    t->clear.color = t->clear.depth = t->clear.stencil = 0;
    [t->mtl release];
    [t->view release];
    [t->twin release];
    [t->linear release];
    [t->undecoded release];
    for (int k = 0; k < t->resolve_count; ++k) [t->resolve_ring[k] release];
    t->resolve_count = t->resolve_last = 0;
    t->mtl = t->view = t->twin = t->linear = t->undecoded = nil;
    t->twin_fresh = 0;
    memset(t->filled, 0, sizeof(t->filled));
    memset(t->empty, 0, sizeof(t->empty));
    t->any_empty = 0;
}

/* the same levels in another Metal texture */
static void replace_metal(struct mgl_ctx *ctx, struct mgl_texture *t, id<MTLTexture> fresh)
{
    uint16_t levels[2][6];
    memcpy(levels[0], t->filled, sizeof(levels[0]));
    memcpy(levels[1], t->empty, sizeof(levels[1]));
    int any = t->any_empty;
    mgl_texture_retire_metal(ctx, t);
    memcpy(t->filled, levels[0], sizeof(levels[0]));
    memcpy(t->empty, levels[1], sizeof(levels[1]));
    t->any_empty = any;
    t->mtl = fresh;
}

void mgl_release_texture(struct mgl_ctx *ctx, struct mgl_texture *t)
{
    mgl_texture_unfollow(ctx, t);
    mgl_texture_retire_metal(ctx, t);
    [t->sampler_state release];
    t->sampler_state = nil;
}

void mgl_texture_retire(struct mgl_ctx *ctx, struct mgl_texture *t)
{
    if (__atomic_sub_fetch(&t->refs, 1, __ATOMIC_ACQ_REL) > 0) return;
    mgl_release_texture(ctx, t);
    free(t);
}

static struct mgl_texture *texture_named(struct mgl_ctx *ctx, GLuint name, GLenum target, int create)
{
    struct mgl_share *s = ctx->share;
    pthread_mutex_lock(&s->lock);
    struct mgl_texture *t = mgl_names_get(&s->textures, name);
    if (!t && create) {
        t = mgl_new_texture(ctx, name, target);
        mgl_names_put(&s->textures, name, t);
    }
    pthread_mutex_unlock(&s->lock);
    return t;
}

void mgl_glGetIntegerv(GLenum pname, GLint *out);

static GLenum proxy_of(GLenum target)
{
    switch (target) {
    case GL_PROXY_TEXTURE_1D: return GL_TEXTURE_1D;
    case GL_PROXY_TEXTURE_2D: return GL_TEXTURE_2D;
    case GL_PROXY_TEXTURE_3D: return GL_TEXTURE_3D;
    case GL_PROXY_TEXTURE_CUBE_MAP: return GL_TEXTURE_CUBE_MAP;
    case GL_PROXY_TEXTURE_RECTANGLE: return GL_TEXTURE_RECTANGLE;
    case GL_PROXY_TEXTURE_2D_ARRAY: return GL_TEXTURE_2D_ARRAY;
    default: return 0;
    }
}

static struct mgl_texture *proxy_object(struct mgl_ctx *ctx, GLenum target)
{
    int slot = mgl_target_slot(target);
    if (!ctx->proxies[slot]) ctx->proxies[slot] = mgl_new_texture(ctx, 0, target);
    return ctx->proxies[slot];
}

/* a proxy says whether a real one would have worked */
static void define_proxy(struct mgl_ctx *ctx, GLenum target, GLint level, GLenum internal, GLsizei w, GLsizei h, GLsizei d)
{
    static const GLenum limits[8] = {GL_MAX_TEXTURE_SIZE, GL_MAX_TEXTURE_SIZE, GL_MAX_3D_TEXTURE_SIZE, GL_MAX_CUBE_MAP_TEXTURE_SIZE,
                                     GL_MAX_RECTANGLE_TEXTURE_SIZE, GL_MAX_TEXTURE_SIZE};
    if (level < 0 || level >= 16) return;
    GLint most = 0, layers = 0;
    mgl_glGetIntegerv(limits[mgl_target_slot(target)], &most);
    mgl_glGetIntegerv(GL_MAX_ARRAY_TEXTURE_LAYERS, &layers);
    if (target != GL_TEXTURE_3D && target != GL_TEXTURE_2D_ARRAY) layers = 1;
    if (target == GL_TEXTURE_3D) layers = most >> level;
    MTLPixelFormat format = mgl_pixel_format(internal);
    struct mgl_texture *t = proxy_object(ctx, target);
    struct mgl_level *l = &t->levels[level];
    int fits = w >= 0 && h >= 0 && d >= 0 && w <= most >> level && h <= most >> level && d <= layers;
    if (!fits) mgl_error(ctx, GL_INVALID_VALUE);
    l->defined = fits && format != MTLPixelFormatInvalid;
    l->width = w;
    l->height = h;
    l->depth = d;
    t->format = format;
    t->internal = internal;
}

struct mgl_texture *mgl_texture_object(struct mgl_ctx *ctx, GLenum target)
{
    int slot = mgl_target_slot(target);
    if (slot < 0) return NULL;
    if (!ctx->units[ctx->active_unit][slot]) {
        /* texture 0 is a texture too */
        struct mgl_texture *t = mgl_new_texture(ctx, 0, base_target(target));
        t->created = 1;
        ctx->unnamed[slot] = t;
        for (int u = 0; u < MGL_UNITS; ++u)
            if (!ctx->units[u][slot]) ctx->units[u][slot] = t;
        ctx->dirty |= MGL_DIRTY_TEXTURES;
    }
    return ctx->units[ctx->active_unit][slot];
}

void mgl_glGenTextures(GLsizei n, GLuint *names)
{
    CTX;
    pthread_mutex_lock(&ctx->share->lock);
    for (GLsizei k = 0; k < n; ++k) names[k] = mgl_names_gen(&ctx->share->textures);
    pthread_mutex_unlock(&ctx->share->lock);
}

struct mgl_texture *mgl_texture_lookup(struct mgl_ctx *ctx, GLuint name)
{
    return texture_named(ctx, name, 0, 0);
}

void mgl_glActiveTexture(GLenum unit)
{
    MGL_LISTS(mgl_glActiveTexture(unit));
    CTX;
    if (unit < GL_TEXTURE0 || unit >= GL_TEXTURE0 + MGL_UNITS) {
        mgl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    ctx->active_unit = unit - GL_TEXTURE0;
}

void mgl_glActiveTextureARB(GLenum unit) { mgl_glActiveTexture(unit); }

void mgl_glBindTexture(GLenum target, GLuint name)
{
    CTX;
    if (mgl_list_compiling(ctx)) {
        float a[2] = {(float)target, (float)name};
        if (mgl_list_record(ctx, MGL_OP_BIND_TEXTURE, a, 2)) return;
    }
    int slot = mgl_target_slot(target);
    if (slot < 0) {
        mgl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    struct mgl_texture *t = name ? texture_named(ctx, name, target, 1) : ctx->unnamed[slot];
    if (ctx->imm_pending && ctx->units[ctx->active_unit][slot] != t) mgl_imm_sync();
    if (t && !t->created) {
        t->created = 1;
        t->target = target;
        mgl_sampler_defaults(&t->sampler, target);
    }
    if (ctx->units[ctx->active_unit][slot] != t) {
        ctx->units[ctx->active_unit][slot] = t;
        ctx->dirty |= MGL_DIRTY_TEXTURES;
    }
}

GLboolean mgl_glIsTexture(GLuint name)
{
    CTXV(GL_FALSE);
    struct mgl_texture *t = texture_named(ctx, name, 0, 0);
    return (GLboolean)(t && t->created);
}

static void detach_everywhere(struct mgl_ctx *ctx, struct mgl_texture *t)
{
    for (int u = 0; u < MGL_UNITS; ++u)
        for (int s = 0; s < 8; ++s)
            if (ctx->units[u][s] == t) ctx->units[u][s] = ctx->unnamed[s];
    struct mgl_framebuffer *fbs[2] = {ctx->draw_fb, ctx->read_fb};
    for (int k = 0; k < 2; ++k) {
        if (!fbs[k]->name) continue;
        for (int a = 0; a < MGL_ATTACHMENTS; ++a)
            if (fbs[k]->att[a].texture == t) {
                fbs[k]->att[a].texture = NULL;
                mgl_framebuffer_changed(ctx, fbs[k]);
                mgl_texture_retire(ctx, t);
            }
    }
    if (ctx->renderbuffer == t) ctx->renderbuffer = NULL;
}

void mgl_glDeleteTextures(GLsizei n, const GLuint *names)
{
    CTX;
    for (GLsizei k = 0; k < n; ++k) {
        if (!names[k]) continue;
        pthread_mutex_lock(&ctx->share->lock);
        struct mgl_texture *t = mgl_names_remove(&ctx->share->textures, names[k]);
        pthread_mutex_unlock(&ctx->share->lock);
        if (!t) continue;
        detach_everywhere(ctx, t);
        mgl_texture_retire(ctx, t);
    }
    ctx->dirty |= MGL_DIRTY_TEXTURES;
}

static int full_chain(GLsizei w, GLsizei h, GLsizei d)
{
    GLsizei m = w > h ? w : h;
    if (d > m) m = d;
    int n = 1;
    while (m > 1) {
        m >>= 1;
        ++n;
    }
    return n;
}

static MTLTextureType metal_type(struct mgl_texture *t)
{
    switch (t->target) {
    case GL_TEXTURE_1D: return MTLTextureType2D; /* Metal has no smaller levels and no comparing for 1D */
    case GL_TEXTURE_3D: return MTLTextureType3D;
    case GL_TEXTURE_CUBE_MAP: return MTLTextureTypeCube;
    case GL_TEXTURE_2D_ARRAY: return MTLTextureType2DArray;
    case GL_TEXTURE_2D_MULTISAMPLE: return MTLTextureType2DMultisample;
    default: return t->samples > 1 ? MTLTextureType2DMultisample : MTLTextureType2D;
    }
}

static int viewed_format(MTLPixelFormat f)
{
    switch (f) {
    case MTLPixelFormatR8Unorm: case MTLPixelFormatRG8Unorm: case MTLPixelFormatA8Unorm: case MTLPixelFormatR16Unorm: case MTLPixelFormatRG16Unorm:
    case MTLPixelFormatR16Float: case MTLPixelFormatRG16Float: case MTLPixelFormatR32Float: case MTLPixelFormatRG32Float:
        return 1;
    default:
        return 0;
    }
}

/* the size of level 0, which may be defined after the smaller ones or never */
static struct mgl_level whole_size(const struct mgl_texture *t)
{
    int first = 0;
    while (first < 15 && !t->levels[first].defined) ++first;
    struct mgl_level l = t->levels[t->levels[first].defined ? first : 0];
    if (l.defined && first) {
        l.width <<= first;
        if (t->target != GL_TEXTURE_1D) l.height <<= first;
        if (t->target == GL_TEXTURE_3D) l.depth <<= first;
    }
    return l;
}

static int fits_level(GLsizei whole, int level, GLsizei size)
{
    GLsizei expected = whole >> level;
    return size == (expected < 1 ? 1 : expected);
}

static id<MTLTexture> make_texture(struct mgl_ctx *ctx, struct mgl_texture *t, int levels)
{
    MTLTextureDescriptor *d = [MTLTextureDescriptor new];
    d.textureType = metal_type(t);
    d.pixelFormat = t->format;
    struct mgl_level whole = whole_size(t), *l0 = &whole;
    d.width = (NSUInteger)(l0->width > 0 ? l0->width : 1);
    d.height = (NSUInteger)(l0->height > 0 ? l0->height : 1);
    if (t->target == GL_TEXTURE_3D) d.depth = (NSUInteger)(l0->depth > 0 ? l0->depth : 1);
    if (t->target == GL_TEXTURE_2D_ARRAY) d.arrayLength = (NSUInteger)(l0->depth > 0 ? l0->depth : 1);
    d.mipmapLevelCount = (NSUInteger)levels;
    if (t->samples > 1) d.sampleCount = (NSUInteger)t->samples;
    d.storageMode = MTLStorageModePrivate;
    if (d.width * d.height <= 16 && d.textureType == MTLTextureType2D && t->samples <= 1 && !compressed(t->format) &&
        !mgl_format_is_depth(t->format) && !mgl_format_has_stencil(t->format) && ctx->device.hasUnifiedMemory)
        d.storageMode = MTLStorageModeShared;
    d.usage = MTLTextureUsageShaderRead;
    if (t->needs_views || viewed_format(t->format)) d.usage |= MTLTextureUsagePixelFormatView;
    if (!compressed(t->format)) d.usage |= MTLTextureUsageRenderTarget;
    id<MTLTexture> mtl = [ctx->device newTextureWithDescriptor:d];
    [d release];
    if (!mtl) mgl_log("could not create a %dx%d texture (format %lu)", l0->width, l0->height, (unsigned long)t->format);
    return mtl;
}

static int face_of(const struct mgl_texture *t, int slice) { return t->target == GL_TEXTURE_CUBE_MAP ? slice : 0; }

static void has_content(struct mgl_texture *t, int level, int slice)
{
    t->filled[face_of(t, slice)] |= (uint16_t)(1 << level);
    t->empty[face_of(t, slice)] &= (uint16_t)~(1 << level);
    t->bare = 0;
}

/* a level of the same size keeps what it holds */
static void has_no_data(struct mgl_texture *t, int level, int slice)
{
    int f = face_of(t, slice);
    if (t->filled[f] >> level & 1) return;
    t->empty[f] |= (uint16_t)(1 << level);
    t->any_empty = t->bare = 1;
}

/* Apple's OpenGL gives zeros for the colours of a level that was defined without data. New Metal memory holds anything, pink for one. */
static void clear_empty(struct mgl_ctx *ctx, struct mgl_texture *t, int grows)
{
    if (!t->mtl || !t->any_empty) return;
    t->any_empty = 0;
    unsigned held = (1u << t->mtl.mipmapLevelCount) - 1;
    int colour = !compressed(t->format) && !mgl_format_is_depth(t->format) && !mgl_format_has_stencil(t->format), ahead = 1;
    for (int f = 0; f < 6; ++f) {
        unsigned levels = t->empty[f] & held, later = grows ? t->empty[f] & ~held : 0;
        t->filled[f] |= (uint16_t)levels;
        t->empty[f] = (uint16_t)later;
        t->any_empty |= later != 0;
        if (!colour) continue;
        for (int l = 0; levels >> l; ++l) {
            if (!(levels >> l & 1)) continue;
            @autoreleasepool {
                MTLRenderPassDescriptor *d = [MTLRenderPassDescriptor renderPassDescriptor];
                MTLRenderPassColorAttachmentDescriptor *c = d.colorAttachments[0];
                c.texture = t->mtl;
                c.level = (NSUInteger)l;
                c.slice = (NSUInteger)f;
                c.loadAction = MTLLoadActionClear;
                c.storeAction = MTLStoreActionStore;
                c.clearColor = MTLClearColorMake(0, 0, 0, 0);
                NSUInteger layers = t->target == GL_TEXTURE_3D ? MAX(t->mtl.depth >> l, 1) : t->target == GL_TEXTURE_2D_ARRAY ? t->mtl.arrayLength : 1;
                if (layers > 1) d.renderTargetArrayLength = layers;
                ahead &= mgl_pass_ahead(ctx, d);
            }
        }
    }
    if (!ahead) t->used_serial = ctx->serial;
    mgl_texture_wrote(ctx, t);
}

static void copy_levels(struct mgl_ctx *ctx, id<MTLTexture> from, id<MTLTexture> to, int levels)
{
    id<MTLBlitCommandEncoder> blit = mgl_blit_encoder(ctx);
    NSUInteger slices = from.textureType == MTLTextureTypeCube ? 6 : from.arrayLength;
    for (int l = 0; l < levels && (NSUInteger)l < from.mipmapLevelCount && (NSUInteger)l < to.mipmapLevelCount; ++l)
        [blit copyFromTexture:from sourceSlice:0 sourceLevel:(NSUInteger)l toTexture:to destinationSlice:0
             destinationLevel:(NSUInteger)l sliceCount:slices levelCount:1];
}

static void copy_defined(struct mgl_ctx *ctx, struct mgl_texture *t, id<MTLTexture> to)
{
    id<MTLBlitCommandEncoder> blit = mgl_blit_encoder(ctx);
    NSUInteger slices = t->mtl.textureType == MTLTextureTypeCube ? 6 : t->mtl.arrayLength;
    for (int l = 1; l < 16 && (NSUInteger)l < t->mtl.mipmapLevelCount; ++l)
        if (t->levels[l].defined)
            [blit copyFromTexture:t->mtl sourceSlice:0 sourceLevel:(NSUInteger)l toTexture:to destinationSlice:0
                 destinationLevel:(NSUInteger)l sliceCount:slices levelCount:1];
}

void mgl_texture_allow_views(struct mgl_ctx *ctx, struct mgl_texture *t)
{
    if (t->needs_views || !t->mtl || (t->mtl.usage & MTLTextureUsagePixelFormatView)) {
        t->needs_views = 1;
        return;
    }
    t->needs_views = 1;
    id<MTLTexture> fresh = make_texture(ctx, t, (int)t->mtl.mipmapLevelCount);
    if (!fresh) return;
    clear_empty(ctx, t, 1);
    copy_levels(ctx, t->mtl, fresh, (int)t->mtl.mipmapLevelCount);
    t->used_serial = ctx->serial;
    mgl_texture_wrote(ctx, t);
    replace_metal(ctx, t, fresh);
}

static void make_storage(struct mgl_ctx *ctx, struct mgl_texture *t)
{
    if (t->target == GL_TEXTURE_BUFFER || t->format == MTLPixelFormatInvalid) return;
    if (t->shown) mgl_texture_follow(ctx, t);
    int want = 1;
    for (int l = 1; l < 16; ++l)
        if (t->levels[l].defined) want = l + 1;
    if (t->mtl && (int)t->mtl.mipmapLevelCount >= want) return;
    if (want > 1) {
        struct mgl_level whole = whole_size(t);
        int most = full_chain(whole.width, whole.height, t->target == GL_TEXTURE_3D ? whole.depth : 1);
        if (t->mtl || want > most) want = most;
        if (t->mtl && (int)t->mtl.mipmapLevelCount >= want) return; /* programs define levels past the last one */
    }
    id<MTLTexture> fresh = make_texture(ctx, t, want);
    if (!fresh) return;
    if (t->mtl) {
        clear_empty(ctx, t, 1);
        copy_levels(ctx, t->mtl, fresh, (int)t->mtl.mipmapLevelCount);
        t->used_serial = ctx->serial;
        mgl_texture_wrote(ctx, t);
        replace_metal(ctx, t, fresh);
    }
    t->mtl = fresh;
    t->mtl_levels = want;
    for (int l = 0; l < want && t->target != GL_TEXTURE_CUBE_MAP; ++l)
        if (t->levels[l].defined) has_no_data(t, l, 0);
    [t->view release];
    [t->undecoded release];
    t->view = t->undecoded = nil;
}

/* A program that reads a texture without its first level, or a cube map without one of its faces, gets black. */
int mgl_texture_complete(struct mgl_texture *t)
{
    int base = t->base_level < 0 ? 0 : t->base_level;
    if (base > 15 || !t->levels[base].defined) return 0;
    for (int f = 0; t->target == GL_TEXTURE_CUBE_MAP && f < 6; ++f)
        if (!((t->filled[f] | t->empty[f]) >> base & 1)) return 0;
    return 1;
}

void mgl_texture_realize(struct mgl_ctx *ctx, struct mgl_texture *t)
{
    make_storage(ctx, t);
    if (__builtin_expect(t->any_empty, 0)) clear_empty(ctx, t, 0);
}

static int format_channels(GLenum format)
{
    switch (format) {
    case GL_RED: case GL_RED_INTEGER: case GL_DEPTH_COMPONENT: case GL_STENCIL_INDEX: case 0x1906 /* ALPHA */:
    case 0x1909 /* LUMINANCE */: case GL_GREEN: case GL_BLUE: case 0x1900 /* COLOR_INDEX */: case GL_GREEN_INTEGER: case GL_BLUE_INTEGER:
    case 0x8D97 /* ALPHA_INTEGER */: case 0x8D9C /* LUMINANCE_INTEGER */:
        return 1;
    case GL_RG: case GL_RG_INTEGER: case 0x190A /* LUMINANCE_ALPHA */: case GL_DEPTH_STENCIL: case 0x8D9D /* LUMINANCE_ALPHA_INTEGER */:
        return 2;
    case GL_RGB: case GL_BGR: case GL_RGB_INTEGER: case GL_BGR_INTEGER:
        return 3;
    default:
        return 4;
    }
}

static int type_bytes(GLenum type)
{
    switch (type) {
    case GL_UNSIGNED_BYTE: case GL_BYTE: return 1;
    case GL_UNSIGNED_SHORT: case GL_SHORT: case GL_HALF_FLOAT: return 2;
    case GL_UNSIGNED_INT: case GL_INT: case GL_FLOAT: return 4;
    default: return 0;
    }
}

static int packed_bytes(GLenum type)
{
    switch (type) {
    case GL_UNSIGNED_INT_8_8_8_8: case GL_UNSIGNED_INT_8_8_8_8_REV: case GL_UNSIGNED_INT_2_10_10_10_REV:
    case GL_UNSIGNED_INT_10_10_10_2: case GL_UNSIGNED_INT_24_8: case GL_UNSIGNED_INT_10F_11F_11F_REV:
    case GL_UNSIGNED_INT_5_9_9_9_REV:
        return 4;
    case GL_UNSIGNED_SHORT_5_6_5: case GL_UNSIGNED_SHORT_5_6_5_REV: case GL_UNSIGNED_SHORT_4_4_4_4:
    case GL_UNSIGNED_SHORT_4_4_4_4_REV: case GL_UNSIGNED_SHORT_5_5_5_1: case GL_UNSIGNED_SHORT_1_5_5_5_REV:
        return 2;
    case 0x85BA: case 0x85BB: /* GL_UNSIGNED_SHORT_8_8_APPLE and its REV */
        return 2;
    case GL_UNSIGNED_BYTE_3_3_2: case GL_UNSIGNED_BYTE_2_3_3_REV:
        return 1;
    case GL_FLOAT_32_UNSIGNED_INT_24_8_REV:
        return 8;
    default:
        return 0;
    }
}

int mgl_pixel_size(GLenum format, GLenum type)
{
    int p = packed_bytes(type);
    if (p) return p;
    return format_channels(format) * type_bytes(type);
}

static uint16_t half_of(float f)
{
    __fp16 h = (__fp16)f;
    uint16_t v;
    memcpy(&v, &h, 2);
    return v;
}

static float unorm(uint32_t v, int bits)
{
    return (float)v / (float)((1u << bits) - 1);
}

static uint8_t byte_of(float f) { return (uint8_t)((f > 0 ? f < 1 ? f : 1 : 0) * 255 + 0.5f); }

/* Converts one row of guest pixels into the texture's Metal format. Returns 0 when the combination is not handled. */
/* Two pixels in four bytes: one blue and one red difference for both, as video has them (ITU-R BT.601). */
static void ycbcr_row(uint8_t *out, const uint8_t *in, int width, int luma_first, int bgra)
{
    for (int x = 0; x < width; ++x) {
        const uint8_t *p = in + (x & ~1) * 2;
        int second = x + 1 < width || x & 1;
        int y = p[(x & 1) * 2 + !luma_first], cb = p[luma_first] - 128, cr = (second ? p[2 + luma_first] : 128) - 128;
        int level = 76309 * (y - 16) + 32768;
        int c[3] = {level + 104597 * cr, level - 25675 * cb - 53279 * cr, level + 132201 * cb};
        for (int k = 0; k < 3; ++k) {
            int v = c[k] >> 16;
            out[4 * x + (bgra ? 2 - k : k)] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
        }
        out[4 * x + 3] = 255;
    }
}

static int is_unorm(MTLPixelFormat f)
{
    return f == MTLPixelFormatRGBA8Unorm || f == MTLPixelFormatRGBA8Unorm_sRGB || f == MTLPixelFormatBGRA8Unorm || f == MTLPixelFormatR8Unorm ||
           f == MTLPixelFormatR8Unorm_sRGB || f == MTLPixelFormatRG8Unorm || f == MTLPixelFormatR16Unorm || f == MTLPixelFormatRG16Unorm ||
           f == MTLPixelFormatRGBA16Unorm;
}

static int convert_bytes(uint8_t *restrict out, const uint8_t *restrict in, int width, GLenum format, int size, int bgra_out)
{
    int bgra = format == GL_BGRA || format == GL_BGRA_INTEGER || format == GL_BGR;
    int first = bgra == bgra_out ? 0 : 2;
    if (format == GL_RGBA || format == GL_RGBA_INTEGER || format == GL_BGRA || format == GL_BGRA_INTEGER) {
        if (!first) {
            memcpy(out, in, (size_t)width * 4);
            return 1;
        }
        for (int x = 0; x < width; ++x) {
            uint32_t v;
            memcpy(&v, in + 4 * x, 4);
            v = (v & 0xff00ff00) | (v >> 16 & 0xff) | (v & 0xff) << 16;
            memcpy(out + 4 * x, &v, 4);
        }
        return 1;
    }
    if (size != 3 || (format != GL_RGB && format != GL_RGB_INTEGER && format != GL_BGR)) return 0;
    for (int x = 0; x < width; ++x) {
        out[4 * x] = in[3 * x + first];
        out[4 * x + 1] = in[3 * x + 1];
        out[4 * x + 2] = in[3 * x + 2 - first];
        out[4 * x + 3] = 255;
    }
    return 1;
}

static int convert_row(MTLPixelFormat dst, uint8_t *out, const uint8_t *in, int width, GLenum format, GLenum type)
{
    if (format == 0x85B9 /* GL_YCBCR_422_APPLE */) {
        int bgra = dst == MTLPixelFormatBGRA8Unorm;
        if ((!bgra && dst != MTLPixelFormatRGBA8Unorm && dst != MTLPixelFormatRGBA8Unorm_sRGB) || (type != 0x85BA && type != 0x85BB)) return 0;
        ycbcr_row(out, in, width, type == 0x85BB, bgra);
        return 1;
    }
    if ((type == GL_BYTE || type == GL_SHORT || type == GL_INT) && is_unorm(dst)) return 0;
    int ch = format_channels(format);
    int tb = type_bytes(type);
    int sz = mgl_pixel_size(format, type);
    int tex = texel_bytes(dst);
    if (dst == MTLPixelFormatRGBA8Unorm || dst == MTLPixelFormatRGBA8Unorm_sRGB || dst == MTLPixelFormatBGRA8Unorm ||
        dst == MTLPixelFormatRGBA8Snorm || dst == MTLPixelFormatRGBA8Uint || dst == MTLPixelFormatRGBA8Sint) {
        int bgra_out = dst == MTLPixelFormatBGRA8Unorm;
        if ((type == GL_UNSIGNED_BYTE || type == GL_UNSIGNED_INT_8_8_8_8_REV) && convert_bytes(out, in, width, format, sz, bgra_out)) return 1;
        for (int x = 0; x < width; ++x) {
            const uint8_t *p = in + x * sz;
            uint8_t r = 0, g = 0, b = 0, a = 255;
            if (type == GL_UNSIGNED_BYTE || type == GL_BYTE || type == GL_UNSIGNED_INT_8_8_8_8_REV) {
                if (format == GL_RGBA || format == GL_RGBA_INTEGER) { r = p[0]; g = p[1]; b = p[2]; a = p[3]; }
                else if (format == GL_BGRA || format == GL_BGRA_INTEGER) { b = p[0]; g = p[1]; r = p[2]; a = p[3]; }
                else if (format == GL_RGB || format == GL_RGB_INTEGER) { r = p[0]; g = p[1]; b = p[2]; }
                else if (format == GL_BGR) { b = p[0]; g = p[1]; r = p[2]; }
                else if (format == GL_RED || format == 0x1909) { r = g = b = p[0]; if (format == GL_RED) g = b = 0; }
                else if (format == 0x1906) { r = g = b = 0; a = p[0]; }
                else if (format == GL_RG) { r = p[0]; g = p[1]; b = 0; }
                else return 0;
            } else if (type == GL_UNSIGNED_INT_8_8_8_8) {
                if (format == GL_RGBA) { a = p[0]; b = p[1]; g = p[2]; r = p[3]; }
                else if (format == GL_BGRA) { a = p[0]; r = p[1]; g = p[2]; b = p[3]; }
                else return 0;
            } else if (type == GL_FLOAT && format == GL_RGBA) {
                const float *f = (const float *)p;
                r = byte_of(f[0]); g = byte_of(f[1]); b = byte_of(f[2]); a = byte_of(f[3]);
            } else if (type == GL_UNSIGNED_SHORT_5_6_5 && format == GL_RGB) {
                uint16_t v; memcpy(&v, p, 2);
                r = (uint8_t)(unorm(v >> 11, 5) * 255 + 0.5f); g = (uint8_t)(unorm((v >> 5) & 63, 6) * 255 + 0.5f); b = (uint8_t)(unorm(v & 31, 5) * 255 + 0.5f);
            } else if (type == GL_UNSIGNED_SHORT_4_4_4_4_REV || type == GL_UNSIGNED_SHORT_4_4_4_4) {
                uint16_t v; memcpy(&v, p, 2);
                uint8_t c[4] = {(uint8_t)((v >> 12) & 15), (uint8_t)((v >> 8) & 15), (uint8_t)((v >> 4) & 15), (uint8_t)(v & 15)};
                if (type == GL_UNSIGNED_SHORT_4_4_4_4_REV) { uint8_t t0 = c[0], t1 = c[1]; c[0] = c[3]; c[1] = c[2]; c[2] = t1; c[3] = t0; }
                if (format == GL_BGRA) { uint8_t t0 = c[0]; c[0] = c[2]; c[2] = t0; }
                r = (uint8_t)(c[0] * 17); g = (uint8_t)(c[1] * 17); b = (uint8_t)(c[2] * 17); a = (uint8_t)(c[3] * 17);
            } else if (type == GL_UNSIGNED_SHORT_1_5_5_5_REV) {
                uint16_t v; memcpy(&v, p, 2);
                uint8_t c0 = (uint8_t)((v & 31) * 255 / 31), c1 = (uint8_t)(((v >> 5) & 31) * 255 / 31), c2 = (uint8_t)(((v >> 10) & 31) * 255 / 31);
                a = v & 0x8000 ? 255 : 0;
                if (format == GL_BGRA) { b = c0; g = c1; r = c2; } else { r = c0; g = c1; b = c2; }
            } else {
                return 0;
            }
            uint8_t *o = out + x * 4;
            if (bgra_out) { o[0] = b; o[1] = g; o[2] = r; o[3] = a; }
            else { o[0] = r; o[1] = g; o[2] = b; o[3] = a; }
        }
        return 1;
    }
    if (dst == MTLPixelFormatRGBA16Float || dst == MTLPixelFormatRGBA32Float) {
        if (format != GL_RGBA && format != GL_BGRA && format != GL_RGB && format != GL_BGR && format != GL_RG && format != GL_RED) return 0;
        int half = dst == MTLPixelFormatRGBA16Float;
        for (int x = 0; x < width; ++x) {
            const uint8_t *p = in + x * sz;
            float c[4] = {0, 0, 0, 1};
            for (int k = 0; k < ch && k < 4; ++k) {
                if (type == GL_FLOAT) memcpy(&c[k], p + 4 * k, 4);
                else if (type == GL_HALF_FLOAT) { __fp16 h; memcpy(&h, p + 2 * k, 2); c[k] = (float)h; }
                else if (type == GL_UNSIGNED_BYTE) c[k] = p[k] / 255.0f;
                else if (type == GL_UNSIGNED_SHORT) { uint16_t v; memcpy(&v, p + 2 * k, 2); c[k] = v / 65535.0f; }
                else return 0;
            }
            if (format == GL_BGRA || format == GL_BGR) { float t = c[0]; c[0] = c[2]; c[2] = t; }
            if (half) {
                uint16_t *o = (uint16_t *)(out + x * 8);
                for (int k = 0; k < 4; ++k) o[k] = half_of(c[k]);
            } else {
                memcpy(out + x * 16, c, 16);
            }
        }
        return 1;
    }
    if (dst == MTLPixelFormatDepth32Float) {
        for (int x = 0; x < width; ++x) {
            float d;
            if (type == GL_FLOAT) memcpy(&d, in + 4 * x, 4);
            else if (type == GL_UNSIGNED_INT) { uint32_t v; memcpy(&v, in + 4 * x, 4); d = (float)((double)v / 4294967295.0); }
            else if (type == GL_UNSIGNED_SHORT) { uint16_t v; memcpy(&v, in + 2 * x, 2); d = v / 65535.0f; }
            else if (type == GL_UNSIGNED_INT_24_8) { uint32_t v; memcpy(&v, in + 4 * x, 4); d = (float)((v >> 8) / 16777215.0); }
            else return 0;
            memcpy(out + 4 * x, &d, 4);
        }
        return 1;
    }
    if (dst == MTLPixelFormatDepth16Unorm && type == GL_UNSIGNED_INT_24_8) {
        for (int x = 0; x < width; ++x) memcpy(out + 2 * x, in + 4 * x + 2, 2);
        return 1;
    }
    if (tb && ch * tb == tex && mgl_same_pixels(dst, format, type)) {
        memcpy(out, in, (size_t)(width * tex));
        return 1;
    }
    if ((dst == MTLPixelFormatR16Float || dst == MTLPixelFormatRG16Float) && type == GL_FLOAT &&
        (format == GL_RED || format == GL_RG || format == GL_RGB || format == GL_RGBA || format == 0x190A || (format == 0x1909 && dst == MTLPixelFormatR16Float))) {
        int n = dst == MTLPixelFormatR16Float ? 1 : 2;
        for (int x = 0; x < width; ++x)
            for (int k = 0; k < n; ++k) {
                float f = 0;
                if (k < ch) memcpy(&f, in + (x * ch + k) * 4, 4);
                ((uint16_t *)out)[x * n + k] = half_of(f);
            }
        return 1;
    }
    if (packed_bytes(type) == tex && mgl_same_pixels(dst, format, type)) {
        memcpy(out, in, (size_t)(width * tex));
        return 1;
    }
    return 0;
}

static float channel(const uint8_t *p, GLenum type, int k)
{
    switch (type) {
    case GL_UNSIGNED_BYTE: return p[k] / 255.0f;
    case GL_BYTE: return (2 * (int8_t)p[k] + 1) / 255.0f;
    case GL_UNSIGNED_SHORT: { uint16_t v; memcpy(&v, p + 2 * k, 2); return v / 65535.0f; }
    case GL_SHORT: { int16_t v; memcpy(&v, p + 2 * k, 2); return (2 * v + 1) / 65535.0f; }
    case GL_UNSIGNED_INT: { uint32_t v; memcpy(&v, p + 4 * k, 4); return (float)(v / 4294967295.0); }
    case GL_INT: { int32_t v; memcpy(&v, p + 4 * k, 4); return (float)(v / 2147483647.0); }
    case GL_HALF_FLOAT: { __fp16 v; memcpy(&v, p + 2 * k, 2); return (float)v; }
    case GL_FLOAT: { float v; memcpy(&v, p + 4 * k, 4); return v; }
    default: return 0;
    }
}

/* Converts a row of any plain format/type into an R8 or RG8 texture, keeping the channels the internal format keeps. */
static int convert_small(GLenum internal, MTLPixelFormat dst, uint8_t *out, const uint8_t *in, int width, GLenum format, GLenum type)
{
    if ((dst != MTLPixelFormatR8Unorm && dst != MTLPixelFormatRG8Unorm) || !type_bytes(type)) return 0;
    if (format == GL_GREEN || format == GL_BLUE || format == 0x8000 /* GL_ABGR_EXT */) return 0;
    int ch = format_channels(format), sz = mgl_pixel_size(format, type);
    int alpha_only = internal == 0x1906 || (internal >= 0x803B && internal <= 0x803E) || internal == 0x84E9;
    for (int x = 0; x < width; ++x) {
        const uint8_t *p = in + x * sz;
        float c[4] = {0, 0, 0, 1};
        for (int k = 0; k < ch && k < 4; ++k) c[k] = channel(p, type, k);
        if (format == GL_BGRA || format == GL_BGR) {
            float s = c[0];
            c[0] = c[2];
            c[2] = s;
        }
        if (format == 0x1906) {
            c[3] = c[0];
            c[0] = c[1] = c[2] = 0;
        } else if (format == 0x1909) {
            c[1] = c[2] = c[0];
        } else if (format == 0x190A) {
            c[3] = c[1];
            c[1] = c[2] = c[0];
        }
        float first = alpha_only ? c[3] : c[0], second = mgl_base_format(internal) == GL_RG ? c[1] : c[3];
        out[x * (dst == MTLPixelFormatRG8Unorm ? 2 : 1)] = (uint8_t)(first < 0 ? 0 : first > 1 ? 255 : first * 255 + 0.5f);
        if (dst == MTLPixelFormatRG8Unorm) out[x * 2 + 1] = (uint8_t)(second < 0 ? 0 : second > 1 ? 255 : second * 255 + 0.5f);
    }
    return 1;
}

/* What the program asks for goes on top of where the format's channels are. */
static void swizzle_for_format(struct mgl_texture *t)
{
    GLenum f[4] = {GL_RED, GL_GREEN, GL_BLUE, GL_ALPHA}, out[4];
    switch (t->format == MTLPixelFormatRG11B10Float || t->format == MTLPixelFormatRGB9E5Float ? GL_RGBA : mgl_base_format(t->internal)) {
    case 0x1909: f[1] = f[2] = GL_RED, f[3] = GL_ONE; break;
    case 0x190A: f[1] = f[2] = GL_RED, f[3] = t->format == MTLPixelFormatRGBA8Unorm_sRGB || t->shown ? GL_ALPHA : GL_GREEN; break;
    case GL_ALPHA: f[0] = f[1] = f[2] = GL_ZERO, f[3] = t->shown ? GL_ALPHA : GL_RED; break;
    case 0x8049: f[1] = f[2] = f[3] = GL_RED; break;
    case GL_RGB: f[3] = GL_ONE; break;
    default: break;
    }
    for (int k = 0; k < 4; ++k) {
        GLenum a = t->asked_swizzle[k];
        out[k] = a == GL_RED ? f[0] : a == GL_GREEN ? f[1] : a == GL_BLUE ? f[2] : a == GL_ALPHA ? f[3] : a;
    }
    if (!memcmp(out, t->swizzle, sizeof(out))) return;
    memcpy(t->swizzle, out, sizeof(out));
    [t->view release];
    [t->undecoded release];
    [t->sampler_state release];
    t->view = t->undecoded = nil;
    t->sampler_state = nil;
}

void mgl_texture_channels(struct mgl_texture *t) { swizzle_for_format(t); }

static int unpack_row_bytes(struct mgl_ctx *ctx, int width, GLenum format, GLenum type)
{
    int row = ctx->unpack_row_length > 0 ? ctx->unpack_row_length : width;
    int bytes = row * mgl_pixel_size(format, type);
    int align = ctx->unpack_alignment > 0 ? ctx->unpack_alignment : 1;
    return (bytes + align - 1) / align * align;
}

const uint8_t *mgl_unpack_source(struct mgl_ctx *ctx, const GLvoid *data)
{
    if (ctx->unpack_buffer) {
        if (!ctx->unpack_buffer->data) return NULL;
        mgl_buffer_resolve(ctx, ctx->unpack_buffer, 1);
        if (ctx->unpack_buffer->used_serial) mgl_wait_serial(ctx, ctx->unpack_buffer->used_serial);
        return ctx->unpack_buffer->data + (uintptr_t)data;
    }
    return data;
}

static void mipmaps(struct mgl_ctx *ctx, struct mgl_texture *t);

static int swapped_unit(GLenum type)
{
    switch (type) {
    case GL_SHORT: case GL_UNSIGNED_SHORT: case GL_HALF_FLOAT: case GL_UNSIGNED_SHORT_5_6_5: case GL_UNSIGNED_SHORT_5_6_5_REV:
    case GL_UNSIGNED_SHORT_4_4_4_4: case GL_UNSIGNED_SHORT_4_4_4_4_REV: case GL_UNSIGNED_SHORT_5_5_5_1:
    case GL_UNSIGNED_SHORT_1_5_5_5_REV: case 0x85BA: case 0x85BB:
        return 2;
    case GL_INT: case GL_UNSIGNED_INT: case GL_FLOAT: case GL_UNSIGNED_INT_24_8: case GL_UNSIGNED_INT_8_8_8_8: case GL_UNSIGNED_INT_8_8_8_8_REV:
    case GL_UNSIGNED_INT_10_10_10_2: case GL_UNSIGNED_INT_2_10_10_10_REV:
        return 4;
    default: return 1;
    }
}

static void swap_row(uint8_t *out, const uint8_t *in, size_t bytes, int unit)
{
    for (size_t k = 0; k + (size_t)unit <= bytes; k += (size_t)unit)
        for (int b = 0; b < unit; ++b) out[k + (size_t)b] = in[k + (size_t)(unit - 1 - b)];
}

/* Whether a row may go into a texture of one or two channels as it is. */
static int keeps_channels(const struct mgl_texture *t, GLenum format)
{
    GLenum base = mgl_base_format(t->internal);
    if (base == GL_ALPHA) return format == GL_ALPHA;
    if (base == 0x1909 || base == 0x8049) return format == 0x1909 || format == GL_RED;
    if (base == 0x190A) return format == 0x190A;
    if (base == GL_RG) return format != GL_ALPHA && format != 0x190A;
    return base != GL_RED || format != GL_ALPHA;
}

static int convert_generally(struct mgl_texture *t, uint8_t *out, const uint8_t *in, int w, GLenum format, GLenum type)
{
    mgl_pixel *row = malloc(sizeof(*row) * (size_t)w);
    int ok = mgl_unpack_row(format, type, in, w, row);
    if (ok) {
        mgl_to_channels(t->internal, row, w);
        ok = mgl_store_row(t->format, row, w, out);
    }
    free(row);
    return ok;
}

/* The pixels of a region that starts and ends at whole blocks, or at the edge of the level. */
static void store_blocks(struct mgl_ctx *ctx, struct mgl_texture *t, int level, int slice, int x, int y, int w, int h, const mgl_pixel *all)
{
    NSUInteger offset, bytes = (NSUInteger)block_bytes(t->format), row = (NSUInteger)((w + 3) / 4) * bytes, rows = (NSUInteger)((h + 3) / 4);
    id<MTLBuffer> staging = mgl_transient(ctx, NULL, row * rows, &offset);
    uint8_t *out = (uint8_t *)staging.contents + offset;
    for (int by = 0; by < h; by += 4)
        for (int bx = 0; bx < w; bx += 4) {
            mgl_pixel block[16];
            for (int k = 0; k < 16; ++k) {
                int px = bx + k % 4, py = by + k / 4;
                memcpy(block[k], all[(py < h ? py : h - 1) * w + (px < w ? px : w - 1)], sizeof(block[k]));
            }
            mgl_store_block(t->internal, t->format, block, out + (NSUInteger)(by / 4) * row + (NSUInteger)(bx / 4) * bytes);
        }
    [mgl_blit_encoder(ctx) copyFromBuffer:staging
                             sourceOffset:offset
                        sourceBytesPerRow:row
                      sourceBytesPerImage:row * rows
                               sourceSize:MTLSizeMake((NSUInteger)w, (NSUInteger)h, 1)
                                toTexture:t->mtl
                         destinationSlice:(NSUInteger)slice
                         destinationLevel:(NSUInteger)level
                        destinationOrigin:MTLOriginMake((NSUInteger)x, (NSUInteger)y, 0)];
    mgl_texture_written(ctx, t);
}

static void compress(struct mgl_ctx *ctx, struct mgl_texture *t, int level, int slice, int x, int y, int w, int h, GLenum format, GLenum type,
                     const uint8_t *src)
{
    const struct mgl_level *l = &t->levels[level];
    int x0 = x & ~3, y0 = y & ~3, x1 = (x + w + 3) & ~3, y1 = (y + h + 3) & ~3;
    x1 = x1 > l->width ? l->width : x1;
    y1 = y1 > l->height ? l->height : y1;
    int whole = x == x0 && y == y0 && x + w >= x1 && y + h >= y1, wide = x1 - x0;
    if (x < 0 || y < 0 || x + w > l->width || y + h > l->height) return;
    mgl_pixel *all = whole ? malloc(sizeof(*all) * (size_t)wide * (size_t)(y1 - y0)) : mgl_texture_pixels(ctx, t, level, slice, x0, y0, wide, y1 - y0);
    size_t row = (size_t)unpack_row_bytes(ctx, w, format, type);
    src += (size_t)ctx->unpack_skip_rows * row + (size_t)ctx->unpack_skip_pixels * (size_t)mgl_pixel_size(format, type);
    for (int r = 0; r < h; ++r) {
        mgl_pixel *line = all + (y - y0 + r) * wide + x - x0;
        if (!mgl_unpack_row(format, type, src + (size_t)r * row, w, line)) break;
        mgl_to_channels(t->internal, line, w);
    }
    store_blocks(ctx, t, level, slice, x0, y0, wide, y1 - y0, all);
    free(all);
    if (t->generate_mipmap && level == 0) mipmaps(ctx, t);
}

static int depth_stencil_row(float *depth, uint8_t *stencil, const uint8_t *in, int w, GLenum format, GLenum type)
{
    if (format != GL_DEPTH_STENCIL) {
        memset(stencil, 0, (size_t)w);
        return convert_row(MTLPixelFormatDepth32Float, (uint8_t *)depth, in, w, format, type);
    }
    for (int x = 0; x < w; ++x) {
        uint32_t v;
        if (type == GL_FLOAT_32_UNSIGNED_INT_24_8_REV) {
            memcpy(depth + x, in + 8 * x, 4);
            memcpy(&v, in + 8 * x + 4, 4);
        } else {
            memcpy(&v, in + 4 * x, 4);
            depth[x] = (float)((v >> 8) / 16777215.0);
        }
        stencil[x] = (uint8_t)v;
    }
    return type == GL_FLOAT_32_UNSIGNED_INT_24_8_REV || type == GL_UNSIGNED_INT_24_8;
}

static void upload_depth_stencil(struct mgl_ctx *ctx, struct mgl_texture *t, int level, int slice, int x, int y, int w, int h, GLenum format,
                                 GLenum type, const uint8_t *src)
{
    NSUInteger offset, texels = (NSUInteger)w * (NSUInteger)h, stencil_at = texels * 4;
    size_t row = (size_t)unpack_row_bytes(ctx, w, format, type), px = (size_t)mgl_pixel_size(format, type);
    id<MTLBuffer> staging = mgl_transient(ctx, NULL, texels * 5, &offset);
    uint8_t *out = (uint8_t *)staging.contents + offset, *swapped = ctx->unpack_swap ? malloc((size_t)w * px) : NULL;
    src += (size_t)ctx->unpack_skip_rows * row + (size_t)ctx->unpack_skip_pixels * px;
    int ok = 1;
    for (int r = 0; r < h && ok; ++r) {
        const uint8_t *in = src + (size_t)r * row;
        if (swapped) {
            swap_row(swapped, in, (size_t)w * px, px == 2 ? 2 : 4);
            in = swapped;
        }
        ok = depth_stencil_row((float *)out + (size_t)r * (size_t)w, out + stencil_at + (size_t)r * (size_t)w, in, w, format, type);
    }
    free(swapped);
    if (!ok) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    id<MTLBlitCommandEncoder> blit = mgl_blit_encoder(ctx);
    for (int part = 0; part < (format == GL_DEPTH_STENCIL ? 2 : 1); ++part)
        [blit copyFromBuffer:staging
                   sourceOffset:offset + (part ? stencil_at : 0)
              sourceBytesPerRow:(NSUInteger)w * (part ? 1 : 4)
            sourceBytesPerImage:texels * (part ? 1 : 4)
                     sourceSize:MTLSizeMake((NSUInteger)w, (NSUInteger)h, 1)
                      toTexture:t->mtl
               destinationSlice:(NSUInteger)slice
               destinationLevel:(NSUInteger)level
              destinationOrigin:MTLOriginMake((NSUInteger)x, (NSUInteger)y, 0)
                        options:part ? MTLBlitOptionStencilFromDepthStencil : MTLBlitOptionDepthFromDepthStencil];
    mgl_texture_written(ctx, t);
}

static void upload(struct mgl_ctx *ctx, struct mgl_texture *t, int level, int slice, int x, int y, int z, int w, int h,
                   int d, GLenum format, GLenum type, const GLvoid *pixels, int image_size)
{
    const uint8_t *src = mgl_unpack_source(ctx, pixels);
    if (!src || w <= 0 || h <= 0 || d <= 0) return;
    const struct mgl_level *l = &t->levels[level];
    if (!x && !y && !z && w >= l->width && h >= l->height && d >= l->depth) has_content(t, level, slice);
    mgl_texture_flush_clear(ctx, t);
    mgl_texture_realize(ctx, t);
    if (!t->mtl || (NSUInteger)level >= t->mtl.mipmapLevelCount) return;
    int block = compressed(t->format) ? 4 : 1;
    NSUInteger most_w = t->mtl.width >> level, most_h = t->mtl.height >> level, most_d = t->mtl.depth >> level;
    if ((x + w + block - 1) / block > ((int)(most_w ? most_w : 1) + block - 1) / block ||
        (y + h + block - 1) / block > ((int)(most_h ? most_h : 1) + block - 1) / block ||
        (t->target == GL_TEXTURE_3D && (NSUInteger)(z + d) > (most_d ? most_d : 1))) {
        t->levels[level].defined = 0;
        return;
    }
    if (format && compressed(t->format)) {
        compress(ctx, t, level, slice, x, y, w, h, format, type, src);
        return;
    }
    if (t->format == MTLPixelFormatDepth32Float_Stencil8 && format) {
        upload_depth_stencil(ctx, t, level, slice, x, y, w, h, format, type, src);
        return;
    }
    NSUInteger row_out, image_out;
    size_t total;
    int is_compressed = compressed(t->format);
    if (is_compressed) {
        int bw = (w + 3) / 4, bh = (h + 3) / 4;
        row_out = (NSUInteger)(bw * block_bytes(t->format));
        image_out = row_out * (NSUInteger)bh;
        total = image_out * (size_t)d;
        if (image_size > 0 && (size_t)image_size < total) total = (size_t)image_size;
    } else {
        row_out = (NSUInteger)(w * texel_bytes(t->format));
        image_out = row_out * (NSUInteger)h;
        total = image_out * (size_t)d;
    }
    NSUInteger staging_offset;
    id<MTLBuffer> staging = mgl_transient(ctx, NULL, total, &staging_offset);
    uint8_t *out = (uint8_t *)staging.contents + staging_offset;
    if (is_compressed) {
        memcpy(out, src, total);
    } else {
        int row_in = unpack_row_bytes(ctx, w, format, type);
        int rows = ctx->unpack_image_height > 0 ? ctx->unpack_image_height : h;
        int px = mgl_pixel_size(format, type);
        const uint8_t *base = src + (size_t)ctx->unpack_skip_images * (size_t)rows * (size_t)row_in +
                              (size_t)ctx->unpack_skip_rows * (size_t)row_in + (size_t)ctx->unpack_skip_pixels * (size_t)px;
        static int warned;
        int unit = ctx->unpack_swap ? swapped_unit(type) : 1;
        uint8_t *swapped = unit > 1 ? malloc((size_t)w * (size_t)px) : NULL;
        for (int k = 0; k < d; ++k)
            for (int r = 0; r < h; ++r) {
                const uint8_t *in = base + ((size_t)k * (size_t)rows + (size_t)r) * (size_t)row_in;
                uint8_t *o = out + (size_t)k * image_out + (size_t)r * row_out;
                if (swapped) {
                    swap_row(swapped, in, (size_t)w * (size_t)px, unit);
                    in = swapped;
                }
                if ((!keeps_channels(t, format) || !convert_row(t->format, o, in, w, format, type)) && !convert_small(t->internal, t->format, o, in, w, format, type) &&
                    !convert_generally(t, o, in, w, format, type)) {
                    if (!warned++) mgl_log("texture upload 0x%04x/0x%04x into format %lu not converted", format, type, (unsigned long)t->format);
                    memset(o, 0, row_out);
                }
            }
        free(swapped);
    }
    if (t->kept) keep_upload(t, level, x, y, w, h, out, row_out);
    int hoist = ctx->cmd && t->used_serial != ctx->serial && !mgl_upload_inline();
    id<MTLBlitCommandEncoder> blit = hoist ? mgl_upload_encoder(ctx) : mgl_blit_encoder(ctx);
    MTLBlitOption options = MTLBlitOptionNone;
    [blit copyFromBuffer:staging
               sourceOffset:staging_offset
          sourceBytesPerRow:row_out
        sourceBytesPerImage:image_out
                 sourceSize:MTLSizeMake((NSUInteger)w, (NSUInteger)h, (NSUInteger)d)
                  toTexture:t->mtl
           destinationSlice:(NSUInteger)slice
           destinationLevel:(NSUInteger)level
          destinationOrigin:MTLOriginMake((NSUInteger)x, (NSUInteger)y, (NSUInteger)z)
                    options:options];
    if (hoist) {
        t->twin_fresh = 0;
        mgl_texture_wrote(ctx, t);
    } else {
        int drawn = t->drawn;
        mgl_texture_written(ctx, t);
        t->drawn = drawn;
    }
    if (t->generate_mipmap && level == 0) mipmaps(ctx, t);
}

static int define_level(struct mgl_ctx *ctx, GLenum target, GLint level, GLenum internal, GLsizei w, GLsizei h, GLsizei d,
                        struct mgl_texture **out, int *slice)
{
    GLenum proxy = proxy_of(target);
    if (proxy) {
        define_proxy(ctx, proxy, level, internal, w, h, d);
        return 0;
    }
    struct mgl_texture *t = mgl_texture_object(ctx, target);
    if (!t) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return 0;
    }
    if (level < 0 || level >= 16) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return 0;
    }
    MTLPixelFormat format = mgl_pixel_format(internal);
    if (format == MTLPixelFormatInvalid) {
        mgl_log("texture internal format 0x%04x is not supported", internal);
        mgl_error(ctx, GL_INVALID_ENUM);
        return 0;
    }
    if (!level) mgl_use(MGL_USE_TEXTURE, NULL, t->target, internal);
    *slice = target >= GL_TEXTURE_CUBE_MAP_POSITIVE_X && target <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z
                 ? (int)(target - GL_TEXTURE_CUBE_MAP_POSITIVE_X)
                 : 0;
    mgl_texture_unfollow(ctx, t);
    int reset = t->format != format;
    if (level == 0 && (t->levels[0].width != w || t->levels[0].height != h || t->levels[0].depth != d)) reset = 1;
    if (level > 0 && t->levels[0].defined) {
        GLsizei ew = t->levels[0].width >> level, eh = t->levels[0].height >> level;
        if (ew < 1) ew = 1;
        if (eh < 1) eh = 1;
        if ((ew != w || eh != h) && t->target != GL_TEXTURE_CUBE_MAP) reset = 0;
    }
    int first = 0;
    while (first < 16 && !t->levels[first].defined) ++first;
    if (level < first && first < 16 && t->mtl && t->format == format) {
        /* the smaller levels came first */
        int fit = 1;
        for (int l = first; l < 16; ++l)
            if (t->levels[l].defined)
                fit &= fits_level(w, l - level, t->levels[l].width) &&
                       (t->target == GL_TEXTURE_1D || fits_level(h, l - level, t->levels[l].height)) &&
                       (t->target != GL_TEXTURE_3D || fits_level(d, l - level, t->levels[l].depth));
        if (fit) {
            t->levels[level] = (struct mgl_level){.width = w, .height = h, .depth = d, .defined = 1};
            struct mgl_level whole = whole_size(t);
            if ((GLsizei)t->mtl.width != whole.width || (GLsizei)t->mtl.height != whole.height ||
                (t->target == GL_TEXTURE_3D && (GLsizei)t->mtl.depth != whole.depth)) {
                id<MTLTexture> fresh = make_texture(ctx, t, (int)t->mtl.mipmapLevelCount);
                if (fresh) {
                    clear_empty(ctx, t, 1);
                    copy_defined(ctx, t, fresh);
                    t->used_serial = ctx->serial;
                    mgl_texture_wrote(ctx, t);
                    replace_metal(ctx, t, fresh);
                }
            }
            reset = 0;
        }
    }
    if (reset && (t->mtl || t->format != format)) {
        if (t->mtl) mgl_texture_retire_metal(ctx, t);
        if (level == 0) memset(t->levels, 0, sizeof(t->levels));
        t->format = format;
    }
    t->format = format;
    t->internal = internal;
    if (level == 0 || !t->levels[0].defined) {
        swizzle_for_format(t);
    }
    if (!t->levels[level].defined) {
        [t->view release];
        [t->undecoded release];
        t->view = t->undecoded = nil;
    }
    t->levels[level].width = w;
    t->levels[level].height = h;
    t->levels[level].depth = d;
    t->levels[level].defined = 1;
    if (level == 0 && !t->levels[0].defined) t->levels[0].defined = 1;
    *out = t;
    ctx->dirty |= MGL_DIRTY_TEXTURES;
    return 1;
}

struct mgl_texture *mgl_define_image(struct mgl_ctx *ctx, GLenum target, GLenum internal, GLsizei w, GLsizei h)
{
    struct mgl_texture *t;
    int slice;
    return define_level(ctx, target, 0, internal, w, h, 1, &t, &slice) ? t : NULL;
}

/* The texture shares the surface's memory, so later changes to the surface show. */
int mgl_surface_image(struct mgl_ctx *ctx, GLenum target, GLenum internal, GLsizei w, GLsizei h, IOSurfaceRef surface, GLuint plane)
{
    OSType kind = IOSurfaceGetPixelFormat(surface);
    MTLPixelFormat format = kind == 'BGRA' || !kind ? MTLPixelFormatBGRA8Unorm : kind == 'RGBA' ? MTLPixelFormatRGBA8Unorm : MTLPixelFormatInvalid;
    if (format == MTLPixelFormatInvalid || IOSurfaceGetBytesPerElement(surface) != 4) {
        mgl_log("an IOSurface of format 0x%08x cannot become a texture yet", (unsigned)kind);
        return 0;
    }
    struct mgl_texture *t;
    int slice;
    if (w > (GLsizei)IOSurfaceGetWidth(surface) || h > (GLsizei)IOSurfaceGetHeight(surface) ||
        !define_level(ctx, target, 0, internal, w, h, 1, &t, &slice))
        return 0;
    if (t->mtl) mgl_texture_retire_metal(ctx, t);
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format
                                                                                 width:(NSUInteger)w
                                                                                height:(NSUInteger)h
                                                                             mipmapped:NO];
    d.usage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget | MTLTextureUsagePixelFormatView;
    d.storageMode = MTLStorageModeShared;
    t->mtl = [ctx->device newTextureWithDescriptor:d iosurface:surface plane:plane];
    t->mtl_levels = 1;
    t->format = format;
    ctx->dirty |= MGL_DIRTY_TEXTURES;
    return t->mtl != nil;
}

static int mgl_is_proxy(GLenum target)
{
    return target == GL_PROXY_TEXTURE_1D || target == GL_PROXY_TEXTURE_2D || target == GL_PROXY_TEXTURE_3D || target == GL_PROXY_TEXTURE_CUBE_MAP ||
           target == GL_PROXY_TEXTURE_RECTANGLE || target == GL_PROXY_TEXTURE_1D_ARRAY || target == GL_PROXY_TEXTURE_2D_ARRAY;
}

static void list_image(struct mgl_ctx *ctx, GLsizei w, GLsizei h, GLenum format, GLenum type, const GLvoid *pixels, void (^call)(GLenum kind, const void *kept))
{
    GLenum kind = type;
    void *image = pixels || ctx->unpack_buffer ? mgl_keep_image(ctx, MAX(w, 0), MAX(h, 0), format, &kind, pixels) : NULL;
    NSData *data = image ? [[NSData alloc] initWithBytesNoCopy:image length:1 freeWhenDone:YES] : nil;
    mgl_list_call(ctx, ^{
        struct mgl_store_modes modes;
        struct mgl_ctx *now = mgl_current;
        mgl_unpack_plainly(now, &modes);
        now->transfer_touched = modes.touched;
        call(kind, data.bytes);
        mgl_unpack_restore(now, &modes);
    });
    [data release];
}

void mgl_glTexImage2D(GLenum target, GLint level, GLint internal, GLsizei w, GLsizei h, GLint border, GLenum format,
                      GLenum type, const GLvoid *pixels)
{
    mgl_lost("glTexImage2D");
    CTX;
    if (ctx->listing && !mgl_is_proxy(target)) {
        list_image(ctx, w, h, format, type, pixels, ^(GLenum kind, const void *kept) { mgl_glTexImage2D(target, level, internal, w, h, border, format, kind, kept); });
        return;
    }
    (void)border;
    if (__builtin_expect(ctx->transfer_touched || format == 0x1900 /* GL_COLOR_INDEX */, 0)) {
        struct mgl_store_modes kept;
        if (mgl_transfer_upload(ctx, target, &w, &h, 1, &format, &type, &pixels, &kept)) {
            mgl_glTexImage2D(target, level, internal, w, h, border, format, type, pixels);
            mgl_unpack_restore(ctx, &kept);
            return;
        }
    }
    struct mgl_texture *t;
    int slice;
    if (!define_level(ctx, target, level, (GLenum)internal, w, h, 1, &t, &slice)) return;
    if (level == 0 || !t->mtl) make_storage(ctx, t);
    if (!pixels && !ctx->unpack_buffer) has_no_data(t, level, slice);
    else upload(ctx, t, level, slice, 0, 0, 0, w, h, 1, format, type, pixels, 0);
    mgl_hand_over(ctx);
}

void mgl_glTexImage1D(GLenum target, GLint level, GLint internal, GLsizei w, GLint border, GLenum format, GLenum type,
                      const GLvoid *pixels)
{
    mgl_glTexImage2D(target == GL_TEXTURE_1D ? GL_TEXTURE_1D : target, level, internal, w, 1, border, format, type, pixels);
}

void mgl_glTexImage3D(GLenum target, GLint level, GLint internal, GLsizei w, GLsizei h, GLsizei d, GLint border,
                      GLenum format, GLenum type, const GLvoid *pixels)
{
    CTX;
    if (ctx->listing && !mgl_is_proxy(target)) {
        list_image(ctx, w, h * d, format, type, pixels, ^(GLenum kind, const void *kept) { mgl_glTexImage3D(target, level, internal, w, h, d, border, format, kind, kept); });
        return;
    }
    (void)border;
    if (__builtin_expect(ctx->transfer_touched || format == 0x1900 /* GL_COLOR_INDEX */, 0)) {
        struct mgl_store_modes kept;
        if (mgl_transfer_upload(ctx, target, &w, &h, d, &format, &type, &pixels, &kept)) {
            mgl_glTexImage3D(target, level, internal, w, h, d, border, format, type, pixels);
            mgl_unpack_restore(ctx, &kept);
            return;
        }
    }
    struct mgl_texture *t;
    int slice;
    if (!define_level(ctx, target, level, (GLenum)internal, w, h, d, &t, &slice)) return;
    make_storage(ctx, t);
    if (!pixels && !ctx->unpack_buffer) {
        has_no_data(t, level, slice);
        mgl_hand_over(ctx);
        return;
    }
    if (t->target == GL_TEXTURE_2D_ARRAY) {
        has_content(t, level, 0);
        for (int k = 0; k < d; ++k) {
            const uint8_t *p = (const uint8_t *)pixels;
            int rows = ctx->unpack_image_height > 0 ? ctx->unpack_image_height : h;
            size_t image = (size_t)unpack_row_bytes(ctx, w, format, type) * (size_t)rows;
            upload(ctx, t, level, k, 0, 0, 0, w, h, 1, format, type, p ? p + image * (size_t)k : (const uint8_t *)(uintptr_t)(image * (size_t)k), 0);
        }
    } else {
        upload(ctx, t, level, 0, 0, 0, 0, w, h, d, format, type, pixels, 0);
    }
    mgl_hand_over(ctx);
}

static int part_fits(struct mgl_ctx *ctx, const struct mgl_texture *t, GLint level, GLint x, GLint y, GLint z, GLsizei w, GLsizei h, GLsizei d)
{
    const struct mgl_level *l = &t->levels[level];
    if (!l->defined || (x >= 0 && y >= 0 && z >= 0 && w >= 0 && h >= 0 && d >= 0 && x + w <= l->width && y + h <= l->height && z + d <= l->depth)) return 1;
    mgl_error(ctx, GL_INVALID_VALUE);
    return 0;
}

void mgl_glTexSubImage2D(GLenum target, GLint level, GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type,
                         const GLvoid *pixels)
{
    CTX;
    if (ctx->listing) {
        list_image(ctx, w, h, format, type, pixels, ^(GLenum kind, const void *kept) { mgl_glTexSubImage2D(target, level, x, y, w, h, format, kind, kept); });
        return;
    }
    struct mgl_texture *t = mgl_texture_object(ctx, target);
    if (!t || level < 0 || level >= 16) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    if (__builtin_expect(ctx->transfer_touched || format == 0x1900 /* GL_COLOR_INDEX */, 0)) {
        struct mgl_store_modes kept;
        int left = mgl_transfer_upload(ctx, target, &w, &h, 1, &format, &type, &pixels, &kept);
        if (left) {
            if (left > 0) mgl_glTexSubImage2D(target, level, x, y, w, h, format, type, pixels);
            mgl_unpack_restore(ctx, &kept);
            return;
        }
    }
    int slice = target >= GL_TEXTURE_CUBE_MAP_POSITIVE_X && target <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z
                    ? (int)(target - GL_TEXTURE_CUBE_MAP_POSITIVE_X)
                    : 0;
    if (part_fits(ctx, t, level, x, y, 0, w, h, 1)) upload(ctx, t, level, slice, x, y, 0, w, h, 1, format, type, pixels, 0);
    mgl_hand_over(ctx);
}

void mgl_glTexSubImage3D(GLenum target, GLint level, GLint x, GLint y, GLint z, GLsizei w, GLsizei h, GLsizei d,
                         GLenum format, GLenum type, const GLvoid *pixels)
{
    CTX;
    if (ctx->listing) {
        list_image(ctx, w, h * d, format, type, pixels, ^(GLenum kind, const void *kept) { mgl_glTexSubImage3D(target, level, x, y, z, w, h, d, format, kind, kept); });
        return;
    }
    struct mgl_texture *t = mgl_texture_object(ctx, target);
    if (!t || level < 0 || level >= 16) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    if (__builtin_expect(ctx->transfer_touched || format == 0x1900 /* GL_COLOR_INDEX */, 0)) {
        struct mgl_store_modes kept;
        int left = mgl_transfer_upload(ctx, target, &w, &h, d, &format, &type, &pixels, &kept);
        if (left) {
            if (left > 0) mgl_glTexSubImage3D(target, level, x, y, z, w, h, d, format, type, pixels);
            mgl_unpack_restore(ctx, &kept);
            return;
        }
    }
    if (!part_fits(ctx, t, level, x, y, z, w, h, d)) return;
    if (t->target == GL_TEXTURE_2D_ARRAY) {
        int rows = ctx->unpack_image_height > 0 ? ctx->unpack_image_height : h;
        size_t image = (size_t)unpack_row_bytes(ctx, w, format, type) * (size_t)rows;
        for (int k = 0; k < d; ++k) {
            const uint8_t *p = (const uint8_t *)pixels;
            upload(ctx, t, level, z + k, x, y, 0, w, h, 1, format, type, p ? p + image * (size_t)k : (const uint8_t *)(uintptr_t)(image * (size_t)k), 0);
        }
    } else {
        upload(ctx, t, level, 0, x, y, z, w, h, d, format, type, pixels, 0);
    }
    mgl_hand_over(ctx);
}

void mgl_glCompressedTexImage2D(GLenum target, GLint level, GLenum internal, GLsizei w, GLsizei h, GLint border,
                                GLsizei size, const GLvoid *data)
{
    mgl_lost("glCompressedTexImage2D");
    CTX;
    if (data && size > 0) MGL_LISTS_COPY(mgl_unpack_source(ctx, data), size, mgl_glCompressedTexImage2D(target, level, internal, w, h, border, size, kept));
    (void)border;
    struct mgl_texture *t;
    int slice;
    if (!define_level(ctx, target, level, internal, w, h, 1, &t, &slice)) return;
    make_storage(ctx, t);
    if (!data && !ctx->unpack_buffer) has_no_data(t, level, slice);
    else upload(ctx, t, level, slice, 0, 0, 0, w, h, 1, 0, 0, data, size);
    mgl_hand_over(ctx);
}

void mgl_glCompressedTexImage2DARB(GLenum target, GLint level, GLenum internal, GLsizei w, GLsizei h, GLint border,
                                   GLsizei size, const GLvoid *data)
{
    mgl_glCompressedTexImage2D(target, level, internal, w, h, border, size, data);
}

void mgl_glCompressedTexSubImage2D(GLenum target, GLint level, GLint x, GLint y, GLsizei w, GLsizei h, GLenum format,
                                   GLsizei size, const GLvoid *data)
{
    CTX;
    if (data && size > 0) MGL_LISTS_COPY(mgl_unpack_source(ctx, data), size, mgl_glCompressedTexSubImage2D(target, level, x, y, w, h, format, size, kept));
    (void)format;
    struct mgl_texture *t = mgl_texture_object(ctx, target);
    if (!t || level < 0 || level > 15 || !t->levels[level].defined) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    int slice = target >= GL_TEXTURE_CUBE_MAP_POSITIVE_X && target <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z
                    ? (int)(target - GL_TEXTURE_CUBE_MAP_POSITIVE_X)
                    : 0;
    upload(ctx, t, level, slice, x, y, 0, w, h, 1, 0, 0, data, size);
    mgl_hand_over(ctx);
}

/* Every compressed format here is made of blocks of four rows, which a one-dimensional image does not have. */
void mgl_glCompressedTexImage1D(GLenum target, GLint level, GLenum internal, GLsizei w, GLint border, GLsizei size, const GLvoid *data)
{
    CTX;
    mgl_error(ctx, GL_INVALID_ENUM);
}

void mgl_glCompressedTexSubImage1D(GLenum target, GLint level, GLint x, GLsizei w, GLenum format, GLsizei size, const GLvoid *data)
{
    CTX;
    mgl_error(ctx, GL_INVALID_ENUM);
}

void mgl_glCompressedTexImage3D(GLenum target, GLint level, GLenum internal, GLsizei w, GLsizei h, GLsizei d, GLint border,
                                GLsizei size, const GLvoid *data)
{
    CTX;
    if (data && size > 0) MGL_LISTS_COPY(mgl_unpack_source(ctx, data), size, mgl_glCompressedTexImage3D(target, level, internal, w, h, d, border, size, kept));
    (void)border;
    struct mgl_texture *t;
    int slice;
    if (!define_level(ctx, target, level, internal, w, h, d, &t, &slice)) return;
    mgl_texture_realize(ctx, t);
    if (!data && !ctx->unpack_buffer) {
        mgl_hand_over(ctx);
        return;
    }
    if (t->target == GL_TEXTURE_2D_ARRAY) {
        size_t image = (size_t)size / (size_t)(d ? d : 1);
        for (int k = 0; k < d; ++k)
            upload(ctx, t, level, k, 0, 0, 0, w, h, 1, 0, 0, (const uint8_t *)data + image * (size_t)k, (int)image);
    } else {
        upload(ctx, t, level, 0, 0, 0, 0, w, h, d, 0, 0, data, size);
    }
    mgl_hand_over(ctx);
}

void mgl_glCompressedTexImage3DARB(GLenum target, GLint level, GLenum internal, GLsizei w, GLsizei h, GLsizei d,
                                   GLint border, GLsizei size, const GLvoid *data)
{
    mgl_glCompressedTexImage3D(target, level, internal, w, h, d, border, size, data);
}

void mgl_glCompressedTexSubImage3D(GLenum target, GLint level, GLint x, GLint y, GLint z, GLsizei w, GLsizei h,
                                   GLsizei d, GLenum format, GLsizei size, const GLvoid *data)
{
    CTX;
    if (data && size > 0) MGL_LISTS_COPY(mgl_unpack_source(ctx, data), size, mgl_glCompressedTexSubImage3D(target, level, x, y, z, w, h, d, format, size, kept));
    (void)format;
    struct mgl_texture *t = mgl_texture_object(ctx, target);
    if (!t || level < 0 || level > 15 || !t->levels[level].defined) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    if (t->target == GL_TEXTURE_2D_ARRAY) {
        size_t image = (size_t)size / (size_t)(d ? d : 1);
        for (int k = 0; k < d; ++k)
            upload(ctx, t, level, z + k, x, y, 0, w, h, 1, 0, 0, (const uint8_t *)data + image * (size_t)k, (int)image);
    } else {
        upload(ctx, t, level, 0, x, y, z, w, h, d, 0, 0, data, size);
    }
    mgl_hand_over(ctx);
}

/* the smallest count the GPU has that is not below the one asked for, as in Apple's OpenGL; 0 if there is none */
int mgl_sample_count_for(struct mgl_ctx *ctx, GLsizei asked)
{
    if (asked <= 0) return 1;
    for (int s = 2; s <= 4; s <<= 1)
        if (s >= asked && [ctx->device supportsTextureSampleCount:(NSUInteger)s]) return s;
    return 0;
}

void mgl_glTexImage2DMultisample(GLenum target, GLsizei samples, GLint internal, GLsizei w, GLsizei h, GLboolean fixed)
{
    CTX;
    (void)fixed;
    struct mgl_texture *t = mgl_texture_object(ctx, target);
    int count = mgl_sample_count_for(ctx, samples);
    if (!t || !count) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    if (t->mtl) mgl_texture_retire_metal(ctx, t);
    memset(t->levels, 0, sizeof(t->levels));
    t->format = mgl_pixel_format((GLenum)internal);
    t->internal = (GLenum)internal;
    t->samples = count;
    t->levels[0].width = w;
    t->levels[0].height = h;
    t->levels[0].depth = 1;
    t->levels[0].defined = 1;
    make_storage(ctx, t);
    has_no_data(t, 0, 0);
}

static void texture_param(struct mgl_texture *t, struct mgl_sampler_params *p, GLenum pname, const GLfloat *f, const GLint *i)
{
    GLfloat v = f ? f[0] : (GLfloat)i[0];
    GLenum e = (GLenum)(f ? (GLint)f[0] : i[0]);
    switch (pname) {
    case GL_TEXTURE_MIN_FILTER: p->min_filter = e; break;
    case GL_TEXTURE_MAG_FILTER: p->mag_filter = e; break;
    case GL_TEXTURE_WRAP_S: p->wrap[0] = e; break;
    case GL_TEXTURE_WRAP_T: p->wrap[1] = e; break;
    case GL_TEXTURE_WRAP_R: p->wrap[2] = e; break;
    case GL_TEXTURE_MIN_LOD: p->min_lod = v; break;
    case GL_TEXTURE_MAX_LOD: p->max_lod = v; break;
    case GL_TEXTURE_LOD_BIAS: p->lod_bias = v; break;
    case GL_TEXTURE_MAX_ANISOTROPY_EXT: p->anisotropy = v; break;
    case GL_TEXTURE_COMPARE_MODE: p->compare_mode = e; break;
    case GL_TEXTURE_COMPARE_FUNC: p->compare_func = e; break;
    case GL_TEXTURE_BORDER_COLOR:
        for (int k = 0; k < 4; ++k) p->border[k] = f ? f[k] : (GLfloat)i[k];
        break;
    case 0x8A48:
        p->srgb_decode = e;
        break;
    default:
        if (!t) return;
        switch (pname) {
        case GL_TEXTURE_BASE_LEVEL: t->base_level = (int)v; break;
        case GL_TEXTURE_MAX_LEVEL: t->max_level = (int)v; break;
        case GL_TEXTURE_SWIZZLE_R: t->asked_swizzle[0] = e; swizzle_for_format(t); break;
        case GL_TEXTURE_SWIZZLE_G: t->asked_swizzle[1] = e; swizzle_for_format(t); break;
        case GL_TEXTURE_SWIZZLE_B: t->asked_swizzle[2] = e; swizzle_for_format(t); break;
        case GL_TEXTURE_SWIZZLE_A: t->asked_swizzle[3] = e; swizzle_for_format(t); break;
        case GL_TEXTURE_SWIZZLE_RGBA:
            for (int k = 0; k < 4; ++k) t->asked_swizzle[k] = (GLenum)(f ? (GLint)f[k] : i[k]);
            swizzle_for_format(t);
            break;
        case 0x8191 /* GL_GENERATE_MIPMAP */: t->generate_mipmap = v != 0; return;
        case GL_TEXTURE_PRIORITY: t->priority = v < 0 ? 0 : v > 1 ? 1 : v; return;
        case GL_DEPTH_TEXTURE_MODE: t->depth_mode = e; break;
        case 0x85BC /* GL_TEXTURE_STORAGE_HINT_APPLE */: t->storage_hint = e; return;
        default: break;
        }
        [t->view release];
        [t->undecoded release];
        t->view = t->undecoded = nil;
        return;
    }
    if (t) {
        [t->sampler_state release];
        t->sampler_state = nil;
    }
}

/* A refused value leaves the one before it: programs ask for mipmaps in the magnifying filter, or repeating rectangles. */
static GLenum parameter_error(GLenum target, GLenum pname, GLfloat v, GLint e)
{
    int rectangle = target == GL_TEXTURE_RECTANGLE, ok = 1;
    switch (pname) {
    case GL_TEXTURE_MIN_FILTER: ok = e == GL_NEAREST || e == GL_LINEAR || (!rectangle && e >= GL_NEAREST_MIPMAP_NEAREST && e <= GL_LINEAR_MIPMAP_LINEAR); break;
    case GL_TEXTURE_MAG_FILTER: ok = e == GL_NEAREST || e == GL_LINEAR; break;
    case GL_TEXTURE_WRAP_S: case GL_TEXTURE_WRAP_T: case GL_TEXTURE_WRAP_R:
        ok = e == GL_CLAMP_TO_EDGE || e == GL_CLAMP_TO_BORDER || e == 0x2900 /* GL_CLAMP */ ||
             (!rectangle && (e == GL_REPEAT || e == GL_MIRRORED_REPEAT || e == 0x8742 || e == 0x8743 || e == 0x8912 /* mirrored once */));
        break;
    case GL_TEXTURE_BASE_LEVEL: return e < 0 ? GL_INVALID_VALUE : rectangle && e ? GL_INVALID_OPERATION : 0;
    case GL_TEXTURE_MAX_LEVEL: return e < 0 ? GL_INVALID_VALUE : 0;
    case GL_TEXTURE_MAX_ANISOTROPY_EXT: return v < 1 ? GL_INVALID_VALUE : 0;
    case GL_TEXTURE_COMPARE_MODE: ok = e == GL_NONE || e == GL_COMPARE_REF_TO_TEXTURE; break;
    case GL_TEXTURE_COMPARE_FUNC: ok = e >= GL_NEVER && e <= GL_ALWAYS; break;
    case GL_DEPTH_TEXTURE_MODE: ok = e == 0x1909 || e == GL_ALPHA || e == 0x8049 || e == GL_RED; break;
    case 0x85BC /* GL_TEXTURE_STORAGE_HINT_APPLE */: ok = e >= 0x85BD && e <= 0x85BF; break;
    case 0x8A48 /* GL_TEXTURE_SRGB_DECODE_EXT */: ok = e == 0x8A49 || e == 0x8A4A; break;
    case GL_TEXTURE_MIN_LOD: case GL_TEXTURE_MAX_LOD: case GL_TEXTURE_LOD_BIAS: case GL_TEXTURE_BORDER_COLOR: case GL_TEXTURE_PRIORITY:
    case 0x8191 /* GL_GENERATE_MIPMAP */: case 0x80BF /* GL_TEXTURE_COMPARE_FAIL_VALUE_ARB */:
    case GL_TEXTURE_SWIZZLE_R: case GL_TEXTURE_SWIZZLE_G: case GL_TEXTURE_SWIZZLE_B: case GL_TEXTURE_SWIZZLE_A: case GL_TEXTURE_SWIZZLE_RGBA:
        break;
    default: ok = 0; break;
    }
    return ok ? 0 : GL_INVALID_ENUM;
}

static void tex_parameter(GLenum target, GLenum pname, const GLfloat *f, const GLint *i)
{
    CTX;
    MGL_LISTS_COPY(f ? (const void *)f : i, pname == GL_TEXTURE_BORDER_COLOR || pname == GL_TEXTURE_SWIZZLE_RGBA ? 16 : 4,
                   tex_parameter(target, pname, f ? kept : NULL, f ? NULL : kept));
    struct mgl_texture *t = mgl_texture_object(ctx, target);
    if (!t || target != base_target(target)) {
        mgl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    GLenum error = parameter_error(target, pname, f ? f[0] : (GLfloat)i[0], f ? (GLint)f[0] : i[0]);
    if (error) {
        mgl_error(ctx, error);
        return;
    }
    texture_param(t, &t->sampler, pname, f, i);
    ctx->dirty |= MGL_DIRTY_TEXTURES;
}

void mgl_glTexParameteri(GLenum target, GLenum pname, GLint v) { tex_parameter(target, pname, NULL, &v); }
void mgl_glTexParameterf(GLenum target, GLenum pname, GLfloat v) { tex_parameter(target, pname, &v, NULL); }
static const GLfloat *color_of(const GLint *v, GLfloat *f)
{
    for (int k = 0; k < 4; ++k) f[k] = (GLfloat)(v[k] / 2147483647.0);
    return f;
}

void mgl_glTexParameteriv(GLenum target, GLenum pname, const GLint *v)
{
    GLfloat f[4];
    if (pname == GL_TEXTURE_BORDER_COLOR) tex_parameter(target, pname, color_of(v, f), NULL);
    else if (pname == GL_TEXTURE_PRIORITY) tex_parameter(target, pname, (f[0] = (GLfloat)(v[0] / 2147483647.0), f), NULL);
    else tex_parameter(target, pname, NULL, v);
}

void mgl_glTexParameterIiv(GLenum target, GLenum pname, const GLint *v) { tex_parameter(target, pname, NULL, v); }
void mgl_glTexParameterIuiv(GLenum target, GLenum pname, const GLuint *v) { tex_parameter(target, pname, NULL, (const GLint *)v); }
void mgl_glTexParameterfv(GLenum target, GLenum pname, const GLfloat *v) { tex_parameter(target, pname, v, NULL); }

static void prioritize(GLuint name, GLfloat priority)
{
    CTX;
    MGL_LISTS(prioritize(name, priority));
    pthread_mutex_lock(&ctx->share->lock);
    struct mgl_texture *t = name ? mgl_names_get(&ctx->share->textures, name) : NULL;
    pthread_mutex_unlock(&ctx->share->lock);
    if (t) t->priority = priority < 0 ? 0 : priority > 1 ? 1 : priority;
}

void mgl_glPrioritizeTextures(GLsizei n, const GLuint *textures, const GLclampf *priorities)
{
    CTX;
    if (n < 0) mgl_error(ctx, GL_INVALID_VALUE);
    for (GLsizei k = 0; k < n; ++k) prioritize(textures[k], priorities[k]);
}

static int texture_get(struct mgl_texture *t, const struct mgl_sampler_params *p, GLenum pname, GLfloat *out)
{
    switch (pname) {
    case GL_TEXTURE_MIN_FILTER: *out = (GLfloat)p->min_filter; return 1;
    case GL_TEXTURE_MAG_FILTER: *out = (GLfloat)p->mag_filter; return 1;
    case GL_TEXTURE_WRAP_S: *out = (GLfloat)p->wrap[0]; return 1;
    case GL_TEXTURE_WRAP_T: *out = (GLfloat)p->wrap[1]; return 1;
    case GL_TEXTURE_WRAP_R: *out = (GLfloat)p->wrap[2]; return 1;
    case GL_TEXTURE_MIN_LOD: *out = p->min_lod; return 1;
    case GL_TEXTURE_MAX_LOD: *out = p->max_lod; return 1;
    case GL_TEXTURE_LOD_BIAS: *out = p->lod_bias; return 1;
    case GL_TEXTURE_MAX_ANISOTROPY_EXT: *out = p->anisotropy; return 1;
    case GL_TEXTURE_COMPARE_MODE: *out = (GLfloat)p->compare_mode; return 1;
    case GL_TEXTURE_COMPARE_FUNC: *out = (GLfloat)p->compare_func; return 1;
    case GL_TEXTURE_BORDER_COLOR: memcpy(out, p->border, sizeof(p->border)); return 4;
    case 0x8A48: *out = (GLfloat)(p->srgb_decode ? p->srgb_decode : 0x8A49); return 1;
    default: break;
    }
    if (!t) return 0;
    switch (pname) {
    case GL_TEXTURE_BASE_LEVEL: *out = (GLfloat)t->base_level; return 1;
    case GL_TEXTURE_MAX_LEVEL: *out = (GLfloat)t->max_level; return 1;
    case GL_TEXTURE_SWIZZLE_R: *out = (GLfloat)t->asked_swizzle[0]; return 1;
    case GL_TEXTURE_SWIZZLE_G: *out = (GLfloat)t->asked_swizzle[1]; return 1;
    case GL_TEXTURE_SWIZZLE_B: *out = (GLfloat)t->asked_swizzle[2]; return 1;
    case GL_TEXTURE_SWIZZLE_A: *out = (GLfloat)t->asked_swizzle[3]; return 1;
    case GL_TEXTURE_IMMUTABLE_FORMAT: *out = (GLfloat)t->immutable; return 1;
    case 0x8191 /* GL_GENERATE_MIPMAP */: *out = (GLfloat)t->generate_mipmap; return 1;
    case GL_TEXTURE_PRIORITY: *out = t->priority; return 1;
    case GL_TEXTURE_RESIDENT: *out = 1; return 1;
    case GL_DEPTH_TEXTURE_MODE: *out = (GLfloat)t->depth_mode; return 1;
    case 0x85B7 /* GL_TEXTURE_RANGE_LENGTH_APPLE */: *out = (GLfloat)t->range_length; return 1;
    case 0x85BC /* GL_TEXTURE_STORAGE_HINT_APPLE */: *out = (GLfloat)(t->storage_hint ? t->storage_hint : 0x85BD); return 1;
    default: return 0;
    }
}

static struct mgl_texture *range_texture(struct mgl_ctx *ctx, GLenum target)
{
    int slot = mgl_target_slot(target);
    if (slot < 0 || slot > 4 || base_target(target) != target) {
        mgl_error(ctx, GL_INVALID_ENUM);
        return NULL;
    }
    return mgl_texture_object(ctx, target);
}

void mgl_glTextureRangeAPPLE(GLenum target, GLsizei length, const GLvoid *pointer)
{
    CTX;
    struct mgl_texture *t = range_texture(ctx, target);
    if (!t) return;
    if (length < 0) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    t->range_length = length;
    t->range = pointer;
}

void mgl_glGetTexParameterPointervAPPLE(GLenum target, GLenum pname, GLvoid **out)
{
    CTX;
    struct mgl_texture *t = range_texture(ctx, target);
    if (!t) return;
    if (pname != 0x85B8) mgl_error(ctx, GL_INVALID_ENUM);
    else *out = (GLvoid *)t->range;
}

void mgl_glGetTexParameterfv(GLenum target, GLenum pname, GLfloat *out)
{
    CTX;
    struct mgl_texture *t = mgl_texture_object(ctx, target);
    if (!t || target != base_target(target) || !texture_get(t, &t->sampler, pname, out)) mgl_error(ctx, GL_INVALID_ENUM);
}

void mgl_glGetTexParameteriv(GLenum target, GLenum pname, GLint *out)
{
    CTX;
    struct mgl_texture *t = mgl_texture_object(ctx, target);
    GLfloat f[4];
    int n = t && target == base_target(target) ? texture_get(t, &t->sampler, pname, f) : 0;
    if (!n) {
        mgl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    int color = pname == GL_TEXTURE_BORDER_COLOR || pname == GL_TEXTURE_PRIORITY;
    for (int k = 0; k < n; ++k) out[k] = color ? (GLint)(f[k] * 2147483647.0) : (GLint)lrintf(f[k]);
}

void mgl_glGetTexLevelParameteriv(GLenum target, GLint level, GLenum pname, GLint *out)
{
    CTX;
    GLenum proxy = proxy_of(target);
    struct mgl_texture *t = proxy ? proxy_object(ctx, proxy) : mgl_texture_object(ctx, target);
    if (!t || level < 0 || level >= 16) {
        *out = 0;
        return;
    }
    if (t->shown) mgl_texture_follow(ctx, t);
    struct mgl_level *l = &t->levels[level];
    switch (pname) {
    case GL_TEXTURE_WIDTH: *out = l->defined ? l->width : 0; break;
    case GL_TEXTURE_HEIGHT: *out = l->defined ? l->height : 0; break;
    case GL_TEXTURE_DEPTH: *out = l->defined ? l->depth : 0; break;
    case GL_TEXTURE_INTERNAL_FORMAT: *out = l->defined ? (GLint)mgl_sized_format(t->internal) : 0; break;
    case GL_TEXTURE_COMPRESSED: *out = compressed(t->format); break;
    case GL_TEXTURE_COMPRESSED_IMAGE_SIZE:
        *out = compressed(t->format) ? ((l->width + 3) / 4) * ((l->height + 3) / 4) * block_bytes(t->format) : 0;
        break;
    case GL_TEXTURE_SAMPLES: *out = t->samples; break;
    case GL_TEXTURE_RED_SIZE: case GL_TEXTURE_GREEN_SIZE: case GL_TEXTURE_BLUE_SIZE: case GL_TEXTURE_ALPHA_SIZE:
    case 0x8060 /* GL_TEXTURE_LUMINANCE_SIZE */: case 0x8061 /* GL_TEXTURE_INTENSITY_SIZE */: case GL_TEXTURE_DEPTH_SIZE:
    case GL_TEXTURE_STENCIL_SIZE:
        *out = l->defined ? mgl_channel_bits(t->internal, pname) : 0;
        break;
    case GL_TEXTURE_SHARED_SIZE: *out = l->defined && t->internal == GL_RGB9_E5 ? 5 : 0; break;
    case GL_TEXTURE_RED_TYPE: case GL_TEXTURE_GREEN_TYPE: case GL_TEXTURE_BLUE_TYPE: case GL_TEXTURE_ALPHA_TYPE:
    case 0x8C14 /* GL_TEXTURE_LUMINANCE_TYPE_ARB */: case 0x8C15 /* GL_TEXTURE_INTENSITY_TYPE_ARB */: case GL_TEXTURE_DEPTH_TYPE:
        *out = l->defined ? mgl_channel_type(t->internal, pname) : 0;
        break;
    case 0x1005 /* GL_TEXTURE_BORDER */: *out = 0; break;
    default: mgl_error(ctx, GL_INVALID_ENUM); break;
    }
}

void mgl_glGetTexLevelParameterfv(GLenum target, GLint level, GLenum pname, GLfloat *out)
{
    GLint v = 0;
    mgl_glGetTexLevelParameteriv(target, level, pname, &v);
    *out = (GLfloat)v;
}

void mgl_glGenerateMipmap(GLenum target)
{
    CTX;
    struct mgl_texture *t = mgl_texture_object(ctx, target);
    if (!t || !t->levels[0].defined) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    mipmaps(ctx, t);
    mgl_hand_over(ctx);
}

static void shrink_blocks(struct mgl_ctx *ctx, struct mgl_texture *t, int slice)
{
    int w = t->levels[0].width, h = t->levels[0].height;
    mgl_pixel *all = mgl_texture_pixels(ctx, t, 0, slice, 0, 0, w, h);
    for (int l = 1; all && l < (int)t->mtl.mipmapLevelCount; ++l) {
        int nw = w > 1 ? w / 2 : 1, nh = h > 1 ? h / 2 : 1;
        for (int y = 0; y < nh; ++y)
            for (int x = 0; x < nw; ++x) {
                int x1 = 2 * x + 1 < w ? 2 * x + 1 : w - 1, y1 = 2 * y + 1 < h ? 2 * y + 1 : h - 1;
                int x0 = 2 * x < w ? 2 * x : w - 1, y0 = 2 * y < h ? 2 * y : h - 1;
                mgl_pixel p;
                for (int c = 0; c < 4; ++c) p[c] = (all[y0 * w + x0][c] + all[y0 * w + x1][c] + all[y1 * w + x0][c] + all[y1 * w + x1][c]) / 4;
                memcpy(all[y * nw + x], p, sizeof(p));
            }
        w = nw;
        h = nh;
        store_blocks(ctx, t, l, slice, 0, 0, w, h, all);
    }
    free(all);
}

static void mipmaps(struct mgl_ctx *ctx, struct mgl_texture *t)
{
    int levels = full_chain(t->levels[0].width, t->levels[0].height, t->target == GL_TEXTURE_3D ? t->levels[0].depth : 1);
    for (int l = 1; l < levels && l < 16; ++l) {
        GLsizei w = t->levels[0].width >> l, h = t->levels[0].height >> l, d = t->target == GL_TEXTURE_3D ? t->levels[0].depth >> l : t->levels[0].depth;
        t->levels[l].width = w > 0 ? w : 1;
        t->levels[l].height = h > 0 ? h : 1;
        t->levels[l].depth = d > 0 ? d : 1;
        t->levels[l].defined = 1;
        for (int f = 0; f < 6; ++f) has_content(t, l, f);
    }
    mgl_texture_realize(ctx, t);
    mgl_texture_flush_clear(ctx, t);
    if (!t->mtl || t->mtl.mipmapLevelCount < 2) return;
    if (compressed(t->format)) {
        for (int s = 0; s < (int)(t->target == GL_TEXTURE_CUBE_MAP ? 6 : t->mtl.arrayLength); ++s) shrink_blocks(ctx, t, s);
        return;
    }
    [mgl_blit_encoder(ctx) generateMipmapsForTexture:t->mtl];
    t->used_serial = ctx->serial;
    mgl_texture_written(ctx, t);
}

void mgl_glGenerateMipmapEXT(GLenum target) { mgl_glGenerateMipmap(target); }

void mgl_glTexBuffer(GLenum target, GLenum internal, GLuint buffer)
{
    CTX;
    struct mgl_texture *t = mgl_texture_object(ctx, target);
    if (!t) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    t->buffer = buffer_object(ctx, buffer, 0);
    t->buffer_format = internal;
    t->format = mgl_pixel_format(internal);
    t->internal = internal;
    if (t->mtl) mgl_texture_retire_metal(ctx, t);
    t->buffer_storage = nil;
    ctx->dirty |= MGL_DIRTY_TEXTURES;
}

void mgl_glTexBufferARB(GLenum target, GLenum internal, GLuint buffer) { mgl_glTexBuffer(target, internal, buffer); }

id<MTLTexture> mgl_buffer_texture(struct mgl_ctx *ctx, struct mgl_texture *t)
{
    struct mgl_buffer *b = t->buffer;
    if (!b || !b->mtl || t->format == MTLPixelFormatInvalid) return nil;
    if (t->mtl && t->buffer_storage == b->mtl) return t->mtl;
    [t->mtl release];
    t->mtl = nil;
    NSUInteger texel = (NSUInteger)texel_bytes(t->format);
    NSUInteger width = (NSUInteger)b->size / texel;
    if (!width) return nil;
    MTLTextureDescriptor *d = [MTLTextureDescriptor textureBufferDescriptorWithPixelFormat:t->format
                                                                                     width:width
                                                                           resourceOptions:b->mtl.resourceOptions
                                                                                     usage:MTLTextureUsageShaderRead];
    NSUInteger align = [ctx->device minimumTextureBufferAlignmentForPixelFormat:t->format];
    NSUInteger row = (width * texel + align - 1) / align * align;
    t->mtl = [b->mtl newTextureWithDescriptor:d offset:0 bytesPerRow:row];
    t->buffer_storage = b->mtl;
    return t->mtl;
}

static void storage(GLenum target, GLsizei levels, GLenum internal, GLsizei w, GLsizei h, GLsizei d)
{
    CTX;
    struct mgl_texture *t = mgl_texture_object(ctx, target);
    MTLPixelFormat format = mgl_pixel_format(internal);
    if (!t || t->immutable) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    if (format == MTLPixelFormatInvalid || levels < 1 || levels > 16) {
        mgl_error(ctx, format == MTLPixelFormatInvalid ? GL_INVALID_ENUM : GL_INVALID_VALUE);
        return;
    }
    mgl_texture_unfollow(ctx, t);
    if (t->mtl) mgl_texture_retire_metal(ctx, t);
    memset(t->levels, 0, sizeof(t->levels));
    t->format = format;
    t->internal = internal;
    t->immutable = 1;
    swizzle_for_format(t);
    int layered = t->target == GL_TEXTURE_2D_ARRAY;
    for (int l = 0; l < levels; ++l) {
        GLsizei lw = w >> l, lh = h >> l, ld = layered ? d : d >> l;
        t->levels[l].width = lw > 0 ? lw : 1;
        t->levels[l].height = lh > 0 ? lh : 1;
        t->levels[l].depth = ld > 0 ? ld : 1;
        t->levels[l].defined = 1;
    }
    t->max_level = levels - 1 < t->max_level ? levels - 1 : t->max_level;
    make_storage(ctx, t);
    for (int l = 0; l < levels; ++l)
        for (int f = 0; f < 6; ++f) has_no_data(t, l, f);
    ctx->dirty |= MGL_DIRTY_TEXTURES;
}

void mgl_glTexStorage1D(GLenum target, GLsizei levels, GLenum internal, GLsizei w) { storage(target, levels, internal, w, 1, 1); }
void mgl_glTexStorage2D(GLenum target, GLsizei levels, GLenum internal, GLsizei w, GLsizei h) { storage(target, levels, internal, w, h, 1); }
void mgl_glTexStorage3D(GLenum target, GLsizei levels, GLenum internal, GLsizei w, GLsizei h, GLsizei d) { storage(target, levels, internal, w, h, d); }

/* sampler objects */

void mgl_glGenSamplers(GLsizei n, GLuint *names)
{
    CTX;
    pthread_mutex_lock(&ctx->share->lock);
    for (GLsizei k = 0; k < n; ++k) {
        names[k] = mgl_names_gen(&ctx->share->samplers);
        struct mgl_sampler *s = calloc(1, sizeof(*s));
        s->name = names[k];
        mgl_sampler_defaults(&s->params, GL_TEXTURE_2D);
        mgl_names_put(&ctx->share->samplers, names[k], s);
    }
    pthread_mutex_unlock(&ctx->share->lock);
}

void mgl_glDeleteSamplers(GLsizei n, const GLuint *names)
{
    CTX;
    for (GLsizei k = 0; k < n; ++k) {
        pthread_mutex_lock(&ctx->share->lock);
        struct mgl_sampler *s = mgl_names_remove(&ctx->share->samplers, names[k]);
        pthread_mutex_unlock(&ctx->share->lock);
        if (!s) continue;
        for (int u = 0; u < MGL_UNITS; ++u)
            if (ctx->unit_samplers[u] == s) ctx->unit_samplers[u] = NULL;
        [s->state release];
        free(s);
    }
    ctx->dirty |= MGL_DIRTY_TEXTURES;
}

static struct mgl_sampler *sampler_named(struct mgl_ctx *ctx, GLuint name)
{
    pthread_mutex_lock(&ctx->share->lock);
    struct mgl_sampler *s = mgl_names_get(&ctx->share->samplers, name);
    pthread_mutex_unlock(&ctx->share->lock);
    return s;
}

void mgl_glBindSampler(GLuint unit, GLuint name)
{
    CTX;
    if (unit >= MGL_UNITS) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    ctx->unit_samplers[unit] = name ? sampler_named(ctx, name) : NULL;
    ctx->dirty |= MGL_DIRTY_TEXTURES;
}

GLboolean mgl_glIsSampler(GLuint name)
{
    CTXV(GL_FALSE);
    return (GLboolean)(sampler_named(ctx, name) != NULL);
}

static void sampler_parameter(GLuint name, GLenum pname, const GLfloat *f, const GLint *i)
{
    CTX;
    struct mgl_sampler *s = sampler_named(ctx, name);
    if (!s) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    texture_param(NULL, &s->params, pname, f, i);
    [s->state release];
    s->state = nil;
    ctx->dirty |= MGL_DIRTY_TEXTURES;
}

void mgl_glSamplerParameteri(GLuint s, GLenum pname, GLint v) { sampler_parameter(s, pname, NULL, &v); }
void mgl_glSamplerParameterf(GLuint s, GLenum pname, GLfloat v) { sampler_parameter(s, pname, &v, NULL); }
void mgl_glSamplerParameteriv(GLuint s, GLenum pname, const GLint *v) { sampler_parameter(s, pname, NULL, v); }
void mgl_glSamplerParameterfv(GLuint s, GLenum pname, const GLfloat *v) { sampler_parameter(s, pname, v, NULL); }

void mgl_glGetSamplerParameteriv(GLuint name, GLenum pname, GLint *out)
{
    CTX;
    struct mgl_sampler *s = sampler_named(ctx, name);
    GLfloat f[4];
    int n = s ? texture_get(NULL, &s->params, pname, f) : 0;
    if (!n) {
        mgl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    for (int k = 0; k < n; ++k) out[k] = (GLint)f[k];
}

void mgl_glGetSamplerParameterfv(GLuint name, GLenum pname, GLfloat *out)
{
    CTX;
    struct mgl_sampler *s = sampler_named(ctx, name);
    if (!s || !texture_get(NULL, &s->params, pname, out)) mgl_error(ctx, GL_INVALID_ENUM);
}

static MTLSamplerAddressMode address_mode(GLenum wrap)
{
    switch (wrap) {
    case GL_CLAMP_TO_EDGE: case 0x2900 /* GL_CLAMP */: return MTLSamplerAddressModeClampToEdge;
    case GL_MIRRORED_REPEAT: return MTLSamplerAddressModeMirrorRepeat;
    case GL_CLAMP_TO_BORDER: return MTLSamplerAddressModeClampToBorderColor;
    case 0x8742 /* GL_MIRROR_CLAMP */: case 0x8743 /* GL_MIRROR_CLAMP_TO_EDGE */: case 0x8912 /* GL_MIRROR_CLAMP_TO_BORDER */: return MTLSamplerAddressModeMirrorClampToEdge;
    default: return MTLSamplerAddressModeRepeat;
    }
}

MTLCompareFunction mgl_compare(GLenum f)
{
    switch (f) {
    case GL_NEVER: return MTLCompareFunctionNever;
    case GL_LESS: return MTLCompareFunctionLess;
    case GL_EQUAL: return MTLCompareFunctionEqual;
    case GL_LEQUAL: return MTLCompareFunctionLessEqual;
    case GL_GREATER: return MTLCompareFunctionGreater;
    case GL_NOTEQUAL: return MTLCompareFunctionNotEqual;
    case GL_GEQUAL: return MTLCompareFunctionGreaterEqual;
    default: return MTLCompareFunctionAlways;
    }
}

id<MTLSamplerState> mgl_sampler_state(struct mgl_ctx *ctx, const struct mgl_sampler_params *p)
{
    static NSMutableDictionary *cache;
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    NSData *key = [[NSData alloc] initWithBytes:p length:sizeof(*p)];
    pthread_mutex_lock(&lock);
    if (!cache) cache = [NSMutableDictionary new];
    id<MTLSamplerState> state = cache[key];
    if (!state) {
        MTLSamplerDescriptor *d = [MTLSamplerDescriptor new];
        d.minFilter = (p->min_filter == GL_NEAREST || p->min_filter == GL_NEAREST_MIPMAP_NEAREST || p->min_filter == GL_NEAREST_MIPMAP_LINEAR)
                          ? MTLSamplerMinMagFilterNearest
                          : MTLSamplerMinMagFilterLinear;
        d.magFilter = p->mag_filter == GL_NEAREST ? MTLSamplerMinMagFilterNearest : MTLSamplerMinMagFilterLinear;
        d.mipFilter = (p->min_filter == GL_NEAREST_MIPMAP_NEAREST || p->min_filter == GL_LINEAR_MIPMAP_NEAREST)
                          ? MTLSamplerMipFilterNearest
                          : (p->min_filter == GL_NEAREST_MIPMAP_LINEAR || p->min_filter == GL_LINEAR_MIPMAP_LINEAR)
                                ? MTLSamplerMipFilterLinear
                                : MTLSamplerMipFilterNotMipmapped;
        d.sAddressMode = address_mode(p->wrap[0]);
        d.tAddressMode = address_mode(p->wrap[1]);
        d.rAddressMode = address_mode(p->wrap[2]);
        d.lodMinClamp = p->min_lod < 0 ? 0 : p->min_lod;
        d.lodMaxClamp = p->max_lod;
        int aniso = (int)p->anisotropy;
        d.maxAnisotropy = (NSUInteger)(aniso < 1 ? 1 : aniso > 16 ? 16 : aniso);
        if (p->compare_mode == GL_COMPARE_REF_TO_TEXTURE) d.compareFunction = mgl_compare(p->compare_func);
        /* a macOS 26 property, which the first macOS 26 SDKs do not declare */
        if (p->lod_bias != 0 && [d respondsToSelector:NSSelectorFromString(@"setLodBias:")])
            [d setValue:@(p->lod_bias) forKey:@"lodBias"];
        if (p->border[3] == 0) d.borderColor = MTLSamplerBorderColorTransparentBlack;
        else if (p->border[0] > 0.5f) d.borderColor = MTLSamplerBorderColorOpaqueWhite;
        else d.borderColor = MTLSamplerBorderColorOpaqueBlack;
        state = [ctx->device newSamplerStateWithDescriptor:d];
        [d release];
        cache[key] = state;
        [state release];
    }
    pthread_mutex_unlock(&lock);
    [key release];
    return state;
}

/* renderbuffers */

void mgl_glGenRenderbuffers(GLsizei n, GLuint *names)
{
    CTX;
    pthread_mutex_lock(&ctx->share->lock);
    for (GLsizei k = 0; k < n; ++k) names[k] = mgl_names_gen(&ctx->share->renderbuffers);
    pthread_mutex_unlock(&ctx->share->lock);
}

static struct mgl_texture *renderbuffer_named(struct mgl_ctx *ctx, GLuint name, int create)
{
    pthread_mutex_lock(&ctx->share->lock);
    struct mgl_texture *t = mgl_names_get(&ctx->share->renderbuffers, name);
    if (!t && create && name) {
        t = mgl_new_texture(ctx, name, GL_TEXTURE_2D);
        t->is_renderbuffer = 1;
        mgl_names_put(&ctx->share->renderbuffers, name, t);
    }
    pthread_mutex_unlock(&ctx->share->lock);
    return t;
}

struct mgl_texture *mgl_renderbuffer(struct mgl_ctx *ctx, GLuint name) { return renderbuffer_named(ctx, name, 1); }

void mgl_glBindRenderbuffer(GLenum target, GLuint name)
{
    CTX;
    (void)target;
    ctx->renderbuffer = name ? renderbuffer_named(ctx, name, 1) : NULL;
    if (ctx->renderbuffer) ctx->renderbuffer->created = 1;
}

GLboolean mgl_glIsRenderbuffer(GLuint name)
{
    CTXV(GL_FALSE);
    struct mgl_texture *t = renderbuffer_named(ctx, name, 0);
    return (GLboolean)(t && t->created);
}

void mgl_glRenderbufferStorageMultisample(GLenum target, GLsizei samples, GLenum internal, GLsizei w, GLsizei h)
{
    CTX;
    (void)target;
    struct mgl_texture *t = ctx->renderbuffer;
    if (!t) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    MTLPixelFormat f = mgl_pixel_format(internal);
    if (f == MTLPixelFormatInvalid) {
        mgl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    /* a program that looks for the most samples stops at the error, one that does not look still gets a buffer */
    if (samples > 4) mgl_error(ctx, GL_INVALID_OPERATION);
    int count = mgl_sample_count_for(ctx, samples < 4 ? samples : 4);
    if (t->mtl && t->format == f && t->levels[0].width == w && t->levels[0].height == h && t->samples == count) return;
    if (t->mtl) mgl_texture_retire_metal(ctx, t);
    memset(t->levels, 0, sizeof(t->levels));
    t->format = f;
    t->internal = internal;
    t->samples = count;
    t->levels[0].width = w;
    t->levels[0].height = h;
    t->levels[0].depth = 1;
    t->levels[0].defined = 1;
    make_storage(ctx, t);
    has_no_data(t, 0, 0);
    for (int k = 0; k < 2; ++k) {
        struct mgl_framebuffer *fb = k ? ctx->read_fb : ctx->draw_fb;
        for (int a = 0; a < MGL_ATTACHMENTS; ++a)
            if (fb->att[a].texture == t) mgl_framebuffer_changed(ctx, fb);
    }
}

void mgl_glRenderbufferStorage(GLenum target, GLenum internal, GLsizei w, GLsizei h)
{
    mgl_glRenderbufferStorageMultisample(target, 0, internal, w, h);
}

void mgl_glDeleteRenderbuffers(GLsizei n, const GLuint *names)
{
    CTX;
    for (GLsizei k = 0; k < n; ++k) {
        pthread_mutex_lock(&ctx->share->lock);
        struct mgl_texture *t = mgl_names_remove(&ctx->share->renderbuffers, names[k]);
        pthread_mutex_unlock(&ctx->share->lock);
        if (!t) continue;
        detach_everywhere(ctx, t);
        mgl_texture_retire(ctx, t);
    }
}

void mgl_glGetRenderbufferParameteriv(GLenum target, GLenum pname, GLint *out)
{
    CTX;
    (void)target;
    struct mgl_texture *t = ctx->renderbuffer;
    if (!t) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    switch (pname) {
    case GL_RENDERBUFFER_WIDTH: *out = t->levels[0].width; break;
    case GL_RENDERBUFFER_HEIGHT: *out = t->levels[0].height; break;
    case GL_RENDERBUFFER_INTERNAL_FORMAT: *out = (GLint)t->internal; break;
    case GL_RENDERBUFFER_SAMPLES: *out = t->samples > 1 ? t->samples : 0; break;
    case GL_RENDERBUFFER_RED_SIZE: *out = mgl_channel_bits(t->internal, GL_TEXTURE_RED_SIZE); break;
    case GL_RENDERBUFFER_GREEN_SIZE: *out = mgl_channel_bits(t->internal, GL_TEXTURE_GREEN_SIZE); break;
    case GL_RENDERBUFFER_BLUE_SIZE: *out = mgl_channel_bits(t->internal, GL_TEXTURE_BLUE_SIZE); break;
    case GL_RENDERBUFFER_ALPHA_SIZE: *out = mgl_channel_bits(t->internal, GL_TEXTURE_ALPHA_SIZE); break;
    case GL_RENDERBUFFER_DEPTH_SIZE: *out = mgl_channel_bits(t->internal, GL_TEXTURE_DEPTH_SIZE); break;
    case GL_RENDERBUFFER_STENCIL_SIZE: *out = mgl_channel_bits(t->internal, GL_TEXTURE_STENCIL_SIZE); break;
    default: mgl_error(ctx, GL_INVALID_ENUM); break;
    }
}

void mgl_glGenRenderbuffersEXT(GLsizei n, GLuint *names) { mgl_glGenRenderbuffers(n, names); }
void mgl_glBindRenderbufferEXT(GLenum target, GLuint name) { mgl_glBindRenderbuffer(target, name); }
void mgl_glDeleteRenderbuffersEXT(GLsizei n, const GLuint *names) { mgl_glDeleteRenderbuffers(n, names); }
void mgl_glRenderbufferStorageEXT(GLenum target, GLenum internal, GLsizei w, GLsizei h) { mgl_glRenderbufferStorage(target, internal, w, h); }
void mgl_glRenderbufferStorageMultisampleEXT(GLenum target, GLsizei samples, GLenum internal, GLsizei w, GLsizei h)
{
    mgl_glRenderbufferStorageMultisample(target, samples, internal, w, h);
}

void mgl_glGetTexParameterIiv(GLenum target, GLenum pname, GLint *v)
{
    GLfloat f[4] = {0};
    if (pname != GL_TEXTURE_BORDER_COLOR) {
        mgl_glGetTexParameteriv(target, pname, v);
        return;
    }
    mgl_glGetTexParameterfv(target, pname, f);
    for (int k = 0; k < 4; ++k) v[k] = (GLint)f[k];
}
void mgl_glGetTexParameterIuiv(GLenum target, GLenum pname, GLuint *v) { mgl_glGetTexParameterIiv(target, pname, (GLint *)v); }

/* GL_APPLE_object_purgeable: nothing is ever thrown away, so an object comes back as it was. */

static int *purgeable(struct mgl_ctx *ctx, GLenum type, GLuint name)
{
    if (type != GL_TEXTURE && type != GL_BUFFER_OBJECT_APPLE && type != GL_RENDERBUFFER) {
        mgl_error(ctx, GL_INVALID_ENUM);
        return NULL;
    }
    pthread_mutex_lock(&ctx->share->lock);
    struct mgl_buffer *b = type == GL_BUFFER_OBJECT_APPLE && name ? mgl_names_get(&ctx->share->buffers, name) : NULL;
    struct mgl_texture *t = type == GL_BUFFER_OBJECT_APPLE || !name ? NULL
                                : mgl_names_get(type == GL_TEXTURE ? &ctx->share->textures : &ctx->share->renderbuffers, name);
    pthread_mutex_unlock(&ctx->share->lock);
    if (!b && !t) mgl_error(ctx, GL_INVALID_VALUE);
    return b ? &b->purgeable : t ? &t->purgeable : NULL;
}

GLenum mgl_glObjectPurgeableAPPLE(GLenum type, GLuint name, GLenum option)
{
    CTXV(0);
    int *on = purgeable(ctx, type, name);
    if (!on) return 0;
    if (*on || (option != GL_VOLATILE_APPLE && option != GL_RELEASED_APPLE)) {
        mgl_error(ctx, *on ? GL_INVALID_OPERATION : GL_INVALID_ENUM);
        return 0;
    }
    *on = 1;
    return GL_VOLATILE_APPLE;
}

GLenum mgl_glObjectUnpurgeableAPPLE(GLenum type, GLuint name, GLenum option)
{
    CTXV(0);
    int *on = purgeable(ctx, type, name);
    if (!on) return 0;
    if (!*on || (option != GL_RETAINED_APPLE && option != GL_UNDEFINED_APPLE)) {
        mgl_error(ctx, *on ? GL_INVALID_ENUM : GL_INVALID_OPERATION);
        return 0;
    }
    *on = 0;
    return option;
}

void mgl_glGetObjectParameterivAPPLE(GLenum type, GLuint name, GLenum pname, GLint *out)
{
    CTX;
    int *on = purgeable(ctx, type, name);
    if (!on) return;
    if (pname == GL_PURGEABLE_APPLE) *out = *on;
    else mgl_error(ctx, GL_INVALID_ENUM);
}
