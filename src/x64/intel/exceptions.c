#include <dlfcn.h>
#include <mach/mach.h>

#define catch_exception_raise to_program
#define catch_exception_raise_state to_program_state
#define catch_exception_raise_state_identity to_program_state_identity
#include "exc_server.c"

kern_return_t to_program(mach_port_t port, mach_port_t thread, mach_port_t task, exception_type_t exception, exception_data_t code, mach_msg_type_number_t count)
{
    kern_return_t (*f)() = dlsym(RTLD_DEFAULT, "catch_exception_raise");
    return f ? f(port, thread, task, exception, code, count) : KERN_FAILURE;
}

kern_return_t to_program_state(mach_port_t port, exception_type_t exception, const exception_data_t code, mach_msg_type_number_t count, int *flavor, const thread_state_t old,
                               mach_msg_type_number_t old_count, thread_state_t new, mach_msg_type_number_t *new_count)
{
    kern_return_t (*f)() = dlsym(RTLD_DEFAULT, "catch_exception_raise_state");
    return f ? f(port, exception, code, count, flavor, old, old_count, new, new_count) : KERN_FAILURE;
}

kern_return_t to_program_state_identity(mach_port_t port, mach_port_t thread, mach_port_t task, exception_type_t exception, exception_data_t code, mach_msg_type_number_t count,
                                        int *flavor, thread_state_t old, mach_msg_type_number_t old_count, thread_state_t new, mach_msg_type_number_t *new_count)
{
    kern_return_t (*f)() = dlsym(RTLD_DEFAULT, "catch_exception_raise_state_identity");
    return f ? f(port, thread, task, exception, code, count, flavor, old, old_count, new, new_count) : KERN_FAILURE;
}
