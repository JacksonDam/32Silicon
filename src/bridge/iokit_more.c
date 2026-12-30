#pragma clang diagnostic ignored "-Wdeprecated-declarations"

#include "bridge.h"
#include "cf.h"
#include "handles.h"
#include "iokit.h"

#include <CoreFoundation/CoreFoundation.h>
#include <DiskArbitration/DiskArbitration.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/IOKitServer.h>
#include <IOKit/OSMessageNotification.h>
#include <IOKit/pwr_mgt/IOPMLib.h>
#include <mach/mach.h>
#include <pthread.h>
#include <stdlib.h>

enum { MAX_ASYNC_ARGS = 16, MAX_MOUNT_ARGUMENTS = 64 };

static const void *object(struct gcall *c, unsigned i)
{
    return A(c, i) ? s32_cf_from_guest(A(c, i)) : NULL;
}

static CFDictionaryRef consumed_dictionary(uint32_t guest)
{
    CFDictionaryRef dictionary = guest ? s32_cf_from_guest(guest) : NULL;
    if (dictionary) CFRetain(dictionary);
    return dictionary;
}

BRIDGE(b_not_privileged) { R32(c, (uint32_t)kIOReturnNotPrivileged); }

BRIDGE(b_IOServiceOpen)
{
    if (iokit_made(A(c, 0))) {
        R32(c, (uint32_t)kIOReturnUnsupported);
        return;
    }
    if (A(c, 0) && iokit_refuses_devices()) {
        R32(c, (uint32_t)kIOReturnNotPermitted);
        return;
    }
    io_connect_t connect = MACH_PORT_NULL;
    kern_return_t r = IOServiceOpen(A(c, 0), A(c, 1), A(c, 2), &connect);
    if (r == KERN_SUCCESS && A(c, 3)) gw32(A(c, 3), connect);
    R32(c, (uint32_t)r);
}

BRIDGE(b_IOServiceRequestProbe)
{
    if (iokit_made(A(c, 0))) {
        R32(c, (uint32_t)kIOReturnUnsupported);
        return;
    }
    if (A(c, 0) && iokit_refuses_devices()) {
        R32(c, (uint32_t)kIOReturnNotPermitted);
        return;
    }
    R32(c, (uint32_t)IOServiceRequestProbe(A(c, 0), A(c, 1)));
}

BRIDGE(b_IOConnectAddRef) { R32(c, (uint32_t)IOConnectAddRef(A(c, 0))); }
BRIDGE(b_IOConnectRelease) { R32(c, (uint32_t)IOConnectRelease(A(c, 0))); }
BRIDGE(b_IOConnectAddClient) { R32(c, (uint32_t)IOConnectAddClient(A(c, 0), A(c, 1))); }

BRIDGE(b_IOConnectGetService)
{
    io_service_t service = MACH_PORT_NULL;
    kern_return_t r = IOConnectGetService(A(c, 0), &service);
    if (r == KERN_SUCCESS && A(c, 1)) gw32(A(c, 1), service);
    R32(c, (uint32_t)r);
}

BRIDGE(b_IOConnectSetCFProperties) { R32(c, (uint32_t)IOConnectSetCFProperties(A(c, 0), object(c, 1))); }
BRIDGE(b_IOConnectSetCFProperty) { R32(c, (uint32_t)IOConnectSetCFProperty(A(c, 0), object(c, 1), object(c, 2))); }

BRIDGE(b_IOConnectSetNotificationPort)
{
    R32(c, (uint32_t)IOConnectSetNotificationPort(A(c, 0), A(c, 1), A(c, 2), (uintptr_t)A(c, 3)));
}

BRIDGE(b_IOConnectCallMethod)
{
    size_t out_struct = A(c, 9) ? gr32(A(c, 9)) : 0;
    kern_return_t r = IOConnectCallMethod(A(c, 0), A(c, 1), AP(c, 2), A(c, 3), AP(c, 4), A(c, 5), AP(c, 6), AP(c, 7), AP(c, 8),
                                          A(c, 9) ? &out_struct : NULL);
    if (A(c, 9)) gw32(A(c, 9), (uint32_t)out_struct);
    R32(c, (uint32_t)r);
}

BRIDGE(b_IOConnectCallScalarMethod)
{
    R32(c, (uint32_t)IOConnectCallScalarMethod(A(c, 0), A(c, 1), AP(c, 2), A(c, 3), AP(c, 4), AP(c, 5)));
}

BRIDGE(b_IOConnectCallStructMethod)
{
    size_t out_struct = A(c, 5) ? gr32(A(c, 5)) : 0;
    kern_return_t r = IOConnectCallStructMethod(A(c, 0), A(c, 1), AP(c, 2), A(c, 3), AP(c, 4), A(c, 5) ? &out_struct : NULL);
    if (A(c, 5)) gw32(A(c, 5), (uint32_t)out_struct);
    R32(c, (uint32_t)r);
}

static void async_callout(void *refcon, IOReturn result, void **args, uint32_t count)
{
    const struct iokit_target *t = refcon;
    if (count > MAX_ASYNC_ARGS) count = MAX_ASYNC_ARGS;
    uint32_t words = count && args ? gcalloc(count, 4) : 0;
    for (uint32_t k = 0; words && k < count; ++k) gw32(words + 4 * k, (uint32_t)(uintptr_t)args[k]);
    uint32_t call[4] = {t->context, (uint32_t)result, words, words ? count : 0};
    cpu_call(t->function, call, 4);
    if (words) gfree(words);
}

static uint64_t *async_reference(uint32_t guest, uint32_t *count, uint64_t host[kOSAsyncRef64Count])
{
    if (!guest) return NULL;
    if (*count > kOSAsyncRef64Count) *count = kOSAsyncRef64Count;
    memset(host, 0, sizeof(uint64_t) * kOSAsyncRef64Count);
    memcpy(host, g2h(guest), sizeof(uint64_t) * *count);
    if (*count > kIOAsyncCalloutRefconIndex && host[kIOAsyncCalloutFuncIndex]) {
        struct iokit_target *t =
            iokit_target((uint32_t)host[kIOAsyncCalloutFuncIndex], (uint32_t)host[kIOAsyncCalloutRefconIndex]);
        host[kIOAsyncCalloutFuncIndex] = (uint64_t)(uintptr_t)async_callout;
        host[kIOAsyncCalloutRefconIndex] = (uint64_t)(uintptr_t)t;
    }
    return host;
}

BRIDGE(b_IOConnectCallAsyncMethod)
{
    uint64_t reference[kOSAsyncRef64Count];
    uint32_t count = A(c, 4);
    uint64_t *ref = async_reference(A(c, 3), &count, reference);
    size_t out_struct = A(c, 12) ? gr32(A(c, 12)) : 0;
    kern_return_t r = IOConnectCallAsyncMethod(A(c, 0), A(c, 1), A(c, 2), ref, count, AP(c, 5), A(c, 6), AP(c, 7), A(c, 8),
                                               AP(c, 9), AP(c, 10), AP(c, 11), A(c, 12) ? &out_struct : NULL);
    if (A(c, 12)) gw32(A(c, 12), (uint32_t)out_struct);
    R32(c, (uint32_t)r);
}

BRIDGE(b_IOConnectCallAsyncScalarMethod)
{
    uint64_t reference[kOSAsyncRef64Count];
    uint32_t count = A(c, 4);
    uint64_t *ref = async_reference(A(c, 3), &count, reference);
    R32(c, (uint32_t)IOConnectCallAsyncScalarMethod(A(c, 0), A(c, 1), A(c, 2), ref, count, AP(c, 5), A(c, 6), AP(c, 7),
                                                    AP(c, 8)));
}

BRIDGE(b_IOConnectCallAsyncStructMethod)
{
    uint64_t reference[kOSAsyncRef64Count];
    uint32_t count = A(c, 4);
    uint64_t *ref = async_reference(A(c, 3), &count, reference);
    size_t out_struct = A(c, 8) ? gr32(A(c, 8)) : 0;
    kern_return_t r = IOConnectCallAsyncStructMethod(A(c, 0), A(c, 1), A(c, 2), ref, count, AP(c, 5), A(c, 6), AP(c, 7),
                                                     A(c, 8) ? &out_struct : NULL);
    if (A(c, 8)) gw32(A(c, 8), (uint32_t)out_struct);
    R32(c, (uint32_t)r);
}

BRIDGE(b_IOConnectTrap0) { R32(c, (uint32_t)IOConnectTrap0(A(c, 0), A(c, 1))); }
BRIDGE(b_IOConnectTrap1) { R32(c, (uint32_t)IOConnectTrap1(A(c, 0), A(c, 1), (uintptr_t)A(c, 2))); }
BRIDGE(b_IOConnectTrap2) { R32(c, (uint32_t)IOConnectTrap2(A(c, 0), A(c, 1), (uintptr_t)A(c, 2), (uintptr_t)A(c, 3))); }

BRIDGE(b_IOConnectTrap3)
{
    R32(c, (uint32_t)IOConnectTrap3(A(c, 0), A(c, 1), (uintptr_t)A(c, 2), (uintptr_t)A(c, 3), (uintptr_t)A(c, 4)));
}

BRIDGE(b_IOConnectTrap4)
{
    R32(c, (uint32_t)IOConnectTrap4(A(c, 0), A(c, 1), (uintptr_t)A(c, 2), (uintptr_t)A(c, 3), (uintptr_t)A(c, 4),
                                    (uintptr_t)A(c, 5)));
}

BRIDGE(b_IOConnectTrap5)
{
    R32(c, (uint32_t)IOConnectTrap5(A(c, 0), A(c, 1), (uintptr_t)A(c, 2), (uintptr_t)A(c, 3), (uintptr_t)A(c, 4),
                                    (uintptr_t)A(c, 5), (uintptr_t)A(c, 6)));
}

BRIDGE(b_IOConnectTrap6)
{
    R32(c, (uint32_t)IOConnectTrap6(A(c, 0), A(c, 1), (uintptr_t)A(c, 2), (uintptr_t)A(c, 3), (uintptr_t)A(c, 4),
                                    (uintptr_t)A(c, 5), (uintptr_t)A(c, 6), (uintptr_t)A(c, 7)));
}

struct connect_map {
    io_connect_t connect;
    uint32_t type;
    uint32_t guest;
    uint32_t start;
    uint32_t span;
    mach_vm_address_t host;
    struct connect_map *next;
};

static pthread_mutex_t map_lock = PTHREAD_MUTEX_INITIALIZER;
static struct connect_map *maps;

static kern_return_t map_connect(io_connect_t connect, uint32_t type, task_port_t task, uint32_t want, IOOptionBits options,
                                 uint32_t *guest, uint64_t *size)
{
    if (task != mach_task_self()) return kIOReturnBadArgument;
    struct connect_map *m = calloc(1, sizeof(*m));
    if (!m) return kIOReturnNoMemory;
    mach_vm_size_t host_size = 0;
    kern_return_t r = IOConnectMapMemory64(connect, type, task, &m->host, &host_size, options | kIOMapAnywhere);
    if (r != KERN_SUCCESS) {
        free(m);
        return r;
    }
    m->guest = iokit_alias(m->host, host_size, want, !(options & kIOMapAnywhere), (options & kIOMapReadOnly) ? GPROT_R : GPROT_RW,
                           &m->start, &m->span);
    if (!m->guest) {
        IOConnectUnmapMemory64(connect, type, task, m->host);
        free(m);
        return kIOReturnNoSpace;
    }
    m->connect = connect;
    m->type = type;
    pthread_mutex_lock(&map_lock);
    m->next = maps;
    maps = m;
    pthread_mutex_unlock(&map_lock);
    *guest = m->guest;
    *size = host_size;
    return KERN_SUCCESS;
}

static struct connect_map *take_map(io_connect_t connect, uint32_t type, uint32_t guest)
{
    pthread_mutex_lock(&map_lock);
    struct connect_map *found = NULL;
    for (struct connect_map **p = &maps; *p; p = &(*p)->next) {
        if ((*p)->connect == connect && (*p)->type == type && (*p)->guest == guest) {
            found = *p;
            *p = found->next;
            break;
        }
    }
    pthread_mutex_unlock(&map_lock);
    return found;
}

static kern_return_t unmap_connect(io_connect_t connect, uint32_t type, task_port_t task, uint64_t guest)
{
    struct connect_map *m = guest <= UINT32_MAX ? take_map(connect, type, (uint32_t)guest) : NULL;
    if (!m) return IOConnectUnmapMemory64(connect, type, task, guest);
    kern_return_t r = IOConnectUnmapMemory64(connect, type, task, m->host);
    iokit_alias_release(m->start, m->span);
    free(m);
    return r;
}

void iokit_connect_closed(io_connect_t connect)
{
    pthread_mutex_lock(&map_lock);
    struct connect_map *gone = NULL;
    for (struct connect_map **p = &maps; *p;) {
        if ((*p)->connect == connect) {
            struct connect_map *m = *p;
            *p = m->next;
            m->next = gone;
            gone = m;
        } else {
            p = &(*p)->next;
        }
    }
    pthread_mutex_unlock(&map_lock);
    while (gone) {
        struct connect_map *next = gone->next;
        iokit_alias_release(gone->start, gone->span);
        free(gone);
        gone = next;
    }
}

BRIDGE(b_IOConnectMapMemory)
{
    uint32_t address = A(c, 3), size_out = A(c, 4);
    if (!address || !size_out) {
        R32(c, (uint32_t)kIOReturnBadArgument);
        return;
    }
    uint32_t guest = 0;
    uint64_t size = 0;
    kern_return_t r = map_connect(A(c, 0), A(c, 1), A(c, 2), gr32(address), A(c, 5), &guest, &size);
    if (r == KERN_SUCCESS) {
        gw32(address, guest);
        gw32(size_out, (uint32_t)size);
    }
    R32(c, (uint32_t)r);
}

BRIDGE(b_IOMapMemory)
{
    uint32_t address = A(c, 3), size_out = A(c, 4);
    if (A(c, 0) == MACH_PORT_NULL) {
        R32(c, MACH_SEND_INVALID_DEST);
        return;
    }
    if (!address || !size_out) {
        R32(c, (uint32_t)kIOReturnBadArgument);
        return;
    }
    uint32_t guest = 0;
    uint64_t size = 0;
    kern_return_t r = map_connect(A(c, 0), A(c, 1), A(c, 2), gr32(address), A(c, 5), &guest, &size);
    if (r == KERN_SUCCESS) {
        gw32(address, guest);
        gw32(size_out, (uint32_t)size);
    }
    R32(c, (uint32_t)r);
}

BRIDGE(b_IOConnectMapMemory64)
{
    uint32_t address = A(c, 3), size_out = A(c, 4);
    if (!address || !size_out) {
        R32(c, (uint32_t)kIOReturnBadArgument);
        return;
    }
    uint64_t want = gr64(address);
    uint32_t guest = 0;
    uint64_t size = 0;
    kern_return_t r = want > UINT32_MAX && !(A(c, 5) & kIOMapAnywhere)
                          ? kIOReturnNoSpace
                          : map_connect(A(c, 0), A(c, 1), A(c, 2), (uint32_t)want, A(c, 5), &guest, &size);
    if (r == KERN_SUCCESS) {
        gw64(address, guest);
        gw64(size_out, size);
    }
    R32(c, (uint32_t)r);
}

BRIDGE(b_IOConnectUnmapMemory) { R32(c, (uint32_t)unmap_connect(A(c, 0), A(c, 1), A(c, 2), A(c, 3))); }
BRIDGE(b_IOConnectUnmapMemory64) { R32(c, (uint32_t)unmap_connect(A(c, 0), A(c, 1), A(c, 2), (uint64_t)AQ(c, 3))); }

BRIDGE(b_IOCatalogueGetData)
{
    char *buffer = NULL;
    uint32_t size = 0;
    kern_return_t r = IOCatalogueGetData(A(c, 0), A(c, 1), &buffer, &size);
    if (r != KERN_SUCCESS) {
        R32(c, (uint32_t)r);
        return;
    }
    uint32_t guest = buffer && size ? gmem_map(0, size, GPROT_RW, 0) : 0;
    if (guest) memcpy(g2h(guest), buffer, size);
    if (buffer) vm_deallocate(mach_task_self(), (vm_address_t)buffer, size);
    if (buffer && size && !guest) {
        R32(c, (uint32_t)kIOReturnNoMemory);
        return;
    }
    if (A(c, 2)) gw32(A(c, 2), guest);
    if (A(c, 3)) gw32(A(c, 3), size);
    R32(c, KERN_SUCCESS);
}

BRIDGE(b_IOPMFindPowerManagement)
{
    R32(c, iokit_refuses_devices() ? MACH_PORT_NULL : IOPMFindPowerManagement(A(c, 0)));
}

BRIDGE(b_IOPMGetAggressiveness)
{
    unsigned long value = A(c, 2) ? gr32(A(c, 2)) : 0;
    IOReturn r = IOPMGetAggressiveness(A(c, 0), A(c, 1), &value);
    if (A(c, 2)) gw32(A(c, 2), (uint32_t)value);
    R32(c, (uint32_t)r);
}

static void interest_callback(void *refcon, io_service_t service, natural_t type, void *argument)
{
    const struct iokit_target *t = refcon;
    uint32_t args[4] = {t->context, service, type, (uint32_t)(uintptr_t)argument};
    cpu_call(t->function, args, 4);
}

BRIDGE(b_IORegisterApp)
{
    struct iokit_target *t = iokit_target(A(c, 3), A(c, 0));
    IONotificationPortRef port = NULL;
    io_object_t notifier = MACH_PORT_NULL;
    io_connect_t connect = t ? IORegisterApp(t, A(c, 1), &port, interest_callback, &notifier) : MACH_PORT_NULL;
    if (connect) {
        if (A(c, 2)) gw32(A(c, 2), handle_for_opaque(port));
        if (A(c, 4)) gw32(A(c, 4), notifier);
    }
    R32(c, connect);
}

BRIDGE(b_IOServiceAddInterestNotification)
{
    IONotificationPortRef port = A(c, 0) ? handle_host(A(c, 0)) : NULL;
    struct iokit_target *t = iokit_target(A(c, 3), A(c, 4));
    if (!port || !t || !A(c, 2)) {
        R32(c, (uint32_t)kIOReturnBadArgument);
        return;
    }
    if (iokit_made(A(c, 1))) {
        uint32_t made = 0;
        R32(c, iokit_made_interest(A(c, 1), port, t, &made));
        if (A(c, 5)) gw32(A(c, 5), made);
        return;
    }
    io_object_t notification = MACH_PORT_NULL;
    kern_return_t r = IOServiceAddInterestNotification(port, A(c, 1), AS(c, 2), interest_callback, t, &notification);
    if (r == KERN_SUCCESS && A(c, 5)) gw32(A(c, 5), notification);
    R32(c, (uint32_t)r);
}

BRIDGE(b_IOServiceAddNotification)
{
    io_iterator_t iterator = MACH_PORT_NULL;
    kern_return_t r = IOServiceAddNotification(A(c, 0), AS(c, 1), consumed_dictionary(A(c, 2)), A(c, 3), (uintptr_t)A(c, 4),
                                               &iterator);
    if (r == KERN_SUCCESS && A(c, 5)) gw32(A(c, 5), iterator);
    R32(c, (uint32_t)r);
}

BRIDGE(b_IODispatchCalloutFromMessage)
{
    if (!A(c, 1)) return;
    IODispatchCalloutFromMessage(NULL, AP(c, 1), A(c, 2) ? handle_host(A(c, 2)) : NULL);
}

BRIDGE(b_OSGetNotificationFromMessage)
{
    uint32_t type = 0;
    uintptr_t reference = 0;
    void *content = NULL;
    vm_size_t size = 0;
    kern_return_t r = A(c, 0) ? OSGetNotificationFromMessage(AP(c, 0), A(c, 1), &type, &reference, &content, &size)
                              : (kern_return_t)kIOReturnBadArgument;
    if (r == KERN_SUCCESS) {
        if (A(c, 2)) gw32(A(c, 2), type);
        if (A(c, 3)) gw32(A(c, 3), (uint32_t)reference);
        if (A(c, 4)) gw32(A(c, 4), content && h_in_guest(content) ? h2g(content) : 0);
        if (A(c, 5)) gw32(A(c, 5), (uint32_t)size);
    }
    R32(c, (uint32_t)r);
}

BRIDGE(b_IOCompatibiltyNumber)
{
    if (A(c, 1)) gw32(A(c, 1), 1);
    R32(c, KERN_SUCCESS);
}

BRIDGE(b_IORegistryDisposeEnumerator)
{
    if (A(c, 0)) IOObjectRelease(A(c, 0));
    R32(c, KERN_SUCCESS);
}

static void mount_callback(DADiskRef disk, DADissenterRef dissenter, void *context)
{
    const struct iokit_target *t = context;
    uint32_t args[3] = {disk ? s32_cf_to_guest(disk) : 0, dissenter ? handle_for_opaque(dissenter) : 0, t->context};
    cpu_call(t->function, args, 3);
}

BRIDGE(b_DADiskMountWithArguments)
{
    DADiskRef disk = (DADiskRef)object(c, 0);
    if (!disk || CFGetTypeID(disk) != DADiskGetTypeID()) return;
    struct iokit_target *t = iokit_target(A(c, 3), A(c, 4));
    CFStringRef arguments[MAX_MOUNT_ARGUMENTS + 1];
    uint32_t list = A(c, 5), n = 0;
    while (list && n < MAX_MOUNT_ARGUMENTS && gr32(list + 4 * n)) {
        arguments[n] = s32_cf_from_guest(gr32(list + 4 * n));
        ++n;
    }
    arguments[n] = NULL;
    DADiskMountWithArguments(disk, (CFURLRef)object(c, 1), A(c, 2), t ? mount_callback : NULL, t, list ? arguments : NULL);
}

BRIDGE(b_s32_iokit_test_callout)
{
    struct iokit_target *t = iokit_target(A(c, 1), A(c, 2));
    if (A(c, 0) == 0) {
        uint64_t reference[kOSAsyncRef64Count];
        uint32_t count = A(c, 4);
        uint64_t *host = async_reference(A(c, 3), &count, reference);
        int rewritten = host && host[kIOAsyncCalloutFuncIndex] == (uint64_t)(uintptr_t)async_callout;
        void *args[3] = {(void *)(uintptr_t)UINT64_C(0x100000001), (void *)2, (void *)(uintptr_t)UINT64_C(0xffffffff00000003)};
        if (rewritten)
            ((IOAsyncCallback)(uintptr_t)host[kIOAsyncCalloutFuncIndex])((void *)(uintptr_t)host[kIOAsyncCalloutRefconIndex],
                                                                         (IOReturn)A(c, 5), args, 3);
        R32(c, (uint32_t)rewritten);
    } else if (A(c, 0) == 1 && t) {
        interest_callback(t, A(c, 3), A(c, 4), (void *)(uintptr_t)(UINT64_C(0xabcd00000000) | A(c, 5)));
    } else if (A(c, 0) == 2 && t) {
        mount_callback((DADiskRef)object(c, 3), A(c, 4) ? handle_host(A(c, 4)) : NULL, t);
    }
}

static const struct bridge_def defs[] = {
    BFN("_IOServiceOpen", b_IOServiceOpen),
    BFN("_IOServiceRequestProbe", b_IOServiceRequestProbe),
    BFN("_IOConnectAddRef", b_IOConnectAddRef),
    BFN("_IOConnectRelease", b_IOConnectRelease),
    BFN("_IOConnectAddClient", b_IOConnectAddClient),
    BFN("_IOConnectGetService", b_IOConnectGetService),
    BFN("_IOConnectSetCFProperties", b_IOConnectSetCFProperties),
    BFN("_IOConnectSetCFProperty", b_IOConnectSetCFProperty),
    BFN("_IOConnectSetNotificationPort", b_IOConnectSetNotificationPort),
    BFN("_IOConnectCallMethod", b_IOConnectCallMethod),
    BFN("_IOConnectCallScalarMethod", b_IOConnectCallScalarMethod),
    BFN("_IOConnectCallStructMethod", b_IOConnectCallStructMethod),
    BFN("_IOConnectCallAsyncMethod", b_IOConnectCallAsyncMethod),
    BFN("_IOConnectCallAsyncScalarMethod", b_IOConnectCallAsyncScalarMethod),
    BFN("_IOConnectCallAsyncStructMethod", b_IOConnectCallAsyncStructMethod),
    BFN("_IOConnectTrap0", b_IOConnectTrap0),
    BFN("_IOConnectTrap1", b_IOConnectTrap1),
    BFN("_IOConnectTrap2", b_IOConnectTrap2),
    BFN("_IOConnectTrap3", b_IOConnectTrap3),
    BFN("_IOConnectTrap4", b_IOConnectTrap4),
    BFN("_IOConnectTrap5", b_IOConnectTrap5),
    BFN("_IOConnectTrap6", b_IOConnectTrap6),
    BFN("_IOConnectMapMemory", b_IOConnectMapMemory),
    BFN("_IOMapMemory", b_IOMapMemory),
    BFN("_IOConnectMapMemory64", b_IOConnectMapMemory64),
    BFN("_IOConnectUnmapMemory", b_IOConnectUnmapMemory),
    BFN("_IOConnectUnmapMemory64", b_IOConnectUnmapMemory64),
    BFN("_IOCatalogueGetData", b_IOCatalogueGetData),
    BFN("_IOCatalogueSendData", b_not_privileged),
    BFN("_IOCatalogueTerminate", b_not_privileged),
    BFN("_IOCatalogueReset", b_not_privileged),
    BFN("_IOCatalogueModuleLoaded", b_not_privileged),
    BFN("_IOPMSetAggressiveness", b_not_privileged),
    BFN("_IOPMSleepSystem", b_not_privileged),
    BFN("_IOPMSchedulePowerEvent", b_not_privileged),
    BFN("_IOPMCancelScheduledPowerEvent", b_not_privileged),
    BFN("_IORegistryEntrySetCFProperty", b_not_privileged),
    BFN("_IORegistryEntrySetCFProperties", b_not_privileged),
    BFN("_IOPMFindPowerManagement", b_IOPMFindPowerManagement),
    BFN("_IOPMGetAggressiveness", b_IOPMGetAggressiveness),
    BFN("_IORegisterApp", b_IORegisterApp),
    BFN("_IOServiceAddInterestNotification", b_IOServiceAddInterestNotification),
    BFN("_IOServiceAddNotification", b_IOServiceAddNotification),
    BFN("_IODispatchCalloutFromMessage", b_IODispatchCalloutFromMessage),
    BFN("_OSGetNotificationFromMessage", b_OSGetNotificationFromMessage),
    BFN("_IOCompatibiltyNumber", b_IOCompatibiltyNumber),
    BFN("_IORegistryDisposeEnumerator", b_IORegistryDisposeEnumerator),
    BFN("_DADiskMountWithArguments", b_DADiskMountWithArguments),
    BFN("_s32_iokit_test_callout", b_s32_iokit_test_callout),
};

void bridge_iokit_more_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
