/* S32_HEAP_CHECK finds the damage in one thread while the others go on asking for memory */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static volatile int stop;

static void *work(void *argument)
{
    while (!stop) {
        void *volatile block = malloc(64);
        free(block);
    }
    return argument;
}

static int child(void)
{
    pthread_t threads[8];
    char *volatile block = malloc(48), *volatile after = malloc(48);
    for (int k = 0; k < 8; ++k) pthread_create(&threads[k], NULL, work, NULL);
    usleep(3000);
    memset(block, 0x41, 70);
    usleep(10000);
    stop = 1;
    for (int k = 0; k < 8; ++k) pthread_join(threads[k], NULL);
    return after != NULL;
}

int main(void)
{
    int good = 0;
    for (int k = 0; k < 60; ++k) {
        pid_t pid = fork();
        if (!pid) _exit(child() ? 5 : 6);
        int status = 0;
        waitpid(pid, &status, 0);
        if (WIFEXITED(status) && WEXITSTATUS(status) == 5) ++good;
        else printf("status %x\n", status);
    }
    printf("%d of 60\n", good);
    return 0;
}
