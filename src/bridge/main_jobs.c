/* Work that only the main thread may do, handed over by another one. Mac OS X let any thread make and change windows, so
   programs do that while they hold a lock the main thread waits for, or before the semaphore it waits for; those waits
   therefore do the work too. */
#include "bridge.h"
#include "../host.h"

#include <Block.h>
#include <dispatch/dispatch.h>
#include <errno.h>
#include <mach/mach.h>
#include <pthread.h>
#include <sched.h>
#include <stdlib.h>
#include <time.h>

struct job {
    void (^block)(void);
    dispatch_semaphore_t done; /* signalled once the block is gone, so nothing that it held is let go of behind the caller's back */
    struct job *next;
};

struct list {
    struct job *first, **last;
    int count;
};

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct list jobs = {NULL, &jobs.first, 0};
static struct list turns = {NULL, &turns.first, 0}; /* what waits for the main queue's turn, so no wait does it */
static dispatch_semaphore_t wake;
static int handed_over;
const void *s32_main_wants;

/* What the main thread waits for now: a semaphore, or a condition with its mutex */
static semaphore_t in_semaphore;
static pthread_mutex_t *in_mutex;
static pthread_cond_t *in_cond;
static thread_t main_port;
static int woken;

/* The main thread's waits for semaphores as the program sees them: each goes on while the main thread does such work instead.
   The kernel would forget a wakeup that leaves no count behind, so that ends the wait here. */
struct main_wait {
    semaphore_t semaphore;
    int over;
    struct main_wait *outer;
};
static struct main_wait *waits;
static const mach_timespec_t at_once = {0, 0};

/* The same for conditions of the program. Its signals end the wait also while the main thread is out of it; the wakeup for
   such work goes to the main thread alone, and the program does not hear of it. */
struct cond_wait {
    void *cond;
    pthread_mutex_t *mutex; /* NULL: a condition of Foundation's */
    uint64_t since;         /* 0: the main thread is not in it now */
    int signalled;
    struct cond_wait *outer;
};
static struct cond_wait *cond_waits;
static pthread_t main_thread;

__attribute__((constructor)) static void prepare(void) { wake = dispatch_semaphore_create(0); }

static int run_first(struct list *l)
{
    pthread_mutex_lock(&lock);
    struct job *j = l->first;
    if (j && !(l->first = j->next)) l->last = &l->first;
    if (j) __atomic_sub_fetch(&l->count, 1, __ATOMIC_SEQ_CST);
    pthread_mutex_unlock(&lock);
    if (!j) return 0;
    j->block();
    Block_release(j->block);
    if (j->done) {
        dispatch_semaphore_signal(j->done);
        dispatch_release(j->done);
    }
    free(j);
    return 1;
}

static int run_one(void) { return run_first(&jobs); }

/* A program may run its whole main loop inside work for the main queue. The system does nothing else from that queue until
   the work returns, as on a Mac of the time, but the runtime's work for the main thread has to go on: from then on the run
   loop does it. */
static int inside;     /* how deep the main thread is in work from the main queue */
static int taken_over; /* a run loop runs in there */
static int rest_queued;

static int count_of(struct list *l) { return __atomic_load_n(&l->count, __ATOMIC_SEQ_CST); }

static void run_present(struct list *l)
{
    for (int k = count_of(l); k > 0 && run_first(l); --k) {}
}

static void run_in_loop(void)
{
    if (!inside) return;
    __atomic_store_n(&taken_over, 1, __ATOMIC_SEQ_CST);
    run_present(&jobs);
    run_present(&turns);
}

static void ask_run_loop(void)
{
    const struct s32_host *host = __atomic_load_n(&s32_host, __ATOMIC_ACQUIRE);
    if (host) host->main_run_loop(run_in_loop);
}

int s32_main_queue_enter(void)
{
    if (!pthread_main_np()) return 0;
    __atomic_add_fetch(&inside, 1, __ATOMIC_SEQ_CST);
    if (count_of(&jobs) || count_of(&turns)) ask_run_loop();
    return 1;
}

void s32_main_queue_leave(int entered)
{
    if (entered && !__atomic_sub_fetch(&inside, 1, __ATOMIC_SEQ_CST)) __atomic_store_n(&taken_over, 0, __ATOMIC_SEQ_CST);
}

static void run_next(void *list)
{
    int entered = s32_main_queue_enter();
    run_first(list);
    s32_main_queue_leave(entered);
}

static void run_rest(void *unused)
{
    (void)unused;
    __atomic_store_n(&rest_queued, 0, __ATOMIC_SEQ_CST);
    int entered = s32_main_queue_enter();
    run_present(&jobs);
    run_present(&turns);
    s32_main_queue_leave(entered);
}

static void add(struct list *l, void (^block)(void), dispatch_semaphore_t done)
{
    struct job *j = malloc(sizeof(*j));
    if (done) dispatch_retain(done);
    *j = (struct job){Block_copy(block), done, NULL};
    pthread_mutex_lock(&lock);
    *l->last = j;
    l->last = &j->next;
    __atomic_add_fetch(&l->count, 1, __ATOMIC_SEQ_CST);
    if (!__atomic_load_n(&taken_over, __ATOMIC_SEQ_CST)) dispatch_async_f(dispatch_get_main_queue(), l, run_next);
    else if (!__atomic_exchange_n(&rest_queued, 1, __ATOMIC_SEQ_CST)) dispatch_async_f(dispatch_get_main_queue(), NULL, run_rest);
    pthread_mutex_unlock(&lock);
    if (__atomic_load_n(&inside, __ATOMIC_SEQ_CST)) ask_run_loop();
}

void s32_main_turn(void (^block)(void)) { add(&turns, block, NULL); }

void s32_main_turn_after(double seconds, void (^block)(void))
{
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(seconds * NSEC_PER_SEC)), dispatch_get_global_queue(0, 0),
                   ^{ s32_main_turn(block); });
}

/* Wakes the main thread alone and counts for nothing. It may still be on its way into the wait: then this lets it have the lock. */
static kern_return_t wake_main(void)
{
    kern_return_t r = semaphore_signal_thread(in_semaphore, main_port);
    if (r != KERN_NOT_WAITING) return r;
    pthread_mutex_unlock(&lock);
    sched_yield();
    pthread_mutex_lock(&lock);
    return r;
}

static uint64_t nanoseconds(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }

/* With the mutex free and some time gone the main thread is in the kernel by now. A signal before that would wake another. */
static void wake_cond_wait(void)
{
    struct cond_wait *w = cond_waits;
    if (!w || !w->mutex || pthread_mutex_trylock(w->mutex)) return;
    uint64_t since = __atomic_load_n(&w->since, __ATOMIC_SEQ_CST);
    if (since && nanoseconds() - since > NSEC_PER_MSEC) {
        __atomic_store_n(&w->since, 0, __ATOMIC_SEQ_CST);
        pthread_cond_signal_thread_np(w->cond, main_thread);
    }
    pthread_mutex_unlock(w->mutex);
}

static void wake_wait(void)
{
    pthread_mutex_lock(&lock);
    wake_cond_wait();
    while (in_semaphore && !woken) {
        kern_return_t r = wake_main();
        if (r == KERN_SUCCESS) woken = 1;
        if (r != KERN_NOT_WAITING) break;
    }
    if (in_cond) {
        pthread_mutex_lock(in_mutex);
        pthread_cond_broadcast(in_cond);
        pthread_mutex_unlock(in_mutex);
    }
    pthread_mutex_unlock(&lock);
}

void s32_main_later(void (^block)(void)) { s32_main_later_done(block, NULL); }

void s32_main_later_done(void (^block)(void), dispatch_semaphore_t done)
{
    __atomic_store_n(&handed_over, 1, __ATOMIC_SEQ_CST);
    add(&jobs, block, done);
    if (!pthread_main_np()) wake_wait();
    if (__atomic_load_n(&s32_main_wants, __ATOMIC_SEQ_CST)) dispatch_semaphore_signal(wake);
}

void s32_main_now(void (^block)(void))
{
    if (pthread_main_np()) {
        block();
        return;
    }
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    s32_main_later_done(block, done);
    s32_main_did(done, UINT64_MAX);
    dispatch_release(done);
}

/* Waits for the work's signal, for so many nanoseconds, and wakes the main thread again if it went to wait meanwhile */
int s32_main_did(dispatch_semaphore_t done, uint64_t limit)
{
    uint64_t until = nanoseconds() + limit, part = 2 * NSEC_PER_MSEC;
    if (until < limit) until = UINT64_MAX;
    for (;;) {
        uint64_t now = nanoseconds(), left = until > now ? until - now : 0;
        if (!dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, (int64_t)(left < part ? left : part)))) return 1;
        if (left <= part) return 0;
        if (count_of(&jobs)) wake_wait();
        if (part < 50 * NSEC_PER_MSEC) part *= 2;
    }
}

/* s32_main_now, but 0 if the main thread did not begin with it in time; then it never will */
int s32_main_try(void (^block)(void), uint64_t limit)
{
    if (pthread_main_np()) {
        block();
        return 1;
    }
    enum { WAITING, BEGUN, GIVEN_UP };
    __block int state = WAITING;
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    s32_main_later_done(^{
        int waiting = WAITING;
        if (__atomic_compare_exchange_n(&state, &waiting, BEGUN, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) block();
    }, done);
    int did = s32_main_did(done, limit), waiting = WAITING;
    if (!did && !__atomic_compare_exchange_n(&state, &waiting, GIVEN_UP, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        did = s32_main_did(done, UINT64_MAX);
    dispatch_release(done);
    return did;
}

void s32_main_unlocked(void) { dispatch_semaphore_signal(wake); }

/* The main thread waits until over says so. s32_main_unlocked wakes it when that is s32_main_wants; the milliseconds are for
   news that nobody tells. */
void s32_main_until(const void *what, int milliseconds, int (*over)(void *context), void *context)
{
    const void *outer = s32_main_wants;
    __atomic_store_n(&s32_main_wants, what, __ATOMIC_SEQ_CST);
    while (!over(context))
        if (!run_one()) dispatch_semaphore_wait(wake, dispatch_time(DISPATCH_TIME_NOW, milliseconds * (int64_t)NSEC_PER_MSEC));
    __atomic_store_n(&s32_main_wants, outer, __ATOMIC_RELEASE);
}

/* The main thread waits for a lock somebody holds. A plain lock is quicker and lends the holder its priority: programs that
   waited this often without such work get that. */
#define ENOUGH_WAITS 2000

int s32_main_locks_plainly(void)
{
    static unsigned waits;
    return !__atomic_load_n(&handed_over, __ATOMIC_SEQ_CST) && ++waits > ENOUGH_WAITS;
}

struct wanted {
    pthread_mutex_t *mutex;
    int result;
};

static int locked(void *context)
{
    struct wanted *w = context;
    return (w->result = pthread_mutex_trylock(w->mutex)) != EBUSY;
}

int s32_main_lock(pthread_mutex_t *mutex)
{
    if (s32_main_locks_plainly()) return pthread_mutex_lock(mutex);
    struct wanted w = {mutex, 0};
    s32_main_until(mutex, 1, locked, &w);
    return w.result;
}

int s32_main_works(void)
{
    if (!count_of(&jobs) || !pthread_main_np()) return 0;
    run_present(&jobs);
    return 1;
}

int s32_main_cond_wait(pthread_cond_t *cond, pthread_mutex_t *mutex, int (*wait)(void *context), void *context)
{
    struct cond_wait w = {cond, mutex, 0, 0, NULL};
    pthread_mutex_lock(&lock);
    main_thread = pthread_self();
    w.outer = cond_waits;
    __atomic_store_n(&cond_waits, &w, __ATOMIC_SEQ_CST);
    pthread_mutex_unlock(&lock);
    int r = 0, over = 0;
    while (!over) {
        if (count_of(&jobs)) {
            pthread_mutex_unlock(mutex);
            run_one();
            pthread_mutex_lock(mutex);
            over = __atomic_load_n(&w.signalled, __ATOMIC_SEQ_CST);
            continue;
        }
        __atomic_store_n(&w.since, nanoseconds(), __ATOMIC_SEQ_CST);
        r = wait(context);
        int woken_for_work = !__atomic_exchange_n(&w.since, 0, __ATOMIC_SEQ_CST);
        over = r || !woken_for_work || __atomic_load_n(&w.signalled, __ATOMIC_SEQ_CST);
    }
    pthread_mutex_lock(&lock);
    __atomic_store_n(&cond_waits, w.outer, __ATOMIC_SEQ_CST);
    pthread_mutex_unlock(&lock);
    return r;
}

/* before the program signals this condition */
void s32_main_cond_signal(void *cond)
{
    if (!__atomic_load_n(&cond_waits, __ATOMIC_SEQ_CST)) return;
    pthread_mutex_lock(&lock);
    for (struct cond_wait *w = cond_waits; w; w = w->outer)
        if (w->cond == cond) __atomic_store_n(&w->signalled, 1, __ATOMIC_SEQ_CST);
    pthread_mutex_unlock(&lock);
}

/* Waits that nobody but their signal can end, for a dispatch semaphore or group: between the slices the main thread does such
   work. The signal ends a slice at once. */
#define SLICE (10 * NSEC_PER_MSEC)

int s32_main_slices(int (*wait)(void *context, uint64_t nanoseconds), void *context, uint64_t limit)
{
    uint64_t until = nanoseconds() + limit;
    if (until < limit) until = UINT64_MAX;
    for (;;) {
        s32_main_works();
        uint64_t now = nanoseconds(), left = until > now ? until - now : 0;
        if (wait(context, left < SLICE ? left : SLICE)) return 1;
        if (left <= SLICE) return 0;
    }
}

/* The same for a condition with a lock, which the main thread holds between the slices. s32_main_cond_signal tells of a signal
   that found it out of the wait. */
int s32_main_condition(const struct s32_condition *condition, uint64_t limit)
{
    struct cond_wait w = {condition->object, NULL, 0, 0, NULL};
    uint64_t until = nanoseconds() + limit;
    if (until < limit) until = UINT64_MAX;
    pthread_mutex_lock(&lock);
    w.outer = cond_waits;
    __atomic_store_n(&cond_waits, &w, __ATOMIC_SEQ_CST);
    pthread_mutex_unlock(&lock);
    int signalled = 0, over = 0;
    while (!over) {
        if (count_of(&jobs)) {
            condition->unlock(condition->object);
            run_one();
            condition->lock(condition->object);
        } else {
            uint64_t now = nanoseconds(), left = until > now ? until - now : 0;
            signalled = condition->wait(condition->object, left < SLICE ? left : SLICE);
            over = left <= SLICE;
        }
        over |= signalled |= __atomic_load_n(&w.signalled, __ATOMIC_SEQ_CST);
    }
    pthread_mutex_lock(&lock);
    __atomic_store_n(&cond_waits, w.outer, __ATOMIC_SEQ_CST);
    pthread_mutex_unlock(&lock);
    return signalled;
}

static int is_over(void *over) { return __atomic_load_n((int *)over, __ATOMIC_SEQ_CST); }

/* A wait that any thread can make: another one does, and tells */
void s32_main_while(void (^wait)(void))
{
    int *over = calloc(1, sizeof(*over));
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE, 0), ^{
        wait();
        __atomic_store_n(over, 1, __ATOMIC_SEQ_CST);
        s32_main_unlocked();
    });
    s32_main_until(over, 10, is_over, over);
    free(over);
}

static kern_return_t wait_in_kernel(semaphore_t semaphore, const mach_timespec_t *limit, uint64_t until)
{
    if (!limit) return semaphore_wait(semaphore);
    uint64_t now = nanoseconds(), left = until > now ? until - now : 0;
    return semaphore_timedwait(semaphore, (mach_timespec_t){(unsigned)(left / NSEC_PER_SEC), (clock_res_t)(left % NSEC_PER_SEC)});
}

/* signal: a semaphore to signal once this wait has begun, or NULL */
kern_return_t s32_semaphore_wait(semaphore_t semaphore, const semaphore_t *signal, const mach_timespec_t *limit)
{
    if (!pthread_main_np() || (limit && BAD_MACH_TIMESPEC(limit))) {
        if (signal) return limit ? semaphore_timedwait_signal(semaphore, *signal, *limit) : semaphore_wait_signal(semaphore, *signal);
        return limit ? semaphore_timedwait(semaphore, *limit) : semaphore_wait(semaphore);
    }
    uint64_t until = limit ? nanoseconds() + limit->tv_sec * NSEC_PER_SEC + (uint64_t)limit->tv_nsec : 0;
    struct main_wait wait = {semaphore, 0, NULL};
    kern_return_t r = KERN_SUCCESS;
    int ended = 0, worked = 0;
    pthread_mutex_lock(&lock);
    main_port = pthread_mach_thread_np(pthread_self());
    if (signal) {
        r = semaphore_timedwait_signal(semaphore, *signal, at_once);
        ended = r != KERN_OPERATION_TIMED_OUT;
    }
    wait.outer = waits;
    if (!ended) waits = &wait;
    pthread_mutex_unlock(&lock);
    while (!ended) {
        pthread_mutex_lock(&lock);
        ended = wait.over;
        int work = !ended && jobs.first;
        if (ended) waits = wait.outer;
        else if (!work) in_semaphore = semaphore;
        pthread_mutex_unlock(&lock);
        if (ended) return KERN_SUCCESS;
        if (work) {
            worked |= run_one();
            continue;
        }
        r = wait_in_kernel(semaphore, limit, until);
        pthread_mutex_lock(&lock);
        ended = !woken;
        in_semaphore = 0;
        woken = 0;
        if (ended) waits = wait.outer;
        pthread_mutex_unlock(&lock);
    }
    return worked && r == KERN_INVALID_NAME ? KERN_TERMINATED : r; /* destroyed meanwhile */
}

/* Ends the main thread's wait for this semaphore, with the lock held. While it is out of the kernel, a signal that came before
   has ended the wait already; then this wakeup finds nobody waiting. */
static kern_return_t end_wait(semaphore_t semaphore)
{
    for (;;) {
        struct main_wait *w = waits;
        while (w && (w->over || w->semaphore != semaphore)) w = w->outer;
        if (!w) return KERN_NOT_WAITING;
        if (in_semaphore != semaphore || woken) {
            w->over = 1;
            return semaphore_timedwait(semaphore, at_once) == KERN_SUCCESS ? KERN_NOT_WAITING : KERN_SUCCESS;
        }
        kern_return_t r = wake_main();
        if (r != KERN_NOT_WAITING) return r;
    }
}

kern_return_t s32_semaphore_signal_all(semaphore_t semaphore)
{
    pthread_mutex_lock(&lock);
    end_wait(semaphore);
    kern_return_t r = semaphore_signal_all(semaphore);
    pthread_mutex_unlock(&lock);
    return r;
}

kern_return_t s32_semaphore_signal_thread(semaphore_t semaphore, thread_t thread)
{
    pthread_mutex_lock(&lock);
    kern_return_t r = semaphore_signal_thread(semaphore, thread);
    if (r == KERN_NOT_WAITING && (!thread || thread == main_port)) r = end_wait(semaphore);
    pthread_mutex_unlock(&lock);
    return r;
}

/* The main thread is about to wait for this condition (NULL: no longer); it asks s32_main_has_work before every wait. */
void s32_main_waits(pthread_mutex_t *mutex, pthread_cond_t *cond)
{
    pthread_mutex_lock(&lock);
    in_mutex = mutex;
    in_cond = cond;
    pthread_mutex_unlock(&lock);
}

int s32_main_has_work(void) { return count_of(&jobs) > 0; }
int s32_main_work(void) { return run_one(); }
