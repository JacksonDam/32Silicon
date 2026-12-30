/* a program that writes into blocks it has freed keeps running, and is told when it asks whether the heap is whole */
#include <malloc/malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { COUNT = 200, MORE = 600 };

static int code(void) { return 1; }

static int distinct(char **blocks, int count, size_t size)
{
    int good = 0;
    for (int k = 0; k < count; ++k) memset(blocks[k], k, size);
    for (int k = 0; k < count; ++k) {
        int same = 1;
        for (size_t b = 0; b < size; ++b) same &= blocks[k][b] == (char)k;
        good += same && !((unsigned long)blocks[k] & 15);
    }
    return good == count;
}

int main(void)
{
    static char *held[COUNT], *more[MORE];
    static const size_t sizes[] = {16, 48, 400, 6000};
    void *volatile wrong[] = {(void *)code, (void *)"text", (void *)held, (void *)1, (void *)0xfffffff0ul, NULL};
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("whole %d\n", malloc_zone_check(NULL));
    for (unsigned s = 0; s < 4; ++s) {
        for (int k = 0; k < COUNT; ++k) held[k] = malloc(sizes[s]);
        for (int k = 0; k < COUNT; k += 2) free(held[k]);
        printf("%d bytes: whole %d", (int)sizes[s], malloc_zone_check(NULL));
        for (int k = 0; k < COUNT; k += 2)
            if (k % 6) *(void *volatile *)held[k] = wrong[(k / 2) % 6];
        printf(" after writing %d\n", malloc_zone_check(NULL));
        for (int k = 0; k < MORE; ++k) more[k] = malloc(sizes[s]);
        printf("distinct %d\n", distinct(more, MORE, sizes[s]));
        for (int k = 0; k < MORE; ++k) free(more[k]);
        for (int k = 1; k < COUNT; k += 2) free(held[k]);
        printf("whole %d\n", malloc_zone_check(NULL));
    }
    return 0;
}
