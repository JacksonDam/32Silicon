#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>

typedef uint64_t function(uint64_t, uint64_t);
static uint8_t *page;

static uint8_t *put(uint8_t *at, const void *code, size_t n) { return (uint8_t *)memcpy(at, code, n) + n; }

/* mov eax, value; ret */
static void constant(uint8_t *at, uint32_t value)
{
    *at++ = 0xb8;
    at = put(at, &value, 4);
    *at = 0xc3;
}

static void rewritten(void)
{
    uint64_t sum = 0;
    for (uint32_t k = 0; k < 5000; ++k) {
        constant(page, k);
        sum = sum * 3 + ((function *)page)(0, 0);
    }
    printf("rewritten %llx\n", sum);
}

static void many_places(void)
{
    uint64_t sum = 0;
    for (int round = 0; round < 3; ++round) {
        for (uint32_t k = 0; k < 4000; ++k) constant(page + 16 * k, k * 7 + round);
        for (uint32_t k = 0; k < 4000; ++k) sum = sum * 3 + ((function *)(page + 16 * k))(0, 0);
    }
    printf("many places %llx\n", sum);
}

/* An instruction changes the one behind it. */
static void ahead(void)
{
    static const uint8_t code[] = {0xc7, 0x05, 1, 0, 0, 0, 1, 2, 3, 4,  /* movl $0x04030201, 1(%rip) */
                                   0xb8, 9, 9, 9, 9,                    /* mov $0x09090909, %eax */
                                   0xc3};
    uint64_t sum = 0;
    for (int k = 0; k < 60; ++k) {
        memcpy(page + 100, code, sizeof(code));
        page[106 + k % 4] = (uint8_t)k;
        sum = sum * 3 + ((function *)(page + 100))(0, 0);
    }
    printf("ahead %llx\n", sum);
}

/* A loop counts in its immediate. */
static void counter(void)
{
    static const uint8_t code[] = {0x31, 0xc0,                         /* xor %eax, %eax */
                                   0x81, 0xc0, 1, 0, 0, 0,             /* add $1, %eax */
                                   0x83, 0x05, 0xf5, 0xff, 0xff, 0xff, 2,  /* addl $2, the immediate */
                                   0xff, 0xcf,                         /* dec %edi */
                                   0x75, 0xef,                         /* jne */
                                   0xc3};
    memcpy(page + 200, code, sizeof(code));
    printf("counter %llu\n", ((function *)(page + 200))(1000, 0));
    printf("counter %llu\n", ((function *)(page + 200))(1000, 0));
}

/* A call site is pointed at another function, as lazy binding and compilers at run time do. */
static void call_site(void)
{
    uint8_t *caller = page + 0x1000, *p = caller;
    int32_t where;
    constant(page + 0x2000, 111);
    constant(page + 0x2100, 222);
    p = put(p, "\x48\x83\xec\x08\xe8\0\0\0\0\x48\x83\xc4\x08\xc3", 14);
    for (int k = 0; k < 6; ++k) {
        where = (int32_t)((k & 1 ? 0x2100 : 0x2000) - 0x1009);
        memcpy(caller + 5, &where, 4);
        printf("call site %llu\n", ((function *)caller)(0, 0));
    }
}

static atomic_int stage;

static void *other_thread(void *argument)
{
    uint64_t sum = 0;
    for (int k = 1; k < 400; k += 2) {
        while (stage != k) {}
        sum = sum * 3 + ((function *)(page + 0x3000))(0, 0);
        stage = k + 1;
    }
    return (void *)sum;
}

static void between_threads(void)
{
    pthread_t thread;
    void *sum;
    pthread_create(&thread, NULL, other_thread, NULL);
    for (int k = 0; k < 400; k += 2) {
        while (stage != k) {}
        constant(page + 0x3000, k * 5);
        stage = k + 1;
    }
    pthread_join(thread, &sum);
    printf("between threads %llx\n", (uint64_t)sum);
}

/* Written while it is not executable, then the other way round. */
static void protected(void)
{
    uint8_t *at = mmap(NULL, 32768, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    for (uint32_t k = 0; k < 20; ++k) {
        mprotect(at, 32768, PROT_READ | PROT_WRITE);
        constant(at + 8 * (k & 3), 1000 + k);
        mprotect(at, 32768, PROT_READ | PROT_EXEC);
        printf("%llu ", ((function *)(at + 8 * (k & 3)))(0, 0));
    }
    munmap(at, 32768);
    uint8_t *again = mmap(at, 32768, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_FIXED | MAP_ANON | MAP_PRIVATE, -1, 0);
    constant(again, 77);
    printf("%llu\n", ((function *)again)(0, 0));
}

/* Code longer than a few words, of which one byte changes. */
static void every_byte(void)
{
    uint8_t *at = page + 0x5000, *p;
    for (unsigned length = 1; length < 70; ++length) {
        uint64_t sum = 0, right = 0;
        p = put(at, "\x31\xc0", 2);
        for (unsigned k = 0; k < length; ++k) p = put(p, "\x83\xc0\x01", 3); /* add $1, %eax */
        *p = 0xc3;
        for (unsigned k = 0; k < 20; ++k) sum += ((function *)at)(0, 0);
        for (unsigned k = 0; k < length; ++k) {
            at[2 + 3 * k + 2] = 3;
            for (unsigned n = 0; n < 14; ++n) sum += ((function *)at)(0, 0);
            right += 14 * (length + 2 * k + 2);
        }
        if (sum != right + 20 * length) printf("length %u: %llu, not %llu\n", length, sum, right + 20 * length);
    }
    printf("every byte\n");
}

int main(void)
{
    page = mmap(NULL, 65536, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_ANON | MAP_PRIVATE, -1, 0);
    rewritten();
    many_places();
    ahead();
    counter();
    call_site();
    between_threads();
    protected();
    every_byte();
    return 0;
}
