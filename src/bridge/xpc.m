/* XPC objects and connections. The host's are Objective-C objects and share their memory, so the program sees them as such
   handles; what a function returns a pointer into is copied for the program and lives as long as the object. */
#include "bridge.h"
#include "cfm.h"
#include "format.h"
#include "gabi.h"
#include "handles.h"
#include "../cpu/cpu.h"
#include "../gmem.h"

#import <Foundation/Foundation.h>
#include <objc/runtime.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <xpc/xpc.h>

/* the objects and types that are variables of the library */
#define VARIABLES(X) \
    X(xpc_error_connection_interrupted) X(xpc_error_connection_invalid) X(xpc_error_termination_imminent) X(xpc_bool_true) X(xpc_bool_false) \
    X(xpc_type_connection) X(xpc_type_endpoint) X(xpc_type_null) X(xpc_type_bool) X(xpc_type_int64) X(xpc_type_uint64) X(xpc_type_double) \
    X(xpc_type_date) X(xpc_type_data) X(xpc_type_string) X(xpc_type_uuid) X(xpc_type_fd) X(xpc_type_shmem) X(xpc_type_array) \
    X(xpc_type_dictionary) X(xpc_type_error) X(xpc_type_activity)

static struct variable {
    const char *name;
    const void *host;
    uint32_t guest;
} variables[] = {
#define X(name) {"__" #name, &_##name, 0},
    VARIABLES(X)
#undef X
};
enum { VARIABLE_COUNT = sizeof(variables) / sizeof(variables[0]) };

static uint32_t address_of(struct variable *v)
{
    if (!v->guest) v->guest = bridge_lookup(v->name);
    return v->guest;
}

static uint32_t give(const void *host)
{
    if (!host) return 0;
    for (int k = 0; k < VARIABLE_COUNT; ++k)
        if (variables[k].host == host) return address_of(&variables[k]);
    return handle_for(host);
}

static xpc_object_t object(uint32_t guest)
{
    if (!guest) return NULL;
    if (handle_is(guest)) return handle_host(guest);
    for (int k = 0; k < VARIABLE_COUNT; ++k)
        if (address_of(&variables[k]) == guest) return (xpc_object_t)(uintptr_t)variables[k].host;
    return NULL;
}

#define X(c, n) object(A(c, n))
#define GIVE(c, value) R32(c, give(value))
#define PLACE(c) ((size_t)(int32_t)A(c, 1)) /* XPC_ARRAY_APPEND is -1 */

static void on_guest_thread(void)
{
    if (!gthread_current()) gthread_attach();
}

@interface S32XpcCopy : NSObject {
@public
    uint32_t at;
    size_t size;
}
@end
@implementation S32XpcCopy
- (void)dealloc
{
    on_guest_thread();
    gfree(at);
    [super dealloc];
}
@end

@interface S32XpcContext : NSObject {
@public
    uint32_t context, finalizer;
}
@end
@implementation S32XpcContext
- (void)dealloc
{
    if (finalizer && context) {
        on_guest_thread();
        cpu_call(finalizer, &context, 1);
    }
    [super dealloc];
}
@end

static char copy_key, context_key;
static pthread_mutex_t copies = PTHREAD_MUTEX_INITIALIZER;

static uint32_t inside(xpc_object_t of, const void *bytes, size_t size)
{
    if (!of || !bytes) return 0;
    pthread_mutex_lock(&copies);
    S32XpcCopy *copy = objc_getAssociatedObject(of, &copy_key);
    if (!copy || copy->size != size) {
        copy = [[S32XpcCopy alloc] init];
        copy->at = gmemdup(bytes, size ? size : 1);
        copy->size = size;
        objc_setAssociatedObject(of, &copy_key, copy, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
        [copy release];
    }
    const uint32_t at = copy->at;
    pthread_mutex_unlock(&copies);
    return at;
}

static uint32_t text_of(xpc_object_t of, const char *text) { return text ? inside(of, text, strlen(text) + 1) : 0; }
static uint32_t string_in(xpc_object_t o) { return o && xpc_get_type(o) == XPC_TYPE_STRING ? text_of(o, xpc_string_get_string_ptr(o)) : 0; }
static uint32_t uuid_in(xpc_object_t o) { return o && xpc_get_type(o) == XPC_TYPE_UUID ? inside(o, xpc_uuid_get_bytes(o), 16) : 0; }
static uint32_t data_in(xpc_object_t o, uint32_t size_out)
{
    if (!o || xpc_get_type(o) != XPC_TYPE_DATA) return 0;
    const size_t size = xpc_data_get_length(o);
    if (size_out) gw32(size_out, (uint32_t)size);
    return inside(o, xpc_data_get_bytes_ptr(o), size);
}

/* The program's blocks run on the queues of the host. */
static void run_plain(const void *block)
{
    on_guest_thread();
    const int main = s32_main_queue_enter();
    s32_block_invoke(s32_host_block_guest(block));
    s32_main_queue_leave(main);
}
static void run_handler(const void *block, xpc_object_t event)
{
    on_guest_thread();
    const int main = s32_main_queue_enter();
    const uint32_t guest = s32_host_block_guest(block), args[2] = {guest, give(event)};
    cpu_call(gr32(guest + 12), args, 2);
    s32_main_queue_leave(main);
}

BRIDGE(b_xpc_connection_set_event_handler)
{
    xpc_handler_t handler = s32_host_block(A(c, 1), run_handler);
    xpc_connection_set_event_handler(X(c, 0), handler);
    Block_release(handler);
}
BRIDGE(b_xpc_connection_send_barrier)
{
    dispatch_block_t barrier = s32_host_block(A(c, 1), run_plain);
    xpc_connection_send_barrier(X(c, 0), barrier);
    Block_release(barrier);
}
BRIDGE(b_xpc_connection_send_message_with_reply)
{
    xpc_handler_t handler = s32_host_block(A(c, 3), run_handler);
    xpc_connection_send_message_with_reply(X(c, 0), X(c, 1), s32_dispatch_queue_host(A(c, 2)), handler);
    Block_release(handler);
}

static S32XpcContext *context_of(xpc_object_t connection)
{
    S32XpcContext *context = objc_getAssociatedObject(connection, &context_key);
    if (context) return context;
    context = [[S32XpcContext alloc] init];
    objc_setAssociatedObject(connection, &context_key, context, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    [context release];
    return context;
}
BRIDGE(b_xpc_connection_set_context) { context_of(X(c, 0))->context = A(c, 1); }
BRIDGE(b_xpc_connection_get_context) { R32(c, context_of(X(c, 0))->context); }
BRIDGE(b_xpc_connection_set_finalizer_f) { context_of(X(c, 0))->finalizer = A(c, 1); }
BRIDGE(b_xpc_connection_get_name)
{
    xpc_object_t connection = X(c, 0);
    R32(c, text_of(connection, xpc_connection_get_name(connection)));
}

BRIDGE(b_xpc_retain)
{
    xpc_retain(X(c, 0));
    R32(c, A(c, 0));
}
BRIDGE(b_xpc_get_type) { GIVE(c, xpc_get_type(X(c, 0))); }
BRIDGE(b_xpc_copy_description)
{
    char *text = xpc_copy_description(X(c, 0));
    R32(c, text ? gstrdup(text) : 0);
    free(text);
}

BRIDGE(b_xpc_data_create_with_dispatch_data) { GIVE(c, xpc_data_create_with_dispatch_data(s32_dispatch_queue_host(A(c, 0)))); }
BRIDGE(b_xpc_data_get_bytes_ptr) { R32(c, data_in(X(c, 0), 0)); }
BRIDGE(b_xpc_string_get_string_ptr) { R32(c, string_in(X(c, 0))); }
BRIDGE(b_xpc_uuid_get_bytes) { R32(c, uuid_in(X(c, 0))); }

static void formatted(struct gcall *c, struct gva values)
{
    struct s32_buffer text;
    s32_buffer_init(&text);
    s32_format(&text, AS(c, 0), &values);
    char *whole = strndup(text.data, text.length);
    s32_buffer_free(&text);
    GIVE(c, xpc_string_create(whole));
    free(whole);
}
BRIDGE(b_xpc_string_create_with_format) { formatted(c, (struct gva){c->sp + 8}); }
BRIDGE(b_xpc_string_create_with_format_and_arguments) { formatted(c, (struct gva){A(c, 1)}); }

BRIDGE(b_xpc_array_create)
{
    xpc_object_t array = xpc_array_create(NULL, 0);
    for (uint32_t k = 0; A(c, 0) && k < A(c, 1); ++k) xpc_array_append_value(array, object(gr32(A(c, 0) + 4 * k)));
    GIVE(c, array);
}
BRIDGE(b_xpc_array_get_string) { R32(c, string_in(xpc_array_get_value(X(c, 0), PLACE(c)))); }
BRIDGE(b_xpc_array_get_uuid) { R32(c, uuid_in(xpc_array_get_value(X(c, 0), PLACE(c)))); }
BRIDGE(b_xpc_array_get_data) { R32(c, data_in(xpc_array_get_value(X(c, 0), PLACE(c)), A(c, 2))); }
BRIDGE(b_xpc_array_apply)
{
    const uint32_t block = A(c, 1);
    R32(c, xpc_array_apply(X(c, 0), ^bool(size_t index, xpc_object_t value) {
          const uint32_t args[3] = {block, (uint32_t)index, give(value)};
          return (cpu_call(gr32(block + 12), args, 3) & 0xff) != 0;
        }));
}

BRIDGE(b_xpc_dictionary_create)
{
    xpc_object_t dictionary = xpc_dictionary_create(NULL, NULL, 0);
    for (uint32_t k = 0; A(c, 0) && k < A(c, 2); ++k) xpc_dictionary_set_value(dictionary, gp(gr32(A(c, 0) + 4 * k)), object(gr32(A(c, 1) + 4 * k)));
    GIVE(c, dictionary);
}
BRIDGE(b_xpc_dictionary_get_string) { R32(c, string_in(xpc_dictionary_get_value(X(c, 0), AS(c, 1)))); }
BRIDGE(b_xpc_dictionary_get_uuid) { R32(c, uuid_in(xpc_dictionary_get_value(X(c, 0), AS(c, 1)))); }
BRIDGE(b_xpc_dictionary_get_data) { R32(c, data_in(xpc_dictionary_get_value(X(c, 0), AS(c, 1)), A(c, 2))); }
BRIDGE(b_xpc_dictionary_apply)
{
    const uint32_t block = A(c, 1);
    R32(c, xpc_dictionary_apply(X(c, 0), ^bool(const char *key, xpc_object_t value) {
          const uint32_t name = gstrdup(key), args[3] = {block, name, give(value)};
          const bool more = (cpu_call(gr32(block + 12), args, 3) & 0xff) != 0;
          gfree(name);
          return more;
        }));
}

BRIDGE(b_xpc_endpoint_create) { GIVE(c, xpc_endpoint_create(X(c, 0))); }
BRIDGE(b_xpc_connection_create) { GIVE(c, xpc_connection_create(AS(c, 0), s32_dispatch_queue_host(A(c, 1)))); }
BRIDGE(b_xpc_connection_create_mach_service) { GIVE(c, xpc_connection_create_mach_service(AS(c, 0), s32_dispatch_queue_host(A(c, 1)), (uint64_t)AQ(c, 2))); }
BRIDGE(b_xpc_connection_create_from_endpoint) { GIVE(c, xpc_connection_create_from_endpoint(X(c, 0))); }
BRIDGE(b_xpc_connection_set_target_queue) { xpc_connection_set_target_queue(X(c, 0), s32_dispatch_queue_host(A(c, 1))); }
BRIDGE(b_xpc_connection_activate) { xpc_connection_activate(X(c, 0)); }
BRIDGE(b_xpc_connection_suspend) { xpc_connection_suspend(X(c, 0)); }
BRIDGE(b_xpc_connection_resume) { xpc_connection_resume(X(c, 0)); }
BRIDGE(b_xpc_connection_send_message) { xpc_connection_send_message(X(c, 0), X(c, 1)); }
BRIDGE(b_xpc_connection_send_message_with_reply_sync) { GIVE(c, xpc_connection_send_message_with_reply_sync(X(c, 0), X(c, 1))); }
BRIDGE(b_xpc_connection_cancel) { xpc_connection_cancel(X(c, 0)); }
BRIDGE(b_xpc_connection_get_euid) { R32(c, (uint32_t)xpc_connection_get_euid(X(c, 0))); }
BRIDGE(b_xpc_connection_get_egid) { R32(c, (uint32_t)xpc_connection_get_egid(X(c, 0))); }
BRIDGE(b_xpc_connection_get_pid) { R32(c, (uint32_t)xpc_connection_get_pid(X(c, 0))); }
BRIDGE(b_xpc_connection_get_asid) { R32(c, (uint32_t)xpc_connection_get_asid(X(c, 0))); }
BRIDGE(b_xpc_release) { xpc_release(X(c, 0)); }
BRIDGE(b_xpc_copy) { GIVE(c, xpc_copy(X(c, 0))); }
BRIDGE(b_xpc_equal) { R32(c, (uint32_t)xpc_equal(X(c, 0), X(c, 1))); }
BRIDGE(b_xpc_hash) { R32(c, (uint32_t)xpc_hash(X(c, 0))); }
BRIDGE(b_xpc_null_create) { GIVE(c, xpc_null_create()); }
BRIDGE(b_xpc_bool_create) { GIVE(c, xpc_bool_create((bool)(A(c, 0) & 0xff))); }
BRIDGE(b_xpc_bool_get_value) { R32(c, (uint32_t)xpc_bool_get_value(X(c, 0))); }
BRIDGE(b_xpc_int64_create) { GIVE(c, xpc_int64_create(AQ(c, 0))); }
BRIDGE(b_xpc_int64_get_value) { R64(c, (uint64_t)xpc_int64_get_value(X(c, 0))); }
BRIDGE(b_xpc_uint64_create) { GIVE(c, xpc_uint64_create((uint64_t)AQ(c, 0))); }
BRIDGE(b_xpc_uint64_get_value) { R64(c, (uint64_t)xpc_uint64_get_value(X(c, 0))); }
BRIDGE(b_xpc_double_create) { GIVE(c, xpc_double_create(AD(c, 0))); }
BRIDGE(b_xpc_double_get_value) { RD(c, xpc_double_get_value(X(c, 0))); }
BRIDGE(b_xpc_date_create) { GIVE(c, xpc_date_create(AQ(c, 0))); }
BRIDGE(b_xpc_date_create_from_current) { GIVE(c, xpc_date_create_from_current()); }
BRIDGE(b_xpc_date_get_value) { R64(c, (uint64_t)xpc_date_get_value(X(c, 0))); }
BRIDGE(b_xpc_data_create) { GIVE(c, xpc_data_create(AP(c, 0), A(c, 1))); }
BRIDGE(b_xpc_data_get_length) { R32(c, (uint32_t)xpc_data_get_length(X(c, 0))); }
BRIDGE(b_xpc_data_get_bytes) { R32(c, (uint32_t)xpc_data_get_bytes(X(c, 0), AP(c, 1), A(c, 2), A(c, 3))); }
BRIDGE(b_xpc_string_create) { GIVE(c, xpc_string_create(AS(c, 0))); }
BRIDGE(b_xpc_string_get_length) { R32(c, (uint32_t)xpc_string_get_length(X(c, 0))); }
BRIDGE(b_xpc_uuid_create) { GIVE(c, xpc_uuid_create(AP(c, 0))); }
BRIDGE(b_xpc_fd_create) { GIVE(c, xpc_fd_create((int)A(c, 0))); }
BRIDGE(b_xpc_fd_dup) { R32(c, (uint32_t)xpc_fd_dup(X(c, 0))); }
BRIDGE(b_xpc_array_set_value) { xpc_array_set_value(X(c, 0), PLACE(c), X(c, 2)); }
BRIDGE(b_xpc_array_append_value) { xpc_array_append_value(X(c, 0), X(c, 1)); }
BRIDGE(b_xpc_array_get_count) { R32(c, (uint32_t)xpc_array_get_count(X(c, 0))); }
BRIDGE(b_xpc_array_get_value) { GIVE(c, xpc_array_get_value(X(c, 0), PLACE(c))); }
BRIDGE(b_xpc_array_set_bool) { xpc_array_set_bool(X(c, 0), PLACE(c), (bool)(A(c, 2) & 0xff)); }
BRIDGE(b_xpc_array_set_int64) { xpc_array_set_int64(X(c, 0), PLACE(c), AQ(c, 2)); }
BRIDGE(b_xpc_array_set_uint64) { xpc_array_set_uint64(X(c, 0), PLACE(c), (uint64_t)AQ(c, 2)); }
BRIDGE(b_xpc_array_set_double) { xpc_array_set_double(X(c, 0), PLACE(c), AD(c, 2)); }
BRIDGE(b_xpc_array_set_date) { xpc_array_set_date(X(c, 0), PLACE(c), AQ(c, 2)); }
BRIDGE(b_xpc_array_set_data) { xpc_array_set_data(X(c, 0), PLACE(c), AP(c, 2), A(c, 3)); }
BRIDGE(b_xpc_array_set_string) { xpc_array_set_string(X(c, 0), PLACE(c), AS(c, 2)); }
BRIDGE(b_xpc_array_set_uuid) { xpc_array_set_uuid(X(c, 0), PLACE(c), AP(c, 2)); }
BRIDGE(b_xpc_array_set_fd) { xpc_array_set_fd(X(c, 0), PLACE(c), (int)A(c, 2)); }
BRIDGE(b_xpc_array_set_connection) { xpc_array_set_connection(X(c, 0), PLACE(c), X(c, 2)); }
BRIDGE(b_xpc_array_get_bool) { R32(c, (uint32_t)xpc_array_get_bool(X(c, 0), PLACE(c))); }
BRIDGE(b_xpc_array_get_int64) { R64(c, (uint64_t)xpc_array_get_int64(X(c, 0), PLACE(c))); }
BRIDGE(b_xpc_array_get_uint64) { R64(c, (uint64_t)xpc_array_get_uint64(X(c, 0), PLACE(c))); }
BRIDGE(b_xpc_array_get_double) { RD(c, xpc_array_get_double(X(c, 0), PLACE(c))); }
BRIDGE(b_xpc_array_get_date) { R64(c, (uint64_t)xpc_array_get_date(X(c, 0), PLACE(c))); }
BRIDGE(b_xpc_array_dup_fd) { R32(c, (uint32_t)xpc_array_dup_fd(X(c, 0), PLACE(c))); }
BRIDGE(b_xpc_array_create_connection) { GIVE(c, xpc_array_create_connection(X(c, 0), PLACE(c))); }
BRIDGE(b_xpc_array_get_dictionary) { GIVE(c, xpc_array_get_dictionary(X(c, 0), PLACE(c))); }
BRIDGE(b_xpc_array_get_array) { GIVE(c, xpc_array_get_array(X(c, 0), PLACE(c))); }
BRIDGE(b_xpc_dictionary_create_reply) { GIVE(c, xpc_dictionary_create_reply(X(c, 0))); }
BRIDGE(b_xpc_dictionary_set_value) { xpc_dictionary_set_value(X(c, 0), AS(c, 1), X(c, 2)); }
BRIDGE(b_xpc_dictionary_get_value) { GIVE(c, xpc_dictionary_get_value(X(c, 0), AS(c, 1))); }
BRIDGE(b_xpc_dictionary_get_count) { R32(c, (uint32_t)xpc_dictionary_get_count(X(c, 0))); }
BRIDGE(b_xpc_dictionary_get_remote_connection) { GIVE(c, xpc_dictionary_get_remote_connection(X(c, 0))); }
BRIDGE(b_xpc_dictionary_set_bool) { xpc_dictionary_set_bool(X(c, 0), AS(c, 1), (bool)(A(c, 2) & 0xff)); }
BRIDGE(b_xpc_dictionary_set_int64) { xpc_dictionary_set_int64(X(c, 0), AS(c, 1), AQ(c, 2)); }
BRIDGE(b_xpc_dictionary_set_uint64) { xpc_dictionary_set_uint64(X(c, 0), AS(c, 1), (uint64_t)AQ(c, 2)); }
BRIDGE(b_xpc_dictionary_set_double) { xpc_dictionary_set_double(X(c, 0), AS(c, 1), AD(c, 2)); }
BRIDGE(b_xpc_dictionary_set_date) { xpc_dictionary_set_date(X(c, 0), AS(c, 1), AQ(c, 2)); }
BRIDGE(b_xpc_dictionary_set_data) { xpc_dictionary_set_data(X(c, 0), AS(c, 1), AP(c, 2), A(c, 3)); }
BRIDGE(b_xpc_dictionary_set_string) { xpc_dictionary_set_string(X(c, 0), AS(c, 1), AS(c, 2)); }
BRIDGE(b_xpc_dictionary_set_uuid) { xpc_dictionary_set_uuid(X(c, 0), AS(c, 1), AP(c, 2)); }
BRIDGE(b_xpc_dictionary_set_fd) { xpc_dictionary_set_fd(X(c, 0), AS(c, 1), (int)A(c, 2)); }
BRIDGE(b_xpc_dictionary_set_connection) { xpc_dictionary_set_connection(X(c, 0), AS(c, 1), X(c, 2)); }
BRIDGE(b_xpc_dictionary_get_bool) { R32(c, (uint32_t)xpc_dictionary_get_bool(X(c, 0), AS(c, 1))); }
BRIDGE(b_xpc_dictionary_get_int64) { R64(c, (uint64_t)xpc_dictionary_get_int64(X(c, 0), AS(c, 1))); }
BRIDGE(b_xpc_dictionary_get_uint64) { R64(c, (uint64_t)xpc_dictionary_get_uint64(X(c, 0), AS(c, 1))); }
BRIDGE(b_xpc_dictionary_get_double) { RD(c, xpc_dictionary_get_double(X(c, 0), AS(c, 1))); }
BRIDGE(b_xpc_dictionary_get_date) { R64(c, (uint64_t)xpc_dictionary_get_date(X(c, 0), AS(c, 1))); }
BRIDGE(b_xpc_dictionary_dup_fd) { R32(c, (uint32_t)xpc_dictionary_dup_fd(X(c, 0), AS(c, 1))); }
BRIDGE(b_xpc_dictionary_create_connection) { GIVE(c, xpc_dictionary_create_connection(X(c, 0), AS(c, 1))); }
BRIDGE(b_xpc_dictionary_get_dictionary) { GIVE(c, xpc_dictionary_get_dictionary(X(c, 0), AS(c, 1))); }
BRIDGE(b_xpc_dictionary_get_array) { GIVE(c, xpc_dictionary_get_array(X(c, 0), AS(c, 1))); }
BRIDGE(b_xpc_transaction_begin) { xpc_transaction_begin(); }
BRIDGE(b_xpc_transaction_end) { xpc_transaction_end(); }

static void init_error_key(uint32_t address) { gw32(address, gstrdup(XPC_ERROR_KEY_DESCRIPTION)); }
static void init_event_key(uint32_t address) { gw32(address, gstrdup(XPC_EVENT_KEY_NAME)); }

static const struct bridge_def defs[] = {
#define D(name) BFN("_" #name, b_##name)
    D(xpc_endpoint_create), D(xpc_connection_create), D(xpc_connection_create_mach_service), D(xpc_connection_create_from_endpoint),
    D(xpc_connection_set_target_queue), D(xpc_connection_activate), D(xpc_connection_suspend), D(xpc_connection_resume),
    D(xpc_connection_send_message), D(xpc_connection_send_message_with_reply_sync), D(xpc_connection_cancel), D(xpc_connection_get_euid),
    D(xpc_connection_get_egid), D(xpc_connection_get_pid), D(xpc_connection_get_asid), D(xpc_release), D(xpc_copy), D(xpc_equal), D(xpc_hash),
    D(xpc_null_create), D(xpc_bool_create), D(xpc_bool_get_value), D(xpc_int64_create), D(xpc_int64_get_value), D(xpc_uint64_create),
    D(xpc_uint64_get_value), D(xpc_double_create), D(xpc_double_get_value), D(xpc_date_create), D(xpc_date_create_from_current),
    D(xpc_date_get_value), D(xpc_data_create), D(xpc_data_get_length), D(xpc_data_get_bytes), D(xpc_string_create), D(xpc_string_get_length),
    D(xpc_uuid_create), D(xpc_fd_create), D(xpc_fd_dup), D(xpc_array_set_value), D(xpc_array_append_value), D(xpc_array_get_count),
    D(xpc_array_get_value), D(xpc_array_set_bool), D(xpc_array_set_int64), D(xpc_array_set_uint64), D(xpc_array_set_double), D(xpc_array_set_date),
    D(xpc_array_set_data), D(xpc_array_set_string), D(xpc_array_set_uuid), D(xpc_array_set_fd), D(xpc_array_set_connection), D(xpc_array_get_bool),
    D(xpc_array_get_int64), D(xpc_array_get_uint64), D(xpc_array_get_double), D(xpc_array_get_date), D(xpc_array_dup_fd),
    D(xpc_array_create_connection), D(xpc_array_get_dictionary), D(xpc_array_get_array), D(xpc_dictionary_create_reply), D(xpc_dictionary_set_value),
    D(xpc_dictionary_get_value), D(xpc_dictionary_get_count), D(xpc_dictionary_get_remote_connection), D(xpc_dictionary_set_bool),
    D(xpc_dictionary_set_int64), D(xpc_dictionary_set_uint64), D(xpc_dictionary_set_double), D(xpc_dictionary_set_date), D(xpc_dictionary_set_data),
    D(xpc_dictionary_set_string), D(xpc_dictionary_set_uuid), D(xpc_dictionary_set_fd), D(xpc_dictionary_set_connection), D(xpc_dictionary_get_bool),
    D(xpc_dictionary_get_int64), D(xpc_dictionary_get_uint64), D(xpc_dictionary_get_double), D(xpc_dictionary_get_date), D(xpc_dictionary_dup_fd),
    D(xpc_dictionary_create_connection), D(xpc_dictionary_get_dictionary), D(xpc_dictionary_get_array), D(xpc_transaction_begin),
    D(xpc_transaction_end), D(xpc_retain), D(xpc_get_type), D(xpc_copy_description), D(xpc_connection_set_event_handler),
    D(xpc_connection_send_barrier), D(xpc_connection_send_message_with_reply), D(xpc_connection_set_context), D(xpc_connection_get_context),
    D(xpc_connection_set_finalizer_f), D(xpc_connection_get_name), D(xpc_data_create_with_dispatch_data), D(xpc_data_get_bytes_ptr),
    D(xpc_string_create_with_format), D(xpc_string_create_with_format_and_arguments), D(xpc_string_get_string_ptr), D(xpc_uuid_get_bytes),
    D(xpc_array_create), D(xpc_array_apply), D(xpc_array_get_data), D(xpc_array_get_string), D(xpc_array_get_uuid), D(xpc_dictionary_create),
    D(xpc_dictionary_apply), D(xpc_dictionary_get_data), D(xpc_dictionary_get_string), D(xpc_dictionary_get_uuid),
#undef X
#define X(name) BDATA("__" #name, 64, NULL),
    VARIABLES(X)
    BDATA("__xpc_error_key_description", 4, init_error_key), BDATA("__xpc_event_key_name", 4, init_event_key),
};

void bridge_xpc_register(void) { bridge_register(defs, sizeof(defs) / sizeof(defs[0])); }
