/* What libSystem gained from Mac OS X 10.7 to 10.13, as far as it is not an addition to an older family. */
#include "bridge.h"
#include "cfm.h"
#include "format.h"
#include "handles.h"

#include <errno.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <os/lock.h>
#include <stdlib.h>
#include <string.h>
#include <sys/clonefile.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sysdir.h>
#include <time.h>
#include <unistd.h>
#include <vis.h>
#include <wchar.h>
#include <xattr_flags.h>

static void result(struct gcall *c, int r)
{
    if (r < 0) guest_set_errno(errno);
    R32(c, (uint32_t)r);
}

/* unfair locks: one word that the kernel can wait for, so the program's word serves */
static os_unfair_lock_t unfair(struct gcall *c) { return (os_unfair_lock_t)AP(c, 0); }
BRIDGE(b_os_unfair_lock_lock) { os_unfair_lock_lock(unfair(c)); }
BRIDGE(b_os_unfair_lock_trylock) { R32(c, os_unfair_lock_trylock(unfair(c))); }
BRIDGE(b_os_unfair_lock_unlock) { os_unfair_lock_unlock(unfair(c)); }
BRIDGE(b_os_unfair_lock_assert_owner) { os_unfair_lock_assert_owner(unfair(c)); }
BRIDGE(b_os_unfair_lock_assert_not_owner) { os_unfair_lock_assert_not_owner(unfair(c)); }

void bridge_forward(const char *name, uint32_t *id, struct gcall *c);
BRIDGE(b_os_retain)
{
    static uint32_t id;
    bridge_forward("_dispatch_retain", &id, c);
    R32(c, A(c, 0));
}
BRIDGE(b_os_release)
{
    static uint32_t id;
    bridge_forward("_dispatch_release", &id, c);
}

/* The system's log takes no messages from here, which a program sees as a log that is switched off. */
static uint32_t default_log;
static void init_default_log(uint32_t address) { default_log = address; }
BRIDGE(b_os_log_create)
{
    static uint32_t log;
    if (!log) log = gcalloc(1, 32);
    R32(c, log);
}
BRIDGE(b_no) { R32(c, 0); }
BRIDGE(b_nothing) { (void)c; }

/* activities only group messages of that log; the work in them is done all the same */
BRIDGE(b_activity_create) { R32(c, default_log ? default_log : (bridge_lookup("__os_log_default"), default_log)); }
BRIDGE(b_activity_block) { if (A(c, 3)) s32_block_invoke(A(c, 3)); }
BRIDGE(b_activity_function) { if (A(c, 4)) cpu_call(A(c, 4), &c->args[3], 1); }
BRIDGE(b_activity_apply) { if (A(c, 1)) s32_block_invoke(A(c, 1)); }
BRIDGE(b_activity_apply_function) { if (A(c, 2)) cpu_call(A(c, 2), &c->args[1], 1); }

/* streams in memory */
BRIDGE(b_fmemopen)
{
    FILE *f = fmemopen(A(c, 0) ? AP(c, 0) : NULL, A(c, 1), AS(c, 2));
    if (!f) guest_set_errno(errno);
    R32(c, f ? bridge_guest_file(f) : 0);
}

struct memory_stream {
    uint32_t text_out, size_out, text;
    size_t at, length, room;
};

static void publish(struct memory_stream *m)
{
    gw32(m->text_out, m->text);
    gw32(m->size_out, (uint32_t)(m->at < m->length ? m->at : m->length));
}

static int memory_write(void *opaque, const char *bytes, int size)
{
    struct memory_stream *m = opaque;
    if (m->at + (size_t)size + 1 > m->room) {
        const size_t room = 2 * (m->at + (size_t)size + 1);
        const uint32_t text = gcalloc(1, room);
        if (!text) {
            errno = ENOMEM;
            return -1;
        }
        memcpy(g2h(text), g2h(m->text), m->length);
        gfree(m->text);
        m->text = text;
        m->room = room;
    }
    memcpy((char *)g2h(m->text) + m->at, bytes, (size_t)size);
    m->at += (size_t)size;
    if (m->at > m->length) m->length = m->at;
    publish(m);
    return size;
}

static fpos_t memory_seek(void *opaque, fpos_t offset, int whence)
{
    struct memory_stream *m = opaque;
    const fpos_t to = offset + (whence == SEEK_CUR ? (fpos_t)m->at : whence == SEEK_END ? (fpos_t)m->length : 0);
    if (to < 0) {
        errno = EINVAL;
        return -1;
    }
    m->at = (size_t)to;
    publish(m);
    return to;
}

static int memory_close(void *opaque)
{
    free(opaque);
    return 0;
}

BRIDGE(b_open_memstream)
{
    struct memory_stream *m = A(c, 0) && A(c, 1) ? calloc(1, sizeof(*m)) : NULL;
    if (!m) {
        guest_set_errno(EINVAL);
        R32(c, 0);
        return;
    }
    m->text_out = A(c, 0);
    m->size_out = A(c, 1);
    m->room = 128;
    m->text = gcalloc(1, m->room);
    publish(m);
    FILE *f = funopen(m, NULL, memory_write, memory_seek, memory_close);
    R32(c, bridge_guest_file(f));
}

BRIDGE(b_fgetwln)
{
    static _Thread_local uint32_t line;
    size_t length = 0;
    FILE *f = bridge_host_file(A(c, 0));
    const wchar_t *text = f ? fgetwln(f, &length) : NULL;
    if (text) {
        if (line) gfree(line);
        line = gmemdup(text, length * sizeof(wchar_t));
        gw32(A(c, 1), (uint32_t)length);
    }
    R32(c, text ? line : 0);
}

BRIDGE(b_wcpncpy)
{
    wchar_t *to = AP(c, 0);
    R32(c, A(c, 0) + (uint32_t)((wcpncpy(to, AP(c, 1), A(c, 2)) - to) * (long)sizeof(wchar_t)));
}

BRIDGE(b_stravis)
{
    char *text = NULL;
    const int r = stravis(&text, AS(c, 1), (int)A(c, 2));
    if (r >= 0) gw32(A(c, 0), gstrdup(text));
    free(text);
    R32(c, (uint32_t)r);
}

BRIDGE(b_getentropy) { result(c, getentropy(AP(c, 0), A(c, 1))); }
BRIDGE(b_clonefile) { result(c, clonefile(AS(c, 0), AS(c, 1), A(c, 2))); }
BRIDGE(b_fclonefileat) { result(c, fclonefileat((int)A(c, 0), (int)A(c, 1), AS(c, 2), A(c, 3))); }
BRIDGE(b_mkdtempat_np)
{
    char *made = mkdtempat_np((int)A(c, 0), AP(c, 1));
    if (!made) guest_set_errno(errno);
    R32(c, made ? A(c, 1) : 0);
}
BRIDGE(b_clock_settime)
{
    /* as settimeofday: the system's clock is not a program's to set */
    guest_set_errno(A(c, 0) == CLOCK_REALTIME ? EPERM : EINVAL);
    R32(c, (uint32_t)-1);
}
BRIDGE(b_sysdir_start) { R32(c, sysdir_start_search_path_enumeration(A(c, 0), A(c, 1))); }
BRIDGE(b_sysdir_next) { R32(c, sysdir_get_next_search_path_enumeration(A(c, 0), AP(c, 1))); }

BRIDGE(b_getifmaddrs)
{
    struct ifmaddrs *list = NULL;
    if (getifmaddrs(&list)) {
        result(c, -1);
        return;
    }
    uint32_t first = 0, previous = 0;
    size_t total = 0;
    for (int pass = 0; pass < 2; ++pass) {
        uint32_t at = first;
        for (struct ifmaddrs *i = list; i; i = i->ifma_next) {
            const struct sockaddr *addresses[3] = {i->ifma_name, i->ifma_addr, i->ifma_lladdr};
            const uint32_t node = at;
            at += 16;
            for (uint32_t k = 0; k < 3; ++k) {
                if (!addresses[k]) continue;
                const uint32_t size = addresses[k]->sa_len ? addresses[k]->sa_len : (uint32_t)sizeof(struct sockaddr);
                if (pass) {
                    gw32(node + 4 + 4 * k, at);
                    memcpy(g2h(at), addresses[k], size);
                }
                at += (size + 3) & ~3u;
            }
            if (!pass) continue;
            if (previous) gw32(previous, node);
            previous = node;
        }
        if (!pass) {
            total = at;
            first = total ? gcalloc(1, total) : 0;
        }
    }
    freeifmaddrs(list);
    gw32(A(c, 0), first);
    R32(c, 0);
}
BRIDGE(b_freeifmaddrs) { if (A(c, 0)) gfree(A(c, 0)); }

static void given_text(struct gcall *c, char *text)
{
    R32(c, text ? gstrdup(text) : 0);
    free(text);
}
BRIDGE(b_xattr_name_with_flags) { given_text(c, xattr_name_with_flags(AS(c, 0), (xattr_flags_t)AQ(c, 1))); }
BRIDGE(b_xattr_name_without_flags) { given_text(c, xattr_name_without_flags(AS(c, 0))); }

BRIDGE(b_activity_get_active)
{
    if (A(c, 1)) gw32(A(c, 1), 0);
    R32(c, 0);
}

static const struct bridge_def defs[] = {
#define D(name) BFN("_" #name, b_##name)
    D(os_unfair_lock_lock), D(os_unfair_lock_trylock), D(os_unfair_lock_unlock), D(os_unfair_lock_assert_owner), D(os_unfair_lock_assert_not_owner),
    D(os_retain), D(os_release),
    BDATA("__os_log_default", 32, init_default_log), BDATA("__os_log_disabled", 32, NULL), D(os_log_create), BFN("__os_log_create", b_os_log_create),
    BFN("_os_log_type_enabled", b_no), BFN("_os_log_is_enabled", b_no), BFN("_os_log_is_debug_enabled", b_no),
    BFN("__os_log_impl", b_nothing), BFN("__os_log_debug_impl", b_nothing), BFN("__os_log_error_impl", b_nothing), BFN("__os_log_fault_impl", b_nothing),
    BFN("__os_activity_create", b_activity_create), BFN("__os_activity_initiate", b_activity_block), BFN("__os_activity_initiate_f", b_activity_function),
    BFN("_os_activity_apply", b_activity_apply), BFN("_os_activity_apply_f", b_activity_apply_function), BFN("_os_activity_scope_enter", b_nothing),
    BFN("_os_activity_scope_leave", b_nothing), BFN("__os_activity_label_useraction", b_nothing), BFN("__os_activity_set_breadcrumb", b_nothing),
    D(fmemopen), D(open_memstream), D(fgetwln), D(wcpncpy), D(stravis), D(getentropy), D(clonefile), D(fclonefileat), D(mkdtempat_np), D(clock_settime),
    BFN("_sysdir_start_search_path_enumeration", b_sysdir_start), BFN("_sysdir_get_next_search_path_enumeration", b_sysdir_next),
    D(getifmaddrs), D(freeifmaddrs), D(xattr_name_with_flags), D(xattr_name_without_flags),
    BFN("_os_activity_get_active", b_activity_get_active), BFN("_os_trace_type_enabled", b_no), BFN("__os_trace_with_buffer", b_nothing),
    BFN("__os_log_internal", b_nothing), BFN("__os_log_sensitive_deprecated", b_nothing), BFN("__pthread_mutex_enable_legacy_mode", b_nothing),
    BFN("_malloc_zone_enable_discharge_checking", b_no), BFN("_malloc_zone_disable_discharge_checking", b_nothing),
    BFN("_malloc_zone_discharge", b_nothing), BFN("_malloc_zone_enumerate_discharged_pointers", b_nothing),
};

void bridge_libc_newer_register(void) { bridge_register(defs, sizeof(defs) / sizeof(defs[0])); }
