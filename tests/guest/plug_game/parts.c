#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static volatile int count = 10;
static void *kept;
static pthread_key_t key;

__attribute__((constructor)) static void start(void) { ++count; }

__attribute__((destructor)) static void end(void)
{
    printf("  parts end at %d, holding %s\n", count, kept ? (const char *)kept : "nothing");
    free(kept);
}

static void leave(void) { printf("  parts leave at %d\n", count++); }

int parts_next(void) { return ++count; }

int parts_at_exit(void) { return atexit(leave); }

char *parts_give(void) { return strcpy(malloc(5000), "from the library"); }

int parts_keep(char *text)
{
    kept = text;
    return 0;
}

int parts_key(void)
{
    if (!key) pthread_key_create(&key, NULL);
    void *before = pthread_getspecific(key);
    pthread_setspecific(key, &count);
    int same = before == &count;
    pthread_key_delete(key);
    key = 0;
    return same;
}
