// sdk: 10.6
#include <errno.h>
#include <fcntl.h>
#include <mach/mach.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

/* As the stubs of a statically linked program or of a server that needs a call its library lacks: the number in eax, the
   arguments above a return address. */
#define STUB(label, set, trap) \
    __asm__(".text\n.globl _" label "\n_" label ":\n" set "\n" trap "\n jnc 1f\n movl %eax, _failed\n movl $-1, %eax\n1: ret\n")
int failed, high;
int raw_kill(mach_port_t thread, int sig);
int raw_getpid(void);
int raw_write(int fd, const void *data, size_t size);
int raw_close(int fd);
int raw_open(const char *path, int flags, int mode);
int raw_fork(void);
int raw_exit(int code);
int raw_indirect(int number, ...);
mach_port_t raw_task(void);
mach_port_t raw_thread(void);
int raw_enter(void);
int raw_suspend(sigset_t mask);
int raw_seek(int fd, off_t offset, int whence);
STUB("raw_kill", "movl $328, %eax", "int $0x80");
STUB("raw_getpid", "movl $20, %eax", "int $0x80");
STUB("raw_write", "movl $4, %eax", "int $0x80");
STUB("raw_close", "movl $6, %eax", "int $0x80");
STUB("raw_open", "movl $5, %eax", "int $0x80");
STUB("raw_indirect", "movl $0, %eax", "int $0x80");
STUB("raw_exit", "movl $1, %eax", "int $0x80");
STUB("raw_suspend", "movl $111, %eax", "int $0x80");
STUB("raw_seek", "movl $199, %eax", "int $0x80; movl %edx, _high");
__asm__(".globl _raw_fork\n_raw_fork: movl $2, %eax\n int $0x80\n jc 1f\n testl %edx, %edx\n jz 1f\n xorl %eax, %eax\n1: ret\n");
__asm__(".globl _raw_task\n_raw_task: movl $-28, %eax\n int $0x81\n ret\n");
__asm__(".globl _raw_thread\n_raw_thread: movl $-27, %eax\n int $0x81\n ret\n");
__asm__(".globl _raw_enter\n_raw_enter: movl $20, %eax\n call 1f\n ret\n1: popl %edx\n movl %esp, %ecx\n sysenter\n");

static volatile int hits, right;
static pthread_t main_thread;

static void on_signal(int sig)
{
    ++hits;
    right += pthread_equal(pthread_self(), main_thread) != 0;
}

static sigjmp_buf back;

static void on_fault(int sig, siginfo_t *info, void *context)
{
    siglongjmp(back, sig);
}

/* the kernel gets the mask itself, not its address */
static void suspend(void)
{
    struct itimerval soon = {{0, 0}, {0, 100000}};
    signal(SIGALRM, on_signal);
    signal(SIGUSR2, on_signal);
    for (int k = 0; k < 2; ++k) {
        sigset_t blocked = sigmask(SIGUSR2), old, now;
        hits = failed = 0;
        sigprocmask(SIG_BLOCK, &blocked, &old);
        kill(getpid(), SIGUSR2);
        if (!k) setitimer(ITIMER_REAL, &soon, NULL);
        printf("suspended with %s: %d", k ? "none blocked" : "one blocked", raw_suspend(k ? 0 : blocked));
        sigprocmask(SIG_SETMASK, &old, &now);
        printf(", error %s, handlers %d, still blocked %d\n", strerror(failed), hits, now == blocked);
    }
}

/* a place whose low half looks like a failure */
static void seek(void)
{
    int file = open("/etc/hosts", O_RDONLY);
    errno = ENOENT;
    failed = 0;
    printf("seek: %d", raw_seek(file, 0xffffffffll, SEEK_SET));
    printf(" %d, failed %d", high, failed);
    printf(", %d", raw_seek(file, 0x1234567890ll, SEEK_SET) == 0x34567890);
    printf(" %x, failed %d", high, failed);
    printf(", %d", raw_seek(file, -5, SEEK_SET));
    printf(", error %s\n", strerror(failed));
    close(file);
}

/* faults of the instruction right behind a system call */
static void faults(void)
{
    struct sigaction act;
    memset(&act, 0, sizeof(act));
    act.sa_sigaction = on_fault;
    act.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &act, NULL);
    sigaction(SIGBUS, &act, NULL);
    sigaction(SIGILL, &act, NULL);
    sigaction(SIGTRAP, &act, NULL);
    void *closed = mmap(NULL, 65536, PROT_NONE, MAP_ANON | MAP_PRIVATE, -1, 0);
    int sig;
    if (!(sig = sigsetjmp(back, 1))) __asm__ volatile("int $0x80; movl (%1), %%ecx" : : "a"(20), "S"(closed) : "ecx", "edx", "memory", "cc");
    printf("behind a call: a read %d", sig == SIGBUS || sig == SIGSEGV);
    if (!(sig = sigsetjmp(back, 1))) __asm__ volatile("int $0x80; movl %%ecx, (%1)" : : "a"(20), "S"(closed) : "ecx", "edx", "memory", "cc");
    printf(", a write %d", sig == SIGBUS || sig == SIGSEGV);
    for (int k = 0; k < 3; ++k) {
        if (!(sig = sigsetjmp(back, 1))) __asm__ volatile("int $0x80; ud2" : : "a"(20) : "ecx", "edx", "memory", "cc");
        printf(", ud2 %d", sig == SIGILL);
    }
    if (!(sig = sigsetjmp(back, 1))) __asm__ volatile("int $0x80; int3" : : "a"(20) : "ecx", "edx", "memory", "cc");
    printf(", int3 %d\n", sig == SIGTRAP);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    main_thread = pthread_self();
    printf("getpid: %d, indirect: %d, by sysenter: %d\n", raw_getpid() == getpid(), raw_indirect(SYS_getpid) == getpid(),
           raw_enter() == getpid());
    int ebx = 0x1234;
    __asm__ volatile("call _raw_getpid" : "+b"(ebx) :: "eax", "ecx", "edx", "memory");
    printf("ebx kept: %x\n", ebx);
    printf("write: %d\n", raw_write(1, "written\n", 8));
    failed = 0;
    printf("close: %d", raw_close(1000));
    printf(", error %s\n", strerror(failed));
    failed = 0;
    printf("open: %d", raw_open("/nowhere at all", O_RDONLY, 0));
    printf(", error %s\n", strerror(failed));
    signal(SIGUSR1, on_signal);
    mach_port_t thread = mach_thread_self();
    failed = 0;
    int r = raw_kill(thread, SIGUSR1);
    for (int k = 0; k < 200 && !hits; ++k) usleep(1000);
    printf("kill: %d, arrived %d, on this thread %d\n", r, hits, right);
    failed = 0;
    printf("kill of nothing: %d", raw_kill(0, SIGUSR1));
    printf(", error %s\n", strerror(failed));
    printf("task: %d, thread: %d\n", raw_task() == mach_task_self(), raw_thread() == thread);
    int pid = raw_fork();
    if (!pid) raw_exit(9);
    int status = 0;
    waitpid(pid, &status, 0);
    printf("child: %d, exit %d\n", pid > 0, WEXITSTATUS(status));
    suspend();
    seek();
    faults();
    return 0;
}
