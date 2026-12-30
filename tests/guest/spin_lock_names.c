/* The names Libc had for a spin lock before OSSpinLock, which it still exported in 10.6. */
#include <libkern/OSAtomic.h>
#include <pthread.h>
#include <stdio.h>

extern void old_lock(OSSpinLock *) __asm__("_spin_lock");
extern void old_unlock(OSSpinLock *) __asm__("_spin_unlock");
extern void inner_lock(OSSpinLock *) __asm__("__spin_lock");
extern int inner_try(OSSpinLock *) __asm__("__spin_lock_try");
extern void inner_unlock(OSSpinLock *) __asm__("__spin_unlock");

static OSSpinLock lock;
static int count;

static void *add(void *which)
{
    for (int k = 0; k < 20000; ++k) {
        if (which) old_lock(&lock);
        else inner_lock(&lock);
        ++count;
        if (which) old_unlock(&lock);
        else inner_unlock(&lock);
    }
    return NULL;
}

int main(void)
{
    printf("try a free lock %d, a held one %d\n", inner_try(&lock) != 0, inner_try(&lock) != 0);
    inner_unlock(&lock);
    old_lock(&lock);
    printf("OSSpinLockTry on it %d\n", OSSpinLockTry(&lock) != 0);
    old_unlock(&lock);
    pthread_t threads[4];
    for (long k = 0; k < 4; ++k) pthread_create(&threads[k], NULL, add, (void *)(k & 1));
    for (int k = 0; k < 4; ++k) pthread_join(threads[k], NULL);
    printf("counted %d, lock %d\n", count, (int)lock);
    return 0;
}
