#include "fork_locks.h"
#include "cpu/cpu.h"

#include <mach/mach_time.h>
#include <unistd.h>

enum { MOST = 48, PATIENCE = 250000000 };

static struct {
    pthread_mutex_t *lock;
    int recursive;
    struct gthread *holder; /* the last that took it for the program's code */
} locks[MOST];
static int count;
static _Thread_local uint64_t held;

void s32_lock(pthread_mutex_t *lock)
{
    gthread_hold_signals();
    pthread_mutex_lock(lock);
}

void s32_unlock(pthread_mutex_t *lock)
{
    pthread_mutex_unlock(lock);
    gthread_let_signals();
}

void s32_lock_for_program(pthread_mutex_t *lock)
{
    s32_lock(lock);
    for (int k = 0; k < count; ++k)
        if (locks[k].lock == lock) __atomic_store_n(&locks[k].holder, gthread_signal_current(), __ATOMIC_SEQ_CST);
}

void s32_fork_forget(const struct gthread *t)
{
    for (int k = 0; k < count; ++k) {
        struct gthread *was = (struct gthread *)t;
        __atomic_compare_exchange_n(&locks[k].holder, &was, NULL, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    }
}

/* A thread holds its signals wherever it is in the runtime with a lock. */
static int in_program(int k)
{
    const struct gthread *t = __atomic_load_n(&locks[k].holder, __ATOMIC_SEQ_CST);
    return t && !t->sig_held;
}

static uint64_t now(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }

static void let_go(void)
{
    for (int k = 0; k < count; ++k)
        if (held >> k & 1) pthread_mutex_unlock(locks[k].lock);
    held = 0;
}

/* All at once or none, so that threads that take them in any order go on. A lock under which another thread
   runs the program's code is passed over. At the end of its patience it takes what it can. */
static void before(void)
{
    gthread_hold_signals();
    uint64_t end = now() + PATIENCE;
    for (unsigned turn = 0;; ++turn) {
        int late = now() > end, k = 0;
        for (; k < count; ++k) {
            if (!pthread_mutex_trylock(locks[k].lock)) held |= UINT64_C(1) << k;
            else if (!late && !in_program(k)) break;
        }
        if (k == count) return;
        let_go();
        usleep(turn < 100 ? 10 : 200);
    }
}

static void in_parent(void)
{
    let_go();
    gthread_let_signals();
}

static void in_child(void)
{
    for (int k = 0; k < count; ++k) {
        if (!(held >> k & 1)) locks[k].holder = NULL;
        *locks[k].lock = locks[k].recursive ? (pthread_mutex_t)PTHREAD_RECURSIVE_MUTEX_INITIALIZER : (pthread_mutex_t)PTHREAD_MUTEX_INITIALIZER;
    }
    held = 0;
}

void s32_fork_lock(pthread_mutex_t *lock, int recursive)
{
    if (!count) pthread_atfork(before, in_parent, in_child);
    for (int k = 0; k < count; ++k)
        if (locks[k].lock == lock) return;
    if (count == MOST) return;
    locks[count].lock = lock;
    locks[count].recursive = recursive;
    ++count;
}
