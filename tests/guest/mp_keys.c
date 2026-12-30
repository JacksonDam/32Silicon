// sdk: 10.6
// A task storage index is a pthread key: a program can make it with one family of functions and use
// it with the other, as Duke Nukem Forever does. Expected output is the same program built natively for arm64.
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <CoreServices/CoreServices.h>
#include <pthread.h>
#include <stdio.h>

static pthread_key_t key;
static TaskStorageIndex slot, other;

static void ended(void *value) { printf("destructor %ld\n", (long)value); }

static OSStatus task(void *param)
{
    printf("task starts %ld %ld\n", (long)MPGetTaskStorageValue(key), (long)pthread_getspecific(slot));
    MPSetTaskStorageValue(key, (TaskStorageValue)param);
    MPSetTaskStorageValue(other, (TaskStorageValue)8);
    pthread_setspecific(slot, (void *)9);
    printf("task %ld %ld %ld\n", (long)MPGetTaskStorageValue(key), (long)MPGetTaskStorageValue(slot),
           (long)pthread_getspecific(other));
    return 0;
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("make %d", pthread_key_create(&key, ended));
    printf(" %d", (int)MPAllocateTaskStorageIndex(&slot));
    printf(" %d different %d\n", (int)MPAllocateTaskStorageIndex(&other), key != slot && slot != other && other != key);
    printf("set %d", (int)MPSetTaskStorageValue(key, (TaskStorageValue)1));
    printf(" %d", pthread_setspecific(slot, (void *)2));
    printf(" %d\n", (int)MPSetTaskStorageValue(other, (TaskStorageValue)3));
    printf("main %ld %ld\n", (long)MPGetTaskStorageValue(key), (long)pthread_getspecific(key));
    printf("main %ld %ld %ld\n", (long)MPGetTaskStorageValue(slot), (long)pthread_getspecific(slot),
           (long)pthread_getspecific(other));

    MPTaskID id;
    MPQueueID ended_queue;
    MPCreateQueue(&ended_queue);
    MPCreateTask(task, (void *)7, 0, ended_queue, NULL, NULL, 0, &id);
    void *p1, *p2, *p3;
    printf("task ended %d\n", (int)MPWaitOnQueue(ended_queue, &p1, &p2, &p3, 5 * durationSecond));
    printf("main still %ld %ld\n", (long)MPGetTaskStorageValue(key), (long)MPGetTaskStorageValue(slot));

    printf("free the pthread key %d", (int)MPDeallocateTaskStorageIndex(key));
    printf(" again %d\n", pthread_key_delete(key));
    printf("delete the index %d", pthread_key_delete(slot));
    printf(" again %d\n", (int)MPDeallocateTaskStorageIndex(slot));
    printf("after that set %d", (int)MPSetTaskStorageValue(slot, (TaskStorageValue)4));
    printf(" get %ld\n", (long)MPGetTaskStorageValue(slot));
    printf("never made %d %ld\n", (int)MPSetTaskStorageValue(100000, (TaskStorageValue)4), (long)MPGetTaskStorageValue(100000));
    printf("other %ld\n", (long)MPGetTaskStorageValue(other));
    return 0;
}
