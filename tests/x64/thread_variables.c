// library: thread_part.c
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

/* Variables of each thread, near and in a library, from code that is translated before a thread has any. */

extern _Thread_local long in_library;
extern _Thread_local char library_text[40];
long library_adds(long by);
long *library_place(void);

static _Thread_local int counted = 5;
static _Thread_local double numbers[600];
static _Thread_local struct { char c; short s; long l; } mixed = {1, 2, 3};
static pthread_key_t late;
static long ended;

static __attribute__((noinline)) long work(int n)
{
    long sum = 0;
    for (int k = 0; k < n; ++k) {
        counted += k & 3;
        numbers[k % 600] += k;
        mixed.s += 1;
        in_library += 2;
        library_text[k % 39] ^= 1;
        sum += library_adds(1) + mixed.l;
    }
    return sum;
}

static __attribute__((noinline)) int flags_stay(int a, int b)
{
    int less = a < b;
    int *p = &counted;
    return less ? *p : -*p;
}

static void ends(void *value)
{
    in_library += 1; /* the variables may be gone, and are made again */
    __sync_fetch_and_add(&ended, mixed.c + in_library);
}

static void *thread(void *argument)
{
    int n = (int)(intptr_t)argument;
    long sum = work(n);
    pthread_setspecific(late, argument);
    char *text;
    double all = 0;
    for (int k = 0; k < 600; ++k) all += numbers[k];
    asprintf(&text, "%d: %ld %d %.0f %d %ld %d %d %d", n, sum, counted, all, mixed.s, in_library, library_text[0], flags_stay(n, 50), library_place() == &in_library);
    return text;
}

int main(void)
{
    pthread_key_create(&late, ends);
    printf("%s\n", (char *)thread((void *)10));
    printf("%s\n", (char *)thread((void *)100000));
    for (int round = 0; round < 3; ++round) {
        pthread_t t[4];
        for (int k = 0; k < 4; ++k) pthread_create(&t[k], NULL, thread, (void *)(intptr_t)(1 + round * 7 + k * 20000));
        for (int k = 0; k < 4; ++k) {
            void *text;
            pthread_join(t[k], &text);
            printf("%s\n", (char *)text);
        }
    }
    printf("%ld %d %ld\n", in_library, counted, ended);
    return 0;
}
