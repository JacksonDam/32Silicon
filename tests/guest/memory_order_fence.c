// sdk: 10.6
#include <pthread.h>
#include <stdio.h>
#include <string.h>

/* Two threads each write a cell, fence, and read the other's cell. One of them has to see the other's write: sleepers
   and wakers that count on it lose a wakeup otherwise. */
enum { ROUNDS = 200000 };

struct cell { volatile unsigned v; char pad[124]; };
static struct cell cells[2][64] __attribute__((aligned(128))), at[2] __attribute__((aligned(128)));
static unsigned seen[2][ROUNDS + 1];

#define FENCED(name, code) \
    static unsigned name(volatile unsigned *mine, volatile unsigned *other, unsigned v) \
    { \
        unsigned r; \
        __asm__ volatile(code "; movl (%2), %0" : "=&r"(r), "+r"(v) : "r"(other), "r"(mine) : "memory", "cc", "eax"); \
        return r; \
    }

FENCED(nothing, "movl %1, (%3)")
FENCED(mfence, "movl %1, (%3); mfence")
FENCED(stack, "movl %1, (%3); lock orl $0, (%%esp)")
FENCED(below, "movl %1, (%3); lock addl $0, -4(%%esp)")
FENCED(xchg, "xchgl %1, (%3)")
FENCED(xadd, "lock xaddl %1, (%3)")
FENCED(add, "lock addl %1, (%3)")
FENCED(cmpxchg, "xorl %%eax, %%eax; lock cmpxchgl %1, (%3)")
FENCED(failed, "movl %1, (%3); xorl %%eax, %%eax; lock cmpxchgl %1, (%3)")

static unsigned (*now)(volatile unsigned *, volatile unsigned *, unsigned);

static void *side(void *which)
{
    int me = which != NULL;
    for (unsigned k = 1; k <= ROUNDS; ++k) {
        cells[me][(k + 32) & 63].v = 0;
        at[me].v = k;
        while (at[!me].v < k) {}
        seen[me][k] = now(&cells[me][k & 63].v, &cells[!me][k & 63].v, k);
    }
    return NULL;
}

static void run(const char *name, unsigned (*body)(volatile unsigned *, volatile unsigned *, unsigned))
{
    memset(cells, 0, sizeof(cells));
    at[0].v = at[1].v = 0;
    now = body;
    pthread_t t;
    pthread_create(&t, NULL, side, &t);
    side(NULL);
    pthread_join(t, NULL);
    unsigned missed = 0;
    for (unsigned k = 1; k <= ROUNDS; ++k) missed += !seen[0][k] && !seen[1][k];
    printf("%s: %u missed\n", name, missed);
}

int main(int argc, char **argv)
{
    if (argc > 1) run("no fence", nothing);
    run("mfence", mfence);
    run("lock or, stack", stack);
    run("lock add, below the stack", below);
    run("xchg", xchg);
    run("lock xadd", xadd);
    run("lock add", add);
    run("lock cmpxchg", cmpxchg);
    run("lock cmpxchg that fails", failed);
    return 0;
}
