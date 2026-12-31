// environment: X64_JIT_ROOM=1 X64_JIT_AFTER=2
// More code than the translator has room for, made by the program, with threads that wait in the system or are called by it meanwhile.
#include <libkern/OSCacheControl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

enum { FUNCTIONS = 12000, SIZE = 160, STEPS = 12 };
static uint8_t *code;
static int ends[2], more[2];

static uint32_t number(unsigned k, unsigned step) { return (k * 2654435761u + step * 40503u) ^ (k >> 3); }

static void make(unsigned k)
{
    uint8_t *p = code + k * SIZE;
    *p++ = 0x89, *p++ = 0xf8; /* mov eax, edi */
    for (unsigned s = 0; s < STEPS; ++s) {
        uint32_t n = number(k, s);
        *p++ = s & 1 ? 0x35 : 0x05; /* xor, add eax, n */
        memcpy(p, &n, 4);
        p += 4;
        *p++ = 0xc1, *p++ = 0xc0, *p++ = (uint8_t)(n & 31); /* rol eax, n */
    }
    *p++ = 0xc3;
}

static uint32_t expected(unsigned k, uint32_t v)
{
    for (unsigned s = 0; s < STEPS; ++s) {
        uint32_t n = number(k, s);
        v = s & 1 ? v ^ n : v + n;
        if (n & 31) v = v << (n & 31) | v >> (32 - (n & 31));
    }
    return v;
}

static uint32_t call(unsigned k, uint32_t v) { return ((uint32_t (*)(uint32_t))(code + k % FUNCTIONS * SIZE))(v); }

static int wrong;
static __thread unsigned turn;

static int compare(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    ++turn;
    if (call(turn, x) != expected(turn % FUNCTIONS, x)) __atomic_add_fetch(&wrong, 1, __ATOMIC_RELAXED);
    return x < y ? -1 : x > y;
}

static void *sorts(void *at)
{
    uint64_t sum = 0;
    turn = (unsigned)(uintptr_t)at * 700;
    for (unsigned round = 0; round < 6; ++round) {
        uint32_t v[1500];
        for (unsigned k = 0; k < 1500; ++k) v[k] = number(k, round);
        qsort(v, 1500, 4, compare);
        for (unsigned k = 0; k < 1500; ++k) sum = sum * 31 + v[k];
    }
    return (void *)sum;
}

static __attribute__((noinline)) unsigned wait_for(int from)
{
    char c = 0;
    unsigned got = 0;
    while (read(from, &c, 1) == 1 && c != 'e') got += (unsigned char)c;
    return got;
}

static void *waits(void *at) { return (void *)(uintptr_t)(wait_for(ends[0]) * 3 + wait_for(more[0])); }

int main(void)
{
    code = mmap(NULL, FUNCTIONS * SIZE, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    for (unsigned k = 0; k < FUNCTIONS; ++k) make(k);
    mprotect(code, FUNCTIONS * SIZE, PROT_READ | PROT_EXEC);
    pipe(ends);
    pipe(more);
    pthread_t threads[4], waiting;
    pthread_create(&waiting, NULL, waits, NULL);
    for (uintptr_t k = 0; k < 4; ++k) pthread_create(&threads[k], NULL, sorts, (void *)k);
    for (unsigned round = 0; round < 10; ++round) {
        for (unsigned k = 0; k < FUNCTIONS; ++k) if (call(k, round) != expected(k, round)) __atomic_add_fetch(&wrong, 1, __ATOMIC_RELAXED);
        if (round % 3 == 0) write(ends[1], "x", 1);
    }
    write(ends[1], "e", 1);
    pid_t child = fork();
    if (!child) {
        for (unsigned round = 0; round < 6; ++round)
            for (unsigned k = 0; k < FUNCTIONS; ++k) if (call(k, round) != expected(k, round)) ++wrong;
        _exit(sorts((void *)9) == sorts((void *)9) && !wrong ? 7 : 8);
    }
    int status = 0;
    waitpid(child, &status, 0);
    printf("child %d\n", WEXITSTATUS(status));
    void *result;
    for (unsigned k = 0; k < 4; ++k) {
        pthread_join(threads[k], &result);
        printf("%llx\n", (unsigned long long)result);
    }
    write(more[1], "abce", 4);
    pthread_join(waiting, &result);
    printf("%lu wrong %d\n", (unsigned long)result, wrong);
    return 0;
}
