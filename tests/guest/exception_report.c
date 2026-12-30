// sdk: 10.6
/* What 32Silicon says when a fault goes to an exception port of the program: crash reporters listen there and end the program. */
#include <mach/exc.h>
#include <mach/mach.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

boolean_t exc_server(mach_msg_header_t *, mach_msg_header_t *);

/* apart from the page of address 0 */
__asm__(".text\n.space 0x4000, 0x90\n");

static volatile int last;

kern_return_t catch_exception_raise(mach_port_t port, mach_port_t thread, mach_port_t task, exception_type_t what, exception_data_t code, mach_msg_type_number_t count) { return KERN_FAILURE; }
kern_return_t catch_exception_raise_state_identity(mach_port_t port, mach_port_t thread, mach_port_t task, exception_type_t what, exception_data_t code, mach_msg_type_number_t count, int *flavor, thread_state_t before,
                                                   mach_msg_type_number_t before_count, thread_state_t after, mach_msg_type_number_t *after_count) { return KERN_FAILURE; }

kern_return_t catch_exception_raise_state(mach_port_t port, exception_type_t what, const exception_data_t code, mach_msg_type_number_t count, int *flavor, const thread_state_t before, mach_msg_type_number_t before_count,
                                          thread_state_t after, mach_msg_type_number_t *after_count)
{
    if (last) {
        fprintf(stderr, "handler: exception %d %s ends the program\n", what, (unsigned)code[1] < 16 ? "at the start" : "elsewhere");
        _exit(3);
    }
    memcpy(after, before, before_count * 4);
    *after_count = before_count;
    ((i386_thread_state_t *)after)->__eip += 2;
    return KERN_SUCCESS;
}

static void *serve(void *port)
{
    mach_msg_server(exc_server, 2048, (mach_port_t)port, 0);
    return 0;
}

static void __attribute__((noinline)) reads(unsigned from) { __asm__ volatile("movl (%0), %%eax" : : "d"(from) : "eax"); }

static int faults(int only_last)
{
    mach_port_t port;
    pthread_t thread;
    mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port);
    mach_port_insert_right(mach_task_self(), port, port, MACH_MSG_TYPE_MAKE_SEND);
    pthread_create(&thread, 0, serve, (void *)port);
    task_set_exception_ports(mach_task_self(), EXC_MASK_BAD_ACCESS, port, EXCEPTION_STATE, i386_THREAD_STATE);
    for (int k = 0; k < 6 && !only_last; ++k) reads(16);
    last = 1;
    char *volatile nowhere = (char *)6;
    return (int)strlen(nowhere);
}

int main(int argc, char **argv)
{
    if (getenv("S32_TEST_TAKEN")) return faults(atoi(getenv("S32_TEST_TAKEN")));
    char runtime[1024] = "", command[4096], line[1024];
    FILE *f = popen("ps -o comm= -p $PPID", "r");
    if (!f || !fgets(runtime, sizeof(runtime), f)) return 1;
    pclose(f);
    runtime[strcspn(runtime, "\n")] = 0;
    for (int only_last = 0; only_last < 2; ++only_last) {
        snprintf(command, sizeof(command), "S32_TEST_TAKEN=%d '%s' '%s' 2>&1", only_last, runtime, argv[0]);
        f = popen(command, "r");
        while (f && fgets(line, sizeof(line), f)) {
            char *at = strstr(line, "guest fault: ");
            if ((at = at ? at : strstr(line, "fault address=0000001")) || (at = strstr(line, "handler: ")) || (at = strstr(line, "bridge stub"))) printf("%s", at);
        }
        printf("ended %d\n", f ? pclose(f) >> 8 : -1);
    }
    return 0;
}
