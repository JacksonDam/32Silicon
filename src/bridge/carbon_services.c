#include "bridge.h"
#include "carbon_files.h"
#include "../loader/loader.h"
#include "../log.h"
#include "../record.h"

#include <fcntl.h>
#include <limits.h>
#include <mach-o/loader.h>
#include <dispatch/dispatch.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <unistd.h>

enum {
    noErr = 0,
    qErr = -1,
    vTypErr = -2,
    fnfErr = -43,
    paramErr = -50,
    cfragConnectionIDErr = -2801,
    cfragNoLibraryErr = -2804,
    cfragFragmentFormatErr = -2806,
    cfragArchitectureErr = -2823,
    gestaltUnknownErr = -5550,
    gestaltUndefSelectorErr = -5551,
    gestaltDupSelectorErr = -5552,
    dtQType = 7,
    kCFBundleCFragLocator = 5,
    kCFBundlePreCFragLocator = 6,
};

static const struct {
    uint32_t selector;
    int32_t value;
} fixed_selectors[] = {
    {'addr', 7}, {'afps', 0x70000040}, {'alis', 0x1c9}, {'appr', 1}, {'apvr', 0x300}, {'ascr', 1},
    {'ascv', 0x1100212}, {'bclm', 0x3e8}, {'cbon', 0x160}, {'cfrg', 1}, {'cltn', 0x1108000}, {'cmta', 3},
    {'cmtc', 0x450}, {'cmvr', 0x400}, {'cntl', 1}, {'copl', 6}, {'cpkr', 0x300}, {'cpnt', 8}, {'csiz', 0x40},
    {'ditl', 1}, {'dlog', 5}, {'dplv', 0x40000}, {'dply', 0x99}, {'drag', 0x3f}, {'dspv', 0x2028000}, {'evnt', 0x17},
    {'fold', 0x11}, {'fs  ', 0x3d332}, {'help', 0}, {'icon', 0x1f}, {'kbd ', 0x28}, {'menu', 0x7f}, {'mmap', 1},
    {'nmgr', 1}, {'otan', 0x33}, {'otra', 0x52}, {'otrv', 0x10308000}, {'otvr', 0x10308000}, {'pgsz', 0x1000},
    {'powr', 1}, {'pwrv', 0x220}, {'qd  ', 0x330}, {'qdrw', 0x2f}, {'qdtf', 0x7f}, {'qdtx', 0x200}, {'qtrs', 1},
    {'qtsf', 0}, {'qtst', 0x7608000}, {'qtth', 0x3f}, {'qtvr', 0xf}, {'qtvv', 0x7608000}, {'rmbg', 0x11f},
    {'rsrc', 3}, {'scr#', 7}, {'scri', 0x1000}, {'snd ', 0x1fff}, {'srad', 0x4170706c}, {'srta', 1}, {'srtb', 0x300},
    {'stdf', 0}, {'te  ', 6}, {'teat', 9}, {'thds', 7}, {'tmTE', 1}, {'tmTV', 0x152}, {'tsmv', 0x240}, {'ttsc', 3},
    {'uisf', 0x3f}, {'uisv', 0x80000}, {'vers', 7}, {'vm  ', 0x11}, {'wind', 0x1ff}, {'xlat', 0},
};

static int32_t machine_name(void)
{
    static uint32_t name;
    if (!name) {
        char model[256] = "";
        size_t size = sizeof(model) - 1;
        sysctlbyname("hw.model", model, &size, NULL, 0);
        size_t length = strnlen(model, 255);
        uint32_t made = gmalloc((uint32_t)length + 1);
        gw8(made, (uint8_t)length);
        memcpy(g2h(made + 1), model, length);
        name = made;
    }
    return (int32_t)name;
}

static int linked_before_10_5(void)
{
    uint32_t header = loader_main ? loader_main->header : 0;
    uint32_t count = loader_main ? gr32(header + 16) : 0, at = header + 28;
    for (uint32_t k = 0; k < count; ++k, at += gr32(at + 4)) {
        if (gr32(at) != LC_LOAD_DYLIB || strcmp(gp(at + gr32(at + 8)), "/usr/lib/libSystem.B.dylib")) continue;
        uint32_t major = gr32(at + 16) >> 16;
        return major > 1 && major < 111;
    }
    return 0;
}

static int builtin_gestalt(uint32_t selector, int32_t *value)
{
    int minor, bugfix;
    s32_os_version(&minor, &bugfix);
    switch (selector) {
    case 0x73797376: *value = 0x1000 | (minor > 9 ? 9 : minor) << 4 | (bugfix > 9 ? 9 : bugfix); break;
    case 0x73797331: *value = 10; break;
    case 0x73797332: *value = minor; break;
    case 0x73797333: *value = bugfix; break;
    case 'sysa': *value = 10; break;
    case 'cpus': {
        size_t size = sizeof(*value);
        sysctlbyname("hw.activecpu", value, &size, NULL, 0);
        break;
    }
    case 'mnam': *value = machine_name(); break;
    case 'x86f': *value = 0x1f8bfbfd; break;
    case 'x86a': *value = 0x00000201; break;
    case 0x70636c6b: *value = 2000000000; break;
    case 0x6d636c6b: *value = 2000; break;
    case 'cput': *value = linked_before_10_5() ? 'i586' : S32_CPU_FAMILY; break;
    case 'cpuf':
        if (!linked_before_10_5()) return 0;
        *value = 'i586';
        break;
    case 0x62636c6b: *value = 1000000000; break;
    case 0x72616d6d: {
        uint64_t memory = 0;
        size_t size = sizeof(memory);
        sysctlbyname("hw.memsize", &memory, &size, NULL, 0);
        *value = (int32_t)(memory >> 20);
        break;
    }
    case 0x6c72616d: *value = 0x7ffff000; break;
    case 0x72616d20: {
        uint64_t memory = 0;
        size_t size = sizeof(memory);
        sysctlbyname("hw.memsize", &memory, &size, NULL, 0);
        *value = memory > 0x7fffffff ? 0x7fffffff : (int32_t)memory;
        break;
    }
    case 0x7174696d: *value = 0x07608000; break;
    case 0x69636d70: *value = 0x14; break;
    case 'tmgr': *value = 0xe; break;
    case 'os  ': *value = 0xfe; break;
    default:
        for (size_t k = 0; k < sizeof(fixed_selectors) / sizeof(*fixed_selectors); ++k) {
            if (fixed_selectors[k].selector != selector) continue;
            *value = fixed_selectors[k].value;
            return 1;
        }
        return 0;
    }
    return 1;
}

struct gestalt_entry {
    uint32_t selector;
    uint32_t proc;
    int32_t value;
    int deleted;
    struct gestalt_entry *next;
};

static pthread_mutex_t gestalt_lock = PTHREAD_MUTEX_INITIALIZER;
static struct gestalt_entry *gestalt_entries;
static uint32_t builtin_stub, value_stub;
static pthread_once_t gestalt_once = PTHREAD_ONCE_INIT;

static struct gestalt_entry *gestalt_find(uint32_t selector)
{
    for (struct gestalt_entry *e = gestalt_entries; e; e = e->next) {
        if (e->selector == selector) return e;
    }
    return NULL;
}

static struct gestalt_entry *gestalt_entry(uint32_t selector)
{
    struct gestalt_entry *e = gestalt_find(selector);
    if (e) {
        e->deleted = 0;
        return e;
    }
    e = calloc(1, sizeof(*e));
    e->selector = selector;
    e->next = gestalt_entries;
    gestalt_entries = e;
    return e;
}

static int gestalt_exists(uint32_t selector)
{
    int32_t value;
    struct gestalt_entry *e = gestalt_find(selector);
    return e ? !e->deleted : builtin_gestalt(selector, &value);
}

static void answer(struct gcall *c, int32_t err, int32_t value)
{
    if (A(c, 1)) gw32(A(c, 1), err ? 0 : (uint32_t)value);
    R32(c, (uint32_t)err);
}

BRIDGE(b_GestaltBuiltinFunction)
{
    int32_t value = 0;
    int found = builtin_gestalt(A(c, 0), &value);
    answer(c, found ? noErr : gestaltUndefSelectorErr, value);
}

BRIDGE(b_GestaltValueFunction)
{
    pthread_mutex_lock(&gestalt_lock);
    struct gestalt_entry *e = gestalt_find(A(c, 0));
    int32_t value = e ? e->value : 0;
    pthread_mutex_unlock(&gestalt_lock);
    answer(c, e ? noErr : gestaltUndefSelectorErr, value);
}

static void gestalt_init(void)
{
    builtin_stub = bridge_callback(b_GestaltBuiltinFunction, "Gestalt built-in selector function");
    value_stub = bridge_callback(b_GestaltValueFunction, "Gestalt value selector function");
}

BRIDGE(b_Gestalt)
{
    pthread_once(&gestalt_once, gestalt_init);
    uint32_t selector = A(c, 0);
    pthread_mutex_lock(&gestalt_lock);
    struct gestalt_entry *e = gestalt_find(selector);
    uint32_t proc = e ? e->proc : 0;
    int32_t value = e ? e->value : 0;
    int found = e ? !e->deleted : builtin_gestalt(selector, &value);
    pthread_mutex_unlock(&gestalt_lock);
    if (!found) {
        s32_debug("Gestalt: unknown selector '%c%c%c%c'", selector >> 24, (selector >> 16) & 0xff,
                  (selector >> 8) & 0xff, selector & 0xff);
        s32_record_note("asked Gestalt for '%c%c%c%c', which this Mac does not have", selector >> 24, (selector >> 16) & 0xff,
                        (selector >> 8) & 0xff, selector & 0xff);
        answer(c, selector == 'a/ux' ? gestaltUnknownErr : gestaltUndefSelectorErr, 0);
    } else if (proc == builtin_stub) {
        b_GestaltBuiltinFunction(c);
    } else if (proc && proc != value_stub) {
        uint32_t args[2] = {selector, A(c, 1)};
        int16_t err = (int16_t)cpu_call(proc, args, 2);
        if (err && A(c, 1)) gw32(A(c, 1), 0);
        R32(c, (uint32_t)(int32_t)err);
    } else {
        if (selector == 'sysv') s32_record_note("asked for the system version and was told %x.%x.%x", value >> 8, (value >> 4) & 15, value & 15);
        answer(c, noErr, value);
    }
}

BRIDGE(b_NewGestalt)
{
    pthread_once(&gestalt_once, gestalt_init);
    if (!A(c, 1)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    pthread_mutex_lock(&gestalt_lock);
    int exists = gestalt_exists(A(c, 0));
    if (!exists) gestalt_entry(A(c, 0))->proc = A(c, 1);
    pthread_mutex_unlock(&gestalt_lock);
    R32(c, exists ? (uint32_t)gestaltDupSelectorErr : noErr);
}

BRIDGE(b_ReplaceGestalt)
{
    pthread_once(&gestalt_once, gestalt_init);
    uint32_t selector = A(c, 0), proc = A(c, 1), out = A(c, 2), old = 0;
    if (!proc) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    pthread_mutex_lock(&gestalt_lock);
    int exists = gestalt_exists(selector);
    if (exists) {
        struct gestalt_entry *e = gestalt_find(selector);
        old = !e ? builtin_stub : e->proc ? e->proc : value_stub;
        gestalt_entry(selector)->proc = proc;
    }
    pthread_mutex_unlock(&gestalt_lock);
    if (exists && out) gw32(out, old);
    R32(c, exists ? noErr : (uint32_t)gestaltUndefSelectorErr);
}

enum { VALUE_NEW, VALUE_REPLACE, VALUE_SET };

static int32_t set_value(uint32_t selector, int32_t value, int mode)
{
    pthread_mutex_lock(&gestalt_lock);
    int exists = gestalt_exists(selector);
    int32_t result = mode == VALUE_NEW && exists        ? gestaltDupSelectorErr
                     : mode == VALUE_REPLACE && !exists ? gestaltUndefSelectorErr
                                                        : noErr;
    if (!result) {
        struct gestalt_entry *e = gestalt_entry(selector);
        e->proc = 0;
        e->value = value;
    }
    pthread_mutex_unlock(&gestalt_lock);
    return result;
}

BRIDGE(b_NewGestaltValue) { R32(c, (uint32_t)set_value(A(c, 0), (int32_t)A(c, 1), VALUE_NEW)); }
BRIDGE(b_ReplaceGestaltValue) { R32(c, (uint32_t)set_value(A(c, 0), (int32_t)A(c, 1), VALUE_REPLACE)); }
BRIDGE(b_SetGestaltValue) { R32(c, (uint32_t)set_value(A(c, 0), (int32_t)A(c, 1), VALUE_SET)); }

BRIDGE(b_DeleteGestaltValue)
{
    pthread_mutex_lock(&gestalt_lock);
    int exists = gestalt_exists(A(c, 0));
    if (exists) gestalt_entry(A(c, 0))->deleted = 1;
    pthread_mutex_unlock(&gestalt_lock);
    R32(c, exists ? noErr : (uint32_t)gestaltUndefSelectorErr);
}

static void store_error_name(uint32_t out, const uint8_t *name)
{
    if (!out) return;
    gw8(out, name ? name[0] : 0);
    if (name && name[0]) memcpy(g2h(out + 1), name + 1, name[0]);
}

static int32_t fragment_failure(int32_t err, uint32_t conn, uint32_t main, uint32_t message, const uint8_t *name)
{
    if (conn) gw32(conn, 0);
    if (main) gw32(main, 0);
    store_error_name(message, name);
    return err;
}

static int32_t container_error(const uint8_t *bytes, size_t length)
{
    if (length >= 12 && !memcmp(bytes, "Joy!peff", 8)) return cfragArchitectureErr;
    return cfragFragmentFormatErr;
}

BRIDGE(b_GetSharedLibrary)
{
    uint8_t name[256] = {0};
    if (A(c, 0)) s32_pascal_from_guest(A(c, 0), name);
    R32(c, (uint32_t)fragment_failure(cfragNoLibraryErr, A(c, 3), A(c, 4), A(c, 5), name));
}

BRIDGE(b_GetDiskFragment)
{
    uint8_t name[256] = {0};
    if (A(c, 3)) s32_pascal_from_guest(A(c, 3), name);
    char path[PATH_MAX];
    struct stat st;
    int16_t err = s32_spec_path(A(c, 0), path, sizeof(path));
    if (!err && stat(path, &st)) err = fnfErr;
    if (err) {
        R32(c, (uint32_t)fragment_failure(err, A(c, 5), A(c, 6), A(c, 7), name));
        return;
    }
    if (!name[0]) s32_mac_name(path, name);
    uint8_t header[12];
    size_t want = A(c, 2) && A(c, 2) < sizeof(header) ? A(c, 2) : sizeof(header);
    ssize_t got = 0;
    int fd = open(path, O_RDONLY);
    if (fd >= 0) {
        got = pread(fd, header, want, (off_t)A(c, 1));
        close(fd);
    }
    R32(c, (uint32_t)fragment_failure(container_error(header, got > 0 ? (size_t)got : 0), A(c, 5), A(c, 6), A(c, 7),
                                      name));
}

BRIDGE(b_GetMemFragment)
{
    uint8_t name[256] = {0};
    if (A(c, 2)) s32_pascal_from_guest(A(c, 2), name);
    int32_t err = A(c, 0) ? container_error(AP(c, 0), A(c, 1)) : cfragFragmentFormatErr;
    R32(c, (uint32_t)fragment_failure(err, A(c, 4), A(c, 5), A(c, 6), name));
}

BRIDGE(b_ConnectionIDErr) { R32(c, (uint32_t)cfragConnectionIDErr); }

BRIDGE(b_ConvertBundlePreLocator)
{
    if (!A(c, 0) || (int32_t)gr32(A(c, 0)) != kCFBundlePreCFragLocator) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    gw32(A(c, 0), kCFBundleCFragLocator);
    R32(c, noErr);
}

static void make_executable(uint32_t address, uint32_t size)
{
    if (!address || !size) return;
    uint32_t first = address & ~(uint32_t)(GMEM_PAGE - 1);
    uint64_t end = ((uint64_t)address + size + GMEM_PAGE - 1) & ~(uint64_t)(GMEM_PAGE - 1);
    for (uint64_t page = first; page < end; page += GMEM_PAGE) {
        int prot = gmem_page_prot((uint32_t)page);
        if (prot >= 0 && !(prot & GPROT_X)) gmem_protect((uint32_t)page, GMEM_PAGE, prot | GPROT_X);
    }
    cpu_flush_code(address, size);
}

BRIDGE(b_MakeDataExecutable) { make_executable(A(c, 0), A(c, 1)); }

static void run_deferred(void *address)
{
    uint32_t task = (uint32_t)(uintptr_t)address, proc = gr32(task + 8), param = gr32(task + 12);
    if (proc) cpu_call(proc, &param, 1);
}

BRIDGE(b_DTInstall)
{
    static dispatch_queue_t queue;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ queue = dispatch_queue_create("32silicon.deferredtasks", DISPATCH_QUEUE_SERIAL); });
    uint32_t task = A(c, 0);
    if (!task) {
        R32(c, (uint32_t)vTypErr);
        return;
    }
    gw32(task, 0);
    dispatch_async_f(queue, (void *)(uintptr_t)task, run_deferred);
    R32(c, noErr);
}

BRIDGE(b_DTUninstall) { R32(c, (uint32_t)(A(c, 0) ? qErr : vTypErr)); }

BRIDGE(b_ReturnNull) { R32(c, 0); }
BRIDGE(b_ReturnNoErr) { R32(c, noErr); }
BRIDGE(b_DoNothing) { (void)c; }

static const struct bridge_def defs[] = {
    BFN("_Gestalt", b_Gestalt),
    BFN("_NewGestalt", b_NewGestalt),
    BFN("_ReplaceGestalt", b_ReplaceGestalt),
    BFN("_NewGestaltValue", b_NewGestaltValue),
    BFN("_ReplaceGestaltValue", b_ReplaceGestaltValue),
    BFN("_SetGestaltValue", b_SetGestaltValue),
    BFN("_DeleteGestaltValue", b_DeleteGestaltValue),
    BFN("_NewSelectorFunctionUPP", bridge_upp_new),
    BFN("_DisposeSelectorFunctionUPP", bridge_upp_dispose),
    BFN("_InvokeSelectorFunctionUPP", bridge_upp_invoke2),
    BFN("_GetSharedLibrary", b_GetSharedLibrary),
    BFN("_GetDiskFragment", b_GetDiskFragment),
    BFN("_GetMemFragment", b_GetMemFragment),
    BFN("_CloseConnection", b_ConnectionIDErr),
    BFN("_CountSymbols", b_ConnectionIDErr),
    BFN("_FindSymbol", b_ConnectionIDErr),
    BFN("_GetIndSymbol", b_ConnectionIDErr),
    BFN("_ConvertBundlePreLocator", b_ConvertBundlePreLocator),
    BFN("_MakeDataExecutable", b_MakeDataExecutable),
    BFN("_MPDataToCode", b_MakeDataExecutable),
    BFN("_DTInstall", b_DTInstall),
    BFN("_DTUninstall", b_DTUninstall),
    BFN("_NewDeferredTaskUPP", bridge_upp_new),
    BFN("_DisposeDeferredTaskUPP", bridge_upp_dispose),
    BFN("_InvokeDeferredTaskUPP", bridge_upp_invoke1),
    BFN("_GetSysPPtr", b_ReturnNull),
    BFN("_InitUtil", b_ReturnNoErr),
    BFN("_WriteParam", b_ReturnNoErr),
    BFN("_WriteLocation", b_DoNothing),
    BFN("_DisposeNMUPP", bridge_upp_dispose),
    BFN("_InvokeNMUPP", bridge_upp_invoke1),
};

void bridge_carbon_services_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
