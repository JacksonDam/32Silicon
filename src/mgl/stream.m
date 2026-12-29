#include "stream.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

enum { CHUNK_SIZE = 256 << 10, CHUNK_MOST = 4 << 20, CLASSES = 16, FEW_FRAMES = 4, MANY_FRAMES = 16, MOST_WAITING = 48 << 20 };
static const uint64_t KEPT_FOR = 1000000000;

struct chunk {
    struct mgl_buffer buffer;
    size_t used;
    uint64_t serial, idle_since;
    unsigned frame; /* when it was new or free again */
    struct chunk *next;
};

/* Memory that is written once and drawn from. Chunks that are full wait in the order in which they filled up, so only
   the oldest has to be asked whether the GPU is done with it; those that are free are kept by size for a second, where
   class k holds chunks of at least CHUNK_SIZE << k bytes. A chunk is as large as what a few frames take. */
struct mgl_stream {
    struct chunk *current, *oldest, *newest, *ready[CLASSES];
    size_t waiting; /* bytes */
};

static int class_of(size_t size)
{
    int k = 0;
    while (k + 1 < CLASSES && (size_t)CHUNK_SIZE << (k + 1) <= size) ++k;
    return k;
}

static struct chunk *make_chunk(struct mgl_ctx *ctx, size_t size, MTLResourceOptions options)
{
    size_t rounded = (size + CHUNK_SIZE - 1) & ~(size_t)(CHUNK_SIZE - 1);
    id<MTLBuffer> mtl = [ctx->device newBufferWithLength:rounded options:options];
    if (!mtl) return NULL;
    struct chunk *c = calloc(1, sizeof(*c));
    c->buffer.mtl = mtl;
    c->buffer.data = mtl.contents;
    c->buffer.size = (GLsizeiptr)rounded;
    return c;
}

static void settle(struct mgl_ctx *ctx, struct mgl_stream *s)
{
    while (s->oldest && mgl_serial_done(ctx, MAX(s->oldest->serial, s->oldest->buffer.used_serial))) {
        struct chunk *c = s->oldest;
        s->oldest = c->next;
        if (!s->oldest) s->newest = NULL;
        int k = class_of((size_t)c->buffer.size);
        c->used = 0;
        c->idle_since = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        s->waiting -= (size_t)c->buffer.size;
        c->next = s->ready[k];
        s->ready[k] = c;
    }
}

static struct chunk *ready_chunk(struct mgl_ctx *ctx, struct mgl_stream *s, size_t size)
{
    settle(ctx, s);
    for (int k = class_of(size); k < CLASSES; ++k)
        for (struct chunk **at = &s->ready[k], *c; (c = *at); at = &c->next) {
            if ((size_t)c->buffer.size < size || (size_t)c->buffer.size > MAX(4 * size, (size_t)CHUNK_MOST)) continue;
            *at = c->next;
            c->next = NULL;
            return c;
        }
    return NULL;
}

static size_t next_size(const struct mgl_ctx *ctx, const struct chunk *full, size_t size)
{
    size_t next = CHUNK_SIZE;
    if (full) {
        unsigned frames = ctx->frames - full->frame;
        next = (size_t)full->buffer.size;
        next = MIN(MAX(frames < FEW_FRAMES ? next * 2 : frames > MANY_FRAMES ? next / 2 : next, (size_t)CHUNK_SIZE), (size_t)CHUNK_MOST);
    }
    return MAX(next, size);
}

/* With marked set, whoever draws from it notes that in the buffer's used_serial. */
static void *take(struct mgl_ctx *ctx, struct mgl_stream **stream, size_t size, size_t unit, int marked, MTLResourceOptions options,
                  struct mgl_buffer **buffer, size_t *offset)
{
    struct mgl_stream *s = *stream;
    if (!s) s = *stream = calloc(1, sizeof(*s));
    size = size ? (size + unit - 1) & ~(unit - 1) : unit;
    mgl_command_buffer(ctx);
    struct chunk *c = s->current;
    if (!c || c->used + size > (size_t)c->buffer.size) {
        struct chunk *full = c;
        size_t next = next_size(ctx, full, size);
        c = ready_chunk(ctx, s, next);
        if (!c) c = make_chunk(ctx, next, options);
        if (!c) return NULL;
        c->frame = ctx->frames;
        if (full) {
            s->waiting += (size_t)full->buffer.size;
            if (!marked) full->serial = ctx->serial;
            if (s->newest) s->newest->next = full;
            else s->oldest = full;
            s->newest = full;
        }
        s->current = c;
    }
    *offset = c->used;
    c->used += size;
    c->serial = ctx->serial;
    *buffer = &c->buffer;
    return c->buffer.data + *offset;
}

void *mgl_stream_alloc(struct mgl_ctx *ctx, size_t size, struct mgl_buffer **buffer, size_t *offset)
{
    return take(ctx, &ctx->stream, size, 16, 1, MTLResourceStorageModeShared | MTLResourceCPUCacheModeWriteCombined, buffer, offset);
}

/* A program that loads hundreds of textures in one go must not have all of them in memory twice. */
static void wait_for_less(struct mgl_ctx *ctx, struct mgl_stream *s)
{
    if (s->waiting < MOST_WAITING) return;
    settle(ctx, s);
    while (s->oldest && s->waiting > MOST_WAITING / 2) {
        mgl_wait_serial(ctx, s->oldest->serial);
        settle(ctx, s);
    }
}

/* Memory for constants and for what is copied to textures. Without bytes it may end the encoder in use. */
id<MTLBuffer> mgl_transient(struct mgl_ctx *ctx, const void *bytes, NSUInteger size, NSUInteger *offset)
{
    struct mgl_buffer *b;
    size_t at = 0;
    if (!bytes && ctx->transient) wait_for_less(ctx, ctx->transient);
    void *to = take(ctx, &ctx->transient, size, 256, 0, MTLResourceStorageModeShared, &b, &at);
    *offset = at;
    if (!to) return nil;
    if (bytes) memcpy(to, bytes, size);
    return b->mtl;
}

/* More room right behind what was taken last, or NULL. */
void *mgl_stream_extend(struct mgl_ctx *ctx, struct mgl_buffer *buffer, size_t end, size_t more)
{
    struct chunk *c = ctx->stream->current;
    size_t used = (end + more + 15) & ~(size_t)15;
    if (&c->buffer != buffer || c->used != ((end + 15) & ~(size_t)15) || used > (size_t)buffer->size) return NULL;
    mgl_command_buffer(ctx);
    c->used = used;
    c->serial = ctx->serial;
    return buffer->data + end;
}

/* Not in the middle of a draw: what it has taken may be in a chunk that is full, and is noted only as it is encoded. */
void mgl_stream_trim(struct mgl_ctx *ctx)
{
    struct mgl_stream *all[] = {ctx->stream, ctx->transient};
    uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    for (int n = 0; n < 2; ++n) {
        if (!all[n]) continue;
        settle(ctx, all[n]);
        for (int k = 0; k < CLASSES; ++k)
            for (struct chunk **at = &all[n]->ready[k], *c; (c = *at);) {
                if (now < c->idle_since + KEPT_FOR) {
                    at = &c->next;
                    continue;
                }
                *at = c->next;
                [c->buffer.mtl release];
                free(c);
            }
    }
}

static void release(struct chunk *c)
{
    for (struct chunk *next; c; c = next) {
        next = c->next;
        [c->buffer.mtl release];
        free(c);
    }
}

void mgl_stream_release(struct mgl_ctx *ctx)
{
    struct mgl_stream *all[] = {ctx->stream, ctx->transient};
    for (int k = 0; k < 2; ++k) {
        if (!all[k]) continue;
        release(all[k]->current);
        release(all[k]->oldest);
        for (int c = 0; c < CLASSES; ++c) release(all[k]->ready[c]);
        free(all[k]);
    }
    ctx->stream = ctx->transient = NULL;
}
