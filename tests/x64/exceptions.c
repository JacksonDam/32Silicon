// Exceptions of Mach and the registers of other threads
#include <emmintrin.h>
#include <mach/mach.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

extern boolean_t exc_server(mach_msg_header_t *, mach_msg_header_t *);
static mach_port_t port;
static volatile int raised;
static volatile long codes[2];
static unsigned long fault_address, trap, saw;
static void (*volatile go_on)(void);
static long place[3];

__attribute__((noinline, naked)) static int marked(void) /* remembers where to go on */
{
    __asm__("popq %rdx; movq %rdx, _where(%rip); movq %rsp, 8+_where(%rip); movq %rbp, 16+_where(%rip); movq %rbx, 24+_where(%rip);"
            "movq %r12, 32+_where(%rip); movq %r13, 40+_where(%rip); movq %r14, 48+_where(%rip); movq %r15, 56+_where(%rip); xorl %eax, %eax; jmpq *%rdx");
}
long where[8];

static void go_back(x86_thread_state64_t *s)
{
    s->__rip = (unsigned long)where[0];
    s->__rsp = (unsigned long)where[1];
    s->__rbp = (unsigned long)where[2];
    s->__rbx = (unsigned long)where[3];
    s->__r12 = (unsigned long)where[4];
    s->__r13 = (unsigned long)where[5];
    s->__r14 = (unsigned long)where[6];
    s->__r15 = (unsigned long)where[7];
    s->__rax = 1;
}

kern_return_t catch_exception_raise(mach_port_t at, mach_port_t thread, mach_port_t task, exception_type_t exception, exception_data_t code, mach_msg_type_number_t count)
{
    x86_thread_state64_t s;
    x86_exception_state64_t e;
    mach_msg_type_number_t n = x86_THREAD_STATE64_COUNT, m = x86_EXCEPTION_STATE64_COUNT;
    kern_return_t a = thread_get_state(thread, x86_THREAD_STATE64, (thread_state_t)&s, &n), b = thread_get_state(thread, x86_EXCEPTION_STATE64, (thread_state_t)&e, &m);
    if (a || b || n != x86_THREAD_STATE64_COUNT || m != x86_EXCEPTION_STATE64_COUNT) printf("states %d %d %d %d\n", a, b, n, m);
    raised = exception;
    codes[0] = code[0];
    codes[1] = code[1];
    fault_address = e.__faultvaddr;
    trap = e.__trapno;
    saw = s.__r8;
    if (s.__r9 == 0x99) return KERN_FAILURE;
    go_back(&s);
    return thread_set_state(thread, x86_THREAD_STATE64, (thread_state_t)&s, n);
}

kern_return_t catch_exception_raise_state(mach_port_t at, exception_type_t exception, const exception_data_t code, mach_msg_type_number_t count, int *flavor, const thread_state_t old,
                                          mach_msg_type_number_t old_count, thread_state_t new, mach_msg_type_number_t *new_count)
{
    x86_thread_state64_t *s = (x86_thread_state64_t *)new;
    memcpy(new, old, old_count * 4);
    *new_count = old_count;
    raised = 100 + exception;
    codes[0] = code[0];
    codes[1] = *flavor;
    saw = s->__r8;
    go_back(s);
    return KERN_SUCCESS;
}

static void *serve(void *argument)
{
    mach_msg_server(exc_server, 4096, port, 0);
    return NULL;
}

static void again(int number, siginfo_t *info, void *context)
{
    printf("signal %d\n", number);
    x86_thread_state64_t *s = &((ucontext_t *)context)->uc_mcontext->__ss;
    go_back(s);
}

static void show(const char *what)
{
    printf("%s: exception %d, code %ld, at %d, trap %ld\n", what, raised, codes[0], fault_address == 0x123450, trap);
    raised = 0;
}

static volatile int stop;
static char *_Atomic low;
__attribute__((noinline)) static void *turns(void *argument)
{
    char here;
    low = &here;
    long result;
    __asm__ volatile("movq $0x4242, %%r15; movdqa %1, %%xmm9; 1: incq %%rcx; cmpq $0x4242, %%r15; je 1b; movq %%r15, %0" : "=r"(result) : "x"((__m128i){0x1111, 0x2222}) : "rcx", "r15", "xmm9");
    return (void *)result;
}

static semaphore_t sleeper;
static void *waits(void *argument)
{
    char here;
    low = &here;
    semaphore_wait(sleeper);
    return NULL;
}

int main(void)
{
    pthread_t server, thread;
    setvbuf(stdout, NULL, _IONBF, 0);
    mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port);
    mach_port_insert_right(mach_task_self(), port, port, MACH_MSG_TYPE_MAKE_SEND);
    pthread_create(&server, NULL, serve, NULL);
    mach_port_t self = mach_thread_self();
    exception_mask_t mask = EXC_MASK_BAD_ACCESS | EXC_MASK_ARITHMETIC | EXC_MASK_BAD_INSTRUCTION | EXC_MASK_BREAKPOINT;
    printf("%d\n", thread_set_exception_ports(self, mask, port, EXCEPTION_DEFAULT, MACHINE_THREAD_STATE));

    if (!marked()) __asm__ volatile("movq $0x77, %%r8; xorl %%r9d, %%r9d; movq (%0), %%rax" :: "r"(0x123450L) : "rax", "r8", "r9");
    printf("r8 %lx ", saw);
    show("read");
    if (!marked()) __asm__ volatile("xorl %%r9d, %%r9d; xorl %%ecx, %%ecx; movl $5, %%eax; cltd; idivl %%ecx" ::: "rax", "rcx", "rdx", "r9");
    show("divide");
    if (!marked()) __asm__ volatile("xorl %%r9d, %%r9d; ud2" ::: "r9");
    show("ud2");
    if (!marked()) __asm__ volatile("xorl %%r9d, %%r9d; int3" ::: "r9");
    show("int3");
    char *closed = mmap(NULL, 0x4000, PROT_READ, MAP_ANON | MAP_PRIVATE, -1, 0);
    if (!marked()) __asm__ volatile("xorl %%r9d, %%r9d; movb $1, (%0)" :: "r"(closed) : "r9");
    printf("%d ", fault_address == (unsigned long)closed);
    show("write");

    printf("%d\n", thread_set_exception_ports(self, mask, port, EXCEPTION_STATE, x86_THREAD_STATE64));
    if (!marked()) __asm__ volatile("movq $0x78, %%r8; movq (%0), %%rax" :: "r"(0x123450L) : "rax", "r8");
    printf("state: exception %d, code %ld, flavor %ld, r8 %lx\n", raised, codes[0], codes[1], saw);

    exception_mask_t masks[EXC_TYPES_COUNT];
    mach_port_t ports[EXC_TYPES_COUNT];
    exception_behavior_t behaviors[EXC_TYPES_COUNT];
    thread_state_flavor_t flavors[EXC_TYPES_COUNT];
    mach_msg_type_number_t count = EXC_TYPES_COUNT;
    printf("%d", thread_swap_exception_ports(self, mask, port, EXCEPTION_DEFAULT, MACHINE_THREAD_STATE, masks, &count, ports, behaviors, flavors));
    printf(" %d %x %d %d %d\n", count, masks[0], ports[0] == port, behaviors[0], flavors[0]);
    count = EXC_TYPES_COUNT;
    printf("%d", thread_get_exception_ports(self, EXC_MASK_BAD_ACCESS, masks, &count, ports, behaviors, flavors));
    printf(" %d %x %d %d\n", count, masks[0], ports[0] == port, behaviors[0]);

    struct sigaction action = {.sa_sigaction = again, .sa_flags = SA_SIGINFO | SA_NODEFER};
    sigaction(SIGSEGV, &action, NULL);
    if (!marked()) __asm__ volatile("movl $0x99, %%r9d; movq (%0), %%rax" :: "r"(0x123450L) : "rax", "r9");
    show("not taken");
    thread_set_exception_ports(self, mask, MACH_PORT_NULL, EXCEPTION_DEFAULT, MACHINE_THREAD_STATE);
    if (!marked()) __asm__ volatile("movq (%0), %%rax" :: "r"(0x123450L) : "rax");
    show("only a signal");

    for (int k = 0; k < 20; ++k) {
        low = NULL;
        pthread_create(&thread, NULL, turns, NULL);
        while (!low) usleep(100);
        usleep(k * 100);
        mach_port_t other = pthread_mach_thread_np(thread);
        x86_thread_state_t s;
        x86_float_state64_t f;
        mach_msg_type_number_t n = x86_THREAD_STATE_COUNT, m = x86_FLOAT_STATE64_COUNT;
        void *result;
        do {
            kern_return_t a = thread_suspend(other), b = thread_get_state(other, x86_THREAD_STATE, (thread_state_t)&s, &n), d = thread_get_state(other, x86_FLOAT_STATE64, (thread_state_t)&f, &m);
            if (a || b || d) printf("%d %d %d\n", a, b, d);
            if (s.uts.ts64.__r15 != 0x4242) thread_resume(other);
        } while (s.uts.ts64.__r15 != 0x4242);
        long before = (long)s.uts.ts64.__rcx;
        usleep(1000);
        thread_get_state(other, x86_THREAD_STATE, (thread_state_t)&s, &n);
        int still = before == (long)s.uts.ts64.__rcx, near = s.uts.ts64.__rip > (unsigned long)turns && s.uts.ts64.__rip < (unsigned long)turns + 200;
        int stack = s.uts.ts64.__rsp < (unsigned long)low + 200 && s.uts.ts64.__rsp > (unsigned long)low - 400;
        s.uts.ts64.__r15 = 0x4343 + k;
        kern_return_t set = thread_set_state(other, x86_THREAD_STATE, (thread_state_t)&s, n);
        thread_resume(other);
        pthread_join(thread, &result);
        if (k % 10 == 0 || !still || !near || !stack || set || (long)result != 0x4343 + k)
            printf("%d %d %d %d %d %lx xmm9 %llx\n", s.tsh.flavor, still, near, stack, set, (long)result, *(long long *)&f.__fpu_xmm9);
    }
    semaphore_create(mach_task_self(), &sleeper, SYNC_POLICY_FIFO, 0);
    low = NULL;
    pthread_create(&thread, NULL, waits, NULL);
    while (!low) usleep(100);
    usleep(10000);
    x86_thread_state64_t s;
    mach_msg_type_number_t n = x86_THREAD_STATE64_COUNT;
    mach_port_t other = pthread_mach_thread_np(thread);
    int a = thread_suspend(other), b = thread_get_state(other, x86_THREAD_STATE64, (thread_state_t)&s, &n);
    printf("%d %d %d\n", a, b, s.__rsp < (unsigned long)low && s.__rsp > (unsigned long)low - 1000);
    n = 3;
    printf("%d\n", thread_get_state(other, x86_THREAD_STATE64, (thread_state_t)&s, &n));
    thread_resume(other);
    semaphore_signal(sleeper);
    pthread_join(thread, NULL);
    return 0;
}
