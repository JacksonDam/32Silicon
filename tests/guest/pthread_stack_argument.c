// A thread gets the address of a local variable of the function that starts it, which returns without waiting for it.
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

struct worker {
    unsigned magic;
    pthread_t thread;
    pthread_mutex_t lock;
    pthread_cond_t ready;
    int go, seen;
};

static volatile int wrong, ran;
static pthread_key_t key;

static void *first(void *argument)
{
    struct worker *w = *(struct worker *volatile *)argument;
    pthread_setspecific(key, w);
    if ((unsigned long)w < 0x1000 || w->magic != 0x574f524b) {
        __sync_fetch_and_add(&wrong, 1);
        return NULL;
    }
    pthread_mutex_lock(&w->lock);
    while (!w->go) pthread_cond_wait(&w->ready, &w->lock);
    w->seen = 1;
    pthread_mutex_unlock(&w->lock);
    __sync_fetch_and_add(&ran, 1);
    return NULL;
}

/* no function is called before the argument is read, and the thread stays busy after that */
static void *second(void *argument)
{
    unsigned value = *(volatile unsigned *)argument;
    if (value != 0x574f524b) __sync_fetch_and_add(&wrong, 1);
    __sync_fetch_and_add(&ran, 1);
    for (volatile int k = 0; k < 2000; ++k) {}
    return NULL;
}

static __attribute__((noinline)) void start_first(struct worker *worker)
{
    struct worker *volatile local = worker;
    pthread_attr_t attributes;
    struct sched_param parameters = {0};
    pthread_attr_init(&attributes);
    pthread_attr_setstacksize(&attributes, 0x40000);
    pthread_create(&worker->thread, &attributes, first, (void *)&local);
    pthread_attr_destroy(&attributes);
    parameters.sched_priority = (sched_get_priority_min(SCHED_OTHER) + sched_get_priority_max(SCHED_OTHER)) / 2;
    pthread_setschedparam(worker->thread, SCHED_OTHER, &parameters);
}

static __attribute__((noinline)) pthread_t start_second(void)
{
    volatile unsigned local = 0x574f524b;
    pthread_t thread;
    pthread_create(&thread, NULL, second, (void *)&local);
    return thread;
}

static __attribute__((noinline)) void use_stack(void)
{
    volatile char filled[600];
    for (unsigned k = 0; k < sizeof(filled); ++k) filled[k] = 0xaa;
}

int main(void)
{
    enum { ROUNDS = 200 };
    static struct worker workers[ROUNDS];
    pthread_key_create(&key, NULL);
    for (int k = 0; k < ROUNDS; ++k) {
        struct worker *w = &workers[k];
        w->magic = 0x574f524b;
        pthread_mutex_init(&w->lock, NULL);
        pthread_cond_init(&w->ready, NULL);
        start_first(w);
        use_stack();
        pthread_mutex_lock(&w->lock);
        w->go = 1;
        pthread_cond_signal(&w->ready);
        pthread_mutex_unlock(&w->lock);
        pthread_join(w->thread, NULL);
    }
    printf("object on the heap: %d ran, %d read something else\n", ran, wrong);
    ran = wrong = 0;
    for (int k = 0; k < ROUNDS; ++k) {
        pthread_t thread = start_second();
        use_stack();
        pthread_join(thread, NULL);
    }
    printf("value on the stack: %d ran, %d read something else\n", ran, wrong);
    return 0;
}
