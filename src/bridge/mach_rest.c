#include "bridge.h"
#include "longtail.h"
#include "../log.h"

#include <IOKit/IOKitLib.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <sched.h>

enum {
    SUBMAP_INFO_COUNT = 15,
    SUBMAP_INFO_SIZE = 60,
    SHARE_PRIVATE = 2,
    MAX_SCALARS = 16,
};

static int spin_try(uint32_t word)
{
    int expected = 0;
    return word && __atomic_compare_exchange_n((int *)g2h(word), &expected, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
}

BRIDGE(b_IOTrySpinLock) { R32(c, spin_try(A(c, 0)) ? 1 : 0); }

BRIDGE(b_IOSpinLock)
{
    if (!A(c, 0)) return;
    while (!spin_try(A(c, 0))) sched_yield();
}

BRIDGE(b_IOSpinUnlock)
{
    if (A(c, 0)) __atomic_store_n((int *)g2h(A(c, 0)), 0, __ATOMIC_RELEASE);
}

static int bad_task(struct gcall *c, uint32_t task)
{
    if (task == MACH_PORT_NULL) R32(c, MACH_SEND_INVALID_DEST);
    else if (task != mach_task_self()) R32(c, KERN_INVALID_ARGUMENT);
    else return 0;
    return 1;
}

BRIDGE(b_vm_region_recurse)
{
    if (bad_task(c, A(c, 0))) return;
    uint32_t address_out = A(c, 1), size_out = A(c, 2), depth_out = A(c, 3), info = A(c, 4), count_out = A(c, 5);
    if (!address_out || !size_out || !info || !count_out || gr32(count_out) < SUBMAP_INFO_COUNT) {
        R32(c, KERN_INVALID_ARGUMENT);
        return;
    }
    uint64_t page = gr32(address_out) & ~(uint32_t)(GMEM_PAGE - 1);
    while (page < GMEM_RUNTIME_END && gmem_page_prot((uint32_t)page) < 0) page += GMEM_PAGE;
    if (page >= GMEM_RUNTIME_END) {
        R32(c, KERN_INVALID_ADDRESS);
        return;
    }
    int prot = gmem_page_prot((uint32_t)page);
    uint64_t end = page + GMEM_PAGE;
    while (end < GMEM_RUNTIME_END && gmem_page_prot((uint32_t)end) == prot) end += GMEM_PAGE;
    memset(g2h(info), 0, SUBMAP_INFO_SIZE);
    gw32(info, (uint32_t)prot);
    gw32(info + 4, VM_PROT_ALL);
    gw32(info + 8, VM_INHERIT_COPY);
    gw32(info + 20, (uint32_t)((end - page) / GMEM_PAGE));
    gw32(info + 36, 1);
    gw8(info + 43, SHARE_PRIVATE);
    gw32(info + 48, VM_BEHAVIOR_DEFAULT);
    gw32(address_out, (uint32_t)page);
    gw32(size_out, (uint32_t)(end - page));
    if (depth_out) gw32(depth_out, 0);
    gw32(count_out, SUBMAP_INFO_COUNT);
    R32(c, KERN_SUCCESS);
}

BRIDGE(b_vm_map_64)
{
    if (bad_task(c, A(c, 0))) return;
    uint32_t address_out = A(c, 1), size = A(c, 2), mask = A(c, 3), flags = A(c, 4), object = A(c, 5);
    int prot = (int)A(c, 9) & GPROT_RWX;
    if (object != MACH_PORT_NULL || !address_out || !size) {
        R32(c, KERN_INVALID_ARGUMENT);
        return;
    }
    int fixed = !(flags & VM_FLAGS_ANYWHERE);
    uint32_t align = mask + 1 > GMEM_PAGE ? mask + 1 : GMEM_PAGE, hint = gr32(address_out), result = 0;
    if (align > GMEM_PAGE && !fixed) {
        uint32_t found = gmem_reserve(0, size, align, GPROT_NONE, 0);
        if (found) {
            gmem_forget(found, size);
            result = gmem_map(found, size, prot, 1);
        }
    } else {
        result = gmem_map(hint, size, prot, fixed);
    }
    if (gmem_map_failed(result, hint, fixed)) {
        R32(c, KERN_NO_SPACE);
        return;
    }
    gw32(address_out, result);
    R32(c, KERN_SUCCESS);
}

BRIDGE(b_task_wire)
{
    if (bad_task(c, A(c, 0))) return;
    R32(c, KERN_SUCCESS);
}

BRIDGE(b_kern_failure) { R32(c, KERN_FAILURE); }
BRIDGE(b_invalid_host) { R32(c, KERN_INVALID_HOST); }

BRIDGE(b_host_zone_info) { R32(c, A(c, 0) == mach_host_self() ? KERN_NOT_SUPPORTED : KERN_INVALID_HOST); }

static int null_connection(struct gcall *c)
{
    if (A(c, 0) != MACH_PORT_NULL) return 0;
    R32(c, MACH_SEND_INVALID_DEST);
    return 1;
}

static uint32_t vararg(struct gcall *c, unsigned fixed, unsigned k) { return gr32(c->sp + 4 * (fixed + 1 + k)); }

BRIDGE(b_IOConnectMethodScalarIScalarO)
{
    if (null_connection(c)) return;
    uint32_t in = A(c, 2), out = A(c, 3);
    if (in > MAX_SCALARS || out > MAX_SCALARS) {
        R32(c, kIOReturnBadArgument);
        return;
    }
    uint64_t inputs[MAX_SCALARS], outputs[MAX_SCALARS];
    for (uint32_t k = 0; k < in; ++k) inputs[k] = (uint64_t)(int64_t)(int32_t)vararg(c, 4, k);
    uint32_t count = out;
    kern_return_t r = IOConnectCallScalarMethod(A(c, 0), A(c, 1), inputs, in, outputs, &count);
    for (uint32_t k = 0; r == KERN_SUCCESS && k < out && k < count; ++k) {
        uint32_t p = vararg(c, 4, in + k);
        if (p) gw32(p, (uint32_t)outputs[k]);
    }
    R32(c, (uint32_t)r);
}

BRIDGE(b_IOConnectMethodScalarIStructureI)
{
    if (null_connection(c)) return;
    uint32_t in = A(c, 2), size = A(c, 3);
    if (in > MAX_SCALARS) {
        R32(c, kIOReturnBadArgument);
        return;
    }
    uint64_t inputs[MAX_SCALARS];
    for (uint32_t k = 0; k < in; ++k) inputs[k] = (uint64_t)(int64_t)(int32_t)vararg(c, 4, k);
    uint32_t structure = vararg(c, 4, in);
    R32(c, (uint32_t)IOConnectCallMethod(A(c, 0), A(c, 1), inputs, in, gp(structure), size, NULL, NULL, NULL, NULL));
}

BRIDGE(b_IOConnectMethodScalarIStructureO)
{
    if (null_connection(c)) return;
    uint32_t in = A(c, 2), size_io = A(c, 3);
    if (in > MAX_SCALARS || !size_io) {
        R32(c, kIOReturnBadArgument);
        return;
    }
    uint64_t inputs[MAX_SCALARS];
    for (uint32_t k = 0; k < in; ++k) inputs[k] = (uint64_t)(int64_t)(int32_t)vararg(c, 4, k);
    uint32_t structure = vararg(c, 4, in);
    size_t size = gr32(size_io);
    kern_return_t r = IOConnectCallMethod(A(c, 0), A(c, 1), inputs, in, NULL, 0, NULL, NULL, gp(structure), &size);
    if (r == KERN_SUCCESS) gw32(size_io, (uint32_t)size);
    R32(c, (uint32_t)r);
}

BRIDGE(b_IOConnectMethodStructureIStructureO)
{
    if (null_connection(c)) return;
    uint32_t size_io = A(c, 3);
    size_t size = size_io ? gr32(size_io) : 0;
    kern_return_t r = IOConnectCallStructMethod(A(c, 0), A(c, 1), AP(c, 4), A(c, 2), AP(c, 5), size_io ? &size : NULL);
    if (r == KERN_SUCCESS && size_io) gw32(size_io, (uint32_t)size);
    R32(c, (uint32_t)r);
}

static const struct bridge_def defs[] = {
    BFN("_IOTrySpinLock", b_IOTrySpinLock),
    BFN("_IOSpinLock", b_IOSpinLock),
    BFN("_IOSpinUnlock", b_IOSpinUnlock),
    BFN("_ev_try_lock", b_IOTrySpinLock),
    BFN("_ev_lock", b_IOSpinLock),
    BFN("_ev_unlock", b_IOSpinUnlock),
    BFN("_vm_region_recurse", b_vm_region_recurse),
    BFN("_vm_map_64", b_vm_map_64),
    BFN("_task_wire", b_task_wire),
    BFN("_mach_vm_region_info", b_kern_failure),
    BFN("_mach_vm_region_info_64", b_kern_failure),
    BFN("_vm_mapped_pages_info", b_kern_failure),
    BFN("_host_ipc_hash_info", b_kern_failure),
    BFN("_host_load_symbol_table", b_kern_failure),
    BFN("_host_zone_info", b_host_zone_info),
    BFN("_get_dp_control_port", b_invalid_host),
    BFN("_set_dp_control_port", b_invalid_host),
    BFN("_IOConnectMethodScalarIScalarO", b_IOConnectMethodScalarIScalarO),
    BFN("_IOConnectMethodScalarIStructureI", b_IOConnectMethodScalarIStructureI),
    BFN("_IOConnectMethodScalarIStructureO", b_IOConnectMethodScalarIStructureO),
    BFN("_IOConnectMethodStructureIStructureO", b_IOConnectMethodStructureIStructureO),
};

void mach_rest_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
