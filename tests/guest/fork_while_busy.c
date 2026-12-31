// sdk: 10.6
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <mach/mach.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

/* A child of a program whose other threads are inside the same functions at the moment of the fork. */
static volatile int stop;

static void nothing(int sig) {}

static void calls(int k)
{
    char *p = mmap(NULL, 0x20000, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    p[k & 0xffff] = 1;
    mprotect(p, 0x10000, PROT_READ);
    munmap(p, 0x20000);
    int fd = open("/dev/zero", O_RDWR);
    p = mmap(NULL, 0x4000, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0);
    if (p != MAP_FAILED) munmap(p, 0x4000);
    close(fd);
    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_handler = nothing;
    sigaction(SIGUSR1 + (k & 1), &action, NULL);
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, SIGHUP);
    sigprocmask(k & 1 ? SIG_BLOCK : SIG_UNBLOCK, &set, NULL);
    free(malloc(100 + (k * 37) % 5000));
    vm_address_t a = 0;
    if (!vm_allocate(mach_task_self(), &a, 0x4000, 1)) vm_deallocate(mach_task_self(), a, 0x4000);
}

static void *busy(void *unused)
{
    for (int k = 0; !stop; ++k) calls(k);
    return NULL;
}

int main(void)
{
    pthread_t threads[4];
    for (int k = 0; k < 4; ++k) pthread_create(&threads[k], NULL, busy, NULL);
    int stuck = 0, wrong = 0;
    for (int k = 0; k < 150 && !stuck; ++k) {
        pid_t child = fork();
        if (!child) {
            for (int n = 0; n < 3; ++n) calls(n);
            kill(getpid(), SIGUSR1);
            if (k % 3) _exit(7);
            execl("/bin/sh", "sh", "-c", "exit 7", NULL);
            _exit(1);
        }
        int status = 0, done = 0;
        for (int n = 0; n < 2000 && !(done = waitpid(child, &status, WNOHANG)); ++n) usleep(5000);
        if (!done) {
            ++stuck;
            kill(child, SIGKILL);
            waitpid(child, &status, 0);
        } else if (!WIFEXITED(status) || WEXITSTATUS(status) != 7) {
            ++wrong;
        }
    }
    stop = 1;
    for (int k = 0; k < 4; ++k) pthread_join(threads[k], NULL);
    printf("stuck %d, wrong %d\n", stuck, wrong);
    return 0;
}
