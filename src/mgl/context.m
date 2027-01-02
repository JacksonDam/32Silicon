#include "fixed.h"

#import <QuartzCore/CAMetalLayer.h>
#import <QuartzCore/CATransaction.h>

#include <OpenGL/OpenGL.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../log.h"
#include "api.h"
#include "encode.h"
#include "stream.h"

__thread struct mgl_ctx *mgl_current;

void mgl_log(const char *format, ...)
{
    char text[512];
    va_list ap;
    va_start(ap, format);
    vsnprintf(text, sizeof(text), format, ap);
    va_end(ap);
    s32_warn("mgl: %s", text);
}

void mgl_lost(const char *name)
{
    static int noted;
    if (!mgl_current && !noted++) mgl_log("%s without a current context does nothing", name);
}

static uint32_t slot_for(const struct mgl_names *t, uint32_t name)
{
    uint32_t mask = t->capacity - 1;
    uint32_t k = (name * 2654435761u) & mask;
    while (t->keys[k] && t->keys[k] != name) k = (k + 1) & mask;
    return k;
}

static void grow(struct mgl_names *t)
{
    uint32_t old = t->capacity;
    uint32_t *keys = t->keys;
    void **values = t->values;
    t->capacity = old ? old * 2 : 64;
    t->keys = calloc(t->capacity, sizeof(uint32_t));
    t->values = calloc(t->capacity, sizeof(void *));
    for (uint32_t k = 0; k < old; ++k) {
        if (!keys[k]) continue;
        uint32_t s = slot_for(t, keys[k]);
        t->keys[s] = keys[k];
        t->values[s] = values[k];
    }
    free(keys);
    free(values);
}

void *mgl_names_get(struct mgl_names *t, uint32_t name)
{
    if (!name || !t->capacity) return NULL;
    uint32_t s = slot_for(t, name);
    return t->keys[s] == name ? t->values[s] : NULL;
}

void mgl_names_put(struct mgl_names *t, uint32_t name, void *value)
{
    if (!name) return;
    if ((t->count + 1) * 2 > t->capacity) grow(t);
    uint32_t s = slot_for(t, name);
    if (t->keys[s] != name) {
        t->keys[s] = name;
        ++t->count;
    }
    t->values[s] = value;
}

void *mgl_names_remove(struct mgl_names *t, uint32_t name)
{
    if (!name || !t->capacity) return NULL;
    uint32_t mask = t->capacity - 1;
    uint32_t i = slot_for(t, name);
    if (t->keys[i] != name) return NULL;
    void *value = t->values[i];
    for (;;) {
        t->keys[i] = 0;
        t->values[i] = NULL;
        uint32_t j = i;
        for (;;) {
            j = (j + 1) & mask;
            if (!t->keys[j]) goto done;
            uint32_t home = (t->keys[j] * 2654435761u) & mask;
            if (i <= j ? (i < home && home <= j) : (i < home || home <= j)) continue;
            break;
        }
        t->keys[i] = t->keys[j];
        t->values[i] = t->values[j];
        i = j;
    }
done:
    --t->count;
    if (name < t->next) t->next = name;
    return value;
}

uint32_t mgl_names_gen(struct mgl_names *t)
{
    if (!t->next) t->next = 1;
    for (;;) {
        uint32_t name = t->next++;
        if (!t->capacity) grow(t);
        uint32_t s = slot_for(t, name);
        if (t->keys[s] == name) continue;
        mgl_names_put(t, name, NULL);
        return name;
    }
}

static void stencil_defaults(struct mgl_stencil_face *f)
{
    f->func = GL_ALWAYS;
    f->fail = f->zfail = f->zpass = GL_KEEP;
    f->ref = 0;
    f->mask = f->writemask = 0xffffffffu;
}

void mgl_reset_state(struct mgl_ctx *ctx)
{
    ctx->depth_range[0] = 0;
    ctx->depth_range[1] = 1;
    ctx->clamp_vertex_color = 1;
    ctx->clamp_color[0] = GL_TRUE;
    ctx->clamp_color[1] = ctx->clamp_color[2] = GL_FIXED_ONLY;
    ctx->cull_face = GL_BACK;
    ctx->front_face = GL_CCW;
    ctx->polygon_mode = ctx->polygon_mode_back = GL_FILL;
    ctx->begin_layout = 1;
    ctx->depth_func = GL_LESS;
    ctx->depth_mask = GL_TRUE;
    ctx->provoking = GL_LAST_VERTEX_CONVENTION;
    ctx->depth_use = mgl_depth_uses[MGL_DEPTHS];
    ctx->line_width = 1;
    ctx->point_size = 1;
    ctx->sample_mask = 0xffffffffu;
    ctx->multisample = 1;
    ctx->dither = 1;
    for (int k = 0; k < MGL_DRAW_BUFFERS; ++k) {
        struct mgl_blend *b = &ctx->blend[k];
        b->enabled = 0;
        b->eq_rgb = b->eq_alpha = GL_FUNC_ADD;
        b->src_rgb = b->src_alpha = GL_ONE;
        b->dst_rgb = b->dst_alpha = GL_ZERO;
        b->mask = 0xf;
    }
    stencil_defaults(&ctx->stencil[0]);
    stencil_defaults(&ctx->stencil[1]);
    stencil_defaults(&ctx->stencil[2]);
    ctx->stencil_back = 1;
    ctx->active_stencil_face = GL_FRONT;
    ctx->coverage_value = 1;
    ctx->clear_depth = 1;
    ctx->pack_alignment = ctx->unpack_alignment = 4;
    for (int k = 0; k < MGL_ATTRIBS; ++k) ctx->current_attrib[k][3] = 1;
    ctx->dirty = MGL_DIRTY_ALL;
}

static void framebuffer_defaults(struct mgl_framebuffer *fb, int is_default)
{
    for (int k = 0; k < MGL_DRAW_BUFFERS; ++k) fb->draw_buffers[k] = GL_NONE;
    fb->draw_buffers[0] = is_default ? GL_BACK : GL_COLOR_ATTACHMENT0;
    fb->read_buffer = is_default ? GL_BACK : GL_COLOR_ATTACHMENT0;
}

static int knows_last_vertex(id<MTLCommandQueue> queue)
{
    const char *text = getenv("S32_MGL_LAST_VERTEX");
    if (text && !atoi(text)) return 0;
    @autoreleasepool {
        MTLRenderPassDescriptor *d = [MTLRenderPassDescriptor renderPassDescriptor];
        d.renderTargetWidth = d.renderTargetHeight = d.defaultRasterSampleCount = 1;
        id<MTLRenderCommandEncoder> e = [[queue commandBuffer] renderCommandEncoderWithDescriptor:d];
        int knows = [e respondsToSelector:@selector(setProvokingVertexMode:)];
        [e endEncoding];
        return knows;
    }
}

struct mgl_ctx *mgl_context_create(struct mgl_ctx *share_with, int core)
{
    struct mgl_ctx *ctx = calloc(1, sizeof(*ctx));
    if (share_with) {
        ctx->share = share_with->share;
        pthread_mutex_lock(&ctx->share->lock);
        ++ctx->share->refs;
        pthread_mutex_unlock(&ctx->share->lock);
    } else {
        struct mgl_share *s = calloc(1, sizeof(*s));
        pthread_mutexattr_t attr;
        pthread_mutexattr_init(&attr);
        pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
        pthread_mutex_init(&s->lock, &attr);
        pthread_mutexattr_destroy(&attr);
        pthread_mutex_init(&s->updates, NULL);
        pthread_mutex_init(&s->ahead_lock, NULL);
        s->refs = 1;
        s->device = MTLCreateSystemDefaultDevice();
        mgl_watch_memory(s, 0);
        s->queue = [s->device newCommandQueueWithMaxCommandBufferCount:64];
        s->last_vertex = knows_last_vertex(s->queue);
        mgl_turns_triangles = !s->last_vertex;
        ctx->share = s;
    }
    ctx->device = ctx->share->device;
    ctx->core = core;
    ctx->event = [ctx->device newSharedEvent];
    const char *threaded = getenv("S32_MGL_THREADED");
    if (threaded && atoi(threaded) == 1 && !getenv("S32_MGL_PASS_DUMP")) ctx->exec = mgl_exec_create(ctx->share->queue);
    mgl_ahead_created(ctx);
    ctx->vao = &ctx->default_vao;
    framebuffer_defaults(&ctx->default_fb, 1);
    ctx->draw_fb = ctx->read_fb = &ctx->default_fb;
    ctx->swap_interval = 1;
    mgl_reset_state(ctx);
    if (!core) mgl_ffp_create(ctx);
    if (threaded && atoi(threaded) == 2 && !getenv("S32_MGL_PASS_DUMP")) mgl_w_start(ctx);
    return ctx;
}

static void drop_presenter(struct mgl_presenter *p);

static uint32_t *names_of(const struct mgl_names *all, uint32_t *n)
{
    uint32_t *names = malloc((all->count + 1) * sizeof(*names));
    *n = 0;
    for (uint32_t k = 0; names && k < all->capacity && *n < all->count; ++k)
        if (all->keys[k]) names[(*n)++] = all->keys[k];
    return names;
}

static void delete_all(struct mgl_names *all, void (*delete)(GLsizei, const GLuint *))
{
    uint32_t n, *names = names_of(all, &n);
    if (n) delete((GLsizei)n, names);
    free(names);
    free(all->keys);
    free(all->values);
    memset(all, 0, sizeof(*all));
}

static void delete_shaders(GLsizei n, const GLuint *names)
{
    for (GLsizei k = 0; k < n; ++k) mgl_glDeleteShader(names[k]);
}

/* whether or not a context that is gone still used them */
static void delete_programs(GLsizei n, const GLuint *names)
{
    struct mgl_ctx *ctx = mgl_current;
    for (GLsizei k = 0; k < n; ++k) {
        struct mgl_program *p = mgl_names_remove(&ctx->share->programs, names[k]);
        if (p) mgl_program_release(ctx, p);
    }
}

/* the objects of a context, and with the last one those of its group */
static void delete_objects(struct mgl_ctx *ctx)
{
    struct mgl_share *s = ctx->share;
    delete_all(&ctx->pipeline_objs, mgl_glDeleteProgramPipelines);
    delete_all(&ctx->framebuffers, mgl_glDeleteFramebuffers);
    delete_all(&ctx->vaos, mgl_glDeleteVertexArrays);
    delete_all(&ctx->queries, mgl_glDeleteQueries);
    pthread_mutex_lock(&s->lock);
    int last = s->refs == 1;
    pthread_mutex_unlock(&s->lock);
    if (!last) return;
    delete_all(&s->textures, mgl_glDeleteTextures);
    delete_all(&s->renderbuffers, mgl_glDeleteRenderbuffers);
    delete_all(&s->samplers, mgl_glDeleteSamplers);
    delete_all(&s->buffers, mgl_glDeleteBuffers);
    delete_all(&s->programs, delete_programs);
    delete_all(&s->shaders, delete_shaders);
    if (s->arb_programs.count) delete_all(&s->arb_programs, mgl_glDeleteProgramsARB);
}

void mgl_context_destroy(struct mgl_ctx *ctx)
{
    if (!ctx) return;
    mgl_w_drain(ctx);
    mgl_w_others(ctx);
    mgl_w_leaves(ctx);
    if (ctx->imm_pending) mgl_imm_flush(ctx);
    mgl_finish(ctx);
    if (ctx->exec != ctx->ahead_exec) mgl_exec_destroy(ctx->exec);
    mgl_ahead_leave(ctx);
    mgl_exec_destroy(ctx->worker);
    ctx->worker = NULL;
    ctx->exec = NULL;
    struct mgl_ctx *previous = mgl_current;
    mgl_current = ctx;
    mgl_drop_targets(ctx);
    delete_objects(ctx);
    mgl_arb_release(ctx);
    mgl_current = previous == ctx ? NULL : previous;
    mgl_ffp_destroy(ctx);
    mgl_stream_release(ctx);
    mgl_accum_release(ctx);
    [ctx->accum.kernel release];
    [ctx->accum.give release];
    for (int k = 0; k < 4; ++k) [ctx->value_quads[k] release], [ctx->blit_quads[k] release];
    if (ctx->depth_program) mgl_program_release(ctx, ctx->depth_program);
    free(ctx->pipeline_memo);
    free(ctx->default_vao.others);
    [ctx->fb0_color release];
    [ctx->fb0_depth release];
    [ctx->fb0_ms release];
    [ctx->fb0_depth_plain release];
    mgl_drop_other_buffers(ctx);
    if (ctx->presenter) drop_presenter(ctx->presenter);
    mgl_shown_release(ctx->shown);
    [ctx->fine release];
    for (int k = 0; k < 2; ++k) [ctx->blit_copy[k] release], [ctx->blit_values[k] release];
    mgl_cache_clear(&ctx->pipe_cache);
    mgl_cache_clear(&ctx->ds_cache);
    mgl_drop_storage(ctx);
    for (int k = 0; k < 8; ++k) {
        if (ctx->unnamed[k]) mgl_texture_retire(ctx, ctx->unnamed[k]);
        free(ctx->proxies[k]);
    }
    [ctx->visibility release];
    [ctx->event release];
    for (int k = 0; k < 8; ++k) [ctx->clear_pipelines[k] release];
    free(ctx->pending_queries);
    free(ctx->scratch);
    free(ctx->targets);
    struct mgl_share *s = ctx->share;
    struct mgl_ctx *gone = ctx;
    atomic_compare_exchange_strong(&s->presenter, &gone, NULL);
    pthread_mutex_lock(&s->lock);
    int last = --s->refs == 0;
    if (last) mgl_watch_memory(s, 1);
    pthread_mutex_unlock(&s->lock);
    if (last) {
        mgl_share_lists_release(s);
        [s->queue release];
        [s->device release];
    }
    free(ctx);
}

id<MTLCommandBuffer> mgl_command_buffer(struct mgl_ctx *ctx)
{
    if (!ctx->cmd) {
        @autoreleasepool {
            ctx->cmd = ctx->exec ? mgl_exec_command_buffer(ctx->exec, 0) : [[ctx->share->queue commandBuffer] retain];
        }
        ++ctx->serial;
    }
    return ctx->cmd;
}

void mgl_end_pass(struct mgl_ctx *ctx)
{
    if (ctx->enc) {
        if (ctx->visibility_on) [ctx->enc setVisibilityResultMode:MTLVisibilityResultModeDisabled offset:0];
        mgl_pass_finish(ctx);
        for (unsigned k = 0; ctx->deferred_store >> k; ++k)
            if (ctx->deferred_store & (1u << k))
                [ctx->enc setColorStoreAction:(ctx->resolve_now & (1u << k)) ? MTLStoreActionStoreAndMultisampleResolve
                                                                              : MTLStoreActionStore
                                      atIndex:k];
        ctx->deferred_store = ctx->resolve_now = 0;
        [ctx->enc endEncoding];
        [ctx->enc release];
        ctx->enc = nil;
        mgl_debug_pass(ctx, "render", ctx->dbg_color, MGL_DRAW_BUFFERS, ctx->dbg_depth, ctx->pass_draws);
        if (mgl_gpu_passes()) {
            mgl_gpu_note(ctx, "%u draws] ", ctx->pass_draws);
            ctx->flush_soon = 1;
        }
        static int threshold = -1;
        if (threshold < 0) {
            const char *text = getenv("S32_MGL_COMMIT_DRAWS");
            threshold = text ? atoi(text) : 16;
        }
        if (threshold > 0 && ctx->cmd_draws >= threshold && mgl_serial_done(ctx, ctx->serial - 1)) ctx->flush_soon = 1;
    }
    ctx->pass_open = 0;
    ctx->bound_pipeline = nil;
    ctx->bound_ds = nil;
}

void mgl_end_blit(struct mgl_ctx *ctx)
{
    if (ctx->blit) {
        [ctx->blit endEncoding];
        [ctx->blit release];
        ctx->blit = nil;
    }
}

id<MTLCommandBuffer> mgl_between_passes(struct mgl_ctx *ctx)
{
    if (ctx->enc) mgl_end_pass(ctx);
    mgl_end_blit(ctx);
    return mgl_command_buffer(ctx);
}

void mgl_gpu_frame(struct mgl_ctx *ctx);
void mgl_gpu_record(unsigned index, char *label, double start, double end);

enum { GPU_SLOTS = 256 };
static struct {
    pthread_mutex_t lock;
    double total[GPU_SLOTS];
    char *label[GPU_SLOTS];
    double interval, started;
    unsigned frames;
} gpu = {.lock = PTHREAD_MUTEX_INITIALIZER};

int mgl_gpu_passes(void)
{
    static int on = -1;
    if (on < 0) {
        const char *text = getenv("S32_MGL_GPU_PASSES");
        gpu.interval = text ? atof(text) : 0;
        on = gpu.interval > 0;
    }
    return on;
}

void mgl_gpu_note(struct mgl_ctx *ctx, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    size_t room = sizeof(ctx->gpu_label) - ctx->gpu_label_len;
    int n = room > 1 ? vsnprintf(ctx->gpu_label + ctx->gpu_label_len, room, format, args) : 0;
    va_end(args);
    if (n > 0) ctx->gpu_label_len += (unsigned)n < room ? (unsigned)n : (unsigned)room - 1;
}

void mgl_gpu_record(unsigned index, char *label, double start, double end)
{
    pthread_mutex_lock(&gpu.lock);
    static double last_end;
    if (start < last_end) start = last_end;
    double seconds = end > start ? end - start : 0;
    if (end > last_end) last_end = end;
    if (index < GPU_SLOTS) {
        gpu.total[index] += seconds;
        if (!gpu.label[index]) {
            gpu.label[index] = label;
            label = NULL;
        }
    }
    free(label);
    pthread_mutex_unlock(&gpu.lock);
}

void mgl_gpu_frame(struct mgl_ctx *ctx)
{
    if (!mgl_gpu_passes()) return;
    ctx->gpu_index = 0;
    pthread_mutex_lock(&gpu.lock);
    double now = CFAbsoluteTimeGetCurrent();
    if (!gpu.started) gpu.started = now;
    ++gpu.frames;
    if (now - gpu.started >= gpu.interval) {
        double sum = 0;
        for (int k = 0; k < GPU_SLOTS; ++k) sum += gpu.total[k];
        mgl_log("gpu %.2f ms a frame over %u frames", sum * 1000 / gpu.frames, gpu.frames);
        for (int k = 0; k < GPU_SLOTS; ++k)
            if (gpu.total[k] * 1000 / gpu.frames >= 0.05)
                mgl_log("gpu %3d %6.3f ms %s", k, gpu.total[k] * 1000 / gpu.frames, gpu.label[k] ? gpu.label[k] : "");
        for (int k = 0; k < GPU_SLOTS; ++k) {
            gpu.total[k] = 0;
            free(gpu.label[k]);
            gpu.label[k] = NULL;
        }
        gpu.frames = 0;
        gpu.started = now;
    }
    pthread_mutex_unlock(&gpu.lock);
}

id<MTLBlitCommandEncoder> mgl_blit_encoder_from(struct mgl_ctx *ctx, const char *from)
{
    if (ctx->enc) mgl_end_pass(ctx);
    if (!ctx->blit) {
        if (mgl_gpu_passes()) mgl_gpu_note(ctx, "blit(%s) ", from);
        @autoreleasepool {
            ctx->blit = [[mgl_command_buffer(ctx) blitCommandEncoder] retain];
        }
    }
    return ctx->blit;
}

id<MTLBlitCommandEncoder> mgl_upload_encoder(struct mgl_ctx *ctx)
{
    if (!ctx->upload_blit) {
        @autoreleasepool {
            if (!ctx->upload_cmd)
                ctx->upload_cmd = ctx->exec ? mgl_exec_command_buffer(ctx->exec, 1) : [[ctx->share->queue commandBuffer] retain];
            ctx->upload_blit = [[ctx->upload_cmd blitCommandEncoder] retain];
        }
    }
    return ctx->upload_blit;
}

int mgl_upload_inline(void)
{
    static int value = -1;
    if (value < 0) {
        const char *text = getenv("S32_MGL_UPLOAD_INLINE");
        value = text && atoi(text) > 0;
    }
    return value;
}

/* A pass on a texture that nothing has used yet: it can come before the drawing that is already recorded. Returns 0 if it doesn't. */
int mgl_pass_ahead(struct mgl_ctx *ctx, MTLRenderPassDescriptor *d)
{
    @autoreleasepool {
        if (!ctx->cmd || mgl_upload_inline()) {
            mgl_encode_pass(mgl_between_passes(ctx), d);
            return 0;
        }
        (void)mgl_upload_encoder(ctx);
        [ctx->upload_blit endEncoding];
        [ctx->upload_blit release];
        ctx->upload_blit = nil;
        mgl_encode_pass(ctx->upload_cmd, d);
        return 1;
    }
}

static void commit_uploads(struct mgl_ctx *ctx)
{
    if (!ctx->upload_cmd) return;
    mgl_ahead_others(ctx);
    if (ctx->upload_blit) {
        [ctx->upload_blit endEncoding];
        [ctx->upload_blit release];
        ctx->upload_blit = nil;
    }
    [ctx->upload_cmd commit];
    [ctx->upload_cmd release];
    ctx->upload_cmd = nil;
}

void mgl_flush(struct mgl_ctx *ctx)
{
    if (!ctx->cmd) {
        commit_uploads(ctx);
        return;
    }
    if (ctx->load.pending && !ctx->pass_open) mgl_ensure_pass(ctx);
    mgl_end_pass(ctx);
    mgl_end_blit(ctx);
    [ctx->cmd encodeSignalEvent:ctx->event value:ctx->serial];
    ctx->cmd_draws = 0;
    commit_uploads(ctx);
    if (mgl_gpu_passes() && !ctx->exec) {
        char *label = strndup(ctx->gpu_label, ctx->gpu_label_len);
        unsigned index = ctx->gpu_index++;
        ctx->gpu_label_len = 0;
        [ctx->cmd addCompletedHandler:^(id<MTLCommandBuffer> done) {
            mgl_gpu_record(index, label, done.GPUStartTime, done.GPUEndTime);
        }];
    }
    static int gpu_time = -1;
    if (gpu_time < 0) gpu_time = getenv("S32_MGL_GPU_TIME") != NULL;
    if (gpu_time && !ctx->exec) {
        [ctx->cmd addCompletedHandler:^(id<MTLCommandBuffer> done) {
            static double busy, window_start, last_end;
            static unsigned buffers;
            static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
            pthread_mutex_lock(&lock);
            double start = done.GPUStartTime, end = done.GPUEndTime;
            if (start < last_end) start = last_end;
            if (end > start) busy += end - start;
            if (end > last_end) last_end = end;
            ++buffers;
            if (!window_start) window_start = end;
            if (end - window_start >= 1.0) {
                mgl_log("gpu busy %.0f ms of %.0f ms over %u command buffers", busy * 1000, (end - window_start) * 1000, buffers);
                busy = 0;
                buffers = 0;
                window_start = end;
            }
            pthread_mutex_unlock(&lock);
        }];
    }
    mgl_ahead_others(ctx);
    [ctx->cmd commit];
    [ctx->cmd release];
    ctx->cmd = nil;
    ctx->dirty = MGL_DIRTY_ALL;
}

/* After a change to a texture or buffer. Another context of the group may use it at once, and a thread that only loads may never
   call glFlush. What the presenting context records gets there with its frame, and who draws has to call glFlush. */
void mgl_hand_over(struct mgl_ctx *ctx)
{
    struct mgl_share *s = ctx->share;
    if ((!ctx->cmd && !ctx->upload_cmd) || ctx->cmd_draws || __atomic_load_n(&s->refs, __ATOMIC_RELAXED) < 2 ||
        atomic_load_explicit(&s->presenter, memory_order_relaxed) == ctx)
        return;
    mgl_flush(ctx);
}

int mgl_serial_done(struct mgl_ctx *ctx, uint64_t serial)
{
    if (serial <= ctx->completed) return 1;
    uint64_t now = ctx->event.signaledValue;
    if (now > ctx->completed) ctx->completed = now;
    return serial <= ctx->completed;
}

void mgl_wait_serial(struct mgl_ctx *ctx, uint64_t serial)
{
    if (mgl_serial_done(ctx, serial)) return;
    if (ctx->cmd && serial >= ctx->serial) mgl_flush(ctx);
    while (!mgl_serial_done(ctx, serial)) {
        dispatch_semaphore_t done = dispatch_semaphore_create(0);
        static MTLSharedEventListener *listener;
        static dispatch_once_t once;
        dispatch_once(&once, ^{
          listener = [[MTLSharedEventListener alloc] init];
        });
        [ctx->event notifyListener:listener
                           atValue:serial
                             block:^(id<MTLSharedEvent> event, uint64_t value) {
                               (void)event;
                               (void)value;
                               dispatch_semaphore_signal(done);
                             }];
        dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 2 * NSEC_PER_SEC));
        dispatch_release(done);
    }
}

void mgl_finish(struct mgl_ctx *ctx)
{
    uint64_t serial = ctx->serial;
    mgl_flush(ctx);
    mgl_wait_serial(ctx, serial);
}

/* new memory holds anything, pink for one */
static void clear_attachments(struct mgl_ctx *ctx)
{
    @autoreleasepool {
        MTLRenderPassDescriptor *p = [MTLRenderPassDescriptor renderPassDescriptor];
        p.colorAttachments[0].texture = ctx->fb0_ms ? ctx->fb0_ms : ctx->fb0_color;
        p.colorAttachments[0].resolveTexture = ctx->fb0_ms ? ctx->fb0_color : nil;
        p.colorAttachments[0].loadAction = MTLLoadActionClear;
        p.colorAttachments[0].storeAction = ctx->fb0_ms ? MTLStoreActionStoreAndMultisampleResolve : MTLStoreActionStore;
        p.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 0);
        if (ctx->fb0_depth) {
            p.depthAttachment.texture = ctx->fb0_depth;
            p.depthAttachment.loadAction = MTLLoadActionClear;
            p.depthAttachment.storeAction = MTLStoreActionStore;
            p.depthAttachment.clearDepth = 1;
            if (ctx->fb0_depth_format == MTLPixelFormatDepth32Float_Stencil8) {
                p.stencilAttachment.texture = ctx->fb0_depth;
                p.stencilAttachment.loadAction = MTLLoadActionClear;
                p.stencilAttachment.storeAction = MTLStoreActionStore;
            }
        }
        id<MTLCommandBuffer> cb = [ctx->share->queue commandBuffer];
        [[cb renderCommandEncoderWithDescriptor:p] endEncoding];
        [cb commit];
    }
}

void mgl_attach_offscreen(struct mgl_ctx *ctx, int width, int height, int depth_bits, int stencil_bits, int samples)
{
    if (width < 1) width = 1;
    if (height < 1) height = 1;
    if (ctx->fb0_color && ctx->fb0_width == width && ctx->fb0_height == height) return;
    if (ctx->pass_open && !ctx->draw_fb->name) mgl_end_pass(ctx);
    mgl_accum_release(ctx);
    [ctx->fb0_color release];
    [ctx->fb0_depth release];
    [ctx->fb0_ms release];
    [ctx->fb0_depth_plain release];
    ctx->fb0_ms = ctx->fb0_depth_plain = nil;
    memset(ctx->fb0_ms_stale, 0, sizeof(ctx->fb0_ms_stale));
    mgl_drop_other_buffers(ctx);
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                                 width:(NSUInteger)width
                                                                                height:(NSUInteger)height
                                                                             mipmapped:NO];
    d.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    d.storageMode = MTLStorageModePrivate;
    ctx->fb0_color = [ctx->device newTextureWithDescriptor:d];
    ctx->fb0_depth = nil;
    ctx->fb0_has_depth = depth_bits > 0;
    ctx->fb0_has_stencil = stencil_bits > 0;
    if (depth_bits || stencil_bits) ctx->fb0_depth_format = stencil_bits ? MTLPixelFormatDepth32Float_Stencil8 : MTLPixelFormatDepth32Float;
    for (samples = samples > 1 ? mgl_sample_count_for(ctx, samples) : 1;; samples = samples > 2 && [ctx->device supportsTextureSampleCount:2] ? 2 : 1) {
        int whole = ctx->fb0_color != nil;
        d.usage = MTLTextureUsageRenderTarget;
        if (samples > 1) {
            d.textureType = MTLTextureType2DMultisample;
            d.sampleCount = (NSUInteger)samples;
            d.pixelFormat = MTLPixelFormatRGBA8Unorm;
            ctx->fb0_ms = [ctx->device newTextureWithDescriptor:d];
            whole = whole && ctx->fb0_ms;
        }
        if (depth_bits || stencil_bits) {
            d.pixelFormat = ctx->fb0_depth_format;
            ctx->fb0_depth = [ctx->device newTextureWithDescriptor:d];
            whole = whole && ctx->fb0_depth;
        }
        if (whole) break;
        mgl_log("no memory for a picture of %dx%d with %d samples", width, height, samples);
        if (samples < 2) break;
        [ctx->fb0_ms release];
        [ctx->fb0_depth release];
        ctx->fb0_ms = ctx->fb0_depth = nil;
        d.textureType = MTLTextureType2D;
        d.sampleCount = 1;
    }
    clear_attachments(ctx);
    ctx->fine_shown = 0;
    ctx->fb0_width = width;
    ctx->fb0_height = height;
    ctx->fb0_samples = samples;
    ++ctx->default_fb.generation;
    ctx->pass_dirty = 1;
    if (!ctx->viewport[2]) {
        ctx->viewport[2] = ctx->scissor[2] = width;
        ctx->viewport[3] = ctx->scissor[3] = height;
    }
}

int mgl_read_fb0(struct mgl_ctx *ctx, int x, int y, int w, int h, uint8_t *rgba)
{
    if (ctx->imm_pending) mgl_imm_flush(ctx);
    if (ctx->load.pending && !ctx->pass_open) mgl_ensure_pass(ctx);
    if (!ctx->fb0_color || w <= 0 || h <= 0 || x + w > ctx->fb0_width || y + h > ctx->fb0_height) return 0;
    NSUInteger row = (NSUInteger)w * 4;
    id<MTLBuffer> staging = [ctx->device newBufferWithLength:row * (NSUInteger)h options:MTLResourceStorageModeShared];
    id<MTLBlitCommandEncoder> b = mgl_blit_encoder(ctx);
    [b copyFromTexture:ctx->fb0_color
                     sourceSlice:0
                     sourceLevel:0
                    sourceOrigin:MTLOriginMake((NSUInteger)x, (NSUInteger)y, 0)
                      sourceSize:MTLSizeMake((NSUInteger)w, (NSUInteger)h, 1)
                        toBuffer:staging
               destinationOffset:0
          destinationBytesPerRow:row
        destinationBytesPerImage:row * (NSUInteger)h];
    mgl_finish(ctx);
    memcpy(rgba, staging.contents, row * (NSUInteger)h);
    [staging release];
    return 1;
}

static void frames_ahead(struct mgl_ctx *ctx);

static void settle_extent(struct mgl_ctx *ctx)
{
    if (ctx->drew_whole || ctx->drew_cut) __atomic_store_n(&ctx->draws_whole, ctx->drew_whole, __ATOMIC_RELEASE);
    ctx->drew_whole = ctx->drew_cut = 0;
}

void mgl_present(struct mgl_ctx *ctx)
{
    if (ctx->imm_pending) mgl_imm_flush(ctx);
    mgl_front_follows(ctx);
    mgl_debug_frame_end(ctx);
    mgl_gpu_frame(ctx);
    if (ctx->shown) mgl_shown_draw(ctx);
    else if (ctx->load.pending && !ctx->pass_open && ctx->fb0_color) mgl_ensure_pass(ctx);
    mgl_pink_frame(ctx);
    mgl_flush(ctx);
    if (ctx->shown) mgl_shown_ready(ctx);
    ctx->fb0_drawn = 0;
    ctx->front_drawn = 0;
    settle_extent(ctx);
    frames_ahead(ctx);
    mgl_stream_trim(ctx);
    ++ctx->frames;
    atomic_store_explicit(&ctx->share->presenter, ctx, memory_order_relaxed);
    mgl_queries_frame(ctx);
    mgl_ahead_frame(ctx);
}

void mgl_present_texture(struct mgl_ctx *ctx, id<MTLTexture> dst);
unsigned s32_cgl_look(void);
void s32_cgl_looked(id place, unsigned number, const uint8_t *pixels, size_t count, int bgra);

static void frames_ahead(struct mgl_ctx *ctx)
{
    static int ahead = -1;
    if (ahead < 0) {
        const char *text = getenv("S32_MGL_FRAMES_AHEAD");
        ahead = text ? atoi(text) : 2;
        if (ahead > 7) ahead = 7;
    }
    ctx->frame_serial[ctx->frames & 7] = ctx->serial;
    if (ahead > 0 && ctx->frames >= (unsigned)ahead) mgl_wait_serial(ctx, ctx->frame_serial[(ctx->frames - (unsigned)ahead) & 7]);
}

enum { SHOWN_FRAMES = 5 };

struct mgl_presenter {
    pthread_mutex_t lock;
    dispatch_queue_t queue;
    id<MTLCommandQueue> commands; /* its own: in the game's queue a copy would wait for everything the game has drawn since */
    id<MTLSharedEvent> event;
    CAMetalLayer *layer;
    struct {
        id<MTLTexture> picture;
        uint64_t serial;
        int drawing, copying;
    } frames[SHOWN_FRAMES];
    int newest, pending, busy, changed, every;
    uint64_t shown;
};

/* A layer's changes wait for the end of the calling thread's transaction, and a game's own thread has no run loop to end it. */
static void commit_layer(void)
{
    if (!pthread_main_np()) [CATransaction flush];
}

/* S32_SHOWN_LOG: when the display showed each frame, 0 for one it left out */
static void log_shown(id<CAMetalDrawable> drawable)
{
    static FILE *log;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        const char *path = getenv("S32_SHOWN_LOG");
        log = path && *path ? fopen(path, "w") : NULL;
    });
    if (log) [drawable addPresentedHandler:^(id<MTLDrawable> d) { fprintf(log, "%.0f\n", d.presentedTime * 1e9); }];
}

/* the newest frame that the GPU has finished; when that is on the screen already, the next one that it will finish */
static int next_shown(struct mgl_presenter *p)
{
    int best = p->newest;
    if (p->every) {
        int waiting = 0, next = best;
        for (int k = 0; k < SHOWN_FRAMES; ++k) {
            if (p->frames[k].drawing || !p->frames[k].picture || p->frames[k].serial <= p->shown) continue;
            ++waiting;
            if (p->frames[k].serial < p->frames[next].serial) next = k;
        }
        if (waiting < SHOWN_FRAMES - 1) return next;
    }
    uint64_t done = p->event.signaledValue;
    if (p->frames[best].serial <= done) return best;
    for (int k = 0; k < SHOWN_FRAMES; ++k) {
        uint64_t serial = p->frames[k].serial, other = p->frames[best].serial;
        if (p->frames[k].drawing || !p->frames[k].picture || serial <= p->shown) continue;
        if (serial <= done ? other > done || serial > other : other > done && serial < other) best = k;
    }
    return best;
}

static void presenter_run(void *opaque)
{
    struct mgl_presenter *p = opaque;
    for (;;) {
        pthread_mutex_lock(&p->lock);
        if (!p->pending) {
            p->busy = 0;
            pthread_mutex_unlock(&p->lock);
            return;
        }
        int changed = p->changed;
        p->changed = 0;
        CAMetalLayer *layer = [p->layer retain];
        pthread_mutex_unlock(&p->lock);
        @autoreleasepool {
            id<CAMetalDrawable> drawable = [layer nextDrawable];
            id<MTLTexture> t = drawable.texture;
            if (changed) commit_layer();
            pthread_mutex_lock(&p->lock);
            int k = next_shown(p);
            id<MTLTexture> frame = p->frames[k].picture;
            uint64_t serial = p->frames[k].serial;
            p->pending = k != p->newest;
            ++p->frames[k].copying;
            p->shown = serial;
            pthread_mutex_unlock(&p->lock);
            if (t && t.width == frame.width && t.height == frame.height && t.pixelFormat == frame.pixelFormat) {
                id<MTLCommandBuffer> cb = [p->commands commandBuffer];
                if (p->event.signaledValue < serial) [cb encodeWaitForEvent:p->event value:serial];
                id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
                [blit copyFromTexture:frame toTexture:t];
                [blit endEncoding];
                log_shown(drawable);
                [cb presentDrawable:drawable];
                [cb addCompletedHandler:^(id<MTLCommandBuffer> done) {
                    (void)done;
                    pthread_mutex_lock(&p->lock);
                    --p->frames[k].copying;
                    pthread_mutex_unlock(&p->lock);
                }];
                [cb commit];
            } else {
                pthread_mutex_lock(&p->lock);
                --p->frames[k].copying;
                pthread_mutex_unlock(&p->lock);
            }
        }
        [layer release];
    }
}

static void present_later(struct mgl_ctx *ctx, CAMetalLayer *layer, int width, int height, int changed, int every)
{
    struct mgl_presenter *p = ctx->presenter;
    if (!p) {
        p = ctx->presenter = calloc(1, sizeof(*p));
        pthread_mutex_init(&p->lock, NULL);
        p->queue = dispatch_queue_create("mgl.present", DISPATCH_QUEUE_SERIAL);
        p->commands = [ctx->device newCommandQueue];
        p->event = [ctx->event retain];
    }
    if (layer.framebufferOnly) {
        layer.framebufferOnly = NO;
        changed = 1;
    }
    if (changed) commit_layer();
    int k = -1;
    pthread_mutex_lock(&p->lock);
    for (int j = 0; j < SHOWN_FRAMES; ++j)
        if (j != p->newest && !p->frames[j].copying && (k < 0 || p->frames[j].serial < p->frames[k].serial)) k = j;
    if (k < 0) k = p->newest;
    p->frames[k].drawing = 1;
    pthread_mutex_unlock(&p->lock);
    id<MTLTexture> frame = p->frames[k].picture;
    if (!frame || (int)frame.width != width || (int)frame.height != height || frame.pixelFormat != layer.pixelFormat) {
        MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:layer.pixelFormat width:(NSUInteger)width
                                                                                    height:(NSUInteger)height mipmapped:NO];
        d.storageMode = MTLStorageModePrivate;
        d.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        [frame release];
        frame = p->frames[k].picture = [ctx->device newTextureWithDescriptor:d];
    }
    mgl_present_texture(ctx, frame);
    mgl_command_buffer(ctx);
    uint64_t serial = ctx->serial;
    mgl_flush(ctx);
    pthread_mutex_lock(&p->lock);
    p->frames[k].serial = serial;
    p->frames[k].drawing = 0;
    p->newest = k;
    [p->layer release];
    p->layer = [layer retain];
    p->pending = 1;
    p->every = every;
    p->changed |= changed;
    int start = !p->busy;
    p->busy = 1;
    pthread_mutex_unlock(&p->lock);
    if (start) dispatch_async_f(p->queue, p, presenter_run);
}

/* upside down against the buffers of the context */
id<MTLTexture> mgl_last_shown(struct mgl_ctx *ctx)
{
    struct mgl_presenter *p = ctx->presenter;
    return p && ctx->presented_later ? p->frames[p->newest].picture : nil;
}

static void drop_presenter(struct mgl_presenter *p)
{
    dispatch_queue_t queue = p->queue;
    dispatch_async(queue, ^{
        @autoreleasepool {
            id<MTLCommandBuffer> last = [p->commands commandBuffer];
            [last commit];
            [last waitUntilCompleted];
        }
        for (int k = 0; k < SHOWN_FRAMES; ++k) [p->frames[k].picture release];
        [p->layer release];
        [p->event release];
        [p->commands release];
        pthread_mutex_destroy(&p->lock);
        free(p);
    });
    dispatch_release(queue);
}

static int every_frame_off(void)
{
    static int off = -1;
    if (off < 0) {
        const char *text = getenv("S32_MGL_EVERY_FRAME");
        off = text && !atoi(text);
    }
    return off;
}

static void look_at_picture(struct mgl_ctx *ctx, CAMetalLayer *layer)
{
    enum { WIDTH = 256, HEIGHT = 144 };
    unsigned number = s32_cgl_look();
    if (!number) return;
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:layer.pixelFormat width:WIDTH height:HEIGHT mipmapped:NO];
    d.usage = MTLTextureUsageRenderTarget;
    d.storageMode = MTLStorageModePrivate;
    id<MTLTexture> small = [ctx->device newTextureWithDescriptor:d];
    id<MTLBuffer> copy = [ctx->device newBufferWithLength:WIDTH * HEIGHT * 4 options:MTLResourceStorageModeShared];
    if (small && copy) {
        mgl_present_texture(ctx, small);
        [mgl_blit_encoder(ctx) copyFromTexture:small sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0)
                                    sourceSize:MTLSizeMake(WIDTH, HEIGHT, 1) toBuffer:copy destinationOffset:0
                        destinationBytesPerRow:WIDTH * 4 destinationBytesPerImage:WIDTH * HEIGHT * 4];
        mgl_end_blit(ctx);
        [mgl_command_buffer(ctx) addCompletedHandler:^(id<MTLCommandBuffer> done) {
            (void)done;
            s32_cgl_looked(layer, number, copy.contents, WIDTH * HEIGHT, layer.pixelFormat == MTLPixelFormatBGRA8Unorm);
        }];
    }
    [small release];
    [copy release];
}

/* sync: 1 waits for the display, more is how many microseconds a frame then stays at least, 0 and -1 (covering the screen) don't wait */
void mgl_present_layer(struct mgl_ctx *ctx, CAMetalLayer *layer, int width, int height, int sync)
{
    ctx->showing = 1;
    if (ctx->imm_pending && !ctx->draw_fb->name) ctx->fine_shown = 0;
    if (ctx->imm_pending) mgl_imm_flush(ctx);
    if (ctx->fine_shown && !ctx->front_shown && width < (int)ctx->fine.width) {
        width = (int)ctx->fine.width;
        height = (int)ctx->fine.height;
    }
    ctx->shown_sharp = [layer.magnificationFilter isEqualToString:kCAFilterNearest];
    @autoreleasepool {
        int changed = ctx->presented_layer != layer;
        ctx->presented_layer = layer;
        if (layer.device != ctx->device) layer.device = ctx->device;
        CGSize size = CGSizeMake(width, height);
        if (!CGSizeEqualToSize(layer.drawableSize, size)) {
            layer.drawableSize = size;
            changed = 1;
        }
        /* Without V-Sync frames are handed over as fast as macOS takes them. A game that covers the screen (sync < 0) gets
           them all taken, in order. In a window macOS may take fewer: then the newest goes first. With two drawables
           instead of three it took only half as many there. */
        int free_running = sync <= 0 && !every_frame_off(), every = sync < 0 && free_running;
        if (sync < 0) sync = 0;
        if (layer.displaySyncEnabled == free_running) layer.displaySyncEnabled = !free_running;
        NSUInteger drawables = sync || free_running ? 3 : 2;
        if (layer.maximumDrawableCount != drawables) {
            layer.maximumDrawableCount = drawables;
            changed = 1;
        }
        mgl_debug_frame_end(ctx);
        mgl_gpu_frame(ctx);
        if (ctx->shown) mgl_shown_draw(ctx);
        int show = ctx->fb0_color && width > 0 && height > 0;
        if (show) look_at_picture(ctx, layer);
        if (show) mgl_pink_frame(ctx);
        ctx->presented_later = show && !sync;
        if (show && !sync) {
            present_later(ctx, layer, width, height, changed, every);
        } else {
            id<CAMetalDrawable> drawable = show ? [layer nextDrawable] : nil;
            if (changed) commit_layer();
            if (drawable) {
                mgl_present_texture(ctx, drawable.texture);
                log_shown(drawable);
                if (sync > 1) [mgl_command_buffer(ctx) presentDrawable:drawable afterMinimumDuration:sync / 1e6];
                else [mgl_command_buffer(ctx) presentDrawable:drawable];
            }
            mgl_flush(ctx);
        }
    }
    if (ctx->shown) mgl_shown_ready(ctx);
    ctx->showing = ctx->front_drawn = 0;
    if (!ctx->front_shown) ctx->fb0_drawn = 0;
    settle_extent(ctx);
    frames_ahead(ctx);
    mgl_stream_trim(ctx);
    ++ctx->frames;
    atomic_store_explicit(&ctx->share->presenter, ctx, memory_order_relaxed);
    mgl_queries_frame(ctx);
    mgl_ahead_frame(ctx);
}

struct mgl_cache_entry {
    uint64_t hash;
    uint32_t size;
    void *key;
    id value;
    unsigned serials[2];
};

static uint64_t hash_bytes(const void *key, uint32_t size)
{
    const uint64_t *w = key;
    uint64_t h = 1469598103934665603ull ^ size;
    uint32_t n = size / 8;
    for (uint32_t k = 0; k < n; ++k) h = (h ^ w[k]) * 1099511628211ull;
    const uint8_t *b = (const uint8_t *)key + n * 8;
    for (uint32_t k = 0; k < size % 8; ++k) h = (h ^ b[k]) * 1099511628211ull;
    return h ^ (h >> 29);
}

id mgl_cache_get(struct mgl_cache *c, const void *key, uint32_t size)
{
    if (!c->capacity) return nil;
    uint64_t h = hash_bytes(key, size);
    uint32_t mask = c->capacity - 1;
    for (uint32_t k = (uint32_t)h & mask;; k = (k + 1) & mask) {
        struct mgl_cache_entry *e = &c->slots[k];
        if (!e->key) return nil;
        if (e->hash == h && e->size == size && !memcmp(e->key, key, size)) return e->value;
    }
}

void mgl_cache_put(struct mgl_cache *c, const void *key, uint32_t size, id value) { mgl_cache_put_for(c, key, size, value, 0, 0); }

void mgl_cache_put_for(struct mgl_cache *c, const void *key, uint32_t size, id value, unsigned serial, unsigned other)
{
    if ((c->count + 1) * 2 > c->capacity) {
        struct mgl_cache_entry *old = c->slots;
        uint32_t old_capacity = c->capacity;
        c->capacity = old_capacity ? old_capacity * 2 : 256;
        c->slots = calloc(c->capacity, sizeof(*c->slots));
        for (uint32_t k = 0; k < old_capacity; ++k) {
            if (!old[k].key) continue;
            uint32_t mask = c->capacity - 1, j = (uint32_t)old[k].hash & mask;
            while (c->slots[j].key) j = (j + 1) & mask;
            c->slots[j] = old[k];
        }
        free(old);
    }
    uint64_t h = hash_bytes(key, size);
    uint32_t mask = c->capacity - 1, k = (uint32_t)h & mask;
    while (c->slots[k].key) k = (k + 1) & mask;
    c->slots[k].hash = h;
    c->slots[k].size = size;
    c->slots[k].key = malloc(size);
    memcpy(c->slots[k].key, key, size);
    c->slots[k].value = [value retain];
    c->slots[k].serials[0] = serial;
    c->slots[k].serials[1] = other;
    ++c->count;
}

void mgl_cache_drop_gone(struct mgl_cache *c)
{
    struct mgl_cache_entry *old = c->slots;
    if (!c->count) return;
    uint32_t mask = c->capacity - 1;
    c->slots = calloc(c->capacity, sizeof(*c->slots));
    for (uint32_t k = 0; k < c->capacity; ++k) {
        struct mgl_cache_entry *e = &old[k];
        if (!e->key) continue;
        if ((e->serials[0] && mgl_program_serial_gone(e->serials[0])) || (e->serials[1] && mgl_program_serial_gone(e->serials[1]))) {
            free(e->key);
            [e->value release];
            --c->count;
            continue;
        }
        uint32_t j = (uint32_t)e->hash & mask;
        while (c->slots[j].key) j = (j + 1) & mask;
        c->slots[j] = *e;
    }
    free(old);
}

void mgl_cache_clear(struct mgl_cache *c)
{
    for (uint32_t k = 0; k < c->capacity; ++k) {
        free(c->slots[k].key);
        [c->slots[k].value release];
    }
    free(c->slots);
    memset(c, 0, sizeof(*c));
}

void mgl_fill_view(struct mgl_ctx *ctx)
{
    if (!__atomic_exchange_n(&ctx->full_view, 0, __ATOMIC_ACQ_REL)) return;
    ctx->viewport[0] = ctx->viewport[1] = ctx->scissor[0] = ctx->scissor[1] = 0;
    ctx->viewport[2] = ctx->scissor[2] = ctx->surface_w;
    ctx->viewport[3] = ctx->scissor[3] = ctx->surface_h;
    ctx->dirty |= MGL_DIRTY_VIEWPORT | MGL_DIRTY_SCISSOR;
}

void mgl_apply_surface(struct mgl_ctx *ctx)
{
    if (!__atomic_load_n(&ctx->surface_pending, __ATOMIC_ACQUIRE)) return;
    if (ctx->fb0_color && (ctx->fb0_drawn || ctx->showing)) return;
    __atomic_store_n(&ctx->surface_pending, 0, __ATOMIC_RELEASE);
    if (ctx->surface_w > 0 && ctx->surface_h > 0)
        mgl_attach_offscreen(ctx, ctx->surface_w, ctx->surface_h, ctx->surface_depth, ctx->surface_stencil, ctx->surface_samples);
}
