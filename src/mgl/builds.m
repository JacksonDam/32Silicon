#import "mgl.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Metal takes 10 to 50 ms for a shader it does not know, and games link hundreds of programs before their first picture. A few
   threads compile them from the moment they are linked. Whoever needs one that nobody has begun with compiles it at once. */

enum { WAITING, RUNNING, DONE };

struct mgl_build {
    id<MTLDevice> device;
    char *msl, *log;
    char name[80];
    id<MTLLibrary> library;
    _Atomic int state, owners, shared;
};

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t built = PTHREAD_COND_INITIALIZER;

id<MTLLibrary> mgl_library(id<MTLDevice> device, const char *msl, const char *name, char **log)
{
    MTLCompileOptions *options = [MTLCompileOptions new];
    options.languageVersion = MTLLanguageVersion2_3;
    if (@available(macOS 11.0, *)) options.preserveInvariance = YES;
    NSError *error = nil;
    NSString *source = [[NSString alloc] initWithUTF8String:msl];
    int work = mgl_work_begin("Metal's compiler for %s, %zu bytes", name, strlen(msl));
    id<MTLLibrary> library = [device newLibraryWithSource:source options:options error:&error];
    mgl_work_end(work, MGL_WORK_METAL);
    [source release];
    [options release];
    if (library) return library;
    const char *text = error.localizedDescription.UTF8String;
    mgl_dump_failed(msl, "metal", text);
    if (log) *log = strdup(text ? text : "Metal compile failed");
    return nil;
}

static void build(struct mgl_build *b)
{
    int waiting = WAITING;
    if (!atomic_compare_exchange_strong(&b->state, &waiting, RUNNING)) return;
    @autoreleasepool {
        b->library = mgl_library(b->device, b->msl, b->name, &b->log);
    }
    if (!b->library) mgl_refused(b->log, b->msl, "Metal refuses %s", b->name);
    pthread_mutex_lock(&lock);
    atomic_store(&b->state, DONE);
    pthread_cond_broadcast(&built);
    pthread_mutex_unlock(&lock);
}

static void let_go(struct mgl_build *b)
{
    if (atomic_fetch_sub(&b->owners, 1) != 1) return;
    [b->library release];
    [b->device release];
    free(b->msl);
    free(b->log);
    free(b);
}

NSOperationQueue *mgl_builders(void)
{
    static NSOperationQueue *queue;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        const char *text = getenv("S32_MGL_BUILDERS");
        NSInteger n = text ? atoi(text) : MAX(2, (NSInteger)NSProcessInfo.processInfo.activeProcessorCount - 2);
        if (n <= 0) return;
        queue = [NSOperationQueue new];
        queue.maxConcurrentOperationCount = n;
        queue.qualityOfService = NSQualityOfServiceUserInitiated;
    });
    return queue;
}

/* one that no thread begins with by itself */
struct mgl_build *mgl_build_new(id<MTLDevice> device, const char *msl, int stage, const char *program)
{
    struct mgl_build *b = calloc(1, sizeof(*b));
    b->device = [device retain];
    b->msl = strdup(msl);
    snprintf(b->name, sizeof(b->name), "the %s shader of %s", stage == MGL_VERTEX ? "vertex" : "fragment", program);
    atomic_init(&b->owners, 1);
    return b;
}

/* each owner finishes or drops it once */
struct mgl_build *mgl_build_share(struct mgl_build *b)
{
    atomic_fetch_add(&b->owners, 1);
    atomic_store(&b->shared, 1);
    return b;
}

struct mgl_build *mgl_build_begin(id<MTLDevice> device, const char *msl, int stage, const char *program)
{
    struct mgl_build *b = mgl_build_new(device, msl, stage, program);
    NSOperationQueue *queue = mgl_builders();
    if (!queue) {
        build(b);
        return b;
    }
    atomic_store(&b->owners, 2);
    @autoreleasepool {
        [queue addOperationWithBlock:^{
            build(b);
            let_go(b);
        }];
    }
    return b;
}

id<MTLLibrary> mgl_build_finish(struct mgl_build *b, char **log)
{
    build(b);
    if (atomic_load(&b->state) != DONE) {
        pthread_mutex_lock(&lock);
        while (atomic_load(&b->state) != DONE) pthread_cond_wait(&built, &lock);
        pthread_mutex_unlock(&lock);
    }
    id<MTLLibrary> library = [b->library retain];
    if (log && b->log) *log = strdup(b->log);
    let_go(b);
    return library;
}

void mgl_build_drop(struct mgl_build *b)
{
    int waiting = WAITING;
    if (!atomic_load(&b->shared)) atomic_compare_exchange_strong(&b->state, &waiting, DONE);
    let_go(b);
}
