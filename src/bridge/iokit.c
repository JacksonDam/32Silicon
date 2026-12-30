#include "bridge.h"
#include "handles.h"
#include "iokit.h"
#include "window.h"
#include "../footprint.h"
#include "../log.h"

#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/pwr_mgt/IOPMLib.h>
#include <SystemConfiguration/SystemConfiguration.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <pthread.h>
#include <stdlib.h>
#include <sys/mman.h>

static uint32_t guest_cf(const void *host)
{
    return host ? s32_cf_to_guest(host) : 0;
}

static pthread_mutex_t target_lock = PTHREAD_MUTEX_INITIALIZER;
static struct iokit_target *targets;

struct iokit_target *iokit_target(uint32_t function, uint32_t context)
{
    if (!function) return NULL;
    pthread_mutex_lock(&target_lock);
    struct iokit_target *t = targets;
    while (t && (t->function != function || t->context != context)) t = t->next;
    if (!t && (t = calloc(1, sizeof(*t)))) {
        t->function = function;
        t->context = context;
        t->next = targets;
        targets = t;
    }
    pthread_mutex_unlock(&target_lock);
    return t;
}

int iokit_refuses_devices(void)
{
    return s32_headless();
}

uint32_t iokit_alias(uint64_t host, uint64_t size, uint32_t want, int fixed, int prot, uint32_t *start_out, uint32_t *span_out)
{
    uint64_t hp = gmem_host_page();
    uint64_t first = host & ~(hp - 1), offset = host - first;
    uint64_t span = (offset + size + hp - 1) & ~(hp - 1);
    if (!host || !size || span >= UINT64_C(0x100000000)) return 0;
    if (fixed && ((want & (hp - 1)) != offset || want < offset || !gmem_is_free(want - (uint32_t)offset, (uint32_t)span)))
        return 0;
    uint32_t start = gmem_reserve(fixed ? want - (uint32_t)offset : 0, (uint32_t)span, (uint32_t)hp, prot, fixed);
    if (!start) return 0;
    if (gmem_share_hook) gmem_share_hook();
    mach_vm_address_t target = (mach_vm_address_t)(uintptr_t)g2h(start);
    vm_prot_t cur = 0, max = 0;
    if (mach_vm_remap(mach_task_self(), &target, span, 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, mach_task_self(), first,
                      FALSE, &cur, &max, VM_INHERIT_NONE) != KERN_SUCCESS ||
        target != (mach_vm_address_t)(uintptr_t)g2h(start)) {
        iokit_alias_release(start, (uint32_t)span);
        return 0;
    }
    if (start_out) *start_out = start;
    if (span_out) *span_out = (uint32_t)span;
    return start + (uint32_t)offset;
}

void iokit_alias_release(uint32_t start, uint32_t span)
{
    if (!start || !span) return;
    mmap(g2h(start), span, PROT_NONE, MAP_ANON | MAP_PRIVATE | MAP_FIXED, S32_VM(S32_VM_GUEST), 0);
    gmem_forget(start, span);
}

BRIDGE(b_IOMasterPort)
{
    mach_port_t port = MACH_PORT_NULL;
    kern_return_t r = IOMasterPort(MACH_PORT_NULL, &port);
    if (A(c, 1)) gw32(A(c, 1), port);
    R32(c, (uint32_t)r);
}

BRIDGE(b_host_get_io_master)
{
    mach_port_t port = MACH_PORT_NULL;
    kern_return_t r = A(c, 0) == mach_host_self() ? IOMasterPort(MACH_PORT_NULL, &port) : KERN_INVALID_HOST;
    if (A(c, 1)) gw32(A(c, 1), port);
    R32(c, (uint32_t)r);
}

BRIDGE(b_IOServiceMatching) { R32(c, guest_cf(IOServiceMatching(AS(c, 0)))); }
BRIDGE(b_IOServiceNameMatching) { R32(c, guest_cf(IOServiceNameMatching(AS(c, 0)))); }
BRIDGE(b_IOBSDNameMatching)
{
    CFMutableDictionaryRef dictionary = IOBSDNameMatching(A(c, 0), A(c, 1), AS(c, 2));
    if (dictionary) CFDictionarySetValue(dictionary, CFSTR(kIOProviderClassKey), CFSTR(kIOServiceClass));
    R32(c, guest_cf(dictionary));
}

struct power_registration {
    uint32_t callback;
    uint32_t refcon;
    IONotificationPortRef port;
    io_object_t notifier;
    io_connect_t root;
    uint32_t port_handle;
};

static void power_callback(void *context, io_service_t service, natural_t type, void *argument)
{
    struct power_registration *r = context;
    uint32_t args[4] = {r->refcon, service, type, (uint32_t)(uintptr_t)argument};
    cpu_call(r->callback, args, 4);
}

BRIDGE(b_IORegisterForSystemPower)
{
    struct power_registration *r = calloc(1, sizeof(*r));
    r->refcon = A(c, 0);
    r->callback = A(c, 2);
    r->root = IORegisterForSystemPower(r, &r->port, power_callback, &r->notifier);
    if (!r->root) {
        free(r);
        if (A(c, 1)) gw32(A(c, 1), 0);
        if (A(c, 3)) gw32(A(c, 3), 0);
        R32(c, 0);
        return;
    }
    r->port_handle = handle_for_opaque(r->port);
    if (A(c, 1)) gw32(A(c, 1), r->port_handle);
    if (A(c, 3)) gw32(A(c, 3), r->notifier);
    R32(c, r->root);
}

BRIDGE(b_IODeregisterForSystemPower)
{
    io_object_t notifier = A(c, 0) ? gr32(A(c, 0)) : 0;
    R32(c, (uint32_t)IODeregisterForSystemPower(&notifier));
    if (A(c, 0)) gw32(A(c, 0), notifier);
}

BRIDGE(b_IOAllowPowerChange) { R32(c, (uint32_t)IOAllowPowerChange(A(c, 0), (intptr_t)(int32_t)A(c, 1))); }
BRIDGE(b_IOCancelPowerChange) { R32(c, (uint32_t)IOCancelPowerChange(A(c, 0), (intptr_t)(int32_t)A(c, 1))); }
BRIDGE(b_IOServiceClose)
{
    kern_return_t r = IOServiceClose(A(c, 0));
    if (r == KERN_SUCCESS) iokit_connect_closed(A(c, 0));
    R32(c, (uint32_t)r);
}

BRIDGE(b_IONotificationPortCreate)
{
    IONotificationPortRef port = IONotificationPortCreate(A(c, 0));
    R32(c, port ? handle_for_opaque(port) : 0);
}

BRIDGE(b_IONotificationPortGetRunLoopSource)
{
    IONotificationPortRef port = handle_host(A(c, 0));
    R32(c, port ? guest_cf(IONotificationPortGetRunLoopSource(port)) : 0);
}

BRIDGE(b_IONotificationPortDestroy)
{
    IONotificationPortRef port = handle_host(A(c, 0));
    if (!port) return;
    handle_drop(A(c, 0));
    IONotificationPortDestroy(port);
}

BRIDGE(b_SCDynamicStoreCopyProxies) { R32(c, guest_cf(SCDynamicStoreCopyProxies(NULL))); }

static const struct bridge_def defs[] = {
    BFN("_IOMasterPort", b_IOMasterPort),
    BFN("_IOMainPort", b_IOMasterPort),
    BFN("_host_get_io_master", b_host_get_io_master),
    BFN("_IOServiceMatching", b_IOServiceMatching),
    BFN("_IOServiceNameMatching", b_IOServiceNameMatching),
    BFN("_IOBSDNameMatching", b_IOBSDNameMatching),
    BFN("_IORegisterForSystemPower", b_IORegisterForSystemPower),
    BFN("_IODeregisterForSystemPower", b_IODeregisterForSystemPower),
    BFN("_IOAllowPowerChange", b_IOAllowPowerChange),
    BFN("_IOCancelPowerChange", b_IOCancelPowerChange),
    BFN("_IOServiceClose", b_IOServiceClose),
    BFN("_IONotificationPortCreate", b_IONotificationPortCreate),
    BFN("_IONotificationPortGetRunLoopSource", b_IONotificationPortGetRunLoopSource),
    BFN("_IONotificationPortDestroy", b_IONotificationPortDestroy),
    BFN("_SCDynamicStoreCopyProxies", b_SCDynamicStoreCopyProxies),
    BDATA("_kIOMasterPortDefault", 4, NULL),
    BDATA("_kIOMainPortDefault", 4, NULL),
};

void bridge_iokit_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
    bridge_iokit_registry_register();
    bridge_iohid_register();
    bridge_iohid_plugin_register();
    bridge_forcefeedback_register();
    bridge_iokit_more_register();
    bridge_iokit_extra_register();
    bridge_iokit_mig_register();
    bridge_iohidsystem_register();
    bridge_iosurface_register();
}
