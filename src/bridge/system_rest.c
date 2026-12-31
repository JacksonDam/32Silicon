#include "bridge.h"
#include "handles.h"
#include "../interp/interp.h"
#include "../fork_locks.h"

#include <dispatch/dispatch.h>
#include <errno.h>
#include <libproc.h>
#include <mach/mach.h>
#include <membership.h>
#include <notify.h>
#include <pthread.h>
#include <string.h>
#include <unistd.h>
#if defined(__x86_64__)
#include <i386/user_ldt.h>
extern uint16_t s32_c32_cs32;
extern int s32_translated;
#endif

int fdatasync(int fd);
int csops(pid_t pid, unsigned int operation, void *data, size_t size);
int pid_suspend(int pid);
int pid_resume(int pid);
int setprivexec(int on);
int vm_pressure_monitor(int wait, int nanoseconds, uint32_t *reclaimed);
int fileport_makeport(int fd, mach_port_t *port);
int fileport_makefd(mach_port_t port);
uint32_t s32_block_copy(uint32_t block);
void *s32_dispatch_queue_host(uint32_t guest);

static int failing(struct gcall *c, int result)
{
    if (result < 0) guest_set_errno(errno);
    R32(c, (uint32_t)result);
    return result;
}

BRIDGE(b_fdatasync) { failing(c, fdatasync((int)A(c, 0))); }
BRIDGE(b_fileport_makeport) { failing(c, fileport_makeport((int)A(c, 0), AP(c, 1))); }
BRIDGE(b_fileport_makefd) { failing(c, fileport_makefd(A(c, 0))); }

BRIDGE(b_getiopolicy_np)
{
    int policy = getiopolicy_np((int)A(c, 0), (int)A(c, 1));
    failing(c, policy == IOPOL_DEFAULT ? IOPOL_IMPORTANT : policy);
}

/* the post itself is not answered: asking for a state next makes sure that it has arrived */
BRIDGE(b_notify_post)
{
    static dispatch_once_t once;
    static int token = NOTIFY_TOKEN_INVALID;
    dispatch_once(&once, ^{ notify_register_check("com.apple.system.timezone", &token); });
    uint32_t status = notify_post(AS(c, 0));
    uint64_t state;
    if (token != NOTIFY_TOKEN_INVALID) notify_get_state(token, &state);
    R32(c, status);
}

BRIDGE(b_notify_register_dispatch)
{
    uint32_t block = s32_block_copy(A(c, 3));
    int token = 0;
    uint32_t status = notify_register_dispatch(AS(c, 0), &token, s32_dispatch_queue_host(A(c, 2)), ^(int t) {
        const uint32_t args[] = {block, (uint32_t)t};
        cpu_call(gr32(block + 12), args, 2);
    });
    if (!status) gw32(A(c, 1), (uint32_t)token);
    R32(c, status);
}

/* launchd may end an idle program between these; nothing ends one here */
static void vproc_mark(struct gcall *c)
{
    static uint32_t mark;
    if (!mark) mark = gcalloc(1, 16);
    R32(c, mark);
}
BRIDGE(b_vproc_transaction_begin) { vproc_mark(c); }
BRIDGE(b_vproc_standby_begin) { vproc_mark(c); }
BRIDGE(b_vproc_transaction_end) { (void)c; }
BRIDGE(b_vproc_standby_end) { (void)c; }

enum { LDT_ENTRIES = 8192, LDT_FIRST = 3 };
static pthread_mutex_t ldt_lock = PTHREAD_MUTEX_INITIALIZER;

static int ldt_error(struct gcall *c, int error)
{
    guest_set_errno(error);
    R32(c, (uint32_t)-1);
    return error;
}

/* a descriptor for the program's own memory, or an empty one */
static int ldt_allowed(uint64_t entry)
{
    uint32_t access = entry >> 40 & 0xff;
    return !(access & 0x80) || ((access & 0x10) && (access & 0x60) == 0x60);
}

/* the entries of %gs, which leads to the thread's data, and of the program's code in the compat32 backend */
static int ldt_taken(uint32_t entry)
{
#if defined(__x86_64__)
    if (cpu_current_kind() == CPU_COMPAT32 && entry == s32_c32_cs32 >> 3) return 1;
#endif
    return entry == THREAD_GS >> 3;
}

static int ldt_on_host(uint32_t start, uint32_t entries, uint32_t count)
{
#if defined(__x86_64__)
    if (cpu_current_kind() != CPU_COMPAT32) return 0;
    for (uint32_t k = 0; k < count; ++k) {
        uint64_t entry = entries ? gr64(entries + 8 * k) : 0;
        /* Rosetta ends the process for any segment with a base that is not a writable one of 4 KB. It does not check limits. */
        if (s32_translated && (entry >> 16 & 0xffffff) + (entry >> 56 << 24)) entry = (entry & 0xff00f0ffffff0000) | 0x0040f30000000fff;
        if (i386_set_ldt((int)(start + k), (union ldt_entry *)&entry, 1) < 0) return errno;
    }
#endif
    return 0;
}

BRIDGE(b_i386_set_ldt)
{
    uint32_t start = A(c, 0), entries = A(c, 1), count = A(c, 2);
    if (start != 0xffffffffu && (start < LDT_FIRST || start + count > LDT_ENTRIES)) {
        ldt_error(c, EINVAL);
        return;
    }
    for (uint32_t k = 0; entries && k < count; ++k)
        if (!ldt_allowed(gr64(entries + 8 * k))) {
            ldt_error(c, EACCES);
            return;
        }
    s32_lock(&ldt_lock);
    if (start == 0xffffffffu) {
        uint32_t run = 0;
        for (start = LDT_FIRST; start < LDT_ENTRIES && run < count; ++start) run = interp_ldt[start] || ldt_taken(start) ? 0 : run + 1;
        start = run == count ? start - count : 0;
    } else {
        for (uint32_t k = start; start && k < start + count; ++k)
            if (ldt_taken(k)) start = 0;
    }
    int error = start ? ldt_on_host(start, entries, count) : ENOMEM;
    if (error) start = 0;
    for (uint32_t k = 0; start && k < count; ++k) interp_ldt[start + k] = entries ? gr64(entries + 8 * k) : 0;
    if (start && start + count > interp_ldt_count) interp_ldt_count = start + count;
    s32_unlock(&ldt_lock);
    if (start) R32(c, start);
    else ldt_error(c, error);
}

BRIDGE(b_i386_get_ldt)
{
    uint32_t start = A(c, 0), count = A(c, 2);
    if (start >= LDT_ENTRIES || count > LDT_ENTRIES - start) {
        ldt_error(c, EINVAL);
        return;
    }
    for (uint32_t k = 0; A(c, 1) && k < count && start + k < interp_ldt_count; ++k) gw64(A(c, 1) + 8 * k, interp_ldt[start + k]);
    R32(c, interp_ldt_count);
}

BRIDGE(b_mbr_identifier_to_uuid) { R32(c, (uint32_t)mbr_identifier_to_uuid((int)A(c, 0), AP(c, 1), A(c, 2), AP(c, 3))); }
BRIDGE(b_proc_listpidspath) { failing(c, proc_listpidspath(A(c, 0), A(c, 1), AS(c, 2), A(c, 3), AP(c, 4), (int)A(c, 5))); }
static void for_root(struct gcall *c, int (*call)(int))
{
    int r = call((int)A(c, 0));
    if (r < 0) guest_set_errno(geteuid() ? EPERM : errno);
    R32(c, (uint32_t)r);
}
BRIDGE(b_pid_suspend) { for_root(c, pid_suspend); }
BRIDGE(b_pid_resume) { for_root(c, pid_resume); }
BRIDGE(b_setprivexec) { failing(c, setprivexec((int)A(c, 0))); }
BRIDGE(b_vm_pressure_monitor) { failing(c, vm_pressure_monitor((int)A(c, 0), (int)A(c, 1), AP(c, 2))); }
BRIDGE(b_mach_init) { R32(c, 0); }
BRIDGE(b_host_self) { R32(c, mach_host_self()); }

/* what the program is told about its own signature is what an unsigned program hears; its marks would reach 32silicon itself */
BRIDGE(b_csops)
{
    enum { STATUS, MARK_INVALID, MARK_HARD, MARK_KILL, PATH, CODE_HASH };
    uint32_t pid = A(c, 0), operation = A(c, 1), size = A(c, 3);
    int own = !pid || pid == (uint32_t)getpid(), error = 0;
    if (operation > CODE_HASH) error = EINVAL;
    else if (!own) error = csops((pid_t)pid, operation, AP(c, 2), size) ? errno : 0;
    else if (operation == STATUS && size < 4) error = ERANGE;
    else if (operation == STATUS && !A(c, 2)) error = EFAULT;
    else if (operation == STATUS) gw32(A(c, 2), 0);
    else if (operation >= PATH) error = ENOEXEC;
    if (error) guest_set_errno(error);
    R32(c, error ? (uint32_t)-1 : 0);
}

BRIDGE(b_nfsclnt)
{
    enum { LOCK_ANSWER = 0x200 };
    guest_set_errno(A(c, 0) & LOCK_ANSWER ? EPERM : EINVAL);
    R32(c, (uint32_t)-1);
}

/* no Mac has a name server, an AppleTalk stack or these event calls any more */
BRIDGE(b_no_name_server) { R32(c, MACH_SEND_INVALID_DEST); }
BRIDGE(b_no_such_call)
{
    guest_set_errno(ENOSYS);
    R32(c, (uint32_t)-1);
}

/* libs32 passes this one by value, so it is bound in every program */
static void init_NXPtrPrototype(uint32_t address)
{
    static const char *const functions[] = {"_NXPtrHash", "_NXPtrIsEqual", "_NXNoEffectFree"};
    for (uint32_t k = 0; k < 3; ++k) gw32(address + 4 * k, bridge_resolve_call(functions[k], NULL, 0, 1));
}

static const struct bridge_def defs[] = {
    BDATA("_NXPtrPrototype", 16, init_NXPtrPrototype),
#define D(name) BFN("_" #name, b_##name)
    D(fdatasync), D(fileport_makeport), D(fileport_makefd), D(notify_post), D(getiopolicy_np), D(notify_register_dispatch), D(vproc_transaction_begin), D(vproc_transaction_end),
    D(vproc_standby_begin), D(vproc_standby_end), D(i386_set_ldt), D(i386_get_ldt), D(mbr_identifier_to_uuid), D(proc_listpidspath),
    D(pid_suspend), D(pid_resume), D(setprivexec), D(vm_pressure_monitor), D(mach_init), D(host_self), D(csops), D(nfsclnt),
    BFN("_netname_check_in", b_no_name_server), BFN("_netname_check_out", b_no_name_server), BFN("_netname_look_up", b_no_name_server),
    BFN("_netname_version", b_no_name_server), BFN("_ATsocket", b_no_such_call), BFN("_ATgetmsg", b_no_such_call),
    BFN("_ATputmsg", b_no_such_call), BFN("_ATPsndreq", b_no_such_call), BFN("_ATPsndrsp", b_no_such_call),
    BFN("_ATPgetreq", b_no_such_call), BFN("_ATPgetrsp", b_no_such_call), BFN("_modwatch", b_no_such_call),
    BFN("_watchevent", b_no_such_call), BFN("_waitevent", b_no_such_call),
};

void bridge_system_rest_register(void)
{
    s32_fork_lock(&ldt_lock, 0);
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
