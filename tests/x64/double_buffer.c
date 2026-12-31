// link: -fno-inline
// expected: file
// A buffer for sound as many programs have it: its memory is there twice in a row, and its length is in pages of 4 KB.
#include <mach/mach.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { char *memory; int32_t length, tail, head; volatile int32_t filled; } TPCircularBuffer;

int TPCircularBufferInit(TPCircularBuffer *b, int32_t length)
{
    char note[64];
    b->length = (length + 0xfff) & ~0xfff;
    snprintf(note, sizeof(note), "%d", b->length);
    for (int tries = 3; tries && note[0]; --tries) {
        vm_address_t at = 0;
        if (vm_allocate(mach_task_self(), &at, (vm_size_t)b->length * 2, VM_FLAGS_ANYWHERE)) continue;
        if (vm_deallocate(mach_task_self(), at + b->length, b->length)) continue;
        vm_address_t second = at + b->length;
        vm_prot_t now, most;
        kern_return_t e = vm_remap(mach_task_self(), &second, b->length, 0, 0, mach_task_self(), at, 0, &now, &most, VM_INHERIT_DEFAULT);
        if (!e && second == at + b->length) {
            b->memory = (char *)at;
            b->head = b->tail = b->filled = 0;
            return 1;
        }
        vm_deallocate(mach_task_self(), at, b->length);
    }
    return 0;
}

static int put(TPCircularBuffer *b, const void *from, int32_t n)
{
    if (b->length - b->filled < n) return 0;
    memcpy(b->memory + b->head, from, n);
    b->head = (b->head + n) % b->length;
    __sync_fetch_and_add(&b->filled, n);
    return 1;
}

static TPCircularBuffer buffer;
enum { ALL = 3000000 };

static void *writer(void *none)
{
    unsigned char part[1021];
    for (int at = 0; at < ALL;) {
        int n = ALL - at < (int)sizeof(part) ? ALL - at : (int)sizeof(part);
        for (int k = 0; k < n; ++k) part[k] = (unsigned char)((at + k) * 7 + (at + k >> 8));
        while (!put(&buffer, part, n)) sched_yield();
        at += n;
    }
    return NULL;
}

int main(void)
{
    static const int32_t lengths[] = {1411200, 1, 4096, 4097, 16384, 20000, 100000};
    for (int k = 0; k < 7; ++k) {
        TPCircularBuffer b = {0};
        int made = TPCircularBufferInit(&b, lengths[k]);
        if (made) memcpy(b.memory + b.length - 3, "mirror", 6);
        printf("%d: made %d, long enough %d, %.3s %.3s\n", lengths[k], made, b.length >= lengths[k], made ? b.memory : "", made ? b.memory + b.length - 3 : "");
    }
    pthread_t t;
    int wrong = 0;
    if (!TPCircularBufferInit(&buffer, 10000)) return 1;
    pthread_create(&t, NULL, writer, NULL);
    for (int at = 0; at < ALL;) {
        int n = buffer.filled;
        if (!n) sched_yield();
        const unsigned char *p = (const unsigned char *)buffer.memory + buffer.tail;
        for (int k = 0; k < n; ++k) wrong += p[k] != (unsigned char)((at + k) * 7 + (at + k >> 8));
        buffer.tail = (buffer.tail + n) % buffer.length;
        __sync_fetch_and_sub(&buffer.filled, n);
        at += n;
    }
    pthread_join(t, NULL);
    printf("wrong %d\n", wrong);
    return 0;
}
