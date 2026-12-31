#include "ae_desc.h"
#include "bridge.h"
#include "carbon_files.h"
#include "cf.h"
#include "handles.h"
#include "icon_internal.h"
#include "ls_open.h"
#include "window.h"
#include "../log.h"

#include <CoreServices/CoreServices.h>
#include <limits.h>
#include <stdlib.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

extern OSStatus host_FSPathMakeRef(const UInt8 *, FSRef *, Boolean *) __asm("_FSPathMakeRef");
extern OSStatus host_LSCopyItemAttribute(const FSRef *, LSRolesMask, CFStringRef, CFTypeRef *) __asm("_LSCopyItemAttribute");
extern OSStatus host_LSCopyItemAttributes(const FSRef *, LSRolesMask, CFArrayRef, CFDictionaryRef *) __asm("_LSCopyItemAttributes");
extern OSStatus host_LSSetItemAttribute(const FSRef *, LSRolesMask, CFStringRef, CFTypeRef) __asm("_LSSetItemAttribute");
extern OSStatus host_LSOpenURLsWithRole(CFArrayRef, LSRolesMask, const AEKeyDesc *, const void *, ProcessSerialNumber *,
                                        CFIndex) __asm("_LSOpenURLsWithRole");
extern LSSharedFileListItemRef host_LSSharedFileListInsertItemURL(LSSharedFileListRef, LSSharedFileListItemRef, CFStringRef,
                                                                  IconRef, CFURLRef, CFDictionaryRef, CFArrayRef)
    __asm("_LSSharedFileListInsertItemURL");
extern OSStatus host_LSSharedFileListItemMove(LSSharedFileListRef, LSSharedFileListItemRef, LSSharedFileListItemRef)
    __asm("_LSSharedFileListItemMove");
extern OSStatus host_LSSharedFileListItemResolve(LSSharedFileListItemRef, UInt32, CFURLRef *, FSRef *)
    __asm("_LSSharedFileListItemResolve");
extern OSStatus host_FSRefMakePath(const FSRef *, UInt8 *, UInt32) __asm("_FSRefMakePath");
extern OSStatus s32_ae_to_host(uint32_t desc, AEDesc *out);


#define FAIL(c, v)                      \
    do {                                \
        R32(c, (uint32_t)(int32_t)(v)); \
        return;                         \
    } while (0)

static CFURLRef url_of(uint32_t ref)
{
    const char *p = ref ? s32_fsref_path(ref) : NULL;
    return p ? CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)p, (CFIndex)strlen(p), false) : NULL;
}

static int fsref_of(uint32_t ref, FSRef *out)
{
    const char *p = ref ? s32_fsref_path(ref) : NULL;
    return p && host_FSPathMakeRef((const UInt8 *)p, out, NULL) == noErr;
}

static void store_url_ref(CFURLRef url, uint32_t ref)
{
    char path[PATH_MAX];
    if (ref && url && CFURLGetFileSystemRepresentation(url, true, (UInt8 *)path, sizeof(path))) s32_fsref_store(ref, path);
}

BRIDGE(b_LSNoop) { R32(c, noErr); }

BRIDGE(b_LSCopyDisplayNameForRef)
{
    CFURLRef url = url_of(A(c, 0));
    CFStringRef name = NULL;
    if (!url || !A(c, 1)) {
        if (url) CFRelease(url);
        FAIL(c, paramErr);
    }
    OSStatus err = LSCopyDisplayNameForURL(url, &name);
    CFRelease(url);
    gw32(A(c, 1), !err && name ? cf_give(name) : 0);
    R32(c, (uint32_t)err);
}

BRIDGE(b_LSCopyKindStringForRef)
{
    CFURLRef url = url_of(A(c, 0));
    CFStringRef kind = NULL;
    if (!url || !A(c, 1)) {
        if (url) CFRelease(url);
        FAIL(c, paramErr);
    }
    OSStatus err = LSCopyKindStringForURL(url, &kind);
    CFRelease(url);
    gw32(A(c, 1), !err && kind ? cf_give(kind) : 0);
    R32(c, (uint32_t)err);
}

BRIDGE(b_LSCopyItemAttribute)
{
    FSRef ref;
    CFTypeRef value = NULL;
    if (!A(c, 3)) FAIL(c, paramErr);
    if (!fsref_of(A(c, 0), &ref)) FAIL(c, fnfErr);
    OSStatus err = host_LSCopyItemAttribute(&ref, A(c, 1), (CFStringRef)s32_cf_from_guest(A(c, 2)), &value);
    gw32(A(c, 3), !err && value ? cf_give(value) : 0);
    R32(c, (uint32_t)err);
}

BRIDGE(b_LSCopyItemAttributes)
{
    FSRef ref;
    CFDictionaryRef values = NULL;
    if (!A(c, 3)) FAIL(c, paramErr);
    if (!fsref_of(A(c, 0), &ref)) FAIL(c, fnfErr);
    CFArrayRef names = cf_array_of_objects(s32_cf_from_guest(A(c, 2)));
    OSStatus err = host_LSCopyItemAttributes(&ref, A(c, 1), names, &values);
    if (names) CFRelease(names);
    gw32(A(c, 3), !err && values ? cf_give(values) : 0);
    R32(c, (uint32_t)err);
}

BRIDGE(b_LSSetItemAttribute)
{
    FSRef ref;
    if (!fsref_of(A(c, 0), &ref)) FAIL(c, fnfErr);
    R32(c, (uint32_t)host_LSSetItemAttribute(&ref, A(c, 1), (CFStringRef)s32_cf_from_guest(A(c, 2)),
                                             s32_cf_from_guest(A(c, 3))));
}

BRIDGE(b_LSCanRefAcceptItem)
{
    CFURLRef item = url_of(A(c, 0)), target = url_of(A(c, 1));
    Boolean ok = false;
    OSStatus err = item && target ? LSCanURLAcceptURL(item, target, A(c, 2), A(c, 3), &ok) : paramErr;
    if (item) CFRelease(item);
    if (target) CFRelease(target);
    if (!err && A(c, 4)) gw8(A(c, 4), ok);
    R32(c, (uint32_t)err);
}

BRIDGE(b_LSGetApplicationForItem)
{
    CFURLRef url = url_of(A(c, 0)), app = NULL;
    if (!url) FAIL(c, paramErr);
    OSStatus err = LSGetApplicationForURL(url, A(c, 1), NULL, &app);
    CFRelease(url);
    if (!err && app) {
        store_url_ref(app, A(c, 2));
        if (A(c, 3)) gw32(A(c, 3), cf_give(app));
        else CFRelease(app);
    }
    R32(c, (uint32_t)err);
}

BRIDGE(b_LSRegisterFSRef)
{
    CFURLRef url = url_of(A(c, 0));
    if (!url) FAIL(c, paramErr);
    OSStatus err = LSRegisterURL(url, (uint8_t)A(c, 1));
    CFRelease(url);
    R32(c, (uint32_t)err);
}

BRIDGE(b_LSSetExtensionHiddenForRef)
{
    CFURLRef url = url_of(A(c, 0));
    if (!url) FAIL(c, paramErr);
    OSStatus err = LSSetExtensionHiddenForURL(url, (uint8_t)A(c, 1));
    CFRelease(url);
    R32(c, (uint32_t)err);
}

#pragma pack(push, 2)
struct host_app_params {
    CFIndex version;
    LSLaunchFlags flags;
    const FSRef *application;
    void *refcon;
    CFDictionaryRef environment;
    CFArrayRef argv;
    AppleEvent *initial;
};
#pragma pack(pop)

static OSStatus open_urls(CFArrayRef urls, uint32_t role, uint32_t param, uint32_t app, uint32_t psns, int32_t max)
{
    if (psns && max > 0) memset(g2h(psns), 0, 8 * (size_t)max);
    OSStatus bad = app ? noErr : s32_ls_check_items(urls);
    if (bad) return bad;
    if (s32_headless()) {
        s32_warn("headless: not opening %ld items", (long)CFArrayGetCount(urls));
        return noErr;
    }
    AEKeyDesc key = {0, {typeNull, NULL}};
    if (param) {
        key.descKey = gr32(param);
        s32_ae_to_host(param + 4, &key.descContent);
    }
    struct host_app_params p;
    FSRef application;
    AppleEvent initial = {typeNull, NULL};
    memset(&p, 0, sizeof(p));
    if (app) {
        p.version = (int32_t)gr32(app);
        p.flags = gr32(app + 4);
        if (gr32(app + 8) && fsref_of(gr32(app + 8), &application)) p.application = &application;
        p.refcon = (void *)(uintptr_t)gr32(app + 12);
        p.environment = s32_cf_from_guest(gr32(app + 16));
        p.argv = s32_cf_from_guest(gr32(app + 20));
        if (gr32(app + 24) && s32_ae_to_host(gr32(app + 24), &initial) == noErr) p.initial = &initial;
    }
    ProcessSerialNumber out[64];
    int32_t n = max > 64 ? 64 : max;
    OSStatus err = host_LSOpenURLsWithRole(urls, role, param ? &key : NULL, app ? &p : NULL, psns ? out : NULL, n);
    for (int32_t k = 0; !err && psns && k < n; ++k) {
        gw32(psns + 8 * (uint32_t)k, out[k].highLongOfPSN);
        gw32(psns + 8 * (uint32_t)k + 4, out[k].lowLongOfPSN);
    }
    AEDisposeDesc(&key.descContent);
    AEDisposeDesc(&initial);
    return err;
}

BRIDGE(b_LSOpenItemsWithRole)
{
    uint32_t items = A(c, 0);
    int32_t n = (int32_t)A(c, 1);
    if (!items || n <= 0) FAIL(c, paramErr);
    CFMutableArrayRef urls = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    for (int32_t k = 0; k < n; ++k) {
        CFURLRef u = url_of(items + 80 * (uint32_t)k);
        if (u) {
            CFArrayAppendValue(urls, u);
            CFRelease(u);
        }
    }
    OSStatus err = CFArrayGetCount(urls) == n ? open_urls(urls, A(c, 2), A(c, 3), A(c, 4), A(c, 5), (int32_t)A(c, 6))
                                              : (OSStatus)fnfErr;
    CFRelease(urls);
    R32(c, (uint32_t)err);
}

BRIDGE(b_LSOpenURLsWithRole)
{
    CFArrayRef urls = cf_array_of_objects(s32_cf_from_guest(A(c, 0)));
    if (!urls) FAIL(c, paramErr);
    R32(c, (uint32_t)open_urls(urls, A(c, 1), A(c, 2), A(c, 3), A(c, 4), (int32_t)A(c, 5)));
    CFRelease(urls);
}

/* kLSSharedFileListItemBeforeFirst and kLSSharedFileListItemLast are 1 and 2, here and there. */
static LSSharedFileListItemRef place_of(uint32_t item)
{
    return item <= 2 ? (LSSharedFileListItemRef)(uintptr_t)item : (LSSharedFileListItemRef)s32_cf_from_guest(item);
}

static void init_place_first(uint32_t address) { gw32(address, 1); }
static void init_place_last(uint32_t address) { gw32(address, 2); }

BRIDGE(b_LSSharedFileListItemMove)
{
    LSSharedFileListRef list = (LSSharedFileListRef)s32_cf_from_guest(A(c, 0));
    LSSharedFileListItemRef item = (LSSharedFileListItemRef)s32_cf_from_guest(A(c, 1));
    if (!list || !item) FAIL(c, paramErr);
    R32(c, (uint32_t)host_LSSharedFileListItemMove(list, item, place_of(A(c, 2))));
}

static LSSharedFileListItemRef insert_item(const struct gcall *c, CFURLRef url)
{
    LSSharedFileListRef list = (LSSharedFileListRef)s32_cf_from_guest(A(c, 0));
    if (!list || !url) return NULL;
    CFDictionaryRef set = cf_plist_of_objects(s32_cf_from_guest(A(c, 5)));
    CFArrayRef cleared = cf_array_of_objects(s32_cf_from_guest(A(c, 6)));
    LSSharedFileListItemRef item = host_LSSharedFileListInsertItemURL(
        list, place_of(A(c, 1)), (CFStringRef)s32_cf_from_guest(A(c, 2)), NULL, url, set, cleared);
    if (set) CFRelease(set);
    if (cleared) CFRelease(cleared);
    return item;
}

BRIDGE(b_LSSharedFileListInsertItemURL)
{
    LSSharedFileListItemRef item = insert_item(c, (CFURLRef)s32_cf_from_guest(A(c, 4)));
    R32(c, item ? cf_give(item) : 0);
}

BRIDGE(b_LSSharedFileListInsertItemFSRef)
{
    CFURLRef url = url_of(A(c, 4));
    LSSharedFileListItemRef item = insert_item(c, url);
    if (url) CFRelease(url);
    R32(c, item ? cf_give(item) : 0);
}

BRIDGE(b_LSSharedFileListItemResolve)
{
    LSSharedFileListItemRef item = (LSSharedFileListItemRef)s32_cf_from_guest(A(c, 0));
    if (!item) FAIL(c, paramErr);
    CFURLRef url = NULL;
    FSRef ref;
    OSStatus err = host_LSSharedFileListItemResolve(item, A(c, 1), &url, A(c, 3) ? &ref : NULL);
    if (!err) {
        char path[PATH_MAX];
        if (A(c, 3) && host_FSRefMakePath(&ref, (UInt8 *)path, sizeof(path)) == noErr) s32_fsref_store(A(c, 3), path);
        else if (A(c, 3)) store_url_ref(url, A(c, 3));
        if (A(c, 2)) gw32(A(c, 2), url ? cf_give(url) : 0);
        else if (url) CFRelease(url);
    } else if (url) {
        CFRelease(url);
    }
    R32(c, (uint32_t)err);
}

BRIDGE(b_LSSharedFileListItemCopyIconRef)
{
    LSSharedFileListItemRef item = (LSSharedFileListItemRef)s32_cf_from_guest(A(c, 0));
    CFURLRef url = NULL;
    char path[PATH_MAX];
    if (!item || host_LSSharedFileListItemResolve(item, kLSSharedFileListNoUserInteraction | kLSSharedFileListDoNotMountVolumes,
                                                  &url, NULL) != noErr || !url) FAIL(c, 0);
    int ok = CFURLGetFileSystemRepresentation(url, true, (UInt8 *)path, sizeof(path));
    CFRelease(url);
    R32(c, ok ? icon_ref_for_path(path) : 0);
}

static const struct bridge_def defs[] = {
    BFN("_LSInit", b_LSNoop),
    BFN("_LSTerm", b_LSNoop),
    BFN("_LSCopyDisplayNameForRef", b_LSCopyDisplayNameForRef),
    BFN("_LSCopyKindStringForRef", b_LSCopyKindStringForRef),
    BFN("_LSCopyItemAttribute", b_LSCopyItemAttribute),
    BFN("_LSCopyItemAttributes", b_LSCopyItemAttributes),
    BFN("_LSSetItemAttribute", b_LSSetItemAttribute),
    BFN("_LSCanRefAcceptItem", b_LSCanRefAcceptItem),
    BFN("_LSGetApplicationForItem", b_LSGetApplicationForItem),
    BFN("_LSRegisterFSRef", b_LSRegisterFSRef),
    BFN("_LSSetExtensionHiddenForRef", b_LSSetExtensionHiddenForRef),
    BFN("_LSOpenItemsWithRole", b_LSOpenItemsWithRole),
    BFN("_LSOpenURLsWithRole", b_LSOpenURLsWithRole),
    BFN("_LSSharedFileListInsertItemURL", b_LSSharedFileListInsertItemURL),
    BFN("_LSSharedFileListItemMove", b_LSSharedFileListItemMove),
    BDATA("_kLSSharedFileListItemBeforeFirst", 4, init_place_first),
    BDATA("_kLSSharedFileListItemLast", 4, init_place_last),
    BFN("_LSSharedFileListInsertItemFSRef", b_LSSharedFileListInsertItemFSRef),
    BFN("_LSSharedFileListItemResolve", b_LSSharedFileListItemResolve),
    BFN("_LSSharedFileListItemCopyIconRef", b_LSSharedFileListItemCopyIconRef),
};

void ls_more_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
