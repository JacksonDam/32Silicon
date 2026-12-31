#ifndef S32_FORK_LOCKS_H
#define S32_FORK_LOCKS_H

#include <pthread.h>

struct gthread;

/* A lock that a child of fork may need. The fork waits until no other thread has it, and the child gets it free. */
void s32_fork_lock(pthread_mutex_t *lock, int recursive);
/* While a thread has such a lock or waits for it, no handler of the program runs in the middle of a host function there. */
void s32_lock(pthread_mutex_t *lock);
void s32_unlock(pthread_mutex_t *lock);
/* The same for a lock under which the program's code runs. A fork does not wait for that code. */
void s32_lock_for_program(pthread_mutex_t *lock);
void s32_fork_forget(const struct gthread *t);

#endif
