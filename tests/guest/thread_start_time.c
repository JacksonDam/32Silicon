// sdk: 10.6
// framework: CoreServices
// A thread or task gets the address of a local variable and computes without calling anything. Its starter goes on at once.
#include <CoreServices/CoreServices.h>
#include <pthread.h>
#include <stdio.h>
#include <unistd.h>

enum { ROUNDS = 40 };

struct part {
    volatile unsigned from, sum;
    volatile int go;
};

static volatile int ran;

static void compute(struct part *p)
{
    unsigned sum = p->from;
    while (!p->go) {}
    for (unsigned k = 0; k < 10; ++k) sum += k;
    p->sum = sum;
    __sync_fetch_and_add(&ran, 1);
}

static void *in_thread(void *part)
{
    compute(part);
    return NULL;
}

static OSStatus in_task(void *part)
{
    compute(part);
    return noErr;
}

int main(void)
{
    int right = 0;
    double begin = CFAbsoluteTimeGetCurrent();
    for (int k = 0; k < ROUNDS; ++k) {
        struct part p = {(unsigned)k, 0, 0};
        pthread_t t;
        pthread_create(&t, NULL, in_thread, &p);
        p.go = 1;
        pthread_join(t, NULL);
        right += p.sum == (unsigned)k + 45;
    }
    printf("threads: %d right, %s\n", right, CFAbsoluteTimeGetCurrent() - begin < 1.2 ? "at once" : "slowly");
    right = ran = 0;
    begin = CFAbsoluteTimeGetCurrent();
    for (int k = 0; k < ROUNDS; ++k) {
        struct part p = {(unsigned)k, 0, 0};
        MPTaskID task;
        MPCreateTask(in_task, &p, 0, kInvalidID, NULL, NULL, 0, &task);
        p.go = 1;
        while (ran <= k) usleep(100);
        right += p.sum == (unsigned)k + 45;
    }
    printf("tasks: %d right, %s\n", right, CFAbsoluteTimeGetCurrent() - begin < 1.2 ? "at once" : "slowly");
    return 0;
}
