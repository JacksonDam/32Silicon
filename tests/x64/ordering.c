#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* What Intel's memory order promises between threads, with plain loads and stores. */
#define LINE __attribute__((aligned(256)))
enum { ROUNDS = 200000 };
static volatile uint64_t x LINE, y LINE;
static volatile uint32_t narrow[2] LINE;
static uint8_t bytes[64] LINE;
static atomic_int start LINE, done LINE;
static uint64_t seen[2][2];

static struct { volatile uint64_t data[4]; volatile uint64_t number LINE; } slot LINE;

static void *producer(void *argument)
{
    for (uint64_t k = 1; k <= ROUNDS; ++k) {
        while (slot.number != 0) {}
        slot.data[0] = k;
        slot.data[1] = k * 3;
        *(volatile uint32_t *)&slot.data[2] = (uint32_t)k;
        __asm__ volatile("movq %0, %%xmm0\npunpcklqdq %%xmm0, %%xmm0\nmovups %%xmm0, 17(%1)" :: "r"(k), "r"(&slot.data[0]) : "xmm0", "memory");
        slot.number = k;
    }
    return NULL;
}

static uint64_t consumer(void)
{
    uint64_t wrong = 0, got;
    for (uint64_t k = 1; k <= ROUNDS; ++k) {
        while ((got = slot.number) == 0) {}
        uint64_t high;
        __asm__ volatile("movups 17(%1), %%xmm0\npsrldq $8, %%xmm0\nmovq %%xmm0, %0" : "=r"(high) : "r"(&slot.data[0]) : "xmm0");
        wrong += got != k || slot.data[0] != k || slot.data[1] != k * 3 || high != k;
        slot.number = 0;
    }
    return wrong;
}

static void *locked_adds(void *argument)
{
    uint8_t *at = argument;
    for (int k = 0; k < ROUNDS; ++k) {
        __asm__ volatile("lock incl %0\nlock addw $3, %1\nlock xaddq %%rax, %2" : "+m"(*(uint32_t *)at), "+m"(*(uint16_t *)(at + 8)), "+m"(*(uint64_t *)(at + 16)) :: "rax", "cc");
        __asm__ volatile("lock incl %0" : "+m"(*(uint32_t *)(at + 30)) :: "cc"); /* across 16 bytes */
    }
    return NULL;
}

static void *wide(void *argument)
{
    static _Atomic __int128 number LINE;
    for (int k = 0; k < ROUNDS / 4; ++k) {
        uint64_t *at = (uint64_t *)&number, a = 0, d = 0;
        unsigned char ok;
        do {
            uint64_t b = a + 1, c = d + 3;
            __asm__ volatile("lock cmpxchg16b %1\nsete %0" : "=q"(ok), "+m"(*(__int128 *)at), "+a"(a), "+d"(d) : "b"(b), "c"(c) : "cc");
        } while (!ok);
    }
    return argument ? (void *)*(uint64_t *)&number : (void *)((uint64_t *)&number)[1];
}

/* Store, then load the other's: both may miss each other, but not with a locked instruction or a fence between. */
static void *crossing(void *argument)
{
    for (int k = 1; k <= ROUNDS / 10; ++k) {
        while (start != k) {}
        uint64_t got, one = (uint64_t)k;
        if (k & 1) {
            __asm__ volatile("mov %1, %2\nmfence\nmov %3, %0" : "=r"(got) : "r"(one), "m"(y), "m"(x) : "memory");
        } else {
            __asm__ volatile("mov %1, %%rax\nxchg %%rax, %2\nmov %3, %0" : "=r"(got) : "r"(one), "m"(y), "m"(x) : "rax", "memory");
        }
        seen[1][0] = got;
        done = k;
    }
    return NULL;
}

/* the same with variables on the stack of one of them */
struct shared { volatile uint64_t data, more[40], number; };

static void *fills(void *argument)
{
    struct shared *s = argument;
    for (uint64_t k = 1; k <= ROUNDS; ++k) {
        while (s->number != 0) {}
        s->data = k;
        s->more[31] = k * 5;
        s->number = k;
    }
    return NULL;
}

static __attribute__((noinline)) uint64_t on_the_stack(void)
{
    struct shared s = {0};
    uint64_t wrong = 0, got;
    pthread_t thread;
    pthread_create(&thread, NULL, fills, &s);
    for (uint64_t k = 1; k <= ROUNDS; ++k) {
        while ((got = s.number) == 0) {}
        wrong += got != k || s.data != k || s.more[31] != k * 5;
        s.more[31] = s.data = 0;
        s.number = 0;
    }
    pthread_join(thread, NULL);
    return wrong;
}

int main(void)
{
    pthread_t a, b;
    void *first, *second;
    pthread_create(&a, NULL, producer, NULL);
    printf("messages: %llu wrong\n", consumer());
    pthread_join(a, NULL);

    pthread_create(&a, NULL, locked_adds, bytes);
    pthread_create(&b, NULL, locked_adds, bytes);
    pthread_join(a, NULL);
    pthread_join(b, NULL);
    uint32_t split;
    memcpy(&split, bytes + 30, 4);
    printf("locked: %u %u %u\n", *(uint32_t *)bytes, *(uint16_t *)(bytes + 8), split);

    pthread_create(&a, NULL, wide, NULL);
    pthread_create(&b, NULL, wide, NULL);
    pthread_join(a, &first);
    pthread_join(b, &second);
    first = wide((void *)1);
    second = wide(NULL);
    printf("16 bytes: %llu %llu\n", (uint64_t)first, (uint64_t)second);

    int both = 0;
    pthread_create(&a, NULL, crossing, NULL);
    for (int k = 1; k <= ROUNDS / 10; ++k) {
        uint64_t got;
        start = k;
        __asm__ volatile("mov %1, %2\nmfence\nmov %3, %0" : "=r"(got) : "r"((uint64_t)k), "m"(x), "m"(y) : "memory");
        while (done != k) {}
        both += got != (uint64_t)k && seen[1][0] != (uint64_t)k;
    }
    pthread_join(a, NULL);
    printf("crossing: %d\n", both);
    printf("on the stack: %llu wrong\n", on_the_stack());
    return 0;
}
