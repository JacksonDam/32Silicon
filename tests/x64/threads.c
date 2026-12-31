#include <dispatch/dispatch.h>
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

static __thread int mine = 5;
static __thread char zeros[100];
_Thread_local long other = 77;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t ready = PTHREAD_COND_INITIALIZER;
static pthread_key_t key;
static atomic_int destroyed, total;
static int counter, turn;

static void destroy(void *value) { atomic_fetch_add(&destroyed, *(int *)value); }

static void *work(void *argument)
{
    long number = (long)argument;
    static int values[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    pthread_setspecific(key, &values[number]);
    mine += (int)number;
    zeros[number] = 1;
    other *= number;
    for (int k = 0; k < 20000; ++k) {
        pthread_mutex_lock(&lock);
        ++counter;
        pthread_mutex_unlock(&lock);
        atomic_fetch_add(&total, 1);
    }
    pthread_mutex_lock(&lock);
    while (turn != number) pthread_cond_wait(&ready, &lock);
    printf("thread %ld: %d %d %ld %d\n", number, mine, zeros[number], other, zeros[number + 1]);
    ++turn;
    pthread_cond_broadcast(&ready);
    pthread_mutex_unlock(&lock);
    if (number == 3) pthread_exit((void *)33);
    return (void *)(number * 2);
}

static void once(void) { puts("once"); }
static void *deep(void *argument)
{
    volatile char big[400000];
    for (int k = 0; k < 400000; k += 1000) big[k] = 1;
    char *top = pthread_get_stackaddr_np(pthread_self());
    size_t size = pthread_get_stacksize_np(pthread_self());
    return (void *)(long)((char *)big < top && (char *)big > top - size && size >= 1 << 20);
}

static char *_Atomic inside;
static dispatch_semaphore_t seen;
static void *holds_still(void *argument)
{
    char here;
    inside = &here;
    dispatch_semaphore_wait(seen, DISPATCH_TIME_FOREVER);
    return NULL;
}

static void add(void *context, size_t index) { atomic_fetch_add((atomic_int *)context, (int)index); }
static void signal_it(void *context) { dispatch_semaphore_signal(context); }

int main(void)
{
    pthread_t threads[8];
    void *results[8];
    pthread_key_create(&key, destroy);
    for (long k = 0; k < 8; ++k) pthread_create(&threads[k], NULL, work, (void *)k);
    for (int k = 0; k < 8; ++k) {
        pthread_join(threads[k], &results[k]);
    }
    for (int k = 0; k < 8; ++k) printf("%ld ", (long)results[k]);
    printf("\n%d %d %d mine %d %ld\n", counter, total, destroyed, mine, other);
    static pthread_once_t control = PTHREAD_ONCE_INIT;
    pthread_once(&control, once);
    pthread_once(&control, once);
    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    pthread_attr_setstacksize(&attributes, 1 << 20);
    pthread_create(&threads[0], &attributes, deep, NULL);
    void *result;
    pthread_join(threads[0], &result);
    printf("%ld %ld\n", (long)result, (long)deep(NULL));
    seen = dispatch_semaphore_create(0);
    pthread_create(&threads[0], NULL, holds_still, NULL);
    while (!inside) usleep(100);
    char *top = pthread_get_stackaddr_np(threads[0]), *bottom = top - pthread_get_stacksize_np(threads[0]);
    printf("%d %d\n", inside > bottom && inside < top, (int)((long)bottom & 4095));
    dispatch_semaphore_signal(seen);
    pthread_join(threads[0], NULL);
    atomic_int sum = 0;
    dispatch_apply_f(1000, dispatch_get_global_queue(0, 0), &sum, add);
    printf("%d\n", sum);
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    dispatch_async_f(dispatch_get_global_queue(0, 0), done, signal_it);
    printf("%ld\n", dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 5000000000LL)));
    return 0;
}
