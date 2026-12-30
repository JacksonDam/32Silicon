/* When the main thread leaves with pthread_exit, the process goes on until its last thread ends, and then exits with 0. */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

static void handler(void) { printf("exit handler\n"); }

static void *inner(void *name)
{
    usleep(150000);
    printf("%s ends last\n", (const char *)name);
    return NULL;
}

static void *worker(void *name)
{
    pthread_t thread;
    usleep(100000);
    printf("%s runs on\n", (const char *)name);
    pthread_create(&thread, NULL, inner, "inner thread");
    pthread_detach(thread);
    return NULL;
}

static void run(int threads)
{
    fflush(stdout);
    pid_t child = fork();
    if (!child) {
        pthread_t thread;
        atexit(handler);
        for (int k = 0; k < threads; ++k) pthread_create(&thread, NULL, worker, "worker");
        pthread_exit((void *)5);
    }
    int status = -1;
    waitpid(child, &status, 0);
    printf("%d threads: exited %d, status %d\n", threads, WIFEXITED(status), WEXITSTATUS(status));
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    run(0);
    run(1);
    return 0;
}
