// While one thread ends the program, its exit handlers destroy what another thread still uses. The program ends with its
// status all the same, also when the handlers wait for the other thread.
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

enum { CALL, WRITE, ABORT, SYSTEM, WAITED, CASES };
static const char *const names[CASES] = {"call", "write", "abort", "in a system function", "waited for"};
static int which;
static volatile int calls;
static pthread_t user;

static void count(void) { ++calls; }
static void (*volatile function)(void) = count;
static char *place;
static volatile int gone;

static void use(void)
{
    switch (which) {
    case WRITE: *(volatile char *)place = 't'; break;
    case ABORT:
        if (gone) abort();
        break;
    case SYSTEM: memset(place, 't', 4); break;
    default: function();
    }
    ++calls;
}

static void *uses(void *unused)
{
    for (;;) use();
    return unused;
}

static void *ends(void *unused)
{
    usleep(20000);
    exit(7);
    return unused;
}

static void destroy(void)
{
    gone = 1;
    munmap(place, 0x10000);
    function = NULL;
    usleep(200000);
    if (which == WAITED) pthread_join(user, NULL);
}

static void child(int other)
{
    pthread_t t;
    place = mmap(NULL, 0x10000, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    atexit(destroy);
    user = pthread_self();
    if (other) {
        pthread_create(&t, NULL, ends, NULL);
        uses(NULL);
    }
    pthread_create(&user, NULL, uses, NULL);
    while (!calls) usleep(1000);
    exit(7);
}

int main(void)
{
    for (which = 0; which < CASES; ++which) {
        for (int other = 0; other < (which == WAITED ? 1 : 2); ++other) {
            int status = 0;
            fflush(stdout);
            pid_t pid = fork();
            if (!pid) child(other);
            waitpid(pid, &status, 0);
            printf("%s, %s ends it: ", names[which], other ? "another thread" : "the main thread");
            if (WIFSIGNALED(status)) printf("signal %d\n", WTERMSIG(status));
            else printf("exit %d\n", WEXITSTATUS(status));
        }
    }
    return 0;
}
