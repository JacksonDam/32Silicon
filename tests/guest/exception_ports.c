// sdk: 10.6
#include <mach/exc.h>
#include <mach/mach.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/ucontext.h>

boolean_t exc_server(mach_msg_header_t *, mach_msg_header_t *);

__asm__(".text\n.space 0x4000, 0x90\n");

static mach_port_t first, second;
static volatile int refuse, mend, skip, copying;
static char *page;

static const char *port_name(mach_port_t port) { return port == first ? "first" : port == second ? "second" : "unknown"; }

static void describe(const char *kind, mach_port_t port, int what, const int *code, int count)
{
    unsigned address = count > 1 ? code[1] : 0;
    printf("  %s at %s: exception %d, code %d", kind, port_name(port), what, code[0]);
    if (what == EXC_BAD_ACCESS && code[0] < 3) printf(" at %s+%x", address >= (unsigned)page && address < (unsigned)page + 0x4000 ? "page" : "0", address & (copying ? 0x3000 : 0x3fff));
    printf("\n");
}

static int decide(void)
{
    if (mend) mprotect(page, 0x4000, PROT_READ | PROT_WRITE);
    if (refuse) {
        --refuse;
        printf("  refused\n");
        return KERN_FAILURE;
    }
    return KERN_SUCCESS;
}

static void step(i386_thread_state_t *s)
{
    if (mend) return;
    s->__eip += skip;
    s->__eax = 0x1234;
}

kern_return_t catch_exception_raise(mach_port_t port, mach_port_t thread, mach_port_t task, exception_type_t what, exception_data_t code, mach_msg_type_number_t count)
{
    i386_thread_state_t s;
    i386_exception_state_t e;
    i386_float_state_t f;
    mach_msg_type_number_t n = i386_THREAD_STATE_COUNT, m = i386_EXCEPTION_STATE_COUNT, k = i386_FLOAT_STATE_COUNT;
    describe("raise", port, what, code, count);
    int r = thread_get_state(thread, i386_THREAD_STATE, (thread_state_t)&s, &n), q = thread_get_state(thread, i386_EXCEPTION_STATE, (thread_state_t)&e, &m);
    int p = thread_get_state(thread, i386_FLOAT_STATE, (thread_state_t)&f, &k);
    printf("  task %d state %d words %d, exception state %d words %d trap %d, float state %d words %d, ebx %x\n", task == mach_task_self(), r, n, q, m, e.__trapno, p, k, copying ? 0 : s.__ebx);
    step(&s);
    ((unsigned *)&f.__fpu_xmm1)[0] = 0x55aa;
    if (!refuse) printf("  set %d %d\n", thread_set_state(thread, i386_THREAD_STATE, (thread_state_t)&s, n), thread_set_state(thread, i386_FLOAT_STATE, (thread_state_t)&f, k));
    mach_port_deallocate(mach_task_self(), thread);
    mach_port_deallocate(mach_task_self(), task);
    return decide();
}

kern_return_t catch_exception_raise_state(mach_port_t port, exception_type_t what, const exception_data_t code, mach_msg_type_number_t count, int *flavor, const thread_state_t before, mach_msg_type_number_t before_count,
                                          thread_state_t after, mach_msg_type_number_t *after_count)
{
    describe("state", port, what, code, count);
    printf("  flavor %d words %d ebx %x\n", *flavor, before_count, ((i386_thread_state_t *)before)->__ebx);
    memcpy(after, before, before_count * 4);
    *after_count = before_count;
    step((i386_thread_state_t *)after);
    return decide();
}

kern_return_t catch_exception_raise_state_identity(mach_port_t port, mach_port_t thread, mach_port_t task, exception_type_t what, exception_data_t code, mach_msg_type_number_t count, int *flavor, thread_state_t before,
                                                   mach_msg_type_number_t before_count, thread_state_t after, mach_msg_type_number_t *after_count)
{
    describe("identity", port, what, code, count);
    printf("  task %d flavor %d words %d ebx %x\n", task == mach_task_self(), *flavor, before_count, ((i386_thread_state_t *)before)->__ebx);
    memcpy(after, before, before_count * 4);
    *after_count = before_count;
    step((i386_thread_state_t *)after);
    mach_port_deallocate(mach_task_self(), thread);
    mach_port_deallocate(mach_task_self(), task);
    return decide();
}

static void *serve(void *port)
{
    mach_msg_server(exc_server, 2048, (mach_port_t)port, 0);
    return 0;
}

static sigjmp_buf out;
static void on_signal(int sig, siginfo_t *info, void *context)
{
    printf("  signal %d, eax %x\n", sig, ((ucontext_t *)context)->uc_mcontext->__ss.__eax);
    siglongjmp(out, sig);
}

#define RUN(code, length) ({ \
    unsigned a = 7, x = 0; \
    skip = length; \
    __asm__ volatile("pushl %%ebx; movl $0xb0b0, %%ebx; pxor %%xmm1, %%xmm1;" code "; movd %%xmm1, %1; popl %%ebx" \
                     : "+a"(a), "=c"(x) : "d"(page) : "xmm1", "memory", "cc"); \
    printf("  went on, eax %x xmm1 %x\n", a, x); })

static void all(void)
{
    if (!sigsetjmp(out, 1)) { printf(" load from 0\n"); RUN("movl 16, %%eax", 5); }
    if (!sigsetjmp(out, 1)) { printf(" store to a page\n"); mprotect(page, 0x4000, PROT_READ); RUN("movl %%eax, 0x20(%%edx)", 3); }
    if (!sigsetjmp(out, 1)) { printf(" division\n"); RUN("xorl %%ecx, %%ecx; pushl %%edx; xorl %%edx, %%edx; divl %%ecx; popl %%edx", 2); }
    if (!sigsetjmp(out, 1)) { printf(" illegal\n"); RUN("ud2", 2); }
    if (!sigsetjmp(out, 1)) { printf(" breakpoint\n"); RUN("int3", 0); }
}

static void list(const char *name, int thread, exception_mask_t mask)
{
    exception_mask_t masks[EXC_TYPES_COUNT];
    mach_port_t ports[EXC_TYPES_COUNT];
    exception_behavior_t behaviors[EXC_TYPES_COUNT];
    thread_state_flavor_t flavors[EXC_TYPES_COUNT];
    mach_msg_type_number_t n = EXC_TYPES_COUNT;
    int r = thread ? thread_get_exception_ports(mach_thread_self(), mask, masks, &n, ports, behaviors, flavors)
                   : task_get_exception_ports(mach_task_self(), mask, masks, &n, ports, behaviors, flavors);
    printf("%s: %d", name, r);
    for (unsigned k = 0; k < n; ++k)
        printf(" [%x %s %d %d]", masks[k], ports[k] ? port_name(ports[k]) : "none", behaviors[k], flavors[k]);
    printf("\n");
}

static mach_port_t make_port(void)
{
    mach_port_t port;
    pthread_t t;
    mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port);
    mach_port_insert_right(mach_task_self(), port, port, MACH_MSG_TYPE_MAKE_SEND);
    pthread_create(&t, 0, serve, (void *)port);
    return port;
}

static void *elsewhere(void *unused)
{
    list("in another thread", 1, 0x4e);
    RUN("movl 16, %%eax", 5);
    return 0;
}

int main(void)
{
    setvbuf(stdout, 0, _IONBF, 0);
    page = mmap(0, 0x10000, PROT_READ, MAP_ANON | MAP_PRIVATE, -1, 0);
    page = (char *)(((unsigned)page + 0x3fff) & ~0x3fff);
    exception_mask_t faults = EXC_MASK_BAD_ACCESS | EXC_MASK_BAD_INSTRUCTION | EXC_MASK_ARITHMETIC | EXC_MASK_BREAKPOINT;
    mach_port_t self = mach_thread_self();
    first = make_port();
    second = make_port();
    list("nothing set", 1, faults);
    printf("set %d\n", thread_set_exception_ports(self, faults, first, EXCEPTION_STATE_IDENTITY, i386_THREAD_STATE));
    printf("bad behavior %d, bad mask %d\n", thread_set_exception_ports(self, faults, first, 9, i386_THREAD_STATE),
           thread_set_exception_ports(self, 0x80000000, first, EXCEPTION_STATE, i386_THREAD_STATE));
    list("set", 1, faults);
    list("half", 1, EXC_MASK_BAD_ACCESS | EXC_MASK_SOFTWARE);
    printf("state and identity\n");
    all();
    thread_set_exception_ports(self, faults, first, EXCEPTION_STATE, i386_THREAD_STATE);
    printf("state\n");
    all();
    thread_set_exception_ports(self, faults, first, EXCEPTION_DEFAULT, i386_THREAD_STATE);
    printf("identity\n");
    all();

    printf("the page opens and the store is done again\n");
    mend = 1;
    mprotect(page, 0x4000, PROT_READ);
    RUN("movl %%eax, 0x20(%%edx)", 3);
    printf("  stored %d\n", page[0x20]);
    mend = 0;

    printf("inside memcpy\n");
    mprotect(page, 0x4000, PROT_READ);
    mend = 1;
    copying = 1;
    memcpy(page + 0x40, "copied", 7);
    copying = 0;
    printf("  %s\n", page + 0x40);
    mend = 0;

    struct sigaction act = {.sa_sigaction = on_signal, .sa_flags = SA_SIGINFO}, before[4];
    int signals[4] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE};
    for (int k = 0; k < 4; ++k) sigaction(signals[k], &act, &before[k]);
    printf("refused by the thread's port\n");
    refuse = 1;
    if (!sigsetjmp(out, 1)) RUN("movl 16, %%eax", 5);
    printf("taken by the task's port\n");
    task_set_exception_ports(mach_task_self(), EXC_MASK_BAD_ACCESS, second, EXCEPTION_STATE, i386_THREAD_STATE);
    list("task", 0, EXC_MASK_BAD_ACCESS);
    refuse = 1;
    if (!sigsetjmp(out, 1)) RUN("movl 16, %%eax", 5);
    printf("refused by both\n");
    refuse = 2;
    if (!sigsetjmp(out, 1)) RUN("movl 16, %%eax", 5);

    printf("another thread uses the task's port\n");
    pthread_t t;
    pthread_create(&t, 0, elsewhere, 0);
    pthread_join(t, 0);

    exception_mask_t masks[EXC_TYPES_COUNT];
    mach_port_t ports[EXC_TYPES_COUNT];
    exception_behavior_t behaviors[EXC_TYPES_COUNT];
    thread_state_flavor_t flavors[EXC_TYPES_COUNT];
    mach_msg_type_number_t n = EXC_TYPES_COUNT;
    int r = thread_swap_exception_ports(self, EXC_MASK_BAD_ACCESS, second, EXCEPTION_STATE, i386_THREAD_STATE, masks, &n, ports, behaviors, flavors);
    printf("swap %d: %d [%x %s %d %d]\n", r, n, masks[0], port_name(ports[0]), behaviors[0], flavors[0]);
    list("swapped", 1, faults);
    RUN("movl 16, %%eax", 5);
    thread_set_exception_ports(self, faults, MACH_PORT_NULL, EXCEPTION_DEFAULT, 0);
    task_set_exception_ports(mach_task_self(), faults, MACH_PORT_NULL, EXCEPTION_DEFAULT, 0);
    printf("only signals\n");
    if (!sigsetjmp(out, 1)) RUN("movl 16, %%eax", 5);
    return 0;
}
