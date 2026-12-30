/* The calls below IOKitLib as iokitmig.h declares them: properties and matching tables travel as serialized text. */
#pragma clang diagnostic ignored "-Wdeprecated-declarations"

#include "bridge.h"
#include "handles.h"
#include "iokit.h"

#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOCFUnserialize.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/IOKitServer.h>
#include <mach/mach.h>

void bridge_forward(const char *name, uint32_t *id, struct gcall *c);

enum { INBAND = 4096, MAX_SCALARS = 16, BSD_NAME_MATCHING = 101 };

static uint32_t call(const char *name, const uint32_t *args, unsigned count)
{
    uint32_t function = bridge_lookup(name);
    return function ? (uint32_t)cpu_call(function, args, count) : (uint32_t)kIOReturnUnsupported;
}

#define SAME(mig, public)                       \
    BRIDGE(m_##mig)                             \
    {                                           \
        static uint32_t id;                     \
        bridge_forward("_" #public, &id, c);    \
    }

SAME(object_get_class, IOObjectGetClass)
SAME(registry_create_iterator, IORegistryCreateIterator)
SAME(registry_iterator_enter_entry, IORegistryIteratorEnterEntry)
SAME(registry_iterator_exit_entry, IORegistryIteratorExitEntry)
SAME(registry_entry_get_name, IORegistryEntryGetName)
SAME(registry_entry_get_name_in_plane, IORegistryEntryGetNameInPlane)
SAME(registry_entry_get_location_in_plane, IORegistryEntryGetLocationInPlane)
SAME(registry_entry_get_path, IORegistryEntryGetPath)
SAME(registry_entry_get_property_bytes, IORegistryEntryGetProperty)
SAME(registry_entry_get_child_iterator, IORegistryEntryGetChildIterator)
SAME(registry_entry_get_parent_iterator, IORegistryEntryGetParentIterator)
SAME(registry_entry_create_iterator, IORegistryEntryCreateIterator)
SAME(registry_entry_get_registry_entry_id, IORegistryEntryGetRegistryEntryID)
SAME(service_open, IOServiceOpen)
SAME(service_close, IOServiceClose)
SAME(service_request_probe, IOServiceRequestProbe)
SAME(connect_get_service, IOConnectGetService)
SAME(connect_set_notification_port, IOConnectSetNotificationPort)
SAME(connect_map_memory, IOConnectMapMemory)
SAME(connect_map_memory_into_task, IOConnectMapMemory64)
SAME(connect_unmap_memory, IOConnectUnmapMemory)
SAME(connect_unmap_memory_from_task, IOConnectUnmapMemory64)
SAME(connect_add_client, IOConnectAddClient)
SAME(catalog_get_data, IOCatalogueGetData)

BRIDGE(m_unsupported) { R32(c, (uint32_t)kIOReturnUnsupported); }
BRIDGE(m_not_privileged) { R32(c, (uint32_t)kIOReturnNotPrivileged); }

static int alive(uint32_t port)
{
    mach_port_type_t type = 0;
    return iokit_made(port) || (port && mach_port_type(mach_task_self(), port, &type) == KERN_SUCCESS);
}

#define NEEDS_PORT(c)                      \
    if (!alive(A(c, 0))) {                 \
        R32(c, MACH_SEND_INVALID_DEST);    \
        return;                            \
    }

static void answer(struct gcall *c, unsigned out, uint32_t value, int32_t missing)
{
    if (A(c, out)) gw32(A(c, out), value);
    R32(c, value ? KERN_SUCCESS : (uint32_t)missing);
}

BRIDGE(m_object_conforms_to)
{
    NEEDS_PORT(c)
    uint32_t args[] = {A(c, 0), A(c, 1)}, yes = call("_IOObjectConformsTo", args, 2);
    if (A(c, 2)) gw32(A(c, 2), yes);
    R32(c, KERN_SUCCESS);
}

BRIDGE(m_object_get_retain_count)
{
    NEEDS_PORT(c)
    if (A(c, 1)) gw32(A(c, 1), call("_IOObjectGetRetainCount", c->args, 1));
    R32(c, KERN_SUCCESS);
}

BRIDGE(m_iterator_next)
{
    NEEDS_PORT(c)
    answer(c, 1, call("_IOIteratorNext", c->args, 1), kIOReturnNoDevice);
}

BRIDGE(m_iterator_reset)
{
    NEEDS_PORT(c)
    call("_IOIteratorReset", c->args, 1);
    R32(c, KERN_SUCCESS);
}

BRIDGE(m_iterator_is_valid)
{
    NEEDS_PORT(c)
    if (A(c, 1)) gw32(A(c, 1), call("_IOIteratorIsValid", c->args, 1));
    R32(c, KERN_SUCCESS);
}

BRIDGE(m_registry_entry_from_path) { answer(c, 2, IORegistryEntryFromPath(A(c, 0), AS(c, 1)), KERN_SUCCESS); }
BRIDGE(m_registry_get_root_entry) { answer(c, 1, IORegistryGetRootEntry(A(c, 0)), kIOReturnNoDevice); }

BRIDGE(m_registry_entry_in_plane)
{
    NEEDS_PORT(c)
    if (A(c, 2)) gw32(A(c, 2), call("_IORegistryEntryInPlane", c->args, 2));
    R32(c, KERN_SUCCESS);
}

BRIDGE(m_service_wait_quiet)
{
    mach_timespec_t wait = {A(c, 1), (clock_res_t)A(c, 2)};
    R32(c, (uint32_t)IOServiceWaitQuiet(A(c, 0), &wait));
}

BRIDGE(m_service_get_busy_state)
{
    uint32_t busy = 0;
    kern_return_t r = IOServiceGetBusyState(A(c, 0), &busy);
    if (r == KERN_SUCCESS && A(c, 1)) gw32(A(c, 1), busy);
    R32(c, (uint32_t)r);
}

BRIDGE(m_service_get_state)
{
    uint32_t busy = 0;
    kern_return_t r = IOServiceGetBusyState(A(c, 0), &busy);
    if (r == KERN_SUCCESS) {
        /* registered, matched and first published */
        if (A(c, 1)) gw64(A(c, 1), 0x1e);
        if (A(c, 2)) gw32(A(c, 2), busy);
        if (A(c, 3)) gw64(A(c, 3), 0);
    }
    R32(c, (uint32_t)r);
}

/* the text goes into pages of its own, as the caller gives them back with vm_deallocate */
static void give_text(struct gcall *c, CFTypeRef value, unsigned out, unsigned count, int32_t error)
{
    CFDataRef text = iokit_serialize(value);
    if (!text) {
        R32(c, (uint32_t)error);
        return;
    }
    uint32_t size = (uint32_t)CFDataGetLength(text), pages = gmem_map(0, size, GPROT_RW, 0);
    if (pages) {
        memcpy(g2h(pages), CFDataGetBytePtr(text), size);
        if (A(c, out)) gw32(A(c, out), pages);
        if (A(c, count)) gw32(A(c, count), size);
    }
    CFRelease(text);
    R32(c, pages ? KERN_SUCCESS : (uint32_t)kIOReturnNoMemory);
}

static CFTypeRef read_text(uint32_t text, uint32_t size)
{
    if (!text) return NULL;
    char *copy = calloc(1, (size_t)size + 1);
    memcpy(copy, g2h(text), size);
    CFTypeRef value = IOCFUnserialize(copy, NULL, 0, NULL);
    free(copy);
    return value;
}

static CFDictionaryRef read_table(uint32_t text, uint32_t size)
{
    CFTypeRef value = read_text(text, size);
    if (value && CFGetTypeID(value) != CFDictionaryGetTypeID()) {
        CFRelease(value);
        value = NULL;
    }
    return value;
}

static uint32_t text_length(uint32_t text) { return text ? (uint32_t)strlen(g2h(text)) : 0; }

BRIDGE(m_registry_entry_get_properties)
{
    NEEDS_PORT(c)
    uint32_t cell = gcalloc(1, 4), args[] = {A(c, 0), cell, 0, 0}, r = call("_IORegistryEntryCreateCFProperties", args, 4);
    CFTypeRef value = r == KERN_SUCCESS && gr32(cell) ? s32_cf_from_guest(gr32(cell)) : NULL;
    give_text(c, value, 1, 2, r == KERN_SUCCESS ? kIOReturnNotFound : (int32_t)r);
    if (value) CFRelease(value);
    gfree(cell);
}

static void one_property(struct gcall *c, const char *function, const uint32_t *before, unsigned count, uint32_t name, uint32_t options,
                         unsigned out)
{
    NEEDS_PORT(c)
    CFStringRef key = name ? CFStringCreateWithCString(NULL, g2h(name), kCFStringEncodingUTF8) : NULL;
    if (!key) {
        R32(c, (uint32_t)kIOReturnBadArgument);
        return;
    }
    uint32_t args[5] = {before[0], before[1]}, word = s32_cf_to_guest(key);
    args[count] = word;
    args[count + 1] = 0;
    args[count + 2] = options;
    uint32_t found = call(function, args, count + 3);
    CFTypeRef value = found ? s32_cf_from_guest(found) : NULL;
    give_text(c, value, out, out + 1, kIOReturnNotFound);
    if (value) CFRelease(value);
    CFRelease(key);
}

BRIDGE(m_registry_entry_get_property)
{
    uint32_t before[2] = {A(c, 0), 0};
    one_property(c, "_IORegistryEntryCreateCFProperty", before, 1, A(c, 1), 0, 2);
}

BRIDGE(m_registry_entry_get_property_recursively)
{
    uint32_t before[2] = {A(c, 0), A(c, 1)};
    one_property(c, "_IORegistryEntrySearchCFProperty", before, 2, A(c, 2), A(c, 3), 4);
}

/* the request itself went through; what became of it is in the result */
static void result(struct gcall *c, unsigned out, int32_t value)
{
    if (A(c, out)) gw32(A(c, out), (uint32_t)value);
    R32(c, KERN_SUCCESS);
}

BRIDGE(m_registry_entry_set_properties)
{
    NEEDS_PORT(c)
    result(c, 3, kIOReturnNotPrivileged);
}

BRIDGE(m_connect_set_properties)
{
    NEEDS_PORT(c)
    CFTypeRef value = read_text(A(c, 1), A(c, 2));
    result(c, 3, value ? IOConnectSetCFProperties(A(c, 0), value) : kIOReturnBadArgument);
    if (value) CFRelease(value);
}

static uint32_t matching_services(uint32_t port, CFDictionaryRef table, uint32_t out)
{
    if (!table) return (uint32_t)kIOReturnUnsupported;
    uint32_t args[] = {port, s32_cf_to_guest(table), out};
    return call("_IOServiceGetMatchingServices", args, 3);
}

BRIDGE(m_service_get_matching_services) { R32(c, matching_services(A(c, 0), read_table(A(c, 1), text_length(A(c, 1))), A(c, 2))); }

BRIDGE(m_service_get_matching_services_ool)
{
    result(c, 3, (int32_t)matching_services(A(c, 0), read_table(A(c, 1), A(c, 2)), A(c, 4)));
}

static int32_t match_table(uint32_t service, CFDictionaryRef table, uint32_t out)
{
    boolean_t matches = 0;
    int32_t r = table ? IOServiceMatchPropertyTable(service, table, &matches) : kIOReturnUnsupported;
    if (r == KERN_SUCCESS && out) gw32(out, matches);
    if (table) CFRelease(table);
    return r;
}

BRIDGE(m_service_match_property_table)
{
    NEEDS_PORT(c)
    R32(c, (uint32_t)match_table(A(c, 0), read_table(A(c, 1), text_length(A(c, 1))), A(c, 2)));
}

BRIDGE(m_service_match_property_table_ool)
{
    NEEDS_PORT(c)
    result(c, 3, match_table(A(c, 0), read_table(A(c, 1), A(c, 2)), A(c, 4)));
}

static uint32_t notify(uint32_t port, uint32_t type, CFDictionaryRef table, uint32_t wake, uint32_t reference, uint32_t out)
{
    if (!table) return (uint32_t)kIOReturnUnsupported;
    uint32_t args[] = {port, type, s32_cf_to_guest(table), wake, reference ? gr32(reference) : 0, out};
    return call("_IOServiceAddNotification", args, 6);
}

BRIDGE(m_service_add_notification)
{
    R32(c, notify(A(c, 0), A(c, 1), read_table(A(c, 2), text_length(A(c, 2))), A(c, 3), A(c, 4), A(c, 6)));
}

BRIDGE(m_service_add_notification_ool)
{
    result(c, 7, (int32_t)notify(A(c, 0), A(c, 1), read_table(A(c, 2), A(c, 3)), A(c, 4), A(c, 5), A(c, 8)));
}

BRIDGE(m_make_matching)
{
    uint32_t type = A(c, 1), size = A(c, 4);
    if (!A(c, 3) || !A(c, 5) || size > INBAND) {
        R32(c, (uint32_t)kIOReturnBadArgument);
        return;
    }
    if (type != BSD_NAME_MATCHING) {
        R32(c, (uint32_t)kIOReturnUnsupported);
        return;
    }
    snprintf(g2h(A(c, 5)), sizeof(io_string_t),
             "<dict ID=\"0\"><key>IOProviderClass</key><string ID=\"1\">IOService</string>"
             "<key>BSD Name</key><string ID=\"2\">%.*s</string></dict>", (int)size, (const char *)g2h(A(c, 3)));
    R32(c, KERN_SUCCESS);
}

static void about_class(struct gcall *c, CFStringRef (*copy)(CFStringRef))
{
    CFStringRef name = A(c, 1) ? CFStringCreateWithCString(NULL, AS(c, 1), kCFStringEncodingUTF8) : NULL, found = name ? copy(name) : NULL;
    io_name_t text = "";
    if (found) CFStringGetCString(found, text, sizeof(text), kCFStringEncodingUTF8);
    if (found && A(c, 2)) memcpy(g2h(A(c, 2)), text, sizeof(text));
    if (found) CFRelease(found);
    if (name) CFRelease(name);
    R32(c, found ? KERN_SUCCESS : (uint32_t)kIOReturnNotFound);
}

BRIDGE(m_object_get_superclass) { about_class(c, IOObjectCopySuperclassForClass); }
BRIDGE(m_object_get_bundle_identifier) { about_class(c, IOObjectCopyBundleIdentifierForClass); }

BRIDGE(m_catalog_send_data) { result(c, 4, kIOReturnNotPrivileged); }

BRIDGE(m_catalog_get_gen_count)
{
    if (A(c, 1)) gw32(A(c, 1), 1);
    R32(c, KERN_SUCCESS);
}

BRIDGE(m_service_open_extended)
{
    uint32_t args[] = {A(c, 0), A(c, 1), A(c, 2), A(c, 8)};
    result(c, 7, (int32_t)call("_IOServiceOpen", args, 4));
}

struct request {
    uint32_t connection, wake, reference, reference_count, selector;
    uint32_t scalars_in, scalars_in_count, struct_in, struct_in_size;
    uint32_t scalars_out, scalars_out_count, struct_out, struct_out_size;
    int async;
};

/* scalars are 32 bits wide here and 64 bits below */
static uint32_t request(const struct request *q)
{
    if (!alive(q->connection)) return MACH_SEND_INVALID_DEST;
    uint32_t room = q->scalars_out_count ? gr32(q->scalars_out_count) : 0;
    if (q->scalars_in_count > MAX_SCALARS || room > MAX_SCALARS || (q->async && q->reference_count > kOSAsyncRef64Count))
        return (uint32_t)kIOReturnBadArgument;
    uint32_t block = gcalloc(1, 8 * (2 * MAX_SCALARS + kOSAsyncRef64Count) + 4), out = block + 8 * MAX_SCALARS;
    uint32_t reference = out + 8 * MAX_SCALARS, count = reference + 8 * kOSAsyncRef64Count;
    for (uint32_t k = 0; k < q->scalars_in_count; ++k) gw64(block + 8 * k, gr32(q->scalars_in + 4 * k));
    for (uint32_t k = 0; q->async && k < q->reference_count; ++k) gw64(reference + 8 * k, gr32(q->reference + 4 * k));
    gw32(count, room);
    uint32_t args[13], n = 0;
    args[n++] = q->connection;
    args[n++] = q->selector;
    if (q->async) args[n++] = q->wake, args[n++] = reference, args[n++] = q->reference_count;
    args[n++] = block;
    args[n++] = q->scalars_in_count;
    args[n++] = q->struct_in;
    args[n++] = q->struct_in_size;
    args[n++] = room ? out : 0;
    args[n++] = room ? count : 0;
    args[n++] = q->struct_out;
    args[n++] = q->struct_out_size;
    uint32_t r = call(q->async ? "_IOConnectCallAsyncMethod" : "_IOConnectCallMethod", args, n);
    if (r == KERN_SUCCESS && room) {
        uint32_t got = gr32(count);
        for (uint32_t k = 0; k < got && k < room; ++k) gw32(q->scalars_out + 4 * k, (uint32_t)gr64(out + 8 * k));
        gw32(q->scalars_out_count, got);
    }
    gfree(block);
    return r;
}

static struct request start(struct gcall *c, int async, unsigned *next)
{
    struct request q = {.connection = A(c, 0), .async = async};
    *next = 1;
    if (async) q.wake = A(c, 1), q.reference = A(c, 2), q.reference_count = A(c, 3), *next = 4;
    q.selector = A(c, *next);
    ++*next;
    return q;
}

static void scalars_to_scalars(struct gcall *c, int async)
{
    unsigned k;
    struct request q = start(c, async, &k);
    q.scalars_in = A(c, k), q.scalars_in_count = A(c, k + 1), q.scalars_out = A(c, k + 2), q.scalars_out_count = A(c, k + 3);
    R32(c, request(&q));
}

static void scalars_to_structure(struct gcall *c, int async)
{
    unsigned k;
    struct request q = start(c, async, &k);
    q.scalars_in = A(c, k), q.scalars_in_count = A(c, k + 1), q.struct_out = A(c, k + 2), q.struct_out_size = A(c, k + 3);
    R32(c, request(&q));
}

static void scalars_and_structure(struct gcall *c, int async)
{
    unsigned k;
    struct request q = start(c, async, &k);
    q.scalars_in = A(c, k), q.scalars_in_count = A(c, k + 1), q.struct_in = A(c, k + 2), q.struct_in_size = A(c, k + 3);
    R32(c, request(&q));
}

static void structure_to_structure(struct gcall *c, int async)
{
    unsigned k;
    struct request q = start(c, async, &k);
    q.struct_in = A(c, k), q.struct_in_size = A(c, k + 1), q.struct_out = A(c, k + 2), q.struct_out_size = A(c, k + 3);
    R32(c, request(&q));
}

BRIDGE(m_connect_method_scalarI_scalarO) { scalars_to_scalars(c, 0); }
BRIDGE(m_connect_method_scalarI_structureO) { scalars_to_structure(c, 0); }
BRIDGE(m_connect_method_scalarI_structureI) { scalars_and_structure(c, 0); }
BRIDGE(m_connect_method_structureI_structureO) { structure_to_structure(c, 0); }
BRIDGE(m_async_method_scalarI_scalarO) { scalars_to_scalars(c, 1); }
BRIDGE(m_async_method_scalarI_structureO) { scalars_to_structure(c, 1); }
BRIDGE(m_async_method_scalarI_structureI) { scalars_and_structure(c, 1); }
BRIDGE(m_async_method_structureI_structureO) { structure_to_structure(c, 1); }

/* The structures come inside the message or, larger ones, at an address given with 64 bits. */
static void method(struct gcall *c, int async)
{
    unsigned k = async ? 4 : 1;
    uint32_t far_in = A(c, k + 5), far_in_size = A(c, k + 7), far_out = A(c, k + 13), far_size = A(c, k + 15);
    uint32_t cell = gcalloc(1, 4), args[13], n = 0;
    if (far_size) gw32(cell, (uint32_t)gr64(far_size));
    args[n++] = A(c, 0);
    args[n++] = A(c, k);
    if (async) args[n++] = A(c, 1), args[n++] = A(c, 2), args[n++] = A(c, 3);
    args[n++] = A(c, k + 1);
    args[n++] = A(c, k + 2);
    args[n++] = far_in ? far_in : A(c, k + 3);
    args[n++] = far_in ? far_in_size : A(c, k + 4);
    args[n++] = A(c, k + 9);
    args[n++] = A(c, k + 10);
    args[n++] = far_out ? far_out : A(c, k + 11);
    args[n++] = far_out ? cell : A(c, k + 12);
    uint32_t r = call(async ? "_IOConnectCallAsyncMethod" : "_IOConnectCallMethod", args, n);
    if (r == KERN_SUCCESS && far_out && far_size) gw64(far_size, gr32(cell));
    gfree(cell);
    R32(c, r);
}

BRIDGE(m_connect_method) { method(c, 0); }
BRIDGE(m_connect_async_method) { method(c, 1); }

static const struct bridge_def defs[] = {
#define M(name) BFN("_io_" #name, m_##name)
    M(object_get_class), M(object_conforms_to), M(object_get_retain_count), M(object_get_superclass), M(object_get_bundle_identifier),
    M(iterator_next), M(iterator_reset), M(iterator_is_valid), M(make_matching),
    M(registry_create_iterator), M(registry_iterator_enter_entry), M(registry_iterator_exit_entry), M(registry_get_root_entry),
    M(registry_entry_from_path), M(registry_entry_in_plane), M(registry_entry_get_name), M(registry_entry_get_name_in_plane),
    M(registry_entry_get_location_in_plane), M(registry_entry_get_path), M(registry_entry_get_properties), M(registry_entry_get_property),
    M(registry_entry_get_property_bytes), M(registry_entry_get_property_recursively), M(registry_entry_set_properties),
    M(registry_entry_get_child_iterator), M(registry_entry_get_parent_iterator), M(registry_entry_create_iterator),
    M(registry_entry_get_registry_entry_id),
    M(service_get_matching_services), M(service_get_matching_services_ool), M(service_match_property_table),
    M(service_match_property_table_ool), M(service_add_notification), M(service_add_notification_ool),
    BFN("_io_service_add_interest_notification", m_unsupported), BFN("_io_service_acknowledge_notification", m_unsupported),
    M(service_open), M(service_open_extended), M(service_close), M(service_get_busy_state), M(service_get_state), M(service_wait_quiet),
    M(service_request_probe),
    M(connect_get_service), M(connect_set_notification_port), BFN("_io_connect_get_notification_semaphore", m_unsupported),
    M(connect_map_memory), M(connect_map_memory_into_task), M(connect_unmap_memory), M(connect_unmap_memory_from_task), M(connect_add_client),
    M(connect_set_properties), M(connect_method), M(connect_async_method),
    M(connect_method_scalarI_scalarO), M(connect_method_scalarI_structureO), M(connect_method_scalarI_structureI),
    M(connect_method_structureI_structureO), M(async_method_scalarI_scalarO), M(async_method_scalarI_structureO),
    M(async_method_scalarI_structureI), M(async_method_structureI_structureO),
    M(catalog_get_data), M(catalog_send_data), M(catalog_get_gen_count), BFN("_io_catalog_terminate", m_not_privileged),
    BFN("_io_catalog_module_loaded", m_not_privileged), BFN("_io_catalog_reset", m_not_privileged),
};

void bridge_iokit_mig_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
