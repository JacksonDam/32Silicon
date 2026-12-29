// Large blocks that are freed, asked for again after a pause and then kept through another one.
#include <malloc/malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

enum { COUNT = 12 };

static void *(*volatile get)(size_t) = malloc;
static void *(*volatile clear)(size_t, size_t) = calloc;
static void (*volatile give)(void *) = free;

static size_t size_of(int k) { return 150000 + (size_t)k * 170001; }

static int holds(const unsigned char *p, int value, size_t n)
{
    for (size_t k = 0; k < n; ++k)
        if (p[k] != value) return 0;
    return 1;
}

int main(void)
{
    unsigned char *p[COUNT];
    int empty = 0, kept = 0, mapped = 0;
    for (int k = 0; k < COUNT; ++k) memset(p[k] = get(size_of(k)), 0xa0 + k, size_of(k));
    for (int k = 0; k < COUNT; k += 2) give(p[k]);
    unsigned char *over = mmap(NULL, 1 << 20, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    memset(over, 0x33, 1 << 20);
    usleep(2600000);
    for (int k = 0; k < COUNT; k += 2) {
        p[k] = clear(1, size_of(k));
        empty += holds(p[k], 0, size_of(k));
        memset(p[k], 0xa0 + k, size_of(k));
    }
    for (int k = 1; k < COUNT; k += 2) kept += holds(p[k], 0xa0 + k, size_of(k)), give(p[k]);
    usleep(2600000);
    for (int k = 0; k < COUNT; k += 2) kept += holds(p[k], 0xa0 + k, size_of(k)), give(p[k]);
    mapped = holds(over, 0x33, 1 << 20);
    printf("empty again %d, kept %d, mapped memory kept %d\n", empty, kept, mapped);
    return 0;
}
