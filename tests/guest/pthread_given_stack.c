#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

enum { SIZE = 256 * 1024 };
static char *low;
static volatile int handled;

static int inside(const void *p) { return (const char *)p >= low && (const char *)p < low + SIZE; }

static void handler(int s)
{
    int local = s;
    handled = inside(&local);
}

static int deep(int n)
{
    volatile char room[1024];
    memset((char *)room, n, sizeof(room));
    return n ? deep(n - 1) + (room[7] == (char)n) : inside((const char *)room);
}

static void *body(void *what)
{
    int local = 0;
    pthread_t me = pthread_self();
    printf("%s: on it %d, top %d, size %d", (char *)what, inside(&local), pthread_get_stackaddr_np(me) == low + SIZE, (int)pthread_get_stacksize_np(me));
    handled = 0;
    pthread_kill(me, SIGUSR1);
    while (!handled) usleep(1000);
    printf(", handler %d, deep %d\n", handled, deep(100));
    strcpy(low, "left behind");
    return &low[3];
}

int main(void)
{
    signal(SIGUSR1, handler);
    setbuf(stdout, NULL);
    for (int k = 0; k < 4; ++k) {
        low = mmap(NULL, SIZE, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
        pthread_attr_t a;
        pthread_attr_init(&a);
        if (k & 1) {
            pthread_attr_setstackaddr(&a, low + SIZE);
            pthread_attr_setstacksize(&a, SIZE);
        } else {
            pthread_attr_setstack(&a, low, SIZE);
        }
        pthread_t t;
        void *result = NULL;
        int r = pthread_create(&t, &a, body, k & 1 ? "address" : "stack");
        pthread_join(t, &result);
        printf("created %d, result %d, %s", r, result == &low[3], low);
        printf(", freed %d\n", munmap(low, SIZE));
        pthread_attr_destroy(&a);
    }
    return 0;
}
