// sdk: 10.6
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <pthread.h>
#include <servers/bootstrap.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

/* What the server of a Windows layer does to the programs it serves: they send it their task port in a message, it
   reads and writes their memory, and it signals their threads by the ports these know themselves by. */
struct hello {
    mach_msg_header_t header;
    mach_msg_body_t body;
    mach_msg_port_descriptor_t task;
    uint32_t text, number, code, thread, closed;
};

struct received {
    struct hello hello;
    mach_msg_trailer_t trailer;
};

static char name[64];
static volatile int hits, right, stop;
static pthread_t worker;

static void on_signal(int sig)
{
    ++hits;
    right += pthread_equal(pthread_self(), worker) != 0;
}

static void *work(void *thread)
{
    *(volatile mach_port_t *)thread = mach_thread_self();
    while (!stop) usleep(1000);
    return NULL;
}

static int call(const unsigned char *code) { return ((int (*)(void))(uintptr_t)code)(); }

static int child(void)
{
    mach_port_t server = MACH_PORT_NULL;
    volatile mach_port_t thread = MACH_PORT_NULL;
    for (int k = 0; k < 200 && bootstrap_look_up(bootstrap_port, name, &server); ++k) usleep(10000);
    signal(SIGUSR1, on_signal);
    pthread_create(&worker, NULL, work, (void *)&thread);
    while (!thread) usleep(1000);
    char *pages = mmap(NULL, 0x10000, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    unsigned char *code = mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_ANON | MAP_PRIVATE, -1, 0);
    strcpy(pages + 100, "from the child");
    unsigned char *closed = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    memcpy(code, "\xb8\x05\0\0\0\xc3", 6);
    memcpy(code + 64, code, 6);
    memcpy(closed, code, 6);
    mprotect(closed, 4096, PROT_READ | PROT_EXEC);
    int before = call(code) + call(code + 64) + call(closed);
    mprotect(pages + 0x4000, 0x4000, PROT_READ);
    static volatile int number = 7;
    struct hello m;
    memset(&m, 0, sizeof(m));
    m.header.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0) | MACH_MSGH_BITS_COMPLEX;
    m.header.msgh_size = sizeof(m);
    m.header.msgh_remote_port = server;
    m.body.msgh_descriptor_count = 1;
    m.task.name = mach_task_self();
    m.task.disposition = MACH_MSG_TYPE_COPY_SEND;
    m.task.type = MACH_MSG_PORT_DESCRIPTOR;
    m.text = (uint32_t)(uintptr_t)pages;
    m.number = (uint32_t)(uintptr_t)&number;
    m.code = (uint32_t)(uintptr_t)code;
    m.thread = thread;
    m.closed = (uint32_t)(uintptr_t)closed;
    kern_return_t r = mach_msg_send(&m.header);
    if (r) printf("send: %d\n", r);
    for (int k = 0; k < 1000 && number != 99; ++k) usleep(10000);
    pages[0x4fff] = pages[0x6000] = 1; /* beside a page that is only for reading now */
    printf("child: number %d, text \"%s\", signals %d, on their thread %d\n", number, pages + 100, hits, right);
    printf("code: %d then %d, %d, %d\n", before, call(code), call(code + 64), call(closed));
    stop = 1;
    pthread_join(worker, NULL);
    fflush(stdout);
    return 3;
}

int main(void)
{
    mach_port_t port = MACH_PORT_NULL;
    snprintf(name, sizeof(name), "s32.test.server.%d", getpid());
    mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port);
    mach_port_insert_right(mach_task_self(), port, port, MACH_MSG_TYPE_MAKE_SEND);
    printf("register: %d\n", bootstrap_register(bootstrap_port, name, port));
    fflush(stdout);
    pid_t pid = fork();
    if (!pid) _exit(child());
    struct received m;
    memset(&m, 0, sizeof(m));
    m.hello.header.msgh_size = sizeof(m);
    m.hello.header.msgh_local_port = port;
    kern_return_t r = mach_msg(&m.hello.header, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof(m), port, 20000, MACH_PORT_NULL);
    printf("receive: %d\n", r);
    mach_port_t task = m.hello.task.name;
    uint32_t pages = m.hello.text;

    printf("suspend: %d\n", task_suspend(task));
    vm_offset_t data = 0;
    mach_msg_type_number_t size = 0;
    r = vm_read(task, pages, 4096, &data, &size);
    printf("read: %d, %u bytes, \"%s\"\n", r, size, r ? "" : (char *)data + 100);
    if (!r) vm_deallocate(mach_task_self(), data, size);
    r = vm_read(task, 0, 4096, &data, &size);
    printf("read of nothing: %d\n", r);
    int number = 0;
    vm_size_t got = 0;
    r = vm_read_overwrite(task, m.hello.number, 4, (vm_address_t)&number, &got);
    printf("number: %d, %d of %lu bytes\n", r, number, (unsigned long)got);
    printf("write: %d\n", vm_write(task, pages + 100, (vm_offset_t) "from the parent", 16));

    vm_address_t at = pages + 0x5000;
    vm_size_t length = 0;
    vm_region_basic_info_data_64_t info;
    mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
    mach_port_t object;
    r = vm_region_64(task, &at, &length, VM_REGION_BASIC_INFO_64, (vm_region_info_t)&info, &count, &object);
    printf("region: %d, from its start %d, %lx bytes, protection %d\n", r, at == pages + 0x4000, (unsigned long)length, info.protection);
    printf("write there: %d", vm_write(task, pages + 0x4000, (vm_offset_t) "abc", 4) != 0);
    printf(", protect: %d", vm_protect(task, pages + 0x4000, 0x4000, FALSE, VM_PROT_READ | VM_PROT_WRITE));
    printf(", write there: %d\n", vm_write(task, pages + 0x4000, (vm_offset_t) "abc", 4));
    printf("protect a page: %d\n", vm_protect(task, pages + 0x5000, 0x1000, FALSE, VM_PROT_READ));
    printf("new code: %d", vm_write(task, m.hello.code, (vm_offset_t) "\xb8\x06\0\0\0\xc3", 6));
    printf(", %d", vm_protect(task, m.hello.closed, 4096, FALSE, VM_PROT_READ | VM_PROT_WRITE));
    printf(", %d", vm_write(task, m.hello.closed + 1, (vm_offset_t) "\x08", 1));
    printf(", %d", vm_protect(task, m.hello.closed, 4096, FALSE, VM_PROT_READ | VM_PROT_EXECUTE));
    int wrong = 0;
    for (int k = 0; k < 20; ++k) wrong += vm_write(task, m.hello.code + 65, (vm_offset_t) "\x07", 1) != 0;
    printf(", %d\n", wrong);

    mach_port_t thread = MACH_PORT_NULL;
    mach_msg_type_name_t type = 0;
    r = mach_port_extract_right(task, m.hello.thread, MACH_MSG_TYPE_COPY_SEND, &thread, &type);
    printf("thread: %d, %d\n", r, type);
    x86_debug_state32_t state;
    mach_msg_type_number_t words = x86_DEBUG_STATE32_COUNT;
    memset(&state, 0, sizeof(state));
    state.__dr0 = 0x1000;
    state.__dr7 = 0x401;
    printf("set debug registers: %d\n", thread_set_state(thread, x86_DEBUG_STATE32, (thread_state_t)&state, words));
    memset(&state, 0, sizeof(state));
    r = thread_get_state(thread, x86_DEBUG_STATE32, (thread_state_t)&state, &words);
    printf("get: %d, %x %x\n", r, state.__dr0, state.__dr7);
    memset(&state, 0, sizeof(state));
    thread_set_state(thread, x86_DEBUG_STATE32, (thread_state_t)&state, words);
    printf("resume: %d\n", task_resume(task));
    for (int k = 0; k < 3; ++k) {
        r = syscall(SYS___pthread_kill, thread, SIGUSR1);
        if (r) printf("signal: %d\n", r);
        usleep(100000);
    }
    number = 99;
    printf("last write: %d\n", vm_write(task, m.hello.number, (vm_offset_t)&number, 4));
    fflush(stdout);
    int status = 0;
    waitpid(pid, &status, 0);
    printf("exit %d\n", WEXITSTATUS(status));
    printf("read of the dead: %d\n", vm_read(task, pages, 4096, &data, &size) != 0);
    return 0;
}
