// More memory than 32 bits can count, touched here and there.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

int main(void)
{
    const size_t size = (size_t)9 << 30, step = (size_t)16 << 20;
    uint8_t *p = malloc(size);
    if (!p) return 1;
    for (size_t at = 0; at < size; at += step) *(uint64_t *)(p + at) = at * 0x9e3779b97f4a7c15 + 1;
    size_t right = 0, last = size - 8;
    for (size_t at = 0; at < size; at += step) right += *(uint64_t *)(p + at) == at * 0x9e3779b97f4a7c15 + 1;
    *(uint64_t *)(p + last) = 77;
    uint64_t *a = (uint64_t *)p, *b = (uint64_t *)(p + last);
    printf("%zu of %zu, %td, %llu\n", right, size / step, b - a, b[0]);
    memcpy(p + size - 4096, p, 64);
    printf("%d\n", memcmp(p + size - 4096, p, 64));
    free(p);
    p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    for (size_t k = 0; k < 9; ++k) p[(k << 30) + k] = (uint8_t)(k + 1);
    unsigned sum = 0;
    for (size_t k = 0; k < 9; ++k) sum += p[(k << 30) + k];
    printf("%u %d\n", sum, munmap(p, size));
    return 0;
}
