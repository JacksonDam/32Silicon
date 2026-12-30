// sdk: 10.6
#include <fcntl.h>
#include <mach/mach.h>
#include <pthread.h>
#include <semaphore.h>
#include <servers/bootstrap.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

/* The server of a Windows layer ends threads of the programs it serves. An ended thread does nothing more: above all it
   takes no lock that others share with it, as its program may be killed next and the lock would be gone with it. */
struct hello {
    mach_msg_header_t header;
    mach_msg_body_t body;
    mach_msg_port_descriptor_t ports[3];
};

struct received {
    struct hello hello;
    mach_msg_trailer_t trailer;
};

static char name[64], lock_name[32];
static sem_t *lock;
static volatile unsigned *turns;
static volatile mach_port_t counter, waiter;

static void *counts(void *unused)
{
    counter = mach_thread_self();
    for (;;) ++turns[0];
    return NULL;
}

static void *waits(void *unused)
{
    waiter = mach_thread_self();
    while (sem_wait(lock)) {}
    ++turns[1];
    for (;;) sleep(1);
    return NULL;
}

static int child(int in)
{
    mach_port_t server = MACH_PORT_NULL;
    for (int k = 0; k < 500 && bootstrap_look_up(bootstrap_port, name, &server); ++k) usleep(10000);
    pthread_t t;
    pthread_create(&t, NULL, counts, NULL);
    pthread_create(&t, NULL, waits, NULL);
    while (!counter || !waiter || !turns[0]) usleep(1000);
    usleep(50000);
    struct hello m;
    memset(&m, 0, sizeof(m));
    m.header.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0) | MACH_MSGH_BITS_COMPLEX;
    m.header.msgh_size = sizeof(m);
    m.header.msgh_remote_port = server;
    m.body.msgh_descriptor_count = 3;
    const mach_port_t ports[3] = {mach_task_self(), counter, waiter};
    for (int k = 0; k < 3; ++k) {
        m.ports[k].name = ports[k];
        m.ports[k].disposition = MACH_MSG_TYPE_COPY_SEND;
        m.ports[k].type = MACH_MSG_PORT_DESCRIPTOR;
    }
    if (mach_msg_send(&m.header)) return 1;
    char byte;
    return read(in, &byte, 1) == 1 ? 5 : 2;
}

int main(void)
{
    mach_port_t port;
    snprintf(name, sizeof(name), "s32.other-task-threads.%d", getpid());
    snprintf(lock_name, sizeof(lock_name), "/s32tt%d", getpid());
    lock = sem_open(lock_name, O_CREAT | O_EXCL, 0600, 0);
    sem_unlink(lock_name);
    FILE *shared = tmpfile();
    ftruncate(fileno(shared), 4096);
    turns = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fileno(shared), 0);
    mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port);
    mach_port_insert_right(mach_task_self(), port, port, MACH_MSG_TYPE_MAKE_SEND);
    printf("registered: %d\n", bootstrap_register(bootstrap_port, name, port));
    fflush(stdout);
    int fds[2];
    pipe(fds);
    pid_t pid = fork();
    if (!pid) _exit(child(fds[0]));
    struct received r;
    memset(&r, 0, sizeof(r));
    if (mach_msg(&r.hello.header, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof(r), port, 15000, MACH_PORT_NULL)) {
        printf("no message\n");
        kill(pid, SIGKILL);
        return 1;
    }
    kern_return_t a = thread_terminate(r.hello.ports[1].name), b = thread_terminate(r.hello.ports[2].name);
    unsigned before = turns[0];
    usleep(100000);
    printf("ended: %d %d, the first goes on: %d\n", a, b, turns[0] != before);
    sem_post(lock);
    usleep(100000);
    int left = sem_trywait(lock);
    printf("the lock is free: %d, taken by the second: %u\n", left == 0, turns[1]);
    int status = 0;
    printf("the program lives: %d\n", waitpid(pid, &status, WNOHANG) == 0);
    write(fds[1], "x", 1);
    waitpid(pid, &status, 0);
    printf("and ends with %d\n", WIFEXITED(status) ? WEXITSTATUS(status) : -WTERMSIG(status));
    return 0;
}
