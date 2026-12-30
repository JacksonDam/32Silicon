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
pthread_mutex_t *s32_main_wants;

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

static void add(struct list *l, void (^block)(void))
{
    struct job *j = malloc(sizeof(*j));
    *j = (struct job){Block_copy(block), NULL};
    pthread_mutex_lock(&lock);
    *l->last = j;
    l->last = &j->next;
    __atomic_add_fetch(&l->count, 1, __ATOMIC_SEQ_CST);
    if (!__atomic_load_n(&taken_over, __ATOMIC_SEQ_CST)) dispatch_async_f(dispatch_get_main_queue(), l, run_next);
    else if (!__atomic_exchange_n(&rest_queued, 1, __ATOMIC_SEQ_CST)) dispatch_async_f(dispatch_get_main_queue(), NULL, run_rest);
    pthread_mutex_unlock(&lock);
    if (__atomic_load_n(&inside, __ATOMIC_SEQ_CST)) ask_run_loop();
}

void s32_main_turn(void (^block)(void)) { add(&turns, block); }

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

static void wake_wait(void)
{
    pthread_mutex_lock(&lock);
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

void s32_main_later(void (^block)(void))
{
    __atomic_store_n(&handed_over, 1, __ATOMIC_SEQ_CST);
    add(&jobs, block);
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
    s32_main_later(^{
        block();
        dispatch_semaphore_signal(done);
    });
    dispatch_semaphore_wait(done, DISPATCH_TIME_FOREVER);
    dispatch_release(done);
}

void s32_main_unlocked(void) { dispatch_semaphore_signal(wake); }

/* The main thread's lock of a mutex somebody holds. The unlock wakes it; the millisecond is for one that just missed.
   A plain lock is quicker and lends the holder its priority: programs that waited this often without such work get that. */
#define ENOUGH_WAITS 2000

int s32_main_lock(pthread_mutex_t *mutex)
{
    static unsigned waits;
    if (!__atomic_load_n(&handed_over, __ATOMIC_SEQ_CST) && ++waits > ENOUGH_WAITS) return pthread_mutex_lock(mutex);
    pthread_mutex_t *outer = s32_main_wants;
    int r;
    __atomic_store_n(&s32_main_wants, mutex, __ATOMIC_SEQ_CST);
    while ((r = pthread_mutex_trylock(mutex)) == EBUSY)
        if (!run_one()) dispatch_semaphore_wait(wake, dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_MSEC));
    __atomic_store_n(&s32_main_wants, outer, __ATOMIC_RELEASE);
    return r;
}

static uint64_t nanoseconds(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }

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
