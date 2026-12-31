#import "mgl.h"
#include "encode.h"
#include <objc/runtime.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

/* Some games hand over a shader and draw with it at once, hundreds of times while they load, so compiling ahead gains nothing:
   each of those draws waits its 60 ms, one after the other, while the other cores are idle. So the pipeline is made by a few
   threads, and the draw is recorded with one that isn't there yet. The thread that plays the record back waits for it when it
   comes to that draw (encode.m). Everything is drawn, in the order the program gave. Recording costs time, so it goes on only
   while new pipelines keep coming. */

enum { QUIET = 120, QUIET_BUFFERS = 960 }; /* frames, or command buffers where nothing is presented, without a new pipeline before a context stops recording */

@interface MGLAhead : NSObject {
@public
    _Atomic int done;
    id<MTLRenderPipelineState> state;
    NSOperation *job;
}
@end

@implementation MGLAhead
- (void)dealloc
{
    [state release];
    [job release];
    [super dealloc];
}
@end

static int allowed(void)
{
    static int on = -1;
    if (on < 0) {
        const char *text = getenv("S32_MGL_PIPELINES_AHEAD"), *threaded = getenv("S32_MGL_THREADED");
        on = (!threaded || atoi(threaded) != 0) && !getenv("S32_MGL_PASS_DUMP") && mgl_builders() ? (text ? atoi(text) : 1) : 0;
    }
    return on;
}

int mgl_ahead_on(struct mgl_ctx *ctx) { return ctx->exec && allowed(); }

static id<MTLFunction> function_of(id<MTLLibrary> library, int constant, int on)
{
    if (!constant) return [library newFunctionWithName:@"main0"];
    MTLFunctionConstantValues *values = [MTLFunctionConstantValues new];
    bool value = on != 0;
    [values setConstantValue:&value type:MTLDataTypeBool atIndex:0];
    id<MTLFunction> f = [library newFunctionWithName:@"main0" constantValues:values error:NULL];
    [values release];
    return f;
}

/* Starts making a pipeline. The job owns all it needs: the program may be gone before it ends. */
id mgl_ahead_begin(struct mgl_ctx *ctx, MTLRenderPipelineDescriptor *d, struct mgl_program *p, struct mgl_program *fp, const char *fragment_text,
                   int alpha_test)
{
    MGLAhead *ahead = [MGLAhead new];
    id<MTLDevice> device = ctx->device;
    id<MTLFunction> made = nil;
    id<MTLLibrary> library = nil;
    struct mgl_build *vertex = mgl_program_stage(p, MGL_VERTEX, &made, NULL), *plain = NULL, *variant = NULL;
    d.vertexFunction = made;
    [made release];
    int draws = fp && fp->sl.msl[MGL_FRAGMENT]; /* a program may write depths alone */
    int constant = fp && fp->sl.alpha_test;
    if (draws) {
        if (fragment_text) variant = mgl_build_new(device, fragment_text, MGL_FRAGMENT, fp->title);
        plain = mgl_program_stage(fp, MGL_FRAGMENT, &made, &library);
        if (alpha_test && library) {
            [made release];
            made = function_of(library, 1, 1);
        }
        d.fragmentFunction = made;
        [made release];
        [library release];
    }
    p->drawn = 1;
    char *name = strdup(p->title);
    @autoreleasepool {
        NSBlockOperation *job = [NSBlockOperation blockOperationWithBlock:^{
            NSError *error = nil;
            char *log = NULL;
            if (vertex) {
                id<MTLLibrary> library = mgl_build_finish(vertex, &log);
                id<MTLFunction> f = function_of(library, 0, 0);
                d.vertexFunction = f;
                [f release];
                [library release];
            }
            int found = 0;
            for (int k = 0; k < 2; ++k) { /* the form this pipeline needs; if Metal refuses it, the shader as it is */
                struct mgl_build *b = k ? plain : variant;
                if (!b) continue;
                if (found) {
                    mgl_build_drop(b);
                    continue;
                }
                id<MTLLibrary> library = mgl_build_finish(b, log ? NULL : &log);
                id<MTLFunction> f = function_of(library, constant, alpha_test);
                if (f) d.fragmentFunction = f;
                found = f != nil;
                [f release];
                [library release];
            }
            if (d.vertexFunction && (!draws || d.fragmentFunction)) {
                int work = mgl_work_begin("Metal's pipeline for %s", name);
                ahead->state = [device newRenderPipelineStateWithDescriptor:d error:&error];
                mgl_work_end(work, MGL_WORK_PIPELINE);
            }
            if (!ahead->state || log) mgl_log("the pipeline for %s %s: %s", name, ahead->state ? "needed another shader" : "failed", log ? log : error.localizedDescription.UTF8String);
            free(log);
            free(name);
            atomic_store(&ahead->done, 1);
            @synchronized(ahead) {
                [ahead->job autorelease];
                ahead->job = nil;
            }
        }];
        ahead->job = [job retain];
        [mgl_builders() addOperation:job];
    }
    ctx->ahead_last = ctx->frames;
    ctx->ahead_serial = ctx->serial;
    return ahead;
}

int mgl_ahead_is(id cached) { return object_getClass(cached) == [MGLAhead class]; }
int mgl_ahead_done(id cached) { return atomic_load(&((MGLAhead *)cached)->done); }

/* waits until it is made; nil if Metal refused it */
id<MTLRenderPipelineState> mgl_ahead_state(id cached)
{
    MGLAhead *ahead = cached;
    if (!atomic_load(&ahead->done)) {
        NSOperation *job;
        @synchronized(ahead) { job = [ahead->job retain]; }
        job.queuePriority = NSOperationQueuePriorityVeryHigh;
        [job waitUntilFinished];
        [job release];
    }
    return ahead->state;
}

/* 1 if the context records from now on */
static int join(struct mgl_ctx *ctx)
{
    struct mgl_share *s = ctx->share;
    if (!ctx->ahead_exec && !(ctx->ahead_exec = mgl_exec_create(s->queue))) return 0;
    pthread_mutex_lock(&s->ahead_lock);
    int n = atomic_load(&s->nahead), room = n < MGL_AHEAD_CONTEXTS;
    if (room) {
        s->ahead[n] = ctx->ahead_exec;
        atomic_store(&s->nahead, n + 1);
    }
    pthread_mutex_unlock(&s->ahead_lock);
    if (room) ctx->exec = ctx->ahead_exec;
    return room;
}

static void stop(struct mgl_ctx *ctx)
{
    struct mgl_share *s = ctx->share;
    mgl_exec_drain(ctx->ahead_exec);
    pthread_mutex_lock(&s->ahead_lock);
    int n = atomic_load(&s->nahead);
    for (int k = 0; k < n; ++k)
        if (s->ahead[k] == ctx->ahead_exec) {
            s->ahead[k] = s->ahead[n - 1];
            atomic_store(&s->nahead, n - 1);
            break;
        }
    pthread_mutex_unlock(&s->ahead_lock);
    ctx->exec = NULL;
}

/* for good */
void mgl_ahead_leave(struct mgl_ctx *ctx)
{
    if (!ctx->ahead_exec) return;
    if (ctx->exec == ctx->ahead_exec) stop(ctx);
    mgl_exec_destroy(ctx->ahead_exec);
    ctx->ahead_exec = NULL;
}

/* 2, for tests: a context records from the beginning and never stops */
void mgl_ahead_created(struct mgl_ctx *ctx)
{
    if (allowed() == 2 && !ctx->exec) (void)join(ctx);
}

/* Contexts of a group see what another one has flushed by the order in Metal's queue. So before one hands over its commands, those
   that the others have recorded until now have to be there. */
void mgl_ahead_others(struct mgl_ctx *ctx)
{
    struct mgl_share *s = ctx->share;
    if (atomic_load(&s->nahead) <= (ctx->exec && ctx->exec == ctx->ahead_exec)) return;
    pthread_mutex_lock(&s->ahead_lock);
    for (int k = 0; k < atomic_load(&s->nahead); ++k)
        if (s->ahead[k] != ctx->ahead_exec) mgl_exec_catch_up(s->ahead[k]);
    pthread_mutex_unlock(&s->ahead_lock);
}

/* A new pipeline was needed and the context doesn't record yet: it does from the next pass on. A game can draw its whole scene for the
   first time in one frame, so this can't wait for the next one. */
int mgl_ahead_starts(struct mgl_ctx *ctx)
{
    return ctx->ahead_wanted && !ctx->exec && !ctx->tied && allowed() && atomic_load(&ctx->share->nahead) < MGL_AHEAD_CONTEXTS;
}

/* Between two frames or passes, with everything handed over: nothing is half recorded then. The first new pipeline is still waited for. */
void mgl_ahead_frame(struct mgl_ctx *ctx)
{
    if ((!ctx->ahead_wanted && !ctx->ahead_exec) || ctx->cmd || ctx->upload_cmd) return;
    if (mgl_ahead_starts(ctx)) {
        ctx->ahead_last = ctx->frames;
        ctx->ahead_serial = ctx->serial;
        (void)join(ctx);
    } else if (ctx->ahead_exec && ctx->exec == ctx->ahead_exec && allowed() != 2 &&
               (ctx->frames - ctx->ahead_last > QUIET || ctx->serial - ctx->ahead_serial > QUIET_BUFFERS)) {
        stop(ctx);
    }
    ctx->ahead_wanted = 0;
}
