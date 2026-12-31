// sdk: 10.6
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/time.h>
#include <unistd.h>

/* Signals close together come to threads that map memory, change protections, lock and wait, and their handler runs on
   the signal stack and maps memory as well, which are plain system calls. */
enum { THREADS = 4, SIZE = 65536 };
static volatile int stop, maps, others, wrong;
static volatile unsigned hits[THREADS];
static pthread_t threads[THREADS];
static pthread_key_t key;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
static int nothing[2];

static void on_signal(int sig)
{
    int saved = errno, n = (int)(long)pthread_getspecific(key) - 1;
    if (n < 0 || !pthread_equal(pthread_self(), threads[n])) {
        ++others;
        return;
    }
    ++hits[n];
    if (maps) {
        char *p = mmap(NULL, 16384, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
        if (p == MAP_FAILED || p[0] || p[16383]) ++wrong;
        else p[1] = 2;
        munmap(p, 16384);
    }
    errno = saved;
}

static void memory(void)
{
    char *p = mmap(NULL, SIZE, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    if (p == MAP_FAILED || p[5]) {
        ++wrong;
        return;
    }
    p[5] = 1;
    if (mprotect(p, 16384, PROT_READ) || p[5] != 1 || munmap(p, SIZE)) ++wrong;
}

static void waiting(int n)
{
    struct pollfd p = {nothing[0], POLLIN, 0};
    if (n & 1) {
        int r = poll(&p, 1, 1);
        if (r > 0 || (r < 0 && errno != EINTR)) ++wrong;
        return;
    }
    struct timeval now;
    gettimeofday(&now, NULL);
    struct timespec until = {now.tv_sec, now.tv_usec * 1000 + 1000000};
    if (until.tv_nsec >= 1000000000) {
        until.tv_nsec -= 1000000000;
        ++until.tv_sec;
    }
    pthread_mutex_lock(&lock);
    int r = pthread_cond_timedwait(&cond, &lock, &until);
    if (r && r != ETIMEDOUT) ++wrong;
    pthread_mutex_unlock(&lock);
}

static void *work(void *argument)
{
    int n = (int)(long)argument;
    stack_t s = {malloc(SIZE), SIZE, 0};
    sigaltstack(&s, NULL);
    pthread_setspecific(key, (void *)(long)(n + 1));
    for (unsigned k = 0; !stop; ++k) {
        if (k % 64) memory();
        else waiting(n);
    }
    s.ss_flags = SS_DISABLE;
    sigaltstack(&s, NULL);
    return NULL;
}

static void round_of(const char *name)
{
    stop = others = wrong = 0;
    memset((void *)hits, 0, sizeof(hits));
    for (int n = 0; n < THREADS; ++n) pthread_create(&threads[n], NULL, work, (void *)(long)n);
    usleep(50000);
    for (int k = 0; k < 2500; ++k) {
        for (int n = 0; n < THREADS; ++n) pthread_kill(threads[n], SIGUSR1);
        usleep(300);
    }
    int arrived = 0;
    for (int n = 0; n < THREADS; ++n) {
        unsigned before = hits[n];
        pthread_kill(threads[n], SIGUSR1);
        for (int k = 0; k < 5000 && hits[n] == before; ++k) usleep(1000);
        arrived += hits[n] > 20;
    }
    stop = 1;
    for (int n = 0; n < THREADS; ++n) pthread_join(threads[n], NULL);
    printf("%s: arrived in %d threads, %d elsewhere, %d wrong\n", name, arrived, others, wrong);
}

int main(void)
{
    struct sigaction act;
    memset(&act, 0, sizeof(act));
    act.sa_handler = on_signal;
    act.sa_flags = SA_ONSTACK | SA_RESTART;
    sigaction(SIGUSR1, &act, NULL);
    pthread_key_create(&key, NULL);
    pipe(nothing);
    round_of("counted");
    maps = 1;
    round_of("mapped");
    return 0;
}
