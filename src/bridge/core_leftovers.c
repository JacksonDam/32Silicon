#include <Carbon/Carbon.h>

#include "bridge.h"
#include "cf.h"
#include "handles.h"
#include "ls_open.h"
#include "objc.h"
#include "qt_internal.h"
#include "../cpu/cpu.h"
#include "../loader/loader.h"
#include "../log.h"

#include <dispatch/dispatch.h>
#include <sched.h>
#include <signal.h>
#include <pthread.h>
#include <stdlib.h>
#include <time.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

Collection s32_collection_host(uint32_t ref);
uint32_t s32_collection_guest(Collection host);
void s32_res_error_set(int16_t err);

extern CFDictionaryRef host_ProcessInformationCopyDictionary(const ProcessSerialNumber *, UInt32)
    __asm("_ProcessInformationCopyDictionary");
extern OSErr host_GetCurrentProcess(ProcessSerialNumber *) __asm("_GetCurrentProcess");

#define FAIL(c, v)                      \
    do {                                \
        R32(c, (uint32_t)(int32_t)(v)); \
        return;                         \
    } while (0)

static uint32_t call_bridge(const char *name, uint32_t *args, unsigned n)
{
    uint32_t fn = bridge_lookup(name);
    return fn ? (uint32_t)cpu_call(fn, args, n) : 0;
}

enum { TM_QTYPE = 4, TM_ADDR = 6, TM_COUNT = 10, TM_WAKEUP = 14, TM_ACTIVE = 0x8000 };

struct timer {
    uint32_t task;
    dispatch_source_t source;
    uint64_t fire;
    int extended;
    struct timer *next;
};

static struct timer *timers;
static pthread_mutex_t timer_lock = PTHREAD_MUTEX_INITIALIZER;
static dispatch_queue_t timer_queue;

static struct timer *timer_find(uint32_t task, int create)
{
    for (struct timer *t = timers; t; t = t->next)
        if (t->task == task) return t;
    if (!create) return NULL;
    struct timer *t = calloc(1, sizeof(*t));
    t->task = task;
    t->next = timers;
    timers = t;
    return t;
}

static uint64_t now_ns(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }

static void timer_cancel(struct timer *t)
{
    if (!t->source) return;
    dispatch_source_cancel(t->source);
    dispatch_release(t->source);
    t->source = NULL;
}

static void timer_fired(void *opaque)
{
    uint32_t task = (uint32_t)(uintptr_t)opaque;
    pthread_mutex_lock(&timer_lock);
    struct timer *t = timer_find(task, 0);
    if (t) timer_cancel(t);
    pthread_mutex_unlock(&timer_lock);
    if (!t) return;
    gw16(task + TM_QTYPE, (uint16_t)(gr16(task + TM_QTYPE) & ~TM_ACTIVE));
    uint32_t proc = gr32(task + TM_ADDR);
    if (proc) {
        uint32_t args[1] = {task};
        cpu_call(proc, args, 1);
    }
}

static void install(uint32_t task, int extended)
{
    if (!task) return;
    pthread_mutex_lock(&timer_lock);
    timer_find(task, 1)->extended = extended;
    pthread_mutex_unlock(&timer_lock);
    gw16(task + TM_QTYPE, (uint16_t)(gr16(task + TM_QTYPE) & ~TM_ACTIVE));
    gw32(task + TM_COUNT, 0);
}

static int32_t prime(uint32_t task, int32_t count)
{
    if (gmem_share_hook) gmem_share_hook();
    pthread_mutex_lock(&timer_lock);
    struct timer *t = timer_find(task, 1);
    timer_cancel(t);
    if (!timer_queue) timer_queue = dispatch_queue_create("32silicon.timemanager", DISPATCH_QUEUE_SERIAL);
    uint64_t delay = count >= 0 ? (uint64_t)count * 1000000 : (uint64_t)(-(int64_t)count) * 1000, now = now_ns();
    t->fire = (t->extended && t->fire && gr32(task + TM_WAKEUP) ? t->fire : now) + delay;
    delay = t->fire > now ? t->fire - now : 0;
    gw32(task + TM_COUNT, (uint32_t)count);
    gw32(task + TM_WAKEUP, (uint32_t)(t->fire / 1000) | 1);
    t->source = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, timer_queue);
    dispatch_set_context(t->source, (void *)(uintptr_t)task);
    dispatch_source_set_event_handler_f(t->source, timer_fired);
    dispatch_source_set_timer(t->source, dispatch_time(DISPATCH_TIME_NOW, (int64_t)delay), DISPATCH_TIME_FOREVER, 0);
    gw16(task + TM_QTYPE, (uint16_t)(gr16(task + TM_QTYPE) | TM_ACTIVE));
    dispatch_resume(t->source);
    pthread_mutex_unlock(&timer_lock);
    return noErr;
}

static int32_t remove_task(uint32_t task)
{
    pthread_mutex_lock(&timer_lock);
    struct timer **at = &timers, *t = NULL;
    while (*at && (*at)->task != task) at = &(*at)->next;
    if (*at) {
        t = *at;
        *at = t->next;
    }
    int active = t && t->source;
    uint64_t left = active && t->fire > now_ns() ? t->fire - now_ns() : 0;
    if (t) timer_cancel(t);
    pthread_mutex_unlock(&timer_lock);
    if (!t) return noErr;
    gw16(task + TM_QTYPE, (uint16_t)(gr16(task + TM_QTYPE) & ~TM_ACTIVE));
    int32_t remaining = left / 1000 > INT32_MAX ? (int32_t)(left / 1000000) : -(int32_t)(left / 1000);
    gw32(task + TM_COUNT, active ? (uint32_t)remaining : 0);
    free(t);
    return noErr;
}

BRIDGE(b_InsTime) { install(A(c, 0), 0); }
BRIDGE(b_InsXTime) { install(A(c, 0), 1); }
BRIDGE(b_InstallTimeTask)
{
    install(A(c, 0), 0);
    R32(c, A(c, 0) ? noErr : (uint32_t)qErr);
}
BRIDGE(b_InstallXTimeTask)
{
    install(A(c, 0), 1);
    R32(c, A(c, 0) ? noErr : (uint32_t)qErr);
}
BRIDGE(b_PrimeTime) { prime(A(c, 0), (int32_t)A(c, 1)); }
BRIDGE(b_PrimeTimeTask) { R32(c, (uint32_t)prime(A(c, 0), (int32_t)A(c, 1))); }
BRIDGE(b_RmvTime) { remove_task(A(c, 0)); }
BRIDGE(b_RemoveTimeTask) { R32(c, (uint32_t)remove_task(A(c, 0))); }

static Handle host_copy(uint32_t g)
{
    uint32_t n = g ? s32_handle_size(g) : 0;
    Handle h = NewHandle((Size)n);
    if (h && n) memcpy(*h, g2h(gr32(g)), n);
    return h;
}

static int32_t copy_back(Handle h, uint32_t g)
{
    uint32_t n = (uint32_t)GetHandleSize(h);
    int32_t err = s32_handle_resize(g, n);
    if (!err && n) memcpy(g2h(gr32(g)), *h, n);
    return err;
}

#define COLL(c, i) s32_collection_host(A(c, i))

BRIDGE(b_AddCollectionItemHdl)
{
    if (!COLL(c, 0)) FAIL(c, paramErr);
    if (!A(c, 3) || !gr32(A(c, 3))) FAIL(c, nilHandleErr);
    Handle h = host_copy(A(c, 3));
    OSErr err = AddCollectionItemHdl(COLL(c, 0), A(c, 1), (SInt32)A(c, 2), h);
    DisposeHandle(h);
    R32(c, (uint32_t)(int32_t)err);
}

BRIDGE(b_ReplaceIndexedCollectionItemHdl)
{
    if (!COLL(c, 0)) FAIL(c, paramErr);
    if (!A(c, 2) || !gr32(A(c, 2))) FAIL(c, nilHandleErr);
    Handle h = host_copy(A(c, 2));
    OSErr err = ReplaceIndexedCollectionItemHdl(COLL(c, 0), (SInt32)A(c, 1), h);
    DisposeHandle(h);
    R32(c, (uint32_t)(int32_t)err);
}

BRIDGE(b_GetCollectionItemHdl)
{
    if (!COLL(c, 0)) FAIL(c, paramErr);
    Handle h = NewHandle(0);
    OSErr err = GetCollectionItemHdl(COLL(c, 0), A(c, 1), (SInt32)A(c, 2), h);
    if (!err && A(c, 3)) err = (OSErr)copy_back(h, A(c, 3));
    DisposeHandle(h);
    R32(c, (uint32_t)(int32_t)err);
}

BRIDGE(b_GetIndexedCollectionItemHdl)
{
    if (!COLL(c, 0)) FAIL(c, paramErr);
    Handle h = NewHandle(0);
    OSErr err = GetIndexedCollectionItemHdl(COLL(c, 0), (SInt32)A(c, 1), h);
    if (!err && A(c, 2)) err = (OSErr)copy_back(h, A(c, 2));
    DisposeHandle(h);
    R32(c, (uint32_t)(int32_t)err);
}

BRIDGE(b_FlattenCollectionToHdl)
{
    if (!COLL(c, 0)) FAIL(c, paramErr);
    if (!A(c, 1) || !gr32(A(c, 1))) FAIL(c, nilHandleErr);
    Handle h = NewHandle(0);
    OSErr err = FlattenCollectionToHdl(COLL(c, 0), h);
    if (!err) err = (OSErr)copy_back(h, A(c, 1));
    DisposeHandle(h);
    R32(c, (uint32_t)(int32_t)err);
}

BRIDGE(b_UnflattenCollectionFromHdl)
{
    if (!COLL(c, 0)) FAIL(c, paramErr);
    if (!A(c, 1) || !gr32(A(c, 1))) FAIL(c, nilHandleErr);
    Handle h = host_copy(A(c, 1));
    OSErr err = UnflattenCollectionFromHdl(COLL(c, 0), h);
    DisposeHandle(h);
    R32(c, (uint32_t)(int32_t)err);
}

struct flatten {
    uint32_t proc, refcon;
    int reading;
};

static OSErr flatten_proc(SInt32 size, void *data, void *refcon)
{
    struct flatten *f = refcon;
    uint32_t buffer = gmalloc(size > 0 ? (uint32_t)size : 1);
    if (!f->reading && size > 0) memcpy(g2h(buffer), data, (size_t)size);
    uint32_t args[3] = {(uint32_t)size, buffer, f->refcon};
    OSErr err = (OSErr)cpu_call(f->proc, args, 3);
    if (f->reading && size > 0) memcpy(data, g2h(buffer), (size_t)size);
    gfree(buffer);
    return err;
}

BRIDGE(b_FlattenCollection)
{
    if (!COLL(c, 0) || !A(c, 1)) FAIL(c, paramErr);
    struct flatten f = {A(c, 1), A(c, 2), 0};
    R32(c, (uint32_t)(int32_t)FlattenCollection(COLL(c, 0), flatten_proc, &f));
}

BRIDGE(b_FlattenPartialCollection)
{
    if (!COLL(c, 0) || !A(c, 1)) FAIL(c, paramErr);
    struct flatten f = {A(c, 1), A(c, 2), 0};
    R32(c, (uint32_t)(int32_t)FlattenPartialCollection(COLL(c, 0), flatten_proc, &f, (SInt32)A(c, 3), (SInt32)A(c, 4)));
}

BRIDGE(b_UnflattenCollection)
{
    if (!COLL(c, 0) || !A(c, 1)) FAIL(c, paramErr);
    struct flatten f = {A(c, 1), A(c, 2), 1};
    R32(c, (uint32_t)(int32_t)UnflattenCollection(COLL(c, 0), flatten_proc, &f));
}

struct exception_proc {
    Collection host;
    uint32_t proc;
};

static struct exception_proc exceptions[64];
static pthread_mutex_t exception_lock = PTHREAD_MUTEX_INITIALIZER;

static OSErr exception_trampoline(Collection c, OSErr status)
{
    uint32_t proc = 0;
    pthread_mutex_lock(&exception_lock);
    for (int k = 0; k < 64 && !proc; ++k)
        if (exceptions[k].host == c) proc = exceptions[k].proc;
    pthread_mutex_unlock(&exception_lock);
    if (!proc) return status;
    uint32_t args[2] = {s32_collection_guest(c), (uint32_t)(int32_t)status};
    return (OSErr)cpu_call(proc, args, 2);
}

BRIDGE(b_SetCollectionExceptionProc)
{
    Collection h = COLL(c, 0);
    if (!h) return;
    pthread_mutex_lock(&exception_lock);
    struct exception_proc *slot = NULL;
    for (int k = 0; k < 64 && !slot; ++k)
        if (exceptions[k].host == h) slot = &exceptions[k];
    for (int k = 0; k < 64 && !slot; ++k)
        if (!exceptions[k].host) slot = &exceptions[k];
    if (slot) *slot = (struct exception_proc){A(c, 1) ? h : NULL, A(c, 1)};
    pthread_mutex_unlock(&exception_lock);
    SetCollectionExceptionProc(h, A(c, 1) ? exception_trampoline : NULL);
}

BRIDGE(b_GetCollectionExceptionProc)
{
    Collection h = COLL(c, 0);
    uint32_t proc = 0;
    pthread_mutex_lock(&exception_lock);
    for (int k = 0; h && k < 64 && !proc; ++k)
        if (exceptions[k].host == h) proc = exceptions[k].proc;
    pthread_mutex_unlock(&exception_lock);
    R32(c, proc);
}

BRIDGE(b_GetNewCollection)
{
    uint32_t args[2] = {'cltn', (uint32_t)(int16_t)A(c, 0)};
    uint32_t res = call_bridge("_GetResource", args, 2);
    if (!res || !gr32(res)) FAIL(c, 0);
    uint32_t coll = s32_collection_guest(NewCollection());
    Handle h = host_copy(res);
    OSErr err = UnflattenCollectionFromHdl(s32_collection_host(coll), h);
    DisposeHandle(h);
    if (err) {
        uint32_t d[1] = {coll};
        call_bridge("_DisposeCollection", d, 1);
        FAIL(c, 0);
    }
    R32(c, coll);
}

static uint32_t component_resource(uint32_t component, uint32_t type, int16_t id, int32_t *err)
{
    int16_t family, file;
    if (!qt_component_icon_family(component, &family, &file)) {
        *err = invalidComponentID;
        return 0;
    }
    *err = resNotFound;
    if (file < 0) return 0;
    uint32_t saved = call_bridge("_CurResFile", NULL, 0);
    uint32_t use[1] = {(uint32_t)file};
    call_bridge("_UseResFile", use, 1);
    uint32_t args[2] = {type, (uint32_t)id};
    uint32_t res = call_bridge("_Get1Resource", args, 2);
    uint32_t copy = 0;
    if (res && gr32(res)) {
        uint32_t n = s32_handle_size(res);
        copy = s32_handle_new(n, 0);
        if (n) memcpy(g2h(gr32(copy)), g2h(gr32(res)), n);
        *err = noErr;
    }
    use[0] = (uint32_t)(int16_t)saved;
    call_bridge("_UseResFile", use, 1);
    return copy;
}

BRIDGE(b_GetComponentResource)
{
    int32_t err;
    uint32_t h = component_resource(A(c, 0), A(c, 1), (int16_t)A(c, 2), &err);
    if (A(c, 3)) gw32(A(c, 3), h);
    R32(c, (uint32_t)err);
}

BRIDGE(b_GetComponentIndString)
{
    int16_t family, file;
    uint32_t out = A(c, 1);
    if (out) gw8(out, 0);
    if (!qt_component_icon_family(A(c, 0), &family, &file)) FAIL(c, invalidComponentID);
    if (file < 0) FAIL(c, resNotFound);
    uint32_t saved = call_bridge("_CurResFile", NULL, 0);
    uint32_t use[1] = {(uint32_t)file};
    call_bridge("_UseResFile", use, 1);
    uint32_t args[3] = {out, (uint32_t)(int16_t)A(c, 2), (uint32_t)(int16_t)A(c, 3)};
    call_bridge("_GetIndString", args, 3);
    use[0] = (uint32_t)(int16_t)saved;
    call_bridge("_UseResFile", use, 1);
    R32(c, out && gr8(out) ? noErr : (uint32_t)resNotFound);
}

BRIDGE(b_GetComponentPublicResourceList)
{
    uint32_t out = A(c, 6);
    if (!out) FAIL(c, paramErr);
    uint32_t args[1] = {out};
    R32(c, call_bridge("_QTNewAtomContainer", args, 1));
}

static int is_self(uint32_t psn) { return psn && gr32(psn) == 0 && gr32(psn + 4) == kCurrentProcess; }

BRIDGE(b_WakeUpProcess) { R32(c, is_self(A(c, 0)) || s32_opened_process(A(c, 0), 0) ? noErr : (uint32_t)procNotFound); }

BRIDGE(b_KillProcess)
{
    if (!is_self(A(c, 0))) FAIL(c, s32_opened_process(A(c, 0), SIGTERM) ? noErr : procNotFound);
    call_bridge("_ExitToShell", NULL, 0);
    R32(c, noErr);
}

BRIDGE(b_ProcessInformationCopyDictionary)
{
    ProcessSerialNumber me;
    if (!is_self(A(c, 0)) || host_GetCurrentProcess(&me)) FAIL(c, 0);
    CFDictionaryRef d = host_ProcessInformationCopyDictionary(&me, A(c, 1));
    CFBundleRef bundle = cf_main_bundle();
    CFURLRef url = d && bundle && s32_guest_bundle_path() ? CFBundleCopyBundleURL(bundle) : NULL;
    if (url) {
        CFMutableDictionaryRef known = CFDictionaryCreateMutableCopy(NULL, 0, d);
        CFStringRef path = cf_copy_file_system_path(url, kCFURLPOSIXPathStyle), identifier = CFBundleGetIdentifier(bundle);
        CFStringRef program = CFStringCreateWithFileSystemRepresentation(NULL, loader_process.executable_path);
        if (path) CFDictionaryReplaceValue(known, CFSTR("BundlePath"), path);
        if (program) CFDictionaryReplaceValue(known, kCFBundleExecutableKey, program);
        if (identifier) CFDictionaryReplaceValue(known, kCFBundleIdentifierKey, identifier);
        if (path) CFRelease(path);
        if (program) CFRelease(program);
        CFRelease(url);
        CFRelease(d);
        d = known;
    }
    R32(c, d ? cf_give(d) : 0);
}

static const struct bridge_def defs[] = {
    BFN("_InsTime", b_InsTime),
    BFN("_InsXTime", b_InsXTime),
    BFN("_InstallTimeTask", b_InstallTimeTask),
    BFN("_InstallXTimeTask", b_InstallXTimeTask),
    BFN("_PrimeTime", b_PrimeTime),
    BFN("_PrimeTimeTask", b_PrimeTimeTask),
    BFN("_RmvTime", b_RmvTime),
    BFN("_RemoveTimeTask", b_RemoveTimeTask),
    BFN("_AddCollectionItemHdl", b_AddCollectionItemHdl),
    BFN("_ReplaceIndexedCollectionItemHdl", b_ReplaceIndexedCollectionItemHdl),
    BFN("_GetCollectionItemHdl", b_GetCollectionItemHdl),
    BFN("_GetIndexedCollectionItemHdl", b_GetIndexedCollectionItemHdl),
    BFN("_FlattenCollectionToHdl", b_FlattenCollectionToHdl),
    BFN("_UnflattenCollectionFromHdl", b_UnflattenCollectionFromHdl),
    BFN("_FlattenCollection", b_FlattenCollection),
    BFN("_FlattenPartialCollection", b_FlattenPartialCollection),
    BFN("_UnflattenCollection", b_UnflattenCollection),
    BFN("_SetCollectionExceptionProc", b_SetCollectionExceptionProc),
    BFN("_GetCollectionExceptionProc", b_GetCollectionExceptionProc),
    BFN("_InvokeCollectionExceptionUPP", bridge_upp_invoke2),
    BFN("_GetNewCollection", b_GetNewCollection),
    BFN("_GetComponentResource", b_GetComponentResource),
    BFN("_GetComponentIndString", b_GetComponentIndString),
    BFN("_GetComponentPublicIndString", b_GetComponentIndString),
    BFN("_GetComponentPublicResourceList", b_GetComponentPublicResourceList),
    BFN("_InvokeComponentMPWorkFunctionUPP", bridge_upp_invoke2),
    BFN("_InvokeComponentRoutineUPP", bridge_upp_invoke2),
    BFN("_InvokeGetMissingComponentResourceUPP", bridge_upp_invoke5),
    BFN("_WakeUpProcess", b_WakeUpProcess),
    BFN("_KillProcess", b_KillProcess),
    BFN("_ProcessInformationCopyDictionary", b_ProcessInformationCopyDictionary),
};

void core_leftovers_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
