#include "bridge.h"
#include "../log.h"

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

void bridge_forward(const char *name, uint32_t *id, struct gcall *c);

/* System calls a program makes without its libraries, which it answers with the function of the same name. What a call
   returns and the carry flag, which says that it failed, are as the kernel leaves them. */
enum { CODE_ANSWER = 0, CODE_FAILED = 2, CODE_SIZE = 4 };
enum answer { FAILS_WITH_MINUS_ONE, FAILS_WITH_WIDE_MINUS_ONE, RETURNS_ERROR, NEVER_FAILS };

struct call {
    int number;
    const char *name;
    enum answer answer;
};

#define F(call) {SYS_##call, "_" #call, FAILS_WITH_MINUS_ONE}
#define N(number, call) {number, "_" #call, NEVER_FAILS}
static const struct call calls[] = {
    N(SYS_exit, _exit), F(fork), F(read), F(write), F(open), F(close), F(wait4), F(link), F(unlink), F(chdir),
    F(fchdir), F(chmod), F(chown), N(SYS_getpid, getpid), N(SYS_getuid, getuid), N(SYS_geteuid, geteuid), F(ptrace),
    F(recvmsg), F(sendmsg), F(recvfrom), F(accept), F(getpeername), F(getsockname), F(access), N(SYS_sync, sync),
    F(kill), N(SYS_getppid, getppid), F(dup), N(SYS_getegid, getegid), N(SYS_getgid, getgid), F(sigprocmask),
    F(sigpending), F(sigaltstack), F(ioctl), F(symlink), F(readlink), F(execve), N(SYS_umask, umask), F(msync),
    F(munmap), F(mprotect), F(madvise), F(mincore), N(SYS_getpgrp, getpgrp), F(setpgid), F(setitimer), F(getitimer),
    F(getdtablesize), F(dup2), F(fcntl), F(select), F(fsync), F(setpriority), F(socket), F(connect), F(bind),
    F(setsockopt), F(listen), F(getrusage), F(getsockopt), F(readv), F(writev), F(rename), F(flock),
    F(sendto), F(shutdown), F(socketpair), F(mkdir), F(rmdir), F(utimes), F(setsid), F(stat), F(fstat), F(lstat),
    F(getrlimit), F(setrlimit), F(mmap), F(truncate), F(ftruncate), F(sysctl), F(poll),
    N(SYS_issetugid, issetugid), {SYS___pthread_sigmask, "_pthread_sigmask", RETURNS_ERROR}, F(stat64), F(fstat64),
    F(lstat64), {SYS_lseek, "_lseek", FAILS_WITH_WIDE_MINUS_ONE},
    {SYS_sigsuspend, "_sigpause", FAILS_WITH_MINUS_ONE}, /* the kernel gets the mask itself, not its address */
};

static const struct call traps[] = {
    N(27, mach_thread_self), N(28, mach_task_self), N(29, mach_host_self), N(33, semaphore_signal),
    N(34, semaphore_signal_all), N(36, semaphore_wait), N(45, task_for_pid), N(46, pid_for_task), N(59, swtch_pri),
    N(60, swtch), N(61, thread_switch), N(89, mach_timebase_info), N(90, mach_wait_until),
};
#undef F
#undef N

static uint32_t stub, code;

static void prepare(void)
{
    static const uint8_t bytes[CODE_SIZE] = {0xf8, 0xc3, 0xf9, 0xc3}; /* clc, ret, stc, ret */
    uint32_t page = gmem_map(0, GMEM_PAGE, GPROT_RW, 0);
    memcpy(g2h(page), bytes, sizeof(bytes));
    gmem_protect(page, GMEM_PAGE, GPROT_R | GPROT_X);
    code = page;
}

static const struct call *find(const struct call *in, size_t count, int number)
{
    for (size_t k = 0; k < count; ++k)
        if (in[k].number == number) return &in[k];
    return NULL;
}

static int run(struct gcall *c, const struct call *call, const uint32_t *args)
{
    static uint32_t ids[sizeof(calls) / sizeof(calls[0]) + sizeof(traps) / sizeof(traps[0])];
    int trap = call >= traps && call < traps + sizeof(traps) / sizeof(traps[0]);
    uint32_t *id = &ids[trap ? sizeof(calls) / sizeof(calls[0]) + (size_t)(call - traps) : (size_t)(call - calls)];
    struct gcall inner = {.args = (uint32_t *)(uintptr_t)args, .sp = h2g(args) - 4, .ret = c->ret};
    bridge_forward(call->name, id, &inner);
    c->eax = inner.eax;
    c->edx = inner.edx;
    if (call->answer == RETURNS_ERROR) return (int)c->eax;
    if (call->number == SYS_fork && !trap) c->edx = !c->eax;
    if (call->answer == NEVER_FAILS || c->eax != UINT32_MAX) return 0;
    return call->answer == FAILS_WITH_WIDE_MINUS_ONE && c->edx != UINT32_MAX ? 0 : guest_errno_value();
}

/* on the stack: where the program goes on, then what it had there */
BRIDGE(b_system_call)
{
    uint32_t number = gthread_attach()->system_call;
    const uint32_t *args = c->args + 2;
    int error = ENOSYS;
    c->eax = c->edx = 0;
    if (number & SYSTEM_CALL_MACH) {
        const struct call *trap = find(traps, sizeof(traps) / sizeof(traps[0]), (int)(number & 0xffff));
        if (trap) error = run(c, trap, args);
    } else {
        number &= 0xffff;
        if (number == SYS_syscall) number = *args++;
        const struct call *call = find(calls, sizeof(calls) / sizeof(calls[0]), (int)number);
        if (call) error = run(c, call, args);
        else if (number == SYS___pthread_kill) error = syscall(SYS___pthread_kill, args[0], args[1]) ? errno : 0;
        else if (number == SYS_pipe) {
            int fds[2];
            error = pipe(fds) ? errno : 0;
            if (!error) {
                c->eax = (uint32_t)fds[0];
                c->edx = (uint32_t)fds[1];
            }
        } else {
            s32_warn("system call %u is not there", number);
        }
    }
    if (error) c->eax = (uint32_t)error;
    c->ret = code + (error ? CODE_FAILED : CODE_ANSWER);
    gw32(c->sp, c->ret);
}

/* The thread goes on in the function, whose return leads to next. */
void s32_system_call(struct gthread *t, uint32_t number, uint32_t next, uint32_t *esp, uint32_t *eip)
{
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, prepare);
    t->system_call = number;
    *esp -= 8;
    gw32(*esp + 4, next);
    gw32(*esp, code);
    *eip = stub;
}

void bridge_system_calls_register(void) { stub = bridge_callback(b_system_call, "_s32_system_call"); }
