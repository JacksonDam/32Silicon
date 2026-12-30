#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static volatile int stop;
static volatile int wrong[4];

static void *opens_and_closes(void *which)
{
    int k = (int)(long)which;
    char line[64];
    while (!stop) {
        FILE *f = fopen("/usr/share/dict/README", "r");
        if (!f || !fgets(line, sizeof(line), f) || line[0] != '#' || fclose(f)) ++wrong[k];
    }
    return NULL;
}

int main(void)
{
    pthread_t threads[4];
    for (long k = 0; k < 4; ++k) pthread_create(&threads[k], NULL, opens_and_closes, (void *)k);
    usleep(600000);
    stop = 1;
    for (int k = 0; k < 4; ++k) pthread_join(threads[k], NULL);
    printf("wrong: %d %d %d %d\n", wrong[0], wrong[1], wrong[2], wrong[3]);
    return 0;
}
