#include <mach/mach.h>
#include <pthread.h>
#include <stdio.h>
#include <unistd.h>

static volatile int ran;

static void *body(void *argument)
{
    ran = 1;
    return (void *)42;
}

static int suspended(pthread_t t)
{
    thread_basic_info_data_t info;
    mach_msg_type_number_t count = THREAD_BASIC_INFO_COUNT;
    return thread_info(pthread_mach_thread_np(t), THREAD_BASIC_INFO, (thread_info_t)&info, &count) ? -1 : info.suspend_count;
}

/* as games ported with a Windows layer do: they resume a thread for as long as it says it is suspended */
static void many(void)
{
    pthread_t threads[100];
    int right = 0;
    for (int k = 0; k < 100; ++k) right += !pthread_create_suspended_np(&threads[k], NULL, body, NULL) && suspended(threads[k]) == 1;
    printf("suspended once: %d\n", right);
    right = 0;
    for (int k = 0; k < 100; ++k) {
        void *value = NULL;
        while (suspended(threads[k]) > 0) thread_resume(pthread_mach_thread_np(threads[k]));
        right += !pthread_join(threads[k], &value) && (long)value == 42;
    }
    printf("ran: %d\n", right);
}

int main(void)
{
    pthread_t t;
    printf("create suspended: %d\n", pthread_create_suspended_np(&t, NULL, body, NULL));
    usleep(30000);
    printf("ran before resume: %d\n", ran);
    printf("count %d, suspend: %d", suspended(t), thread_suspend(pthread_mach_thread_np(t)));
    printf(", count %d, resume: %d", suspended(t), thread_resume(pthread_mach_thread_np(t)));
    usleep(30000);
    printf(", count %d, ran %d\n", suspended(t), ran);
    printf("resume: %d\n", thread_resume(pthread_mach_thread_np(t)));
    void *value = NULL;
    printf("join: %d, value %ld, ran %d\n", pthread_join(t, &value), (long)value, ran);
    many();
    return 0;
}
