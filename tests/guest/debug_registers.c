// sdk: 10.6
// The debug registers of a thread, set and read back.
#include <mach/mach.h>
#include <mach/thread_status.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>

static void show(const char *what, thread_t thread)
{
    x86_debug_state32_t s;
    memset(&s, 0xaa, sizeof(s));
    mach_msg_type_number_t count = x86_DEBUG_STATE32_COUNT;
    kern_return_t r = thread_get_state(thread, x86_DEBUG_STATE32, (thread_state_t)&s, &count);
    printf("%s: %d, %u values: %x %x %x %x, %x %x, %x %x\n", what, r, count, s.__dr0, s.__dr1, s.__dr2, s.__dr3, s.__dr4,
           s.__dr5, s.__dr6, s.__dr7);
}

static kern_return_t set(thread_t thread, unsigned dr0, unsigned dr6, unsigned dr7)
{
    x86_debug_state32_t s = {dr0, 0x2000, 0x3000, 0x4000, 0x44, 0x55, dr6, dr7};
    return thread_set_state(thread, x86_DEBUG_STATE32, (thread_state_t)&s, x86_DEBUG_STATE32_COUNT);
}

static pthread_mutex_t gate = PTHREAD_MUTEX_INITIALIZER;
static void *wait(void *unused)
{
    pthread_mutex_lock(&gate);
    pthread_mutex_unlock(&gate);
    return unused;
}

int main(void)
{
    thread_t me = mach_thread_self();
    show("at first", me);
    printf("set %d\n", set(me, 0x1000, 0, 0));
    show("after", me);
    printf("status %d\n", set(me, 0x1004, 0x0f, 0));
    show("after", me);
    printf("fixed bits %d\n", set(me, 0x1000, 0, 0xd800));
    show("after", me);
    printf("length without a kind %d\n", set(me, 0x1000, 0, 0x000c0000));
    printf("a global one %d\n", set(me, 0x1000, 0, 2));
    show("after", me);

    x86_debug_state_t both;
    memset(&both, 0, sizeof(both));
    mach_msg_type_number_t count = x86_DEBUG_STATE_COUNT;
    kern_return_t r = thread_get_state(me, x86_DEBUG_STATE, (thread_state_t)&both, &count);
    printf("either kind %d: flavor %d count %d, %u values, dr0 %x dr7 %x\n", r, both.dsh.flavor, both.dsh.count, count,
           both.uds.ds32.__dr0, both.uds.ds32.__dr7);
    both.uds.ds32.__dr0 = 0x5678;
    printf("set either %d\n", thread_set_state(me, x86_DEBUG_STATE, (thread_state_t)&both, x86_DEBUG_STATE_COUNT));
    show("after", me);
    count = 3;
    printf("too small %d\n", thread_get_state(me, x86_DEBUG_STATE32, (thread_state_t)&both, &count));

    pthread_t other;
    pthread_mutex_lock(&gate);
    pthread_create(&other, NULL, wait, NULL);
    thread_t port = pthread_mach_thread_np(other);
    show("another thread", port);
    printf("set %d\n", set(port, 0x7000, 0, 0));
    show("another thread", port);
    show("this one", me);
    printf("clear %d\n", set(me, 0, 0, 0));
    pthread_mutex_unlock(&gate);
    pthread_join(other, NULL);
    printf("no thread %d\n", set(MACH_PORT_NULL, 0, 0, 0) != 0);
    return 0;
}
