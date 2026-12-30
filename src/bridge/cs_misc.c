#include <ApplicationServices/ApplicationServices.h>
#include <Carbon/Carbon.h>
#include <CoreServices/CoreServices.h>

#include "carbon_files.h"
#include "cf.h"
#include "cfm.h"
#include "window.h"
#include "../interp/interp.h"
#include "../log.h"
#include "../record.h"

#include <limits.h>
#include <pthread.h>
#include <stdlib.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

#define FAIL(c, v)                      \
    do {                                \
        R32(c, (uint32_t)(int32_t)(v)); \
        return;                         \
    } while (0)

static void *opaque(uint32_t handle)
{
    return handle && handle_is(handle) ? handle_host(handle) : NULL;
}

static const uint8_t *pstr(uint32_t a) { return a ? (const uint8_t *)g2h(a) : NULL; }

BRIDGE(b_PLstrcpy)
{
    uint32_t d = A(c, 0), s = A(c, 1);
    if (d && s) memmove(g2h(d), g2h(s), (size_t)gr8(s) + 1);
    R32(c, d);
}

BRIDGE(b_PLstrncpy)
{
    uint32_t d = A(c, 0), s = A(c, 1);
    int16_t n = (int16_t)A(c, 2);
    if (d && s && n > 0) {
        uint8_t len = gr8(s);
        if (len > n) len = (uint8_t)n;
        memmove(g2h(d + 1), g2h(s + 1), len);
        gw8(d, len);
    }
    R32(c, d);
}

static void append(uint32_t d, uint32_t s, int limit)
{
    if (!d || !s) return;
    unsigned have = gr8(d), add = gr8(s);
    if (limit >= 0 && add > (unsigned)limit) add = (unsigned)limit;
    if (have + add > 255) add = 255 - have;
    memmove(g2h(d + 1 + have), g2h(s + 1), add);
    gw8(d, (uint8_t)(have + add));
}

BRIDGE(b_PLstrcat)
{
    append(A(c, 0), A(c, 1), -1);
    R32(c, A(c, 0));
}

BRIDGE(b_PLstrncat)
{
    int16_t n = (int16_t)A(c, 2);
    append(A(c, 0), A(c, 1), n > 0 ? n : 0);
    R32(c, A(c, 0));
}

BRIDGE(b_PLstrchr)
{
    const uint8_t *s = pstr(A(c, 0));
    uint8_t ch = (uint8_t)A(c, 1);
    for (unsigned k = 1; s && k <= s[0]; ++k)
        if (s[k] == ch) {
            R32(c, A(c, 0) + k);
            return;
        }
    R32(c, 0);
}

BRIDGE(b_PLstrrchr)
{
    const uint8_t *s = pstr(A(c, 0));
    uint8_t ch = (uint8_t)A(c, 1);
    for (unsigned k = s ? s[0] : 0; k >= 1; --k)
        if (s[k] == ch) {
            R32(c, A(c, 0) + k);
            return;
        }
    R32(c, 0);
}

BRIDGE(b_PLstrpbrk)
{
    const uint8_t *s = pstr(A(c, 0)), *set = pstr(A(c, 1));
    for (unsigned k = 1; s && set && k <= s[0]; ++k)
        for (unsigned j = 1; j <= set[0]; ++j)
            if (s[k] == set[j]) {
                R32(c, A(c, 0) + k);
                return;
            }
    R32(c, 0);
}

BRIDGE(b_PLstrstr)
{
    const uint8_t *s = pstr(A(c, 0)), *t = pstr(A(c, 1));
    if (!s || !t) {
        R32(c, 0);
        return;
    }
    if (!t[0]) {
        R32(c, A(c, 0) + 1);
        return;
    }
    for (unsigned k = 1; k + t[0] <= (unsigned)s[0] + 1; ++k)
        if (!memcmp(s + k, t + 1, t[0])) {
            R32(c, A(c, 0) + k);
            return;
        }
    R32(c, 0);
}

static uint32_t assert_handler;

static uint32_t copy_cstr(const char *s)
{
    return s ? gstrdup(s) : 0;
}

static void assert_trampoline(OSType component, UInt32 options, const char *assertion, const char *label, const char *error,
                              const char *file, long line, void *value, ConstStr255Param message)
{
    if (!assert_handler) return;
    uint32_t strings[4] = {copy_cstr(assertion), copy_cstr(label), copy_cstr(error), copy_cstr(file)};
    uint32_t msg = message ? gmemdup(message, (size_t)message[0] + 1) : 0;
    const uint32_t args[] = {component, options, strings[0], strings[1], strings[2], strings[3], (uint32_t)line,
                             (uint32_t)(uintptr_t)value, msg};
    cpu_call(assert_handler, args, 9);
    for (int k = 0; k < 4; ++k)
        if (strings[k]) gfree(strings[k]);
    if (msg) gfree(msg);
}

BRIDGE(b_InstallDebugAssertOutputHandler)
{
    assert_handler = A(c, 0);
    InstallDebugAssertOutputHandler(assert_handler ? assert_trampoline : NULL);
}

BRIDGE(b_DebugAssert)
{
    DebugAssert(A(c, 0), A(c, 1), AS(c, 2), AS(c, 3), AS(c, 4), AS(c, 5), (long)(int32_t)A(c, 6), (void *)(uintptr_t)A(c, 7));
}

struct flipper {
    OSType domain, type;
    uint32_t proc, refcon;
    struct flipper *next;
};

struct host_flipper {
    CoreEndianFlipProc proc;
    void *refcon;
    uint32_t stub;
};

enum { HOST_FLIPPERS = 64 };

static struct flipper *flippers;
static struct host_flipper host_flippers[HOST_FLIPPERS];
static char host_flipper_labels[HOST_FLIPPERS][32];
static pthread_mutex_t flip_lock = PTHREAD_MUTEX_INITIALIZER;

static OSStatus flip_trampoline(OSType domain, OSType type, SInt16 id, void *data, ByteCount size, Boolean native, void *refcon)
{
    struct flipper *f = refcon;
    uint32_t g = data && h_in_guest(data) ? h2g(data) : 0, copy = 0;
    if (data && !g) {
        copy = g = gmalloc(size ? size : 1);
        memcpy(g2h(g), data, size);
    }
    const uint32_t args[] = {domain, type, (uint32_t)(int32_t)id, g, (uint32_t)size, native ? 1u : 0u, f->refcon};
    OSStatus err = (OSStatus)(int32_t)(uint32_t)cpu_call(f->proc, args, 7);
    if (copy) {
        memcpy(data, g2h(copy), size);
        gfree(copy);
    }
    return err;
}

int s32_flipped_by_program(uint32_t type, int16_t id, void *data, uint32_t length, int native)
{
    CoreEndianFlipProc proc = NULL;
    void *refcon = NULL;
    if (CoreEndianGetFlipper(kCoreEndianResourceManagerDomain, type, &proc, &refcon) || proc != flip_trampoline) return 0;
    flip_trampoline(kCoreEndianResourceManagerDomain, type, id, data, length, native != 0, refcon);
    return 1;
}

void s32_flip_as_macos(uint32_t type, int16_t id, void *data, uint32_t length, int native)
{
    CoreEndianFlipData(kCoreEndianResourceManagerDomain, type, id, data, length, native != 0);
}

BRIDGE(b_host_flipper)
{
    const char *name = bridge_current_name(c);
    int k = name ? atoi(name + 18) : -1;
    if (k < 0 || k >= HOST_FLIPPERS || !host_flippers[k].proc) FAIL(c, paramErr);
    R32(c, (uint32_t)host_flippers[k].proc(A(c, 0), A(c, 1), (SInt16)A(c, 2), gp(A(c, 3)), A(c, 4), (Boolean)(A(c, 5) & 0xff),
                                           host_flippers[k].refcon));
}

static struct host_flipper *host_flipper_for_stub(uint32_t stub)
{
    for (int k = 0; k < HOST_FLIPPERS; ++k)
        if (host_flippers[k].stub == stub && stub) return &host_flippers[k];
    return NULL;
}

static uint32_t stub_for_host(CoreEndianFlipProc proc, void *refcon)
{
    pthread_mutex_lock(&flip_lock);
    uint32_t stub = 0;
    for (int k = 0; k < HOST_FLIPPERS && !stub; ++k) {
        if (host_flippers[k].proc == proc && host_flippers[k].refcon == refcon) stub = host_flippers[k].stub;
        else if (!host_flippers[k].proc) {
            snprintf(host_flipper_labels[k], sizeof(host_flipper_labels[k]), "CoreEndian flipper %d", k);
            host_flippers[k] = (struct host_flipper){proc, refcon, bridge_callback(b_host_flipper, host_flipper_labels[k])};
            stub = host_flippers[k].stub;
        }
    }
    pthread_mutex_unlock(&flip_lock);
    return stub;
}

BRIDGE(b_CoreEndianInstallFlipper)
{
    OSType domain = A(c, 0), type = A(c, 1);
    uint32_t proc = A(c, 2);
    pthread_mutex_lock(&flip_lock);
    struct host_flipper *h = host_flipper_for_stub(proc);
    pthread_mutex_unlock(&flip_lock);
    if (h) {
        R32(c, (uint32_t)CoreEndianInstallFlipper(domain, type, h->proc, h->refcon));
        return;
    }
    if (!proc) {
        R32(c, (uint32_t)CoreEndianInstallFlipper(domain, type, NULL, NULL));
        return;
    }
    pthread_mutex_lock(&flip_lock);
    struct flipper *f = flippers;
    while (f && !(f->domain == domain && f->type == type)) f = f->next;
    if (!f) {
        f = calloc(1, sizeof(*f));
        f->domain = domain;
        f->type = type;
        f->next = flippers;
        flippers = f;
    }
    f->proc = proc;
    f->refcon = A(c, 3);
    pthread_mutex_unlock(&flip_lock);
    R32(c, (uint32_t)CoreEndianInstallFlipper(domain, type, flip_trampoline, f));
}

BRIDGE(b_CoreEndianGetFlipper)
{
    CoreEndianFlipProc proc = NULL;
    void *refcon = NULL;
    OSStatus err = CoreEndianGetFlipper(A(c, 0), A(c, 1), &proc, &refcon);
    uint32_t gproc = 0, gref = 0;
    if (err == noErr && proc == flip_trampoline) {
        struct flipper *f = refcon;
        gproc = f->proc;
        gref = f->refcon;
    } else if (err == noErr && proc) {
        gproc = stub_for_host(proc, refcon);
    }
    if (A(c, 2)) gw32(A(c, 2), gproc);
    if (A(c, 3)) gw32(A(c, 3), gref);
    R32(c, (uint32_t)err);
}

enum { SLEEP_QUEUE_TYPE = 16 };

struct sleeper {
    uint32_t record;
    struct sleeper *next;
};

static struct sleeper *sleepers;
static pthread_mutex_t sleep_lock = PTHREAD_MUTEX_INITIALIZER;

BRIDGE(b_SleepQInstall)
{
    uint32_t rec = A(c, 0);
    if (!rec) return;
    pthread_mutex_lock(&sleep_lock);
    struct sleeper *s = sleepers;
    while (s && s->record != rec) s = s->next;
    if (!s) {
        s = calloc(1, sizeof(*s));
        s->record = rec;
        s->next = sleepers;
        sleepers = s;
    }
    pthread_mutex_unlock(&sleep_lock);
}

BRIDGE(b_SleepQRemove)
{
    uint32_t rec = A(c, 0);
    pthread_mutex_lock(&sleep_lock);
    for (struct sleeper **link = &sleepers; *link; link = &(*link)->next)
        if ((*link)->record == rec) {
            struct sleeper *s = *link;
            *link = s->next;
            free(s);
            break;
        }
    pthread_mutex_unlock(&sleep_lock);
}

BRIDGE(b_ICGetSeed)
{
    ICInstance inst = opaque(A(c, 0));
    long seed = 0;
    OSStatus err = inst ? ICGetSeed(inst, &seed) : paramErr;
    if (A(c, 1)) gw32(A(c, 1), (uint32_t)seed);
    R32(c, (uint32_t)err);
}

BRIDGE(b_ICEditPreferences)
{
    ICInstance inst = opaque(A(c, 0));
    if (!inst) FAIL(c, paramErr);
    ConstStringPtr key = pstr(A(c, 1));
    ICAttr attributes;
    long size = 0;
    if (key && key[0] && ICGetPref(inst, key, &attributes, NULL, &size) == icPrefNotFoundErr) FAIL(c, icPrefNotFoundErr);
    if (s32_headless()) {
        s32_record_alert("Internet preferences", "");
        s32_warn("ICEditPreferences: headless, the preferences are not shown");
        FAIL(c, noErr);
    }
    R32(c, (uint32_t)ICEditPreferences(inst, key));
}

BRIDGE(b_ICLaunchURL)
{
    ICInstance inst = opaque(A(c, 0));
    if (!inst || !A(c, 2)) FAIL(c, paramErr);
    if (s32_headless()) {
        int32_t len = (int32_t)A(c, 3);
        s32_warn("headless: not opening the URL '%.*s'", len > 0 && len < 1024 ? len : 0, (const char *)AP(c, 2));
        FAIL(c, noErr);
    }
    long start = A(c, 4) ? (int32_t)gr32(A(c, 4)) : 0, end = A(c, 5) ? (int32_t)gr32(A(c, 5)) : (int32_t)A(c, 3);
    OSStatus err = ICLaunchURL(inst, pstr(A(c, 1)), AP(c, 2), (int32_t)A(c, 3), &start, &end);
    if (A(c, 4)) gw32(A(c, 4), (uint32_t)start);
    if (A(c, 5)) gw32(A(c, 5), (uint32_t)end);
    R32(c, (uint32_t)err);
}


struct kc_callback {
    uint32_t proc, context, mask;
    struct kc_callback *next;
};

static struct kc_callback *kc_callbacks;
static pthread_mutex_t kc_lock = PTHREAD_MUTEX_INITIALIZER;

static OSStatus kc_trampoline(KCEvent event, KCCallbackInfo *info, void *context)
{
    struct kc_callback *k = context;
    uint32_t g = gcalloc(1, 36);
    if (info) {
        gw32(g, info->version);
        gw32(g + 4, s32_cf_to_guest(info->item));
        memcpy(g2h(g + 8), info->processID, 8);
        memcpy(g2h(g + 16), info->event, 16);
        gw32(g + 32, s32_cf_to_guest(info->keychain));
    }
    const uint32_t args[] = {event, info ? g : 0, k->context};
    OSStatus err = (OSStatus)(int32_t)(uint32_t)cpu_call(k->proc, args, 3);
    gfree(g);
    return err;
}

BRIDGE(b_KCAddCallback)
{
    if (!A(c, 0)) FAIL(c, paramErr);
    struct kc_callback *k = calloc(1, sizeof(*k));
    k->proc = A(c, 0);
    k->context = A(c, 2);
    k->mask = A(c, 1);
    OSStatus err = KCAddCallback(kc_trampoline, (KCEventMask)k->mask, k);
    if (err) {
        free(k);
        FAIL(c, err);
    }
    pthread_mutex_lock(&kc_lock);
    k->next = kc_callbacks;
    kc_callbacks = k;
    pthread_mutex_unlock(&kc_lock);
    R32(c, noErr);
}

BRIDGE(b_KCRemoveCallback)
{
    pthread_mutex_lock(&kc_lock);
    struct kc_callback *found = NULL;
    for (struct kc_callback **link = &kc_callbacks; *link; link = &(*link)->next)
        if ((*link)->proc == A(c, 0)) {
            found = *link;
            *link = found->next;
            break;
        }
    pthread_mutex_unlock(&kc_lock);
    if (!found) FAIL(c, errKCInvalidCallback);
    KCRemoveCallback(kc_trampoline);
    pthread_mutex_lock(&kc_lock);
    for (struct kc_callback *k = kc_callbacks; k; k = k->next) KCAddCallback(kc_trampoline, (KCEventMask)k->mask, k);
    pthread_mutex_unlock(&kc_lock);
    free(found);
    R32(c, noErr);
}

BRIDGE(b_KCGetKeychainManagerVersion)
{
    UInt32 v = 0;
    OSStatus err = KCGetKeychainManagerVersion(&v);
    if (A(c, 0)) gw32(A(c, 0), v);
    R32(c, (uint32_t)err);
}

BRIDGE(b_KCSetInteractionAllowed)
{
    R32(c, (uint32_t)KCSetInteractionAllowed((Boolean)(A(c, 0) & 0xff)));
}

static void attribute_in(uint32_t g, KCAttribute *a)
{
    a->tag = gr32(g);
    a->length = gr32(g + 4);
    a->data = gp(gr32(g + 8));
}

BRIDGE(b_KCGetAttribute)
{
    KCItemRef item = (KCItemRef)CFA(c, 0);
    if (!item) FAIL(c, errKCInvalidItemRef);
    if (!A(c, 1)) FAIL(c, paramErr);
    KCAttribute a;
    attribute_in(A(c, 1), &a);
    UInt32 actual = 0;
    OSStatus err = KCGetAttribute(item, &a, &actual);
    gw32(A(c, 1) + 4, a.length);
    if (A(c, 2)) gw32(A(c, 2), actual);
    R32(c, (uint32_t)err);
}

BRIDGE(b_KCSetAttribute)
{
    KCItemRef item = (KCItemRef)CFA(c, 0);
    if (!item) FAIL(c, errKCInvalidItemRef);
    if (!A(c, 1)) FAIL(c, paramErr);
    KCAttribute a;
    attribute_in(A(c, 1), &a);
    R32(c, (uint32_t)KCSetAttribute(item, &a));
}

static void release_ref(struct gcall *c)
{
    if (!A(c, 0)) FAIL(c, paramErr);
    const void *o = s32_cf_from_guest(gr32(A(c, 0)));
    if (!o) FAIL(c, errKCInvalidItemRef);
    CFRelease(o);
    gw32(A(c, 0), 0);
    R32(c, noErr);
}

BRIDGE(b_KCReleaseItem) { release_ref(c); }

BRIDGE(b_KCReleaseSearch)
{
    if (!A(c, 0)) FAIL(c, paramErr);
    void *search = opaque(gr32(A(c, 0)));
    if (!search) FAIL(c, errKCInvalidSearchRef);
    KCSearchRef s = search;
    OSStatus err = KCReleaseSearch(&s);
    if (!err) gw32(A(c, 0), 0);
    R32(c, (uint32_t)err);
}

static void find_appleshare(struct gcall *c, int c_strings)
{
    if (s32_headless()) {
        s32_debug("%s: headless, the keychain is not searched", bridge_current_name(c));
        FAIL(c, errKCItemNotFound);
    }
    AFPServerSignature *sig = AP(c, 0);
    UInt32 actual = 0;
    KCItemRef item = NULL;
    OSStatus err;
    if (c_strings)
        err = kcfindapplesharepassword(sig, AS(c, 1), AS(c, 2), AS(c, 3), AS(c, 4), A(c, 5), AP(c, 6), &actual, A(c, 8) ? &item : NULL);
    else
        err = KCFindAppleSharePassword(sig, pstr(A(c, 1)), pstr(A(c, 2)), pstr(A(c, 3)), pstr(A(c, 4)), A(c, 5), AP(c, 6), &actual,
                                       A(c, 8) ? &item : NULL);
    if (A(c, 7) && err != errKCItemNotFound) gw32(A(c, 7), actual);
    if (A(c, 8) && err == noErr) gw32(A(c, 8), cf_give(item));
    R32(c, (uint32_t)err);
}

BRIDGE(b_KCFindAppleSharePassword) { find_appleshare(c, 0); }
BRIDGE(b_kcfindapplesharepassword) { find_appleshare(c, 1); }

BRIDGE(b_LSGetExtensionInfo)
{
    UniCharCount start = 0;
    OSStatus err = LSGetExtensionInfo(A(c, 0), AP(c, 1), &start);
    if (A(c, 2)) gw32(A(c, 2), start == kLSInvalidExtensionIndex ? 0xffffffffu : (uint32_t)start);
    R32(c, (uint32_t)err);
}

int s32_mdquery_guest_values(const void *query);

static uint32_t md_value_out(MDQueryRef q, const void *v, int results)
{
    if (!v) return 0;
    if ((results && s32_mdquery_guest_values(q)) || (uintptr_t)v <= UINT32_MAX) return (uint32_t)(uintptr_t)v;
    return s32_cf_to_guest(v);
}

BRIDGE(b_MDQueryGetResultAtIndex)
{
    MDQueryRef q = (MDQueryRef)CFA(c, 0);
    if (!q || (int32_t)A(c, 1) < 0 || (int32_t)A(c, 1) >= MDQueryGetResultCount(q)) {
        R32(c, 0);
        return;
    }
    R32(c, md_value_out(q, MDQueryGetResultAtIndex(q, (int32_t)A(c, 1)), 1));
}

BRIDGE(b_MDQueryGetAttributeValueOfResultAtIndex)
{
    MDQueryRef q = (MDQueryRef)CFA(c, 0);
    if (!q || (int32_t)A(c, 2) < 0 || (int32_t)A(c, 2) >= MDQueryGetResultCount(q)) {
        R32(c, 0);
        return;
    }
    R32(c, md_value_out(q, MDQueryGetAttributeValueOfResultAtIndex(q, CFA(c, 1), (int32_t)A(c, 2)), 0));
}

BRIDGE(b_MDQueryGetIndexOfResult)
{
    MDQueryRef q = (MDQueryRef)CFA(c, 0);
    const void *result = q && s32_mdquery_guest_values(q) ? (const void *)(uintptr_t)A(c, 1) : CFA(c, 1);
    R32(c, q && result ? cf_clamp_index(MDQueryGetIndexOfResult(q, result)) : (uint32_t)kCFNotFound);
}

BRIDGE(b_MDQueryGetBatchingParameters)
{
    MDQueryRef q = (MDQueryRef)CFA(c, 1);
    MDQueryBatchingParams p;
    memset(&p, 0, sizeof(p));
    if (q) p = MDQueryGetBatchingParameters(q);
    size_t v[6] = {p.first_max_num, p.first_max_ms, p.progress_max_num, p.progress_max_ms, p.update_max_num, p.update_max_ms};
    for (int k = 0; k < 6 && A(c, 0); ++k) gw32(A(c, 0) + 4 * (uint32_t)k, v[k] > UINT32_MAX ? UINT32_MAX : (uint32_t)v[k]);
    c->pop = 4;
    R32(c, A(c, 0));
}

BRIDGE(b_MDQuerySetBatchingParameters)
{
    MDQueryRef q = (MDQueryRef)CFA(c, 0);
    if (!q) return;
    MDQueryBatchingParams p = {A(c, 1), A(c, 2), A(c, 3), A(c, 4), A(c, 5), A(c, 6)};
    MDQuerySetBatchingParameters(q, p);
}

BRIDGE(b_MDQuerySetDispatchQueue)
{
    MDQueryRef q = (MDQueryRef)CFA(c, 0);
    if (q) MDQuerySetDispatchQueue(q, s32_dispatch_queue_host(A(c, 1)));
}

struct sorter {
    MDQueryRef query;
    uint32_t function, context;
    struct sorter *next;
};

static struct sorter *sorters;
static pthread_mutex_t sort_lock = PTHREAD_MUTEX_INITIALIZER;

static CFComparisonResult sort_trampoline(const CFTypeRef a[], const CFTypeRef b[], void *context)
{
    struct sorter *s = context;
    CFArrayRef names = MDQueryCopySortingAttributes(s->query);
    CFIndex n = names ? CFArrayGetCount(names) : 0;
    if (names) CFRelease(names);
    uint32_t g = gcalloc((size_t)(2 * n + 1), 4);
    for (CFIndex k = 0; k < n; ++k) {
        gw32(g + 4 * (uint32_t)k, md_value_out(s->query, a[k], 0));
        gw32(g + 4 * (uint32_t)(n + k), md_value_out(s->query, b[k], 0));
    }
    const uint32_t args[] = {g, g + 4 * (uint32_t)n, s->context};
    CFComparisonResult r = (int32_t)(uint32_t)cpu_call(s->function, args, 3);
    gfree(g);
    return r;
}

BRIDGE(b_MDQuerySetSortComparator)
{
    MDQueryRef q = (MDQueryRef)CFA(c, 0);
    if (!q) return;
    if (!A(c, 1)) {
        MDQuerySetSortComparator(q, NULL, NULL);
        return;
    }
    pthread_mutex_lock(&sort_lock);
    struct sorter *s = sorters;
    while (s && s->query != q) s = s->next;
    if (!s) {
        s = calloc(1, sizeof(*s));
        s->query = q;
        s->next = sorters;
        sorters = s;
    }
    s->function = A(c, 1);
    s->context = A(c, 2);
    pthread_mutex_unlock(&sort_lock);
    MDQuerySetSortComparator(q, sort_trampoline, s);
}

static CFIndex *ids_in(uint32_t g, CFIndex n)
{
    CFIndex *a = calloc((size_t)(n > 0 ? n : 1), sizeof(*a));
    for (CFIndex k = 0; g && k < n; ++k) a[k] = (int32_t)gr32(g + 4 * (uint32_t)k);
    return a;
}

static void ids_out(uint32_t g, const CFIndex *a, CFIndex n)
{
    for (CFIndex k = 0; g && k < n; ++k) gw32(g + 4 * (uint32_t)k, cf_clamp_index(a[k]));
}

static void objects_out(uint32_t g, const void **a, CFIndex n)
{
    for (CFIndex k = 0; g && k < n; ++k) gw32(g + 4 * (uint32_t)k, cf_give(a[k]));
}

BRIDGE(b_SKIndexCopyDocumentRefsForDocumentIDs)
{
    SKIndexRef index = (SKIndexRef)CFA(c, 0);
    CFIndex n = (int32_t)A(c, 1);
    if (!index || n <= 0) return;
    CFIndex *ids = ids_in(A(c, 2), n);
    SKDocumentRef *docs = calloc((size_t)n, sizeof(*docs));
    SKIndexCopyDocumentRefsForDocumentIDs(index, n, ids, docs);
    objects_out(A(c, 3), (const void **)docs, n);
    free(docs);
    free(ids);
}

BRIDGE(b_SKIndexCopyDocumentURLsForDocumentIDs)
{
    SKIndexRef index = (SKIndexRef)CFA(c, 0);
    CFIndex n = (int32_t)A(c, 1);
    if (!index || n <= 0) return;
    CFIndex *ids = ids_in(A(c, 2), n);
    CFURLRef *urls = calloc((size_t)n, sizeof(*urls));
    SKIndexCopyDocumentURLsForDocumentIDs(index, n, ids, urls);
    objects_out(A(c, 3), (const void **)urls, n);
    free(urls);
    free(ids);
}

BRIDGE(b_SKIndexCopyInfoForDocumentIDs)
{
    SKIndexRef index = (SKIndexRef)CFA(c, 0);
    CFIndex n = (int32_t)A(c, 1);
    if (!index || n <= 0) return;
    CFIndex *ids = ids_in(A(c, 2), n), *parents = calloc((size_t)n, sizeof(CFIndex));
    CFStringRef *names = calloc((size_t)n, sizeof(*names));
    SKIndexCopyInfoForDocumentIDs(index, n, ids, A(c, 3) ? names : NULL, A(c, 4) ? parents : NULL);
    objects_out(A(c, 3), (const void **)names, n);
    ids_out(A(c, 4), parents, n);
    free(names);
    free(parents);
    free(ids);
}

BRIDGE(b_SKSearchFindMatches)
{
    SKSearchRef search = (SKSearchRef)CFA(c, 0);
    CFIndex max = (int32_t)A(c, 1);
    if (!search || max < 0) {
        RBOOL(c, 0);
        return;
    }
    CFIndex *ids = calloc((size_t)(max ? max : 1), sizeof(*ids)), found = 0;
    Boolean more = SKSearchFindMatches(search, max, ids, AP(c, 3), AD(c, 4), &found);
    ids_out(A(c, 2), ids, found < max ? found : max);
    if (A(c, 6)) gw32(A(c, 6), cf_clamp_index(found));
    free(ids);
    RBOOL(c, more);
}

BRIDGE(b_SKSearchResultsGetInfoInRange)
{
    SKSearchResultsRef results = (SKSearchResultsRef)CFA(c, 0);
    CFRange r = ARANGE(c, 1);
    if (!results || r.length <= 0) {
        R32(c, 0);
        return;
    }
    SKDocumentRef *docs = calloc((size_t)r.length, sizeof(*docs));
    SKIndexRef *indexes = calloc((size_t)r.length, sizeof(*indexes));
    CFIndex n = SKSearchResultsGetInfoInRange(results, r, A(c, 3) ? docs : NULL, A(c, 4) ? indexes : NULL, AP(c, 5));
    for (CFIndex k = 0; k < n && k < r.length; ++k) {
        if (A(c, 3)) gw32(A(c, 3) + 4 * (uint32_t)k, s32_cf_to_guest(docs[k]));
        if (A(c, 4)) gw32(A(c, 4) + 4 * (uint32_t)k, s32_cf_to_guest(indexes[k]));
    }
    free(docs);
    free(indexes);
    R32(c, cf_clamp_index(n));
}

BRIDGE(b_SKSummaryGetParagraphSummaryInfo)
{
    SKSummaryRef s = (SKSummaryRef)CFA(c, 0);
    CFIndex n = (int32_t)A(c, 1);
    if (!s || n <= 0) {
        R32(c, 0);
        return;
    }
    CFIndex *rank = calloc((size_t)n, sizeof(CFIndex)), *index = calloc((size_t)n, sizeof(CFIndex));
    CFIndex got = SKSummaryGetParagraphSummaryInfo(s, n, A(c, 2) ? rank : NULL, A(c, 3) ? index : NULL);
    ids_out(A(c, 2), rank, got < n ? got : n);
    ids_out(A(c, 3), index, got < n ? got : n);
    free(rank);
    free(index);
    R32(c, cf_clamp_index(got));
}

BRIDGE(b_SKSummaryGetSentenceSummaryInfo)
{
    SKSummaryRef s = (SKSummaryRef)CFA(c, 0);
    CFIndex n = (int32_t)A(c, 1);
    if (!s || n <= 0) {
        R32(c, 0);
        return;
    }
    CFIndex *rank = calloc((size_t)n, sizeof(CFIndex)), *sentence = calloc((size_t)n, sizeof(CFIndex)),
            *paragraph = calloc((size_t)n, sizeof(CFIndex));
    CFIndex got = SKSummaryGetSentenceSummaryInfo(s, n, A(c, 2) ? rank : NULL, A(c, 3) ? sentence : NULL, A(c, 4) ? paragraph : NULL);
    CFIndex m = got < n ? got : n;
    ids_out(A(c, 2), rank, m);
    ids_out(A(c, 3), sentence, m);
    ids_out(A(c, 4), paragraph, m);
    free(rank);
    free(sentence);
    free(paragraph);
    R32(c, cf_clamp_index(got));
}

static uint16_t be16(uint32_t a) { return (uint16_t)(gr8(a) << 8 | gr8(a + 1)); }

static void put_be16(uint32_t a, uint16_t v)
{
    gw8(a, (uint8_t)(v >> 8));
    gw8(a + 1, (uint8_t)v);
}

BRIDGE(b_x80told)
{
    if (!A(c, 0) || !A(c, 1)) return;
    uint64_t mantissa = 0;
    for (int k = 0; k < 4; ++k) mantissa = mantissa << 16 | be16(A(c, 0) + 2 + 2 * (uint32_t)k);
    uint16_t exp = be16(A(c, 0));
    memcpy(g2h(A(c, 1)), &mantissa, 8);
    memcpy(g2h(A(c, 1) + 8), &exp, 2);
}

BRIDGE(b_ldtox80)
{
    if (!A(c, 0) || !A(c, 1)) return;
    uint64_t mantissa;
    uint16_t exp;
    memcpy(&mantissa, g2h(A(c, 0)), 8);
    memcpy(&exp, g2h(A(c, 0) + 8), 2);
    put_be16(A(c, 1), exp);
    for (int k = 0; k < 4; ++k) put_be16(A(c, 1) + 2 + 2 * (uint32_t)k, (uint16_t)(mantissa >> (48 - 16 * k)));
}

static int nan80(const uint8_t *b)
{
    uint16_t exp;
    uint64_t m;
    memcpy(&exp, b + 8, 2);
    memcpy(&m, b, 8);
    return (exp & 0x7fff) == 0x7fff && (m << 1) != 0;
}

static int compare80(const uint8_t *a, const uint8_t *b)
{
    uint16_t ea, eb;
    uint64_t ma, mb;
    memcpy(&ea, a + 8, 2);
    memcpy(&eb, b + 8, 2);
    memcpy(&ma, a, 8);
    memcpy(&mb, b, 8);
    int za = (ea & 0x7fff) == 0 && ma == 0, zb = (eb & 0x7fff) == 0 && mb == 0;
    if (za && zb) return 0;
    int sa = ea >> 15, sb = eb >> 15;
    if (sa != sb) return sa ? -1 : 1;
    int mag = (ea & 0x7fff) != (eb & 0x7fff) ? ((ea & 0x7fff) < (eb & 0x7fff) ? -1 : 1) : ma == mb ? 0 : ma < mb ? -1 : 1;
    return sa ? -mag : mag;
}

BRIDGE(b_relationl)
{
    const uint8_t *x = (const uint8_t *)&c->args[0], *y = (const uint8_t *)&c->args[4];
    if (nan80(x) || nan80(y)) FAIL(c, UNORDERED);
    int r = compare80(x, y);
    R32(c, r > 0 ? GREATERTHAN : r < 0 ? LESSTHAN : EQUALTO);
}

BRIDGE(b_dec2numl)
{
    uint32_t d = A(c, 0);
    double v = 0;
    if (d) {
        decimal host;
        memcpy(&host, g2h(d), sizeof(host));
        v = dec2num(&host);
    }
    uint8_t f[10];
    double_to_f80(v, f);
    c->fp = 2;
    c->fpv = v;
    memcpy(c->fpx, f, 10);
}

BRIDGE(b_num2decl)
{
    uint32_t form = A(c, 0), out = A(c, 5);
    if (!form || !out) return;
    double v = f80_to_double((const uint8_t *)&c->args[1]);
    decform f;
    memcpy(&f, g2h(form), sizeof(f));
    decimal d;
    num2dec(&f, v, &d);
    memcpy(g2h(out), &d, sizeof(d));
}

static const struct bridge_def defs[] = {
    BFN("_PLstrcpy", b_PLstrcpy),
    BFN("_PLstrncpy", b_PLstrncpy),
    BFN("_PLstrcat", b_PLstrcat),
    BFN("_PLstrncat", b_PLstrncat),
    BFN("_PLstrchr", b_PLstrchr),
    BFN("_PLstrrchr", b_PLstrrchr),
    BFN("_PLstrpbrk", b_PLstrpbrk),
    BFN("_PLstrstr", b_PLstrstr),
    BFN("_InstallDebugAssertOutputHandler", b_InstallDebugAssertOutputHandler),
    BFN("_DebugAssert", b_DebugAssert),
    BFN("_CoreEndianInstallFlipper", b_CoreEndianInstallFlipper),
    BFN("_CoreEndianGetFlipper", b_CoreEndianGetFlipper),
    BFN("_SleepQInstall", b_SleepQInstall),
    BFN("_SleepQRemove", b_SleepQRemove),
    BFN("_ICGetSeed", b_ICGetSeed),
    BFN("_ICEditPreferences", b_ICEditPreferences),
    BFN("_ICLaunchURL", b_ICLaunchURL),
    BFN("_KCAddCallback", b_KCAddCallback),
    BFN("_KCRemoveCallback", b_KCRemoveCallback),
    BFN("_KCGetKeychainManagerVersion", b_KCGetKeychainManagerVersion),
    BFN("_KCSetInteractionAllowed", b_KCSetInteractionAllowed),
    BFN("_KCGetAttribute", b_KCGetAttribute),
    BFN("_KCSetAttribute", b_KCSetAttribute),
    BFN("_KCReleaseItem", b_KCReleaseItem),
    BFN("_KCReleaseSearch", b_KCReleaseSearch),
    BFN("_KCFindAppleSharePassword", b_KCFindAppleSharePassword),
    BFN("_kcfindapplesharepassword", b_kcfindapplesharepassword),
    BFN("_LSGetExtensionInfo", b_LSGetExtensionInfo),
    BFN("_MDQueryGetResultAtIndex", b_MDQueryGetResultAtIndex),
    BFN("_MDQueryGetAttributeValueOfResultAtIndex", b_MDQueryGetAttributeValueOfResultAtIndex),
    BFN("_MDQueryGetIndexOfResult", b_MDQueryGetIndexOfResult),
    BFN("_MDQueryGetBatchingParameters", b_MDQueryGetBatchingParameters),
    BFN("_MDQuerySetBatchingParameters", b_MDQuerySetBatchingParameters),
    BFN("_MDQuerySetDispatchQueue", b_MDQuerySetDispatchQueue),
    BFN("_MDQuerySetSortComparator", b_MDQuerySetSortComparator),
    BFN("_SKIndexCopyDocumentRefsForDocumentIDs", b_SKIndexCopyDocumentRefsForDocumentIDs),
    BFN("_SKIndexCopyDocumentURLsForDocumentIDs", b_SKIndexCopyDocumentURLsForDocumentIDs),
    BFN("_SKIndexCopyInfoForDocumentIDs", b_SKIndexCopyInfoForDocumentIDs),
    BFN("_SKSearchFindMatches", b_SKSearchFindMatches),
    BFN("_SKSearchResultsGetInfoInRange", b_SKSearchResultsGetInfoInRange),
    BFN("_SKSummaryGetParagraphSummaryInfo", b_SKSummaryGetParagraphSummaryInfo),
    BFN("_SKSummaryGetSentenceSummaryInfo", b_SKSummaryGetSentenceSummaryInfo),
    BFN("_x80told", b_x80told),
    BFN("_ldtox80", b_ldtox80),
    BFN("_relationl", b_relationl),
    BFN("_dec2numl", b_dec2numl),
    BFN("_num2decl", b_num2decl),
};

void cs_misc_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
