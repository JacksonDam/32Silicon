#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

/* The same loops run while the program has one thread and nothing to share, and again once a second thread or another
   process watches their stores: Intel's order must hold from the first shared access. */

enum { SLOTS = 256, ALONE = 8000, ROUNDS = 600000 };
struct line { volatile uint32_t v; uint32_t pad[31]; };
struct area { struct line data[SLOTS], ready[SLOTS], tail; };
static struct area mine __attribute__((aligned(16384)));

static __attribute__((noinline)) void writer(struct area *a, uint32_t from, uint32_t to, uint32_t room)
{
    for (uint32_t i = from; i <= to; ++i) {
        while (i - a->tail.v > room) {}
        a->data[i * 37 % SLOTS].v = i;
        a->ready[i % SLOTS].v = i;
    }
}

static __attribute__((noinline)) uint32_t reader(struct area *a, uint32_t from, uint32_t to)
{
    uint32_t bad = 0;
    for (uint32_t i = from; i <= to; ++i) {
        while (a->ready[i % SLOTS].v != i) {}
        if (a->data[i * 37 % SLOTS].v != i) ++bad;
        a->tail.v = i;
    }
    return bad;
}

static uint32_t alone(struct area *a)
{
    uint32_t bad = 0;
    for (uint32_t k = 0; k < ALONE; k += 200) {
        writer(a, k + 1, k + 200, SLOTS - 1);
        bad += reader(a, k + 1, k + 200);
    }
    return bad;
}

static void *read_all(void *p) { return (void *)(uintptr_t)reader(p, ALONE + 1, ALONE + ROUNDS); }
static void *write_all(void *p)
{
    writer(p, ALONE + 1, ALONE + ROUNDS, SLOTS - 1);
    return p;
}

int main(void)
{
    pthread_t thread;
    void *bad;
    setbuf(stdout, NULL);
    /* another process first, as a thread of this one would end the time with one thread for both */
    if (fork() == 0) {
        struct area *a = mmap(NULL, sizeof(*a), PROT_READ | PROT_WRITE, MAP_ANON | MAP_SHARED, -1, 0);
        printf("alone, before memory is shared: %u\n", alone(a));
        pid_t child = fork();
        if (child == 0) {
            write_all(a);
            _exit(0);
        }
        printf("two processes: %u\n", reader(a, ALONE + 1, ALONE + ROUNDS));
        waitpid(child, NULL, 0);
        _exit(0);
    }
    wait(NULL);
    printf("alone: %u\n", alone(&mine));
    pthread_create(&thread, NULL, write_all, &mine);
    printf("the first thread reads: %u\n", reader(&mine, ALONE + 1, ALONE + ROUNDS));
    pthread_join(thread, NULL);
    mine.tail.v = ALONE;
    memset(mine.ready, 0, sizeof(mine.ready));
    pthread_create(&thread, NULL, read_all, &mine);
    write_all(&mine);
    pthread_join(thread, &bad);
    printf("the first thread writes: %u\n", (uint32_t)(uintptr_t)bad);
    return 0;
}
