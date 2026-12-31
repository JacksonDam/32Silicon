// target: 10.13
// XPC objects of every type, and a conversation between two ends of a connection inside one program.
#include <dispatch/dispatch.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <uuid/uuid.h>
#include <xpc/xpc.h>

static const char *type_name(xpc_object_t o)
{
    const xpc_type_t type = xpc_get_type(o);
#define T(name) if (type == XPC_TYPE_##name) return #name;
    T(CONNECTION) T(ENDPOINT) T(NULL) T(BOOL) T(INT64) T(UINT64) T(DOUBLE) T(DATE) T(DATA) T(STRING) T(UUID) T(FD) T(ARRAY) T(DICTIONARY) T(ERROR)
    return "unknown";
}

static void values(void)
{
    xpc_object_t all[] = {
        xpc_null_create(), xpc_bool_create(true), xpc_int64_create(-5000000000ll), xpc_uint64_create(18000000000000000000ull), xpc_double_create(2.5),
        xpc_date_create(1000000000000000000ll), xpc_data_create("some bytes", 10), xpc_string_create("a string"),
        xpc_uuid_create((uint8_t[16]){1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16}), xpc_string_create_with_format("%s %d %.1f", "formatted", 42, 0.5),
    };
    const size_t count = sizeof(all) / sizeof(all[0]);
    for (size_t k = 0; k < count; ++k) printf("%s ", type_name(all[k]));
    printf("\n");
    printf("%d %lld %llu %g %lld\n", xpc_bool_get_value(all[1]), (long long)xpc_int64_get_value(all[2]), (unsigned long long)xpc_uint64_get_value(all[3]),
           xpc_double_get_value(all[4]), (long long)xpc_date_get_value(all[5]));
    printf("%d %.10s %s %d %s\n", (int)xpc_data_get_length(all[6]), (const char *)xpc_data_get_bytes_ptr(all[6]), xpc_string_get_string_ptr(all[7]),
           (int)xpc_string_get_length(all[7]), xpc_string_get_string_ptr(all[9]));
    char part[8] = "";
    printf("part %d %s, uuid %d\n", (int)xpc_data_get_bytes(all[6], part, 5, 5), part, xpc_uuid_get_bytes(all[8])[15]);
    printf("same pointer %d\n", xpc_string_get_string_ptr(all[7]) == xpc_string_get_string_ptr(all[7]));
    printf("bools %d %d\n", xpc_bool_create(true) == XPC_BOOL_TRUE, xpc_bool_get_value(XPC_BOOL_FALSE));
    xpc_object_t twin = xpc_copy(all[7]), now = xpc_date_create_from_current();
    printf("equal %d %d hash %d now %d\n", xpc_equal(twin, all[7]), xpc_equal(twin, all[9]), xpc_hash(twin) == xpc_hash(all[7]),
           llabs(xpc_date_get_value(now) / 1000000000 - (long long)time(NULL)) < 5);
    xpc_release(twin);
    xpc_release(now);

    xpc_object_t array = xpc_array_create(all, count);
    xpc_array_append_value(array, all[7]);
    printf("array %d", (int)xpc_array_get_count(array));
    xpc_array_set_value(array, 0, all[4]);
    printf(" %s\n", type_name(xpc_array_get_value(array, 0)));
    size_t size = 0;
    printf("%d %lld %llu %g %lld %s", xpc_array_get_bool(array, 1), (long long)xpc_array_get_int64(array, 2), (unsigned long long)xpc_array_get_uint64(array, 3),
           xpc_array_get_double(array, 4), (long long)xpc_array_get_date(array, 5), xpc_array_get_string(array, 7));
    printf(" %.4s", (const char *)xpc_array_get_data(array, 6, &size));
    printf(" %d %d %d\n", (int)size, xpc_array_get_uuid(array, 8)[1], xpc_array_get_string(array, 6) == NULL);
    __block int seen = 0;
    const bool whole = xpc_array_apply(array, ^bool(size_t index, xpc_object_t value) {
        seen += type_name(value) != NULL;
        return index < 3;
    });
    printf("applied %d %d\n", whole, seen);
    xpc_release(array);

    array = xpc_array_create(NULL, 0);
    xpc_array_set_bool(array, XPC_ARRAY_APPEND, true);
    xpc_array_set_int64(array, XPC_ARRAY_APPEND, -1);
    xpc_array_set_uint64(array, XPC_ARRAY_APPEND, 1ull << 40);
    xpc_array_set_double(array, XPC_ARRAY_APPEND, -0.25);
    xpc_array_set_date(array, XPC_ARRAY_APPEND, 77);
    xpc_array_set_data(array, XPC_ARRAY_APPEND, "data", 4);
    xpc_array_set_string(array, XPC_ARRAY_APPEND, "text");
    xpc_array_set_uuid(array, XPC_ARRAY_APPEND, (uint8_t[16]){9});
    printf("%d: %d %lld %llu %g %lld %s\n", (int)xpc_array_get_count(array), xpc_array_get_bool(array, 0), (long long)xpc_array_get_int64(array, 1),
           (unsigned long long)xpc_array_get_uint64(array, 2), xpc_array_get_double(array, 3), (long long)xpc_array_get_date(array, 4), xpc_array_get_string(array, 6));

    const char *keys[] = {"one", "two"};
    xpc_object_t dictionary = xpc_dictionary_create(keys, &all[6], 2);
    xpc_dictionary_set_bool(dictionary, "bool", true);
    xpc_dictionary_set_int64(dictionary, "int", -9);
    xpc_dictionary_set_uint64(dictionary, "uint", 9);
    xpc_dictionary_set_double(dictionary, "double", 1.25);
    xpc_dictionary_set_date(dictionary, "date", 88);
    xpc_dictionary_set_data(dictionary, "data", "abcdef", 6);
    xpc_dictionary_set_string(dictionary, "string", "in here");
    xpc_dictionary_set_uuid(dictionary, "uuid", (uint8_t[16]){3});
    xpc_dictionary_set_value(dictionary, "array", array);
    printf("dictionary %d %s %d %lld %llu %g %lld", (int)xpc_dictionary_get_count(dictionary), xpc_dictionary_get_string(dictionary, "two"),
           xpc_dictionary_get_bool(dictionary, "bool"), (long long)xpc_dictionary_get_int64(dictionary, "int"),
           (unsigned long long)xpc_dictionary_get_uint64(dictionary, "uint"), xpc_dictionary_get_double(dictionary, "double"),
           (long long)xpc_dictionary_get_date(dictionary, "date"));
    printf(" %.6s", (const char *)xpc_dictionary_get_data(dictionary, "data", &size));
    printf(" %d %s %d\n", (int)size, xpc_dictionary_get_string(dictionary, "string"), xpc_dictionary_get_uuid(dictionary, "uuid")[0]);
    printf("nothing %d %d %lld\n", xpc_dictionary_get_value(dictionary, "none") == NULL, xpc_dictionary_get_string(dictionary, "none") == NULL,
           (long long)xpc_dictionary_get_int64(dictionary, "none"));
    printf("inside %d %d\n", (int)xpc_array_get_count(xpc_dictionary_get_array(dictionary, "array")), xpc_dictionary_get_dictionary(dictionary, "array") == NULL);
    xpc_dictionary_set_value(dictionary, "array", NULL);
    seen = 0;
    xpc_dictionary_apply(dictionary, ^bool(const char *key, xpc_object_t value) {
        seen += (int)strlen(key) + (xpc_get_type(value) == XPC_TYPE_STRING ? 100 : 0);
        return true;
    });
    printf("applied %d\n", seen);
    xpc_array_append_value(array, dictionary);
    printf("nested %d %d\n", (int)xpc_dictionary_get_count(xpc_array_get_dictionary(array, 8)), xpc_array_get_array(array, 8) == NULL);

    int ends[2];
    pipe(ends);
    xpc_object_t file = xpc_fd_create(ends[1]);
    xpc_dictionary_set_fd(dictionary, "file", ends[1]);
    xpc_array_set_fd(array, XPC_ARRAY_APPEND, ends[1]);
    const int copies[3] = {xpc_fd_dup(file), xpc_dictionary_dup_fd(dictionary, "file"), xpc_array_dup_fd(array, 9)};
    for (int k = 0; k < 3; ++k) write(copies[k], "abc" + k, 1);
    char got[4] = "";
    read(ends[0], got, 3);
    printf("files %s %s\n", type_name(file), got);
    xpc_release(file);

    dispatch_data_t pieces = dispatch_data_create("in pieces", 9, NULL, DISPATCH_DATA_DESTRUCTOR_DEFAULT);
    xpc_object_t data = xpc_data_create_with_dispatch_data(pieces);
    dispatch_release(pieces);
    printf("%.9s\n", (const char *)xpc_data_get_bytes_ptr(data));
    char *description = xpc_copy_description(data);
    printf("described %d\n", strstr(description, "data") != NULL);
    free(description);
    xpc_release(data);
    xpc_release(array);
    xpc_retain(dictionary);
    xpc_release(dictionary);
    printf("kept %d\n", (int)xpc_dictionary_get_count(dictionary));
    xpc_release(dictionary);
    for (size_t k = 0; k < count; ++k) xpc_release(all[k]);
}

static dispatch_semaphore_t ended;
static void finished(void *context)
{
    printf("finalizer %s\n", (const char *)context);
    dispatch_semaphore_signal(ended);
}

static void conversation(void)
{
    dispatch_queue_t queue = dispatch_queue_create("server", NULL), client_queue = dispatch_queue_create("client", NULL);
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    ended = dispatch_semaphore_create(0);
    __block int messages = 0, server_ended = 0, client_ended = 0;
    xpc_connection_t listener = xpc_connection_create(NULL, queue);
    xpc_connection_set_event_handler(listener, ^(xpc_object_t peer) {
        if (xpc_get_type(peer) != XPC_TYPE_CONNECTION) return;
        printf("a peer, from this program %d\n", xpc_connection_get_pid(peer) == getpid() && xpc_connection_get_euid(peer) == geteuid() && xpc_connection_get_egid(peer) == getegid() && xpc_connection_get_asid(peer) > 0);
        xpc_connection_set_event_handler(peer, ^(xpc_object_t event) {
            if (xpc_get_type(event) == XPC_TYPE_ERROR) {
                server_ended = event == XPC_ERROR_CONNECTION_INVALID && xpc_dictionary_get_string(event, XPC_ERROR_KEY_DESCRIPTION) != NULL;
                dispatch_semaphore_signal(done);
                return;
            }
            ++messages;
            xpc_object_t reply = xpc_dictionary_create_reply(event);
            if (!reply) return;
            xpc_dictionary_set_int64(reply, "twice", 2 * xpc_dictionary_get_int64(event, "number"));
            xpc_dictionary_set_string(reply, "said", xpc_dictionary_get_string(event, "text"));
            xpc_connection_send_message(xpc_dictionary_get_remote_connection(event), reply);
            xpc_release(reply);
        });
        xpc_connection_resume(peer);
    });
    xpc_connection_resume(listener);

    xpc_endpoint_t endpoint = xpc_endpoint_create(listener);
    printf("%s\n", type_name(endpoint));
    xpc_connection_t client = xpc_connection_create_from_endpoint(endpoint);
    xpc_release(endpoint);
    xpc_connection_set_target_queue(client, client_queue);
    printf("no name %d\n", xpc_connection_get_name(client) == NULL);
    char *context = "of the client";
    xpc_connection_set_context(client, context);
    xpc_connection_set_finalizer_f(client, finished);
    printf("context %d\n", xpc_connection_get_context(client) == context);
    xpc_connection_set_event_handler(client, ^(xpc_object_t event) {
        client_ended = event == XPC_ERROR_CONNECTION_INVALID;
        dispatch_semaphore_signal(done);
    });
    xpc_connection_resume(client);

    xpc_object_t message = xpc_dictionary_create(NULL, NULL, 0);
    xpc_dictionary_set_int64(message, "number", 21);
    xpc_dictionary_set_string(message, "text", "hello");
    xpc_connection_send_message(client, message);
    xpc_object_t reply = xpc_connection_send_message_with_reply_sync(client, message);
    printf("reply %lld %s\n", (long long)xpc_dictionary_get_int64(reply, "twice"), xpc_dictionary_get_string(reply, "said"));
    xpc_release(reply);
    xpc_dictionary_set_int64(message, "number", 4000000000ll);
    xpc_connection_send_message_with_reply(client, message, client_queue, ^(xpc_object_t answer) {
        printf("later %lld\n", (long long)xpc_dictionary_get_int64(answer, "twice"));
        dispatch_semaphore_signal(done);
    });
    dispatch_semaphore_wait(done, DISPATCH_TIME_FOREVER);
    xpc_connection_send_barrier(client, ^{ dispatch_semaphore_signal(done); });
    dispatch_semaphore_wait(done, DISPATCH_TIME_FOREVER);
    xpc_connection_suspend(client);
    xpc_connection_resume(client);
    xpc_connection_cancel(client);
    dispatch_semaphore_wait(done, DISPATCH_TIME_FOREVER);
    dispatch_semaphore_wait(done, DISPATCH_TIME_FOREVER);
    printf("messages %d, ended %d %d\n", messages, server_ended, client_ended);
    xpc_release(message);
    xpc_release(client);
    dispatch_semaphore_wait(ended, DISPATCH_TIME_FOREVER);
    xpc_connection_cancel(listener);
}

static int finals;
static void counted(void *context)
{
    finals += context ? 1 : 100;
    dispatch_semaphore_signal(ended);
}

/* a finalizer is for a context: without one it isn't called */
static void finalizers(void)
{
    int context = 0;
    for (int k = 0; k < 3; ++k) {
        xpc_connection_t connection = xpc_connection_create("com.example.nosuch", NULL);
        xpc_connection_set_finalizer_f(connection, counted);
        if (k) xpc_connection_set_context(connection, &context);
        if (k == 1) xpc_connection_set_context(connection, NULL);
        xpc_connection_set_event_handler(connection, ^(xpc_object_t event) { (void)event; });
        xpc_connection_resume(connection);
        xpc_connection_cancel(connection);
        xpc_release(connection);
    }
    dispatch_semaphore_wait(ended, DISPATCH_TIME_FOREVER);
    dispatch_semaphore_wait(ended, dispatch_time(DISPATCH_TIME_NOW, 200000000));
    printf("finalizers %d\n", finals);
}

static xpc_object_t written(const char *format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    xpc_object_t text = xpc_string_create_with_format_and_arguments(format, arguments);
    va_end(arguments);
    return text;
}

static void finish(xpc_connection_t connection)
{
    xpc_connection_set_event_handler(connection, ^(xpc_object_t event) { (void)event; });
    xpc_connection_activate(connection);
    xpc_connection_cancel(connection);
    xpc_release(connection);
}

static void in_containers(void)
{
    xpc_object_t text = written("%d of %s, %.2f %lld", 3, "four", 0.25, 5000000000ll);
    printf("%s\n", xpc_string_get_string_ptr(text));
    xpc_release(text);
    xpc_connection_t listener = xpc_connection_create(NULL, NULL), mach = xpc_connection_create_mach_service("com.example.nosuch", NULL, 0);
    xpc_object_t dictionary = xpc_dictionary_create(NULL, NULL, 0), array = xpc_array_create(NULL, 0);
    xpc_dictionary_set_connection(dictionary, "way", listener);
    xpc_array_append_value(array, xpc_dictionary_get_value(dictionary, "way"));
    xpc_array_set_connection(array, 0, listener);
    printf("ways %s %s\n", type_name(xpc_dictionary_get_value(dictionary, "way")), type_name(xpc_array_get_value(array, 0)));
    xpc_connection_t first = xpc_dictionary_create_connection(dictionary, "way"), second = xpc_array_create_connection(array, 0);
    printf("ends %s %s, none %d\n", type_name(first), type_name(second), xpc_dictionary_create_connection(dictionary, "other") == NULL);
    printf("service %s\n", xpc_connection_get_name(mach));
    finish(first);
    finish(second);
    finish(mach);
    finish(listener);
    xpc_release(dictionary);
    xpc_release(array);
    xpc_transaction_begin();
    xpc_transaction_end();
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    values();
    in_containers();
    conversation();
    finalizers();
    printf("%s\n", XPC_ERROR_KEY_DESCRIPTION);
    return 0;
}
