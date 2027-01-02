#include "bridge.h"
#include "../log.h"
#include "../record.h"

#include <IOKit/IOKitLib.h>
#include <mach/clock.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <mach/mig_errors.h>
#include <mach/thread_switch.h>
#include <pthread.h>
#include <signal.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

enum {
    G_THREAD_STATE32 = 1,
    G_FLOAT_STATE32 = 2,
    G_EXCEPTION_STATE32 = 3,
    G_THREAD_STATE = 7,
    G_FLOAT_STATE = 8,
    G_EXCEPTION_STATE = 9,
    G_DEBUG_STATE32 = 10,
    G_DEBUG_STATE = 12,
    THREAD_STATE32_COUNT = 16,
    FLOAT_STATE32_COUNT = 131,
    EXCEPTION_STATE32_COUNT = 3,
    DEBUG_STATE32_COUNT = 8,
    SUBMAP_INFO_64_COUNT = 16,
    SUBMAP_INFO_64_SIZE = 64,
    SHARE_PRIVATE = 2,
    MAX_PORTS = 1024,
};

static kern_return_t ok_task(uint32_t task)
{
    if (task == MACH_PORT_NULL) return MACH_SEND_INVALID_DEST;
    if (task != mach_task_self()) return KERN_INVALID_ARGUMENT;
    return KERN_SUCCESS;
}

#define SELF_TASK(c, task)                       \
    do {                                         \
        kern_return_t bad_ = ok_task(task);      \
        if (bad_) {                              \
            R32(c, (uint32_t)bad_);              \
            return;                              \
        }                                        \
    } while (0)

static uint32_t ool_copy(const void *data, size_t bytes)
{
    if (!bytes) return 0;
    uint32_t size = (uint32_t)((bytes + GMEM_PAGE - 1) & ~(size_t)(GMEM_PAGE - 1));
    uint32_t g = gmem_map(0, size, GPROT_RW, 0);
    if (g) memcpy(g2h(g), data, bytes);
    return g;
}

static void ool_out(uint32_t out, void *host, size_t bytes)
{
    if (out) gw32(out, host && bytes ? ool_copy(host, bytes) : 0);
    if (host && bytes) vm_deallocate(mach_task_self(), (vm_address_t)host, bytes);
}

static void *host_range(uint32_t address, uint32_t size, size_t *length)
{
    size_t page = gmem_host_page();
    uintptr_t start = (uintptr_t)g2h(address) & ~(uintptr_t)(page - 1);
    uintptr_t end = ((uintptr_t)g2h(address) + size + page - 1) & ~(uintptr_t)(page - 1);
    *length = end - start;
    return (void *)start;
}

static int guest_range(uint32_t address, uint32_t size, int need)
{
    if (!size) return 1;
    if ((uint64_t)address + size > UINT64_C(0x100000000)) return 0;
    for (uint64_t p = address & ~(uint32_t)(GMEM_PAGE - 1); p < (uint64_t)address + size; p += GMEM_PAGE) {
        int prot = gmem_page_prot((uint32_t)p);
        if (prot < 0 || (prot & need) != need) return 0;
    }
    return 1;
}

static kern_return_t range_error(uint32_t address, uint32_t size, int need)
{
    if (guest_range(address, size, 0)) return guest_range(address, size, need) ? KERN_SUCCESS : KERN_PROTECTION_FAILURE;
    return KERN_INVALID_ADDRESS;
}

BRIDGE(b_host_page_size_)
{
    if (A(c, 1)) gw32(A(c, 1), GMEM_PAGE);
    R32(c, KERN_SUCCESS);
}

BRIDGE(b_host_info)
{
    mach_msg_type_number_t count = A(c, 3) ? gr32(A(c, 3)) : 0;
    integer_t buffer[256] = {0};
    if (count > 256) count = 256;
    kern_return_t r = host_info(A(c, 0), (host_flavor_t)A(c, 1), buffer, &count);
    if (r == KERN_SUCCESS) {
        if (A(c, 1) == HOST_BASIC_INFO && count >= 5) {
            buffer[3] = CPU_TYPE_X86;
            buffer[4] = CPU_SUBTYPE_486;
            /* like hw.physmem, for programs that cannot count higher; max_mem has all of it */
            uint64_t all = 0;
            size_t size = sizeof(all);
            if (!sysctlbyname("hw.memsize", &all, &size, NULL, 0)) buffer[2] = (integer_t)(all > 0x80000000u ? 0x80000000u : all);
        }
        if (A(c, 2)) memcpy(AP(c, 2), buffer, count * sizeof(integer_t));
    }
    if (A(c, 3)) gw32(A(c, 3), count);
    R32(c, (uint32_t)r);
}

static void scale_pages(natural_t *field)
{
    uint64_t v = (uint64_t)*field * (vm_kernel_page_size / GMEM_PAGE);
    *field = v > UINT32_MAX ? UINT32_MAX : (natural_t)v;
}

BRIDGE(b_host_statistics64)
{
    mach_msg_type_number_t count = A(c, 3) ? gr32(A(c, 3)) : 0;
    integer_t buffer[256] = {0};
    if (count > 256) count = 256;
    kern_return_t r = host_statistics64(A(c, 0), (host_flavor_t)A(c, 1), buffer, &count);
    if (r == KERN_SUCCESS && A(c, 1) == HOST_VM_INFO64) {
        vm_statistics64_t v = (vm_statistics64_t)buffer;
        if (count >= 4) {
            scale_pages(&v->free_count);
            scale_pages(&v->active_count);
            scale_pages(&v->inactive_count);
            scale_pages(&v->wire_count);
        }
        if (count >= 22) {
            scale_pages(&v->purgeable_count);
            scale_pages(&v->speculative_count);
        }
    }
    if (r == KERN_SUCCESS && A(c, 2)) memcpy(AP(c, 2), buffer, count * sizeof(integer_t));
    if (A(c, 3)) gw32(A(c, 3), count);
    R32(c, (uint32_t)r);
}

BRIDGE(b_host_priv_statistics)
{
    mach_msg_type_number_t count = A(c, 3) ? gr32(A(c, 3)) : 0;
    integer_t buffer[256] = {0};
    if (count > 256) count = 256;
    kern_return_t r = host_priv_statistics(A(c, 0), (host_flavor_t)A(c, 1), buffer, &count);
    if (r == KERN_SUCCESS && A(c, 2)) memcpy(AP(c, 2), buffer, count * sizeof(integer_t));
    if (A(c, 3)) gw32(A(c, 3), count);
    R32(c, (uint32_t)r);
}

BRIDGE(b_host_request_notification)
{
    R32(c, (uint32_t)host_request_notification(A(c, 0), (host_flavor_t)A(c, 1), A(c, 2)));
}

BRIDGE(b_host_lockgroup_info)
{
    lockgroup_info_array_t info = NULL;
    mach_msg_type_number_t count = 0;
    kern_return_t r = host_lockgroup_info(A(c, 0), &info, &count);
    if (r == KERN_SUCCESS) ool_out(A(c, 1), info, count * sizeof(lockgroup_info_t));
    if (A(c, 2)) gw32(A(c, 2), r == KERN_SUCCESS ? count : 0);
    R32(c, (uint32_t)r);
}

BRIDGE(b_host_processor_info)
{
    natural_t processors = 0;
    processor_info_array_t info = NULL;
    mach_msg_type_number_t count = 0;
    kern_return_t r = host_processor_info(A(c, 0), (processor_flavor_t)A(c, 1), &processors, &info, &count);
    if (r == KERN_SUCCESS) ool_out(A(c, 3), info, count * sizeof(integer_t));
    if (A(c, 2)) gw32(A(c, 2), r == KERN_SUCCESS ? processors : 0);
    if (A(c, 4)) gw32(A(c, 4), r == KERN_SUCCESS ? count : 0);
    R32(c, (uint32_t)r);
}

static void port_array(struct gcall *c, kern_return_t r, mach_port_t *ports, mach_msg_type_number_t count, unsigned out,
                       unsigned out_count)
{
    if (r == KERN_SUCCESS) ool_out(A(c, out), ports, count * sizeof(mach_port_t));
    if (A(c, out_count)) gw32(A(c, out_count), r == KERN_SUCCESS ? count : 0);
    R32(c, (uint32_t)r);
}

BRIDGE(b_host_processor_sets)
{
    processor_set_name_array_t sets = NULL;
    mach_msg_type_number_t count = 0;
    kern_return_t r = host_processor_sets(A(c, 0), &sets, &count);
    port_array(c, r, sets, count, 1, 2);
}

BRIDGE(b_host_processors)
{
    processor_array_t list = NULL;
    mach_msg_type_number_t count = 0;
    kern_return_t r = host_processors(A(c, 0), &list, &count);
    port_array(c, r, list, count, 1, 2);
}

BRIDGE(b_host_virtual_physical_table_info)
{
    hash_info_bucket_array_t info = NULL;
    mach_msg_type_number_t count = 0;
    kern_return_t r = host_virtual_physical_table_info(A(c, 0), &info, &count);
    if (r == KERN_SUCCESS) ool_out(A(c, 1), info, count * sizeof(hash_info_bucket_t));
    if (A(c, 2)) gw32(A(c, 2), r == KERN_SUCCESS ? count : 0);
    R32(c, (uint32_t)r);
}

BRIDGE(b_processor_set_tasks)
{
    task_array_t list = NULL;
    mach_msg_type_number_t count = 0;
    kern_return_t r = processor_set_tasks(A(c, 0), &list, &count);
    port_array(c, r, list, count, 1, 2);
}

BRIDGE(b_processor_set_threads)
{
    thread_act_array_t list = NULL;
    mach_msg_type_number_t count = 0;
    kern_return_t r = processor_set_threads(A(c, 0), &list, &count);
    port_array(c, r, list, count, 1, 2);
}

BRIDGE(b_processor_set_stack_usage)
{
    unsigned total = 0;
    vm_size_t space = 0, resident = 0, maxusage = 0;
    vm_offset_t maxstack = 0;
    kern_return_t r = processor_set_stack_usage(A(c, 0), &total, &space, &resident, &maxusage, &maxstack);
    if (A(c, 1)) gw32(A(c, 1), total);
    if (A(c, 2)) gw32(A(c, 2), (uint32_t)space);
    if (A(c, 3)) gw32(A(c, 3), (uint32_t)resident);
    if (A(c, 4)) gw32(A(c, 4), (uint32_t)maxusage);
    if (A(c, 5)) gw32(A(c, 5), (uint32_t)maxstack);
    R32(c, (uint32_t)r);
}

BRIDGE(b_kern_not_supported) { R32(c, KERN_NOT_SUPPORTED); }
BRIDGE(b_kern_no_access) { R32(c, KERN_NO_ACCESS); }
BRIDGE(b_kern_invalid_argument) { R32(c, KERN_INVALID_ARGUMENT); }
BRIDGE(b_kern_invalid_host) { R32(c, KERN_INVALID_HOST); }

BRIDGE(b_clock_sleep)
{
    mach_timespec_t sleep_time = {A(c, 2), (clock_res_t)A(c, 3)}, wake = {0, 0};
    int point = bridge_cancel_point_begin();
    kern_return_t r = clock_sleep(A(c, 0), (int)A(c, 1), sleep_time, &wake);
    bridge_cancel_point_end(point);
    if (A(c, 4)) {
        gw32(A(c, 4), wake.tv_sec);
        gw32(A(c, 4) + 4, (uint32_t)wake.tv_nsec);
    }
    R32(c, (uint32_t)r);
}

BRIDGE(b_etap_trace_thread) { R32(c, (uint32_t)etap_trace_thread(A(c, 0), (boolean_t)A(c, 1))); }

BRIDGE(b_lock_set_create)
{
    SELF_TASK(c, A(c, 0));
    lock_set_t set = MACH_PORT_NULL;
    kern_return_t r = lock_set_create(mach_task_self(), &set, (int)A(c, 2), (int)A(c, 3));
    if (A(c, 1)) gw32(A(c, 1), set);
    R32(c, (uint32_t)r);
}

BRIDGE(b_lock_set_destroy)
{
    SELF_TASK(c, A(c, 0));
    R32(c, (uint32_t)lock_set_destroy(mach_task_self(), A(c, 1)));
}

BRIDGE(b_mach_error)
{
    fflush(stdout);
    mach_error((char *)(AS(c, 0) ? AS(c, 0) : ""), (mach_error_t)A(c, 1));
}

static uint32_t guest_text(const char *text)
{
    static struct {
        const char *host;
        uint32_t guest;
    } cache[128];
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    if (!text) return 0;
    pthread_mutex_lock(&lock);
    uint32_t guest = 0;
    for (int k = 0; k < 128 && !guest; ++k) {
        if (cache[k].host == text) guest = cache[k].guest;
        else if (!cache[k].host) {
            cache[k].host = text;
            cache[k].guest = guest = gstrdup(text);
        }
    }
    pthread_mutex_unlock(&lock);
    return guest ? guest : gstrdup(text);
}

BRIDGE(b_mach_error_type) { R32(c, guest_text(mach_error_type((mach_error_t)A(c, 0)))); }

BRIDGE(b_slot_name)
{
    char *name = NULL, *subname = NULL;
    slot_name((cpu_type_t)A(c, 0), (cpu_subtype_t)A(c, 1), &name, &subname);
    if (A(c, 2)) gw32(A(c, 2), guest_text(name));
    if (A(c, 3)) gw32(A(c, 3), guest_text(subname));
}

static int portable(uint32_t message, uint32_t size)
{
    if (!message) return 1;
    uint32_t bits = gr32(message);
    if (!(bits & MACH_MSGH_BITS_COMPLEX)) return 1;
    if (size < sizeof(mach_msg_header_t) + 4) return 0;
    uint32_t count = gr32(message + sizeof(mach_msg_header_t));
    uint32_t at = message + sizeof(mach_msg_header_t) + 4;
    for (uint32_t k = 0; k < count; ++k) {
        if (at + 12 > message + size || gr8(at + 11) != MACH_MSG_PORT_DESCRIPTOR) return 0;
        at += 12;
    }
    return 1;
}

static mach_msg_return_t message(uint32_t msg, mach_msg_option_t option, mach_msg_size_t send, mach_msg_size_t receive,
                                 mach_port_t name, mach_msg_timeout_t timeout, mach_port_t notify, uint32_t rcv_msg,
                                 mach_msg_size_t limit)
{
    if ((option & MACH_SEND_MSG) && !portable(msg, send)) return MACH_SEND_INVALID_TYPE;
    int point = (option & MACH_RCV_MSG) ? bridge_cancel_point_begin() : 0;
    mach_msg_return_t r = rcv_msg ? mach_msg_overwrite(gp(msg), option, send, receive, name, timeout, notify, gp(rcv_msg), limit)
                                  : mach_msg(gp(msg), option, send, receive, name, timeout, notify);
    bridge_cancel_point_end(point);
    return r;
}

BRIDGE(b_mach_msg_overwrite)
{
    R32(c, (uint32_t)message(A(c, 0), (mach_msg_option_t)A(c, 1), A(c, 2), A(c, 3), A(c, 4), A(c, 5), A(c, 6), A(c, 7),
                             A(c, 8)));
}

BRIDGE(b_mach_msg_send)
{
    uint32_t msg = A(c, 0);
    R32(c, (uint32_t)message(msg, MACH_SEND_MSG, gr32(msg + 4), 0, MACH_PORT_NULL, 0, MACH_PORT_NULL, 0, 0));
}

BRIDGE(b_mach_msg_receive)
{
    uint32_t msg = A(c, 0);
    R32(c, (uint32_t)message(msg, MACH_RCV_MSG, 0, gr32(msg + 4), gr32(msg + 12), 0, MACH_PORT_NULL, 0, 0));
}

static mach_msg_return_t serve(uint32_t demux, mach_msg_size_t max, mach_port_t port, mach_msg_option_t options, int once)
{
    mach_msg_size_t size = max + MAX_TRAILER_SIZE;
    uint32_t request = gcalloc(1, size), reply = gcalloc(1, size);
    mach_msg_return_t r;
    for (;;) {
        r = message(request, MACH_RCV_MSG | (options & ~MACH_SEND_MSG), 0, size, port, 0, MACH_PORT_NULL, 0, 0);
        if (r != MACH_MSG_SUCCESS) {
            if (r == MACH_RCV_TOO_LARGE && !once) continue;
            break;
        }
        uint32_t args[2] = {request, reply};
        cpu_call(demux, args, 2);
        uint32_t bits = gr32(reply);
        if (!(bits & MACH_MSGH_BITS_COMPLEX)) {
            int32_t code = (int32_t)gr32(reply + 32);
            if (code == MIG_NO_REPLY) gw32(reply + 8, MACH_PORT_NULL);
            else if (code != KERN_SUCCESS && (gr32(request) & MACH_MSGH_BITS_COMPLEX)) {
                gw32(request + 8, MACH_PORT_NULL);
                mach_msg_destroy(g2h(request));
            }
        }
        if (gr32(reply + 8) == MACH_PORT_NULL) {
            if (bits & MACH_MSGH_BITS_COMPLEX) mach_msg_destroy(g2h(reply));
        } else {
            mach_msg_option_t send = MACH_SEND_MSG | (options & MACH_SEND_TIMEOUT);
            if (MACH_MSGH_BITS_REMOTE(bits) == MACH_MSG_TYPE_MOVE_SEND_ONCE) send |= MACH_SEND_TIMEOUT;
            r = message(reply, send, gr32(reply + 4), 0, MACH_PORT_NULL, 0, MACH_PORT_NULL, 0, 0);
            if (r == MACH_SEND_INVALID_DEST || r == MACH_SEND_TIMED_OUT) {
                mach_msg_destroy(g2h(reply));
                r = MACH_MSG_SUCCESS;
            }
            if (r != MACH_MSG_SUCCESS) break;
        }
        if (once) break;
    }
    gfree(request);
    gfree(reply);
    return r;
}

BRIDGE(b_mach_msg_server) { R32(c, (uint32_t)serve(A(c, 0), A(c, 1), A(c, 2), (mach_msg_option_t)A(c, 3), 0)); }
BRIDGE(b_mach_msg_server_once) { R32(c, (uint32_t)serve(A(c, 0), A(c, 1), A(c, 2), (mach_msg_option_t)A(c, 3), 1)); }

BRIDGE(b_mig_allocate)
{
    uint32_t size = (A(c, 1) + GMEM_PAGE - 1) & ~(uint32_t)(GMEM_PAGE - 1);
    uint32_t g = size ? gmem_map(0, size, GPROT_RW, 0) : 0;
    if (A(c, 0)) gw32(A(c, 0), g);
}

BRIDGE(b_mig_deallocate)
{
    uint32_t size = (A(c, 1) + GMEM_PAGE - 1) & ~(uint32_t)(GMEM_PAGE - 1);
    if (A(c, 0) && size) gmem_unmap(A(c, 0) & ~(uint32_t)(GMEM_PAGE - 1), size);
}

BRIDGE(b_mig_reply_setup)
{
    if (A(c, 0) && A(c, 1)) mig_reply_setup(AP(c, 0), AP(c, 1));
}

BRIDGE(b_mach_port_extract_right)
{
    mach_port_t poly = MACH_PORT_NULL;
    mach_msg_type_name_t type = 0;
    kern_return_t r = mach_port_extract_right(A(c, 0), A(c, 1), A(c, 2), &poly, &type);
    if (!r && s32_other_task(A(c, 0))) s32_other_thread(poly, A(c, 0));
    if (A(c, 3)) gw32(A(c, 3), poly);
    if (A(c, 4)) gw32(A(c, 4), type);
    R32(c, (uint32_t)r);
}

BRIDGE(b_mach_port_get_context)
{
    SELF_TASK(c, A(c, 0));
    mach_port_context_t context = 0;
    kern_return_t r = mach_port_get_context(mach_task_self(), A(c, 1), &context);
    if (A(c, 2)) gw64(A(c, 2), context);
    R32(c, (uint32_t)r);
}

BRIDGE(b_mach_port_set_context)
{
    SELF_TASK(c, A(c, 0));
    R32(c, (uint32_t)mach_port_set_context(mach_task_self(), A(c, 1), (mach_port_context_t)AQ(c, 2)));
}

BRIDGE(b_mach_port_get_set_status)
{
    SELF_TASK(c, A(c, 0));
    mach_port_name_array_t members = NULL;
    mach_msg_type_number_t count = 0;
    kern_return_t r = mach_port_get_set_status(mach_task_self(), A(c, 1), &members, &count);
    port_array(c, r, members, count, 2, 3);
}

BRIDGE(b_mach_port_kobject)
{
    SELF_TASK(c, A(c, 0));
    natural_t type = 0;
    mach_vm_address_t address = 0;
    kern_return_t r = mach_port_kobject(mach_task_self(), A(c, 1), &type, &address);
    if (A(c, 2)) gw32(A(c, 2), type);
    if (A(c, 3)) gw64(A(c, 3), address);
    R32(c, (uint32_t)r);
}

BRIDGE(b_mach_port_names)
{
    SELF_TASK(c, A(c, 0));
    mach_port_name_array_t names = NULL;
    mach_port_type_array_t types = NULL;
    mach_msg_type_number_t name_count = 0, type_count = 0;
    kern_return_t r = mach_port_names(mach_task_self(), &names, &name_count, &types, &type_count);
    if (r == KERN_SUCCESS) {
        ool_out(A(c, 1), names, name_count * sizeof(mach_port_name_t));
        ool_out(A(c, 3), types, type_count * sizeof(mach_port_type_t));
    }
    if (A(c, 2)) gw32(A(c, 2), r == KERN_SUCCESS ? name_count : 0);
    if (A(c, 4)) gw32(A(c, 4), r == KERN_SUCCESS ? type_count : 0);
    R32(c, (uint32_t)r);
}

BRIDGE(b_mach_port_request_notification)
{
    SELF_TASK(c, A(c, 0));
    mach_port_t previous = MACH_PORT_NULL;
    kern_return_t r = mach_port_request_notification(mach_task_self(), A(c, 1), (mach_msg_id_t)A(c, 2), A(c, 3), A(c, 4),
                                                     A(c, 5), &previous);
    if (A(c, 6)) gw32(A(c, 6), previous);
    R32(c, (uint32_t)r);
}

BRIDGE(b_mach_port_space_info)
{
    SELF_TASK(c, A(c, 0));
    ipc_info_space_t space;
    ipc_info_name_array_t table = NULL;
    ipc_info_tree_name_array_t tree = NULL;
    mach_msg_type_number_t table_count = 0, tree_count = 0;
    kern_return_t r = mach_port_space_info(mach_task_self(), &space, &table, &table_count, &tree, &tree_count);
    if (r == KERN_SUCCESS) {
        if (A(c, 1)) memcpy(AP(c, 1), &space, sizeof(space));
        ool_out(A(c, 2), table, table_count * sizeof(ipc_info_name_t));
        ool_out(A(c, 4), tree, tree_count * sizeof(ipc_info_tree_name_t));
    }
    if (A(c, 3)) gw32(A(c, 3), r == KERN_SUCCESS ? table_count : 0);
    if (A(c, 5)) gw32(A(c, 5), r == KERN_SUCCESS ? tree_count : 0);
    R32(c, (uint32_t)r);
}

BRIDGE(b_mach_ports_lookup)
{
    SELF_TASK(c, A(c, 0));
    mach_port_array_t ports = NULL;
    mach_msg_type_number_t count = 0;
    kern_return_t r = mach_ports_lookup(mach_task_self(), &ports, &count);
    port_array(c, r, ports, count, 1, 2);
}

BRIDGE(b_mach_ports_register)
{
    SELF_TASK(c, A(c, 0));
    R32(c, (uint32_t)mach_ports_register(mach_task_self(), AP(c, 1), A(c, 2)));
}

BRIDGE(b_semaphore_signal_thread) { R32(c, (uint32_t)s32_semaphore_signal_thread(A(c, 0), A(c, 1))); }
BRIDGE(b_semaphore_wait_signal)
{
    semaphore_t signal = A(c, 1);
    int point = bridge_cancel_point_begin();
    kern_return_t r = s32_semaphore_wait(A(c, 0), &signal, NULL);
    bridge_cancel_point_end(point);
    R32(c, (uint32_t)r);
}
BRIDGE(b_semaphore_timedwait_signal)
{
    mach_timespec_t t = {A(c, 2), (clock_res_t)A(c, 3)};
    semaphore_t signal = A(c, 1);
    int point = bridge_cancel_point_begin();
    kern_return_t r = s32_semaphore_wait(A(c, 0), &signal, &t);
    bridge_cancel_point_end(point);
    R32(c, (uint32_t)r);
}

BRIDGE(b_task_for_pid)
{
    mach_port_name_t task = MACH_PORT_NULL;
    kern_return_t r = task_for_pid(A(c, 0), (int)A(c, 1), &task);
    if (A(c, 2)) gw32(A(c, 2), task);
    R32(c, (uint32_t)r);
}

BRIDGE(b_task_name_for_pid)
{
    mach_port_name_t task = MACH_PORT_NULL;
    kern_return_t r = task_name_for_pid(A(c, 0), (int)A(c, 1), &task);
    if (A(c, 2)) gw32(A(c, 2), task);
    R32(c, (uint32_t)r);
}

BRIDGE(b_task_self_trap) { R32(c, mach_task_self()); }

BRIDGE(b_task_create)
{
    task_t child = MACH_PORT_NULL;
    kern_return_t r = task_create(A(c, 0), AP(c, 1), A(c, 2), (boolean_t)A(c, 3), &child);
    if (A(c, 4)) gw32(A(c, 4), child);
    R32(c, (uint32_t)r);
}

BRIDGE(b_task_terminate)
{
    if (A(c, 0) == mach_task_self()) {
        bridge_note_exit("task_terminate", 0, c->ret);
        s32_record_write();
        kill(getpid(), SIGKILL);
    }
    R32(c, (uint32_t)task_terminate(A(c, 0)));
}
BRIDGE(b_task_suspend) { R32(c, (uint32_t)task_suspend(A(c, 0))); }
BRIDGE(b_task_resume) { R32(c, (uint32_t)task_resume(A(c, 0))); }
BRIDGE(b_task_assign) { R32(c, (uint32_t)task_assign(A(c, 0), A(c, 1), (boolean_t)A(c, 2))); }
BRIDGE(b_task_assign_default) { R32(c, (uint32_t)task_assign_default(A(c, 0), (boolean_t)A(c, 1))); }
BRIDGE(b_task_sample) { R32(c, (uint32_t)task_sample(A(c, 0), A(c, 1))); }
BRIDGE(b_task_set_port_space) { R32(c, (uint32_t)task_set_port_space(A(c, 0), (int)A(c, 1))); }
BRIDGE(b_task_set_emulation) { R32(c, (uint32_t)task_set_emulation(A(c, 0), A(c, 1), (int)A(c, 2))); }
BRIDGE(b_task_set_emulation_vector)
{
    R32(c, (uint32_t)task_set_emulation_vector(A(c, 0), (int)A(c, 1), AP(c, 2), A(c, 3)));
}

BRIDGE(b_task_get_emulation_vector)
{
    int start = 0;
    emulation_vector_t vector = NULL;
    mach_msg_type_number_t count = 0;
    kern_return_t r = task_get_emulation_vector(A(c, 0), &start, &vector, &count);
    if (A(c, 1)) gw32(A(c, 1), (uint32_t)start);
    if (r == KERN_SUCCESS) ool_out(A(c, 2), vector, count * sizeof(vm_offset_t));
    if (A(c, 3)) gw32(A(c, 3), r == KERN_SUCCESS ? count : 0);
    R32(c, (uint32_t)r);
}

BRIDGE(b_task_get_assignment)
{
    processor_set_name_t set = MACH_PORT_NULL;
    kern_return_t r = task_get_assignment(A(c, 0), &set);
    if (A(c, 1)) gw32(A(c, 1), set);
    R32(c, (uint32_t)r);
}

BRIDGE(b_task_get_special_port)
{
    mach_port_t port = MACH_PORT_NULL;
    kern_return_t r = task_get_special_port(A(c, 0), (int)A(c, 1), &port);
    if (A(c, 2)) gw32(A(c, 2), port);
    R32(c, (uint32_t)r);
}

BRIDGE(b_task_set_special_port) { R32(c, (uint32_t)task_set_special_port(A(c, 0), (int)A(c, 1), A(c, 2))); }

BRIDGE(b_task_policy)
{
    R32(c, (uint32_t)task_policy(A(c, 0), (policy_t)A(c, 1), AP(c, 2), A(c, 3), (boolean_t)A(c, 4), (boolean_t)A(c, 5)));
}

BRIDGE(b_task_set_policy)
{
    R32(c, (uint32_t)task_set_policy(A(c, 0), A(c, 1), (policy_t)A(c, 2), AP(c, 3), A(c, 4), AP(c, 5), A(c, 6),
                                     (boolean_t)A(c, 7)));
}

BRIDGE(b_task_policy_set)
{
    R32(c, (uint32_t)task_policy_set(A(c, 0), (task_policy_flavor_t)A(c, 1), AP(c, 2), A(c, 3)));
}

BRIDGE(b_task_policy_get)
{
    mach_msg_type_number_t count = A(c, 3) ? gr32(A(c, 3)) : 0;
    boolean_t get_default = A(c, 4) ? (boolean_t)gr32(A(c, 4)) : 0;
    kern_return_t r = task_policy_get(A(c, 0), (task_policy_flavor_t)A(c, 1), AP(c, 2), &count, &get_default);
    if (A(c, 3)) gw32(A(c, 3), count);
    if (A(c, 4)) gw32(A(c, 4), (uint32_t)get_default);
    R32(c, (uint32_t)r);
}

BRIDGE(b_task_set_info)
{
    R32(c, (uint32_t)task_set_info(A(c, 0), (task_flavor_t)A(c, 1), AP(c, 2), A(c, 3)));
}

BRIDGE(b_task_threads)
{
    SELF_TASK(c, A(c, 0));
    uint32_t ports[MAX_PORTS];
    uint32_t n = s32_signals_thread_ports(ports, MAX_PORTS);
    for (uint32_t k = 0; k < n; ++k) mach_port_mod_refs(mach_task_self(), ports[k], MACH_PORT_RIGHT_SEND, 1);
    uint32_t list = n ? ool_copy(ports, n * sizeof(uint32_t)) : 0;
    if (A(c, 1)) gw32(A(c, 1), list);
    if (A(c, 2)) gw32(A(c, 2), n);
    R32(c, KERN_SUCCESS);
}

static uint32_t words_of(uint32_t flavor)
{
    return flavor == G_THREAD_STATE32 ? THREAD_STATE32_COUNT : flavor == G_FLOAT_STATE32 ? FLOAT_STATE32_COUNT
           : flavor == G_EXCEPTION_STATE32 ? EXCEPTION_STATE32_COUNT : flavor == G_DEBUG_STATE32 ? DEBUG_STATE32_COUNT : 0;
}

static uint32_t either_kind(uint32_t flavor)
{
    return flavor == G_THREAD_STATE || flavor == G_FLOAT_STATE || flavor == G_EXCEPTION_STATE ? flavor - 6
           : flavor == G_DEBUG_STATE ? G_DEBUG_STATE32 : 0;
}

static void read_fault(struct gthread *t, void *context)
{
    uint32_t *words = context;
    const struct cpu_fault *f = t->fault;
    if (!f) return;
    words[0] = (uint32_t)f->trapno;
    words[1] = f->err;
    words[2] = f->vaddr;
}

static kern_return_t thread_state(uint32_t port, uint32_t flavor, uint32_t *words, uint32_t *count)
{
    uint32_t regs[16], header = 0, room = *count, kind = either_kind(flavor);
    uint8_t fx[288];
    if (kind) {
        header = 2;
        flavor = kind;
    }
    if (flavor != G_DEBUG_STATE32 && s32_signals_thread_state(port, regs, fx) != 0) return KERN_INVALID_ARGUMENT;
    uint32_t need = words_of(flavor);
    if (!need || room < need + header) return KERN_INVALID_ARGUMENT;
    if (header) {
        words[0] = flavor;
        words[1] = need;
        words += 2;
    }
    memset(words, 0, need * 4);
    if (flavor == G_THREAD_STATE32) memcpy(words, regs, sizeof(regs));
    else if (flavor == G_FLOAT_STATE32) memcpy(words + 2, fx, sizeof(fx));
    else if (flavor == G_EXCEPTION_STATE32) s32_signals_with_port(port, read_fault, words);
    else if (s32_thread_debug_state(port, words, 0) != 0) return KERN_INVALID_ARGUMENT;
    *count = need + header;
    return KERN_SUCCESS;
}

static int debug_control_is_valid(uint32_t *dr7)
{
    for (int k = 0; k < 4; ++k) {
        uint32_t kind = *dr7 >> (16 + 4 * k) & 3, length = *dr7 >> (18 + 4 * k) & 3;
        if (kind == 2 || (kind == 0 && length)) return 0;
    }
    if (*dr7 & 0xaa) return 0;
    *dr7 = (*dr7 & ~0xd800u) | 0x400;
    return 1;
}

struct new_state {
    uint32_t flavor;
    const uint32_t *words;
    int done;
};

/* only a thread whose fault the program looks at is where its registers can change */
static void change_fault_state(struct gthread *t, void *context)
{
    static const int order[8] = {0, 3, 1, 2, 7, 6, 5, 4};
    struct new_state *n = context;
    struct cpu_state *s = t->fault_state;
    if (!s) return;
    if (n->flavor == G_THREAD_STATE32) {
        for (int k = 0; k < 8; ++k) s->regs[order[k]] = n->words[k];
        s->eflags = n->words[9];
        s->eip = n->words[10];
        s->fs = (uint16_t)n->words[14];
        s->gs = (uint16_t)n->words[15];
    } else {
        memcpy(s->fx, n->words + 2, sizeof(s->fx));
    }
    n->done = 1;
}

static void other_breakpoints(struct gthread *t, void *values) { cpu_breakpoints(t, values); }

static kern_return_t set_thread_state(uint32_t port, uint32_t flavor, const uint32_t *words, uint32_t count)
{
    uint32_t kind = either_kind(flavor), values[DEBUG_STATE32_COUNT];
    if (kind) {
        if (count < 2 || words[0] != kind) return KERN_INVALID_ARGUMENT;
        flavor = kind;
        words += 2;
        count -= 2;
    }
    if (flavor == G_EXCEPTION_STATE32) return KERN_INVALID_ARGUMENT;
    if (!words_of(flavor) || count < words_of(flavor)) return KERN_INVALID_ARGUMENT;
    if (flavor == G_DEBUG_STATE32) {
        memcpy(values, words, sizeof(values));
        if (!debug_control_is_valid(&values[7]) || s32_thread_debug_state(port, values, 1)) return KERN_INVALID_ARGUMENT;
        struct gthread *me = gthread_current();
        if (me && pthread_mach_thread_np((pthread_t)me->host_thread) == port) cpu_breakpoints(me, values);
        else s32_signals_with_port(port, other_breakpoints, values);
        return KERN_SUCCESS;
    }
    struct new_state n = {flavor, words, 0};
    if (!s32_signals_with_port(port, change_fault_state, &n)) return KERN_INVALID_ARGUMENT;
    return n.done ? KERN_SUCCESS : KERN_NOT_SUPPORTED;
}

int s32_thread_state_of_fault(struct gthread *t, uint32_t flavor, uint32_t *words, uint32_t *count)
{
    return thread_state(pthread_mach_thread_np((pthread_t)t->host_thread), flavor, words, count);
}

int s32_set_state_of_fault(struct gthread *t, uint32_t flavor, const uint32_t *words, uint32_t count)
{
    return set_thread_state(pthread_mach_thread_np((pthread_t)t->host_thread), flavor, words, count);
}

BRIDGE(b_thread_set_state)
{
    R32(c, A(c, 2) ? (uint32_t)set_thread_state(A(c, 0), A(c, 1), AP(c, 2), A(c, 3)) : KERN_INVALID_ARGUMENT);
}

BRIDGE(b_thread_get_state)
{
    R32(c, A(c, 2) && A(c, 3) ? (uint32_t)thread_state(A(c, 0), A(c, 1), AP(c, 2), AP(c, 3)) : KERN_INVALID_ARGUMENT);
}

BRIDGE(b_thread_abort) { R32(c, (uint32_t)thread_abort(A(c, 0))); }
BRIDGE(b_thread_abort_safely) { R32(c, (uint32_t)thread_abort_safely(A(c, 0))); }
BRIDGE(b_thread_depress_abort) { R32(c, (uint32_t)thread_depress_abort(A(c, 0))); }
BRIDGE(b_thread_assign) { R32(c, (uint32_t)thread_assign(A(c, 0), A(c, 1))); }
BRIDGE(b_thread_assign_default) { R32(c, (uint32_t)thread_assign_default(A(c, 0))); }
BRIDGE(b_thread_sample) { R32(c, (uint32_t)thread_sample(A(c, 0), A(c, 1))); }
BRIDGE(b_thread_wire) { R32(c, (uint32_t)thread_wire(A(c, 0), A(c, 1), (boolean_t)A(c, 2))); }

BRIDGE(b_thread_switch)
{
    R32(c, (uint32_t)thread_switch(A(c, 0), (int)A(c, 1), A(c, 2)));
}

BRIDGE(b_thread_get_assignment)
{
    processor_set_name_t set = MACH_PORT_NULL;
    kern_return_t r = thread_get_assignment(A(c, 0), &set);
    if (A(c, 1)) gw32(A(c, 1), set);
    R32(c, (uint32_t)r);
}

BRIDGE(b_thread_get_special_port)
{
    mach_port_t port = MACH_PORT_NULL;
    kern_return_t r = thread_get_special_port(A(c, 0), (int)A(c, 1), &port);
    if (r && A(c, 1) == THREAD_KERNEL_PORT) {
        r = mach_port_mod_refs(mach_task_self(), A(c, 0), MACH_PORT_RIGHT_SEND, 1);
        port = r ? MACH_PORT_NULL : A(c, 0);
    }
    if (A(c, 2)) gw32(A(c, 2), port);
    R32(c, (uint32_t)r);
}

BRIDGE(b_thread_set_special_port) { R32(c, (uint32_t)thread_set_special_port(A(c, 0), (int)A(c, 1), A(c, 2))); }

BRIDGE(b_thread_policy)
{
    R32(c, (uint32_t)thread_policy(A(c, 0), (policy_t)A(c, 1), AP(c, 2), A(c, 3), (boolean_t)A(c, 4)));
}

BRIDGE(b_thread_set_policy)
{
    R32(c, (uint32_t)thread_set_policy(A(c, 0), A(c, 1), (policy_t)A(c, 2), AP(c, 3), A(c, 4), AP(c, 5), A(c, 6)));
}

BRIDGE(b_vm_copy)
{
    SELF_TASK(c, A(c, 0));
    uint32_t source = A(c, 1), size = A(c, 2), target = A(c, 3);
    kern_return_t r = range_error(source, size, GPROT_R);
    if (!r) r = range_error(target, size, GPROT_W);
    if (!r && size) memmove(g2h(target), g2h(source), size);
    R32(c, (uint32_t)r);
}

/* a copy of another program's memory, in new pages */
static kern_return_t other_copy(uint32_t task, uint32_t address, uint32_t size, uint32_t *copy)
{
    uint32_t start = address & ~(uint32_t)(GMEM_PAGE - 1);
    if ((uint64_t)address + size > GMEM_RUNTIME_END) return KERN_INVALID_ADDRESS;
    uint32_t span = (address + size - start + GMEM_PAGE - 1) & ~(uint32_t)(GMEM_PAGE - 1);
    *copy = 0;
    if (!size) return KERN_SUCCESS;
    uint32_t pages = gmem_map(0, span, GPROT_RW, 0);
    if (!pages) return KERN_RESOURCE_SHORTAGE;
    kern_return_t r = s32_other_read(task, start, span, g2h(pages));
    if (r) gmem_unmap(pages, span);
    else *copy = pages + (address - start);
    return r;
}

BRIDGE(b_vm_read)
{
    if (s32_other_task(A(c, 0))) {
        uint32_t copied = 0;
        kern_return_t got = other_copy(A(c, 0), A(c, 1), A(c, 2), &copied);
        if (A(c, 3)) gw32(A(c, 3), copied);
        if (A(c, 4)) gw32(A(c, 4), got ? 0 : A(c, 2));
        R32(c, (uint32_t)got);
        return;
    }
    SELF_TASK(c, A(c, 0));
    uint32_t address = A(c, 1), size = A(c, 2);
    kern_return_t r = range_error(address, size, GPROT_R);
    uint32_t copy = 0;
    if (!r && size) {
        copy = ool_copy(g2h(address), size);
        if (!copy) r = KERN_RESOURCE_SHORTAGE;
    }
    if (A(c, 3)) gw32(A(c, 3), r ? 0 : copy);
    if (A(c, 4)) gw32(A(c, 4), r ? 0 : size);
    R32(c, (uint32_t)r);
}

BRIDGE(b_vm_read_list)
{
    SELF_TASK(c, A(c, 0));
    uint32_t list = A(c, 1), count = A(c, 2);
    if (count > VM_MAP_ENTRY_MAX) {
        R32(c, KERN_INVALID_ARGUMENT);
        return;
    }
    kern_return_t result = KERN_SUCCESS;
    for (uint32_t k = 0; k < count; ++k) {
        uint32_t entry = list + 8 * k, address = gr32(entry), size = gr32(entry + 4);
        kern_return_t r = range_error(address, size, GPROT_R);
        uint32_t copy = !r && size ? ool_copy(g2h(address), size) : 0;
        if (r) result = r;
        gw32(entry, copy);
        if (r) gw32(entry + 4, 0);
    }
    R32(c, (uint32_t)result);
}

BRIDGE(b_vm_read_overwrite)
{
    int other = s32_other_task(A(c, 0));
    if (!other) SELF_TASK(c, A(c, 0));
    uint32_t address = A(c, 1), size = A(c, 2), data = A(c, 3);
    kern_return_t r = other ? KERN_SUCCESS : range_error(address, size, GPROT_R);
    if (!r) r = range_error(data, size, GPROT_W);
    if (!r && other) r = s32_other_read(A(c, 0), address, size, g2h(data));
    else if (!r && size) memmove(g2h(data), g2h(address), size);
    if (A(c, 4)) gw32(A(c, 4), r ? 0 : size);
    R32(c, (uint32_t)r);
}

BRIDGE(b_vm_write)
{
    int other = s32_other_task(A(c, 0));
    if (!other) SELF_TASK(c, A(c, 0));
    uint32_t address = A(c, 1), data = A(c, 2), size = A(c, 3);
    kern_return_t r = range_error(data, size, GPROT_R);
    if (!r && other) {
        R32(c, (uint32_t)s32_other_write(A(c, 0), address, g2h(data), size));
        return;
    }
    if (!r) r = range_error(address, size, GPROT_W);
    if (!r && size) memmove(g2h(address), g2h(data), size);
    R32(c, (uint32_t)r);
}

BRIDGE(b_vm_behavior_set)
{
    SELF_TASK(c, A(c, 0));
    if (!guest_range(A(c, 1), A(c, 2), 0)) {
        R32(c, KERN_INVALID_ADDRESS);
        return;
    }
    size_t length;
    void *host = host_range(A(c, 1), A(c, 2), &length);
    kern_return_t r = vm_behavior_set(mach_task_self(), (vm_address_t)host, length, (vm_behavior_t)A(c, 3));
    R32(c, (uint32_t)(r == KERN_INVALID_ADDRESS ? KERN_SUCCESS : r));
}

BRIDGE(b_vm_inherit)
{
    SELF_TASK(c, A(c, 0));
    if (!guest_range(A(c, 1), A(c, 2), 0)) {
        R32(c, KERN_INVALID_ADDRESS);
        return;
    }
    size_t length;
    void *host = host_range(A(c, 1), A(c, 2), &length);
    if (gmem_share_hook) gmem_share_hook();
    R32(c, (uint32_t)vm_inherit(mach_task_self(), (vm_address_t)host, length, (vm_inherit_t)A(c, 3)));
}

BRIDGE(b_vm_msync)
{
    SELF_TASK(c, A(c, 0));
    if (!guest_range(A(c, 1), A(c, 2), 0)) {
        R32(c, KERN_INVALID_ADDRESS);
        return;
    }
    size_t length;
    void *host = host_range(A(c, 1), A(c, 2), &length);
    R32(c, (uint32_t)vm_msync(mach_task_self(), (vm_address_t)host, length, (vm_sync_t)A(c, 3)));
}

BRIDGE(b_vm_machine_attribute)
{
    SELF_TASK(c, A(c, 0));
    vm_machine_attribute_val_t value = A(c, 4) ? (vm_machine_attribute_val_t)gr32(A(c, 4)) : 0;
    size_t length;
    void *host = host_range(A(c, 1), A(c, 2), &length);
    kern_return_t r = vm_machine_attribute(mach_task_self(), (vm_address_t)host, length,
                                           (vm_machine_attribute_t)A(c, 3), &value);
    if (A(c, 4)) gw32(A(c, 4), (uint32_t)value);
    R32(c, (uint32_t)r);
}

BRIDGE(b_vm_map_page_query)
{
    SELF_TASK(c, A(c, 0));
    integer_t disposition = 0, references = 0;
    kern_return_t r = vm_map_page_query(mach_task_self(), (vm_offset_t)g2h(A(c, 1)), &disposition, &references);
    if (A(c, 2)) gw32(A(c, 2), (uint32_t)disposition);
    if (A(c, 3)) gw32(A(c, 3), (uint32_t)references);
    R32(c, (uint32_t)r);
}

BRIDGE(b_vm_purgable_control)
{
    SELF_TASK(c, A(c, 0));
    int state = A(c, 3) ? (int)gr32(A(c, 3)) : 0;
    kern_return_t r = vm_purgable_control(mach_task_self(), (vm_address_t)g2h(A(c, 1)), (vm_purgable_t)A(c, 2), &state);
    if (r == KERN_INVALID_ARGUMENT && guest_range(A(c, 1), 1, 0)) {
        r = KERN_SUCCESS;
        state = VM_PURGABLE_NONVOLATILE;
    }
    if (A(c, 3)) gw32(A(c, 3), (uint32_t)state);
    R32(c, (uint32_t)r);
}

static kern_return_t wire(uint32_t host_priv, uint32_t task, uint32_t address, uint32_t size, vm_prot_t access)
{
    kern_return_t bad = ok_task(task);
    if (bad) return bad;
    size_t length;
    void *host = host_range(address, size, &length);
    return vm_wire(host_priv, mach_task_self(), (vm_address_t)host, length, access);
}

BRIDGE(b_vm_wire) { R32(c, (uint32_t)wire(A(c, 0), A(c, 1), A(c, 2), A(c, 3), (vm_prot_t)A(c, 4))); }
BRIDGE(b_mach_vm_wire)
{
    if (AQ(c, 2) >> 32 || AQ(c, 4) >> 32) {
        R32(c, KERN_INVALID_ADDRESS);
        return;
    }
    R32(c, (uint32_t)wire(A(c, 0), A(c, 1), A(c, 2), A(c, 4), (vm_prot_t)A(c, 6)));
}

static uint32_t reserve_host_aligned(uint32_t hint, uint32_t size, uint32_t mask, int fixed, int prot)
{
    uint32_t align = (uint32_t)gmem_host_page();
    if (mask + 1 > align) align = mask + 1;
    if (fixed) return gmem_map(hint, size, prot, 1);
    uint32_t found = gmem_reserve(0, size, align, GPROT_NONE, 0);
    if (!found) return 0;
    gmem_forget(found, size);
    return gmem_map(found, size, prot, 1);
}

static uint32_t delta_of(mach_port_t port);

/* of a whole mapped host page the program knows only the part it asked for, and releases only that */
static void keep_part(uint32_t address, uint32_t span, uint32_t inner, uint32_t size)
{
    uint32_t low = inner & ~4095u, high = (inner + size + 4095) & ~4095u;
    gmem_spare(address, low);
    if (high < span) gmem_spare(address + high, span - high);
}

BRIDGE(b_vm_map)
{
    SELF_TASK(c, A(c, 0));
    uint32_t address_out = A(c, 1), size = A(c, 2), mask = A(c, 3), flags = A(c, 4), object = A(c, 5), offset = A(c, 6);
    boolean_t copy = (boolean_t)A(c, 7);
    vm_prot_t current = (vm_prot_t)A(c, 8), maximum = (vm_prot_t)A(c, 9);
    vm_inherit_t inherit = (vm_inherit_t)A(c, 10);
    int fixed = !(flags & VM_FLAGS_ANYWHERE);
    if (!address_out || !size) {
        R32(c, KERN_INVALID_ARGUMENT);
        return;
    }
    if (fixed && object == MACH_PORT_NULL) {
        uint32_t address = gr32(address_out) & ~(uint32_t)(GMEM_PAGE - 1);
        kern_return_t r = address & mask ? KERN_NO_SPACE : s32_claim(address, size, current & GPROT_RWX, flags & VM_FLAGS_OVERWRITE);
        if (r == KERN_SUCCESS) gw32(address_out, address);
        R32(c, (uint32_t)r);
        return;
    }
    uint32_t page = (uint32_t)gmem_host_page();
    uint32_t inner = 0;
    if (object != MACH_PORT_NULL) {
        uint32_t at = offset + delta_of(object);
        inner = at & (page - 1);
        offset = at - inner;
    }
    uint32_t span = (size + inner + page - 1) & ~(page - 1);
    uint32_t hint = gr32(address_out);
    if (fixed && (hint & (page - 1))) {
        R32(c, KERN_INVALID_ARGUMENT);
        return;
    }
    if (fixed) {
        int replace = flags & VM_FLAGS_OVERWRITE;
        int room = span <= size || (replace ? gmem_is_unused : gmem_is_free)(hint + size, span - size);
        kern_return_t r = room ? s32_claim(hint, span, current & GPROT_RWX, replace) : KERN_NO_SPACE;
        if (r != KERN_SUCCESS) {
            R32(c, (uint32_t)r);
            return;
        }
    }
    uint32_t address = fixed ? hint : reserve_host_aligned(0, span, mask, 0, current & GPROT_RWX);
    if (!address) {
        R32(c, KERN_NO_SPACE);
        return;
    }
    if (object != MACH_PORT_NULL) {
        vm_address_t host = (vm_address_t)g2h(address);
        if (gmem_share_hook) gmem_share_hook();
        kern_return_t r = vm_map(mach_task_self(), &host, span, 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, object, offset,
                                 copy, current, maximum, inherit);
        if (r != KERN_SUCCESS) {
            gmem_unmap(address, span);
            R32(c, (uint32_t)r);
            return;
        }
    }
    keep_part(address, span, inner, size);
    gw32(address_out, address + inner);
    R32(c, KERN_SUCCESS);
}

BRIDGE(b_vm_remap)
{
    SELF_TASK(c, A(c, 0));
    uint32_t target_out = A(c, 1), size = A(c, 2), mask = A(c, 3), flags = A(c, 4), source = A(c, 6);
    boolean_t copy = (boolean_t)A(c, 7);
    if (A(c, 5) != mach_task_self() || !target_out || !size) {
        R32(c, KERN_INVALID_ARGUMENT);
        return;
    }
    kern_return_t r = range_error(source, size, GPROT_R);
    if (r) {
        R32(c, (uint32_t)r);
        return;
    }
    int fixed = !(flags & VM_FLAGS_ANYWHERE);
    uint32_t page = (uint32_t)gmem_host_page();
    int prot = gmem_page_prot(source & ~(uint32_t)(GMEM_PAGE - 1));
    uint32_t address;
    if (copy) {
        uint32_t span = (size + GMEM_PAGE - 1) & ~(uint32_t)(GMEM_PAGE - 1);
        address = fixed ? gmem_map(gr32(target_out), span, GPROT_RW, 1) : gmem_map(0, span, GPROT_RW, 0);
        if (!address) {
            R32(c, KERN_NO_SPACE);
            return;
        }
        memcpy(g2h(address), g2h(source), size);
        gmem_protect(address, span, prot);
    } else {
        if ((source & (page - 1)) || (size & (page - 1))) {
            R32(c, KERN_INVALID_ARGUMENT);
            return;
        }
        address = reserve_host_aligned(gr32(target_out), size, mask, fixed, prot);
        if (!address) {
            R32(c, KERN_NO_SPACE);
            return;
        }
        cpu_flush_code(source, size);
        mach_vm_address_t host = (mach_vm_address_t)(uintptr_t)g2h(address);
        vm_prot_t cur = 0, max = 0;
        r = mach_vm_remap(mach_task_self(), &host, size, 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, mach_task_self(),
                          (mach_vm_address_t)(uintptr_t)g2h(source), FALSE, &cur, &max, (vm_inherit_t)A(c, 10));
        if (r != KERN_SUCCESS) {
            gmem_unmap(address, size);
            R32(c, (uint32_t)r);
            return;
        }
    }
    gw32(target_out, address);
    if (A(c, 8)) gw32(A(c, 8), (uint32_t)prot);
    if (A(c, 9)) gw32(A(c, 9), VM_PROT_ALL);
    R32(c, KERN_SUCCESS);
}

BRIDGE(b_vm_region_recurse_64)
{
    SELF_TASK(c, A(c, 0));
    uint32_t address_out = A(c, 1), size_out = A(c, 2), depth_out = A(c, 3), info = A(c, 4), count_out = A(c, 5);
    if (!address_out || !size_out || !info || !count_out || gr32(count_out) < SUBMAP_INFO_64_COUNT) {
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
    memset(g2h(info), 0, SUBMAP_INFO_64_SIZE);
    gw32(info, (uint32_t)prot);
    gw32(info + 4, VM_PROT_ALL);
    gw32(info + 8, VM_INHERIT_COPY);
    gw32(info + 24, (uint32_t)((end - page) / GMEM_PAGE));
    gw32(info + 40, 1);
    gw8(info + 47, SHARE_PRIVATE);
    gw32(info + 52, VM_BEHAVIOR_DEFAULT);
    gw32(address_out, (uint32_t)page);
    gw32(size_out, (uint32_t)(end - page));
    if (depth_out) gw32(depth_out, 0);
    gw32(count_out, SUBMAP_INFO_64_COUNT);
    R32(c, KERN_SUCCESS);
}

struct entry_delta {
    mach_port_t port;
    uint32_t delta;
};

static struct entry_delta entry_deltas[64];
static unsigned entry_delta_next;
static pthread_mutex_t entry_delta_lock = PTHREAD_MUTEX_INITIALIZER;

static void remember_delta(mach_port_t port, uint32_t delta)
{
    pthread_mutex_lock(&entry_delta_lock);
    unsigned slot = entry_delta_next++ % (sizeof(entry_deltas) / sizeof(entry_deltas[0]));
    for (unsigned k = 0; k < sizeof(entry_deltas) / sizeof(entry_deltas[0]); ++k)
        if (entry_deltas[k].port == port) slot = k;
    entry_deltas[slot] = (struct entry_delta){port, delta};
    pthread_mutex_unlock(&entry_delta_lock);
}

static uint32_t delta_of(mach_port_t port)
{
    uint32_t delta = 0;
    pthread_mutex_lock(&entry_delta_lock);
    for (unsigned k = 0; k < sizeof(entry_deltas) / sizeof(entry_deltas[0]); ++k)
        if (entry_deltas[k].port == port) delta = entry_deltas[k].delta;
    pthread_mutex_unlock(&entry_delta_lock);
    return delta;
}

static kern_return_t make_entry(memory_object_size_t *size, uint32_t guest, vm_prot_t prot, mach_port_t *handle,
                                mach_port_t parent)
{
    uintptr_t host = (uintptr_t)g2h(guest);
    uint32_t delta = (uint32_t)(host & (gmem_host_page() - 1));
    memory_object_size_t whole = *size + delta;
    if (*size && *size <= UINT64_C(0x100000000) - guest) cpu_flush_code(guest, (uint32_t)*size);
    if (gmem_share_hook) gmem_share_hook();
    kern_return_t r = mach_make_memory_entry_64(mach_task_self(), &whole, (memory_object_offset_t)(host - delta), prot,
                                                handle, parent);
    if (r == KERN_SUCCESS) {
        memory_object_size_t asked = ((guest & 4095) + *size + 4095) & ~4095ull, given = whole > delta ? whole - delta : 0;
        *size = asked < given ? asked : given;
        remember_delta(*handle, delta);
    }
    return r;
}

BRIDGE(b_mach_make_memory_entry)
{
    SELF_TASK(c, A(c, 0));
    memory_object_size_t size = A(c, 1) ? gr32(A(c, 1)) : 0;
    mach_port_t handle = MACH_PORT_NULL;
    kern_return_t r = make_entry(&size, A(c, 2), (vm_prot_t)A(c, 3), &handle, A(c, 5));
    if (A(c, 1)) gw32(A(c, 1), (uint32_t)size);
    if (A(c, 4)) gw32(A(c, 4), handle);
    R32(c, (uint32_t)r);
}

BRIDGE(b_mach_make_memory_entry_64)
{
    SELF_TASK(c, A(c, 0));
    memory_object_size_t size = A(c, 1) ? gr64(A(c, 1)) : 0;
    uint64_t offset = (uint64_t)AQ(c, 2);
    if (offset >> 32) {
        R32(c, KERN_INVALID_ADDRESS);
        return;
    }
    mach_port_t handle = MACH_PORT_NULL;
    kern_return_t r = make_entry(&size, (uint32_t)offset, (vm_prot_t)A(c, 4), &handle, A(c, 6));
    if (A(c, 1)) gw64(A(c, 1), size);
    if (A(c, 5)) gw32(A(c, 5), handle);
    R32(c, (uint32_t)r);
}

BRIDGE(b_mach_memory_object_memory_entry)
{
    mach_port_t handle = MACH_PORT_NULL;
    kern_return_t r = mach_memory_object_memory_entry(A(c, 0), (boolean_t)A(c, 1), A(c, 2), (vm_prot_t)A(c, 3), A(c, 4),
                                                      &handle);
    if (A(c, 5)) gw32(A(c, 5), handle);
    R32(c, (uint32_t)r);
}

BRIDGE(b_mach_memory_object_memory_entry_64)
{
    mach_port_t handle = MACH_PORT_NULL;
    kern_return_t r = mach_memory_object_memory_entry_64(A(c, 0), (boolean_t)A(c, 1), (memory_object_size_t)AQ(c, 2),
                                                         (vm_prot_t)A(c, 4), A(c, 5), &handle);
    if (A(c, 6)) gw32(A(c, 6), handle);
    R32(c, (uint32_t)r);
}

static void init_ndr(uint32_t at) { gw32(at + 4, 1); }

static const struct bridge_def defs[] = {
    BDATA("_NDR_record", 8, init_ndr),
    BFN("__host_page_size", b_host_page_size_),
    BFN("_host_info", b_host_info),
    BFN("_host_statistics64", b_host_statistics64),
    BFN("_host_priv_statistics", b_host_priv_statistics),
    BFN("_host_request_notification", b_host_request_notification),
    BFN("_host_lockgroup_info", b_host_lockgroup_info),
    BFN("_host_processor_info", b_host_processor_info),
    BFN("_host_processor_sets", b_host_processor_sets),
    BFN("_host_processors", b_host_processors),
    BFN("_host_virtual_physical_table_info", b_host_virtual_physical_table_info),
    BFN("_host_security_create_task_token", b_kern_no_access),
    BFN("_host_security_set_task_token", b_kern_no_access),
    BFN("_processor_set_tasks", b_processor_set_tasks),
    BFN("_processor_set_threads", b_processor_set_threads),
    BFN("_processor_set_stack_usage", b_processor_set_stack_usage),
    BFN("_kext_request", b_kern_not_supported),
    BFN("_kmod_control", b_kern_not_supported),
    BFN("_kmod_create", b_kern_not_supported),
    BFN("_kmod_get_info", b_kern_not_supported),
    BFN("_clock_set_time", b_kern_invalid_argument),
    BFN("_clock_sleep", b_clock_sleep),
    BFN("_etap_trace_thread", b_etap_trace_thread),
    BFN("_lock_set_create", b_lock_set_create),
    BFN("_lock_set_destroy", b_lock_set_destroy),
    BFN("_mach_error", b_mach_error),
    BFN("_mach_error_type", b_mach_error_type),
    BFN("_slot_name", b_slot_name),
    BFN("_mach_msg_overwrite", b_mach_msg_overwrite),
    BFN("_mach_msg_send", b_mach_msg_send),
    BFN("_mach_msg_receive", b_mach_msg_receive),
    BFN("_mach_msg_server", b_mach_msg_server),
    BFN("_mach_msg_server_once", b_mach_msg_server_once),
    BFN("_mig_allocate", b_mig_allocate),
    BFN("_mig_deallocate", b_mig_deallocate),
    BFN("_mig_reply_setup", b_mig_reply_setup),
    BFN("_mach_port_extract_right", b_mach_port_extract_right),
    BFN("_mach_port_get_context", b_mach_port_get_context),
    BFN("_mach_port_set_context", b_mach_port_set_context),
    BFN("_mach_port_get_set_status", b_mach_port_get_set_status),
    BFN("_mach_port_kobject", b_mach_port_kobject),
    BFN("_mach_port_names", b_mach_port_names),
    BFN("_mach_port_request_notification", b_mach_port_request_notification),
    BFN("_mach_port_space_info", b_mach_port_space_info),
    BFN("_mach_ports_lookup", b_mach_ports_lookup),
    BFN("_mach_ports_register", b_mach_ports_register),
    BFN("_semaphore_signal_thread", b_semaphore_signal_thread),
    BFN("_semaphore_wait_signal", b_semaphore_wait_signal),
    BFN("_semaphore_timedwait_signal", b_semaphore_timedwait_signal),
    BFN("_task_for_pid", b_task_for_pid),
    BFN("_task_name_for_pid", b_task_name_for_pid),
    BFN("_task_self_trap", b_task_self_trap),
    BFN("_task_create", b_task_create),
    BFN("_task_terminate", b_task_terminate),
    BFN("_task_suspend", b_task_suspend),
    BFN("_task_resume", b_task_resume),
    BFN("_task_assign", b_task_assign),
    BFN("_task_assign_default", b_task_assign_default),
    BFN("_task_get_assignment", b_task_get_assignment),
    BFN("_task_sample", b_task_sample),
    BFN("_task_set_port_space", b_task_set_port_space),
    BFN("_task_set_emulation", b_task_set_emulation),
    BFN("_task_set_emulation_vector", b_task_set_emulation_vector),
    BFN("_task_get_emulation_vector", b_task_get_emulation_vector),
    BFN("_task_get_special_port", b_task_get_special_port),
    BFN("_task_set_special_port", b_task_set_special_port),
    BFN("_task_policy", b_task_policy),
    BFN("_task_set_policy", b_task_set_policy),
    BFN("_task_policy_set", b_task_policy_set),
    BFN("_task_policy_get", b_task_policy_get),
    BFN("_task_set_info", b_task_set_info),
    BFN("_task_threads", b_task_threads),
    BFN("_task_get_state", b_kern_not_supported),
    BFN("_task_set_state", b_kern_not_supported),
    BFN("_task_set_ras_pc", b_kern_not_supported),
    BFN("_thread_get_state", b_thread_get_state),
    BFN("_act_get_state", b_thread_get_state),
    BFN("_thread_set_state", b_thread_set_state),
    BFN("_act_set_state", b_thread_set_state),
    BFN("_thread_create", b_kern_not_supported),
    BFN("_thread_create_running", b_kern_not_supported),
    BFN("_thread_abort", b_thread_abort),
    BFN("_thread_abort_safely", b_thread_abort_safely),
    BFN("_thread_depress_abort", b_thread_depress_abort),
    BFN("_thread_assign", b_thread_assign),
    BFN("_thread_assign_default", b_thread_assign_default),
    BFN("_thread_get_assignment", b_thread_get_assignment),
    BFN("_thread_sample", b_thread_sample),
    BFN("_thread_wire", b_thread_wire),
    BFN("_thread_switch", b_thread_switch),
    BFN("_thread_get_special_port", b_thread_get_special_port),
    BFN("_thread_set_special_port", b_thread_set_special_port),
    BFN("_thread_policy", b_thread_policy),
    BFN("_thread_set_policy", b_thread_set_policy),
    BFN("_vm_copy", b_vm_copy),
    BFN("_vm_read", b_vm_read),
    BFN("_vm_read_list", b_vm_read_list),
    BFN("_vm_read_overwrite", b_vm_read_overwrite),
    BFN("_vm_write", b_vm_write),
    BFN("_vm_behavior_set", b_vm_behavior_set),
    BFN("_vm_inherit", b_vm_inherit),
    BFN("_vm_msync", b_vm_msync),
    BFN("_vm_machine_attribute", b_vm_machine_attribute),
    BFN("_vm_map_page_query", b_vm_map_page_query),
    BFN("_vm_purgable_control", b_vm_purgable_control),
    BFN("_vm_wire", b_vm_wire),
    BFN("_mach_vm_wire", b_mach_vm_wire),
    BFN("_vm_allocate_cpm", b_kern_invalid_host),
    BFN("_vm_map", b_vm_map),
    BFN("_vm_remap", b_vm_remap),
    BFN("_vm_region_recurse_64", b_vm_region_recurse_64),
    BFN("_mach_make_memory_entry", b_mach_make_memory_entry),
    BFN("_mach_make_memory_entry_64", b_mach_make_memory_entry_64),
    BFN("_mach_memory_object_memory_entry", b_mach_memory_object_memory_entry),
    BFN("_mach_memory_object_memory_entry_64", b_mach_memory_object_memory_entry_64),
};

void bridge_mach_more_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
