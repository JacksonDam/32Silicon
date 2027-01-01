#include "security.h"
#include "cf.h"
#include "window.h"
#include "../log.h"

#include <Security/Security.h>
#include <ffi/ffi.h>
#include <pthread.h>
#include <stdlib.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

enum { GUEST_ATTR = 12, MAX_ATTRS = 4096 };

static Boolean guest_interaction = true;

static void quiet(void) { SecKeychainSetUserInteractionAllowed(false); }

static void headless_quiet(void)
{
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    if (s32_headless()) pthread_once(&once, quiet);
}

static int interaction_allowed(void)
{
    headless_quiet();
    Boolean allowed = false;
    if (SecKeychainGetUserInteractionAllowed(&allowed) != errSecSuccess) return 0;
    return allowed && !s32_headless();
}

struct attr_list {
    SecKeychainAttributeList list;
    int present;
};

static int list_in(uint32_t g, struct attr_list *out)
{
    memset(out, 0, sizeof(*out));
    if (!g) return 1;
    uint32_t count = gr32(g), attrs = gr32(g + 4);
    if (count > MAX_ATTRS || (count && !attrs)) return 0;
    out->present = 1;
    out->list.count = count;
    out->list.attr = count ? calloc(count, sizeof(SecKeychainAttribute)) : NULL;
    for (uint32_t k = 0; k < count; ++k) {
        uint32_t a = attrs + k * GUEST_ATTR;
        out->list.attr[k].tag = gr32(a);
        out->list.attr[k].length = gr32(a + 4);
        out->list.attr[k].data = gp(gr32(a + 8));
    }
    return 1;
}

static SecKeychainAttributeList *list_ptr(struct attr_list *l) { return l->present ? &l->list : NULL; }

static void list_done(struct attr_list *l) { free(l->list.attr); }

static uint32_t content_out(const void *data, UInt32 length)
{
    uint32_t g = sec_dup(data, length);
    sec_track(g, SEC_KC_CONTENT, 0);
    return g;
}

static void content_free(uint32_t g)
{
    if (sec_untrack(g, SEC_KC_CONTENT, NULL)) gfree(g);
}

static uint32_t list_out(const SecKeychainAttributeList *host)
{
    if (!host) return 0;
    uint32_t count = host->count > MAX_ATTRS ? MAX_ATTRS : host->count;
    size_t size = 8 + (size_t)count * GUEST_ATTR;
    for (uint32_t k = 0; k < count; ++k)
        if (host->attr[k].data) size += host->attr[k].length;
    uint32_t g = gcalloc(1, size);
    if (!g) return 0;
    uint32_t attrs = g + 8, bytes = attrs + count * GUEST_ATTR;
    gw32(g, count);
    gw32(g + 4, count ? attrs : 0);
    for (uint32_t k = 0; k < count; ++k) {
        const SecKeychainAttribute *at = &host->attr[k];
        uint32_t a = attrs + k * GUEST_ATTR;
        gw32(a, at->tag);
        gw32(a + 4, at->length);
        if (at->data) {
            memcpy(g2h(bytes), at->data, at->length);
            gw32(a + 8, bytes);
            bytes += at->length;
        }
    }
    sec_track(g, SEC_KC_ATTRS, 0);
    return g;
}

static uint32_t info_out(const SecKeychainAttributeInfo *host)
{
    if (!host) return 0;
    uint32_t count = host->count > MAX_ATTRS ? MAX_ATTRS : host->count;
    uint32_t g = gcalloc(1, 12 + (size_t)count * 8);
    if (!g) return 0;
    gw32(g, count);
    if (count) {
        gw32(g + 4, g + 12);
        gw32(g + 8, g + 12 + count * 4);
        if (host->tag) memcpy(g2h(g + 12), host->tag, count * 4);
        if (host->format) memcpy(g2h(g + 12 + count * 4), host->format, count * 4);
    }
    sec_track(g, SEC_KC_INFO, 0);
    return g;
}

static OSStatus password_result(struct gcall *c, OSStatus status, UInt32 length, void *data, SecKeychainItemRef item,
                                unsigned length_arg)
{
    if (status == errSecSuccess) {
        if (A(c, length_arg)) gw32(A(c, length_arg), length);
        if (A(c, length_arg + 1)) gw32(A(c, length_arg + 1), content_out(data, length));
        if (A(c, length_arg + 2)) gw32(A(c, length_arg + 2), cf_give(item));
        else if (item) CFRelease(item);
    } else if (item) CFRelease(item);
    if (data) SecKeychainItemFreeContent(NULL, data);
    return status;
}

BRIDGE(b_SecKeychainFindGenericPassword)
{
    headless_quiet();
    UInt32 length = 0;
    void *data = NULL;
    SecKeychainItemRef item = NULL;
    OSStatus s = SecKeychainFindGenericPassword(CFA(c, 0), A(c, 1), AS(c, 2), A(c, 3), AS(c, 4), &length,
                                                A(c, 6) ? &data : NULL, A(c, 7) ? &item : NULL);
    R32(c, (uint32_t)password_result(c, s, length, data, item, 5));
}

BRIDGE(b_SecKeychainFindInternetPassword)
{
    headless_quiet();
    UInt32 length = 0;
    void *data = NULL;
    SecKeychainItemRef item = NULL;
    OSStatus s = SecKeychainFindInternetPassword(CFA(c, 0), A(c, 1), AS(c, 2), A(c, 3), AS(c, 4), A(c, 5), AS(c, 6),
                                                 A(c, 7), AS(c, 8), (UInt16)A(c, 9), A(c, 10), A(c, 11), &length,
                                                 A(c, 13) ? &data : NULL, A(c, 14) ? &item : NULL);
    R32(c, (uint32_t)password_result(c, s, length, data, item, 12));
}

BRIDGE(b_SecKeychainItemCopyContent)
{
    headless_quiet();
    struct attr_list list;
    if (!list_in(A(c, 2), &list)) {
        R32(c, (uint32_t)errSecParam);
        return;
    }
    for (UInt32 k = 0; k < list.list.count; ++k) {
        list.list.attr[k].length = 0;
        list.list.attr[k].data = NULL;
    }
    UInt32 length = 0;
    void *data = NULL;
    OSStatus s = SecKeychainItemCopyContent((SecKeychainItemRef)CFA(c, 0), AP(c, 1), list_ptr(&list),
                                            A(c, 3) || A(c, 4) ? &length : NULL, A(c, 4) ? &data : NULL);
    if (s == errSecSuccess) {
        uint32_t attrs = list.present ? gr32(A(c, 2) + 4) : 0;
        for (UInt32 k = 0; k < list.list.count; ++k) {
            uint32_t a = attrs + k * GUEST_ATTR;
            gw32(a + 4, list.list.attr[k].length);
            gw32(a + 8, content_out(list.list.attr[k].data, list.list.attr[k].length));
        }
        if (A(c, 3)) gw32(A(c, 3), length);
        if (A(c, 4)) gw32(A(c, 4), content_out(data, length));
        SecKeychainItemFreeContent(list_ptr(&list), data);
    }
    list_done(&list);
    R32(c, (uint32_t)s);
}

BRIDGE(b_SecKeychainItemFreeContent)
{
    uint32_t list = A(c, 0);
    if (list) {
        uint32_t count = gr32(list), attrs = gr32(list + 4);
        for (uint32_t k = 0; attrs && k < count && k < MAX_ATTRS; ++k) content_free(gr32(attrs + k * GUEST_ATTR + 8));
    }
    content_free(A(c, 1));
    R32(c, errSecSuccess);
}

BRIDGE(b_SecKeychainItemCopyAttributesAndData)
{
    headless_quiet();
    SecKeychainAttributeInfo info = {0, NULL, NULL};
    uint32_t g = A(c, 1);
    if (g) {
        info.count = gr32(g);
        info.tag = gp(gr32(g + 4));
        info.format = gp(gr32(g + 8));
    }
    SecKeychainAttributeList *list = NULL;
    UInt32 length = 0;
    void *data = NULL;
    OSStatus s = SecKeychainItemCopyAttributesAndData((SecKeychainItemRef)CFA(c, 0), g ? &info : NULL, AP(c, 2),
                                                      A(c, 3) ? &list : NULL, A(c, 4) || A(c, 5) ? &length : NULL,
                                                      A(c, 5) ? &data : NULL);
    if (s == errSecSuccess) {
        if (A(c, 3)) gw32(A(c, 3), list_out(list));
        if (A(c, 4)) gw32(A(c, 4), length);
        if (A(c, 5)) gw32(A(c, 5), content_out(data, length));
    }
    if (list || data) SecKeychainItemFreeAttributesAndData(list, data);
    R32(c, (uint32_t)s);
}

BRIDGE(b_SecKeychainItemFreeAttributesAndData)
{
    if (sec_untrack(A(c, 0), SEC_KC_ATTRS, NULL)) gfree(A(c, 0));
    content_free(A(c, 1));
    R32(c, errSecSuccess);
}

BRIDGE(b_SecKeychainAttributeInfoForItemID)
{
    if (!A(c, 2)) {
        R32(c, (uint32_t)errSecParam);
        return;
    }
    SecKeychainAttributeInfo *info = NULL;
    OSStatus s = SecKeychainAttributeInfoForItemID((SecKeychainRef)CFA(c, 0), A(c, 1), &info);
    if (s == errSecSuccess) gw32(A(c, 2), info_out(info));
    if (info) SecKeychainFreeAttributeInfo(info);
    R32(c, (uint32_t)s);
}

BRIDGE(b_SecKeychainFreeAttributeInfo)
{
    if (sec_untrack(A(c, 0), SEC_KC_INFO, NULL)) gfree(A(c, 0));
    R32(c, errSecSuccess);
}

BRIDGE(b_SecKeychainItemModifyAttributesAndData)
{
    struct attr_list list;
    if (!list_in(A(c, 1), &list)) {
        R32(c, (uint32_t)errSecParam);
        return;
    }
    headless_quiet();
    OSStatus s = SecKeychainItemModifyAttributesAndData((SecKeychainItemRef)CFA(c, 0), list_ptr(&list), A(c, 2), AP(c, 3));
    list_done(&list);
    R32(c, (uint32_t)s);
}

BRIDGE(b_SecKeychainItemModifyContent)
{
    struct attr_list list;
    if (!list_in(A(c, 1), &list)) {
        R32(c, (uint32_t)errSecParam);
        return;
    }
    headless_quiet();
    OSStatus s = SecKeychainItemModifyContent((SecKeychainItemRef)CFA(c, 0), list_ptr(&list), A(c, 2), AP(c, 3));
    list_done(&list);
    R32(c, (uint32_t)s);
}

BRIDGE(b_SecKeychainItemCreateFromContent)
{
    struct attr_list list;
    if (!list_in(A(c, 1), &list)) {
        R32(c, (uint32_t)errSecParam);
        return;
    }
    headless_quiet();
    SecKeychainItemRef item = NULL;
    OSStatus s = SecKeychainItemCreateFromContent(A(c, 0), list_ptr(&list), A(c, 2), AP(c, 3), (SecKeychainRef)CFA(c, 4),
                                                  (SecAccessRef)CFA(c, 5), A(c, 6) ? &item : NULL);
    if (s == errSecSuccess && A(c, 6)) gw32(A(c, 6), cf_give(item));
    else if (item) CFRelease(item);
    list_done(&list);
    R32(c, (uint32_t)s);
}

BRIDGE(b_SecKeychainSearchCreateFromAttributes)
{
    struct attr_list list;
    if (!list_in(A(c, 2), &list)) {
        R32(c, (uint32_t)errSecParam);
        return;
    }
    SecKeychainSearchRef search = NULL;
    OSStatus s = SecKeychainSearchCreateFromAttributes(CFA(c, 0), A(c, 1), list_ptr(&list), A(c, 3) ? &search : NULL);
    if (s == errSecSuccess && A(c, 3)) gw32(A(c, 3), cf_give(search));
    else if (search) CFRelease(search);
    list_done(&list);
    R32(c, (uint32_t)s);
}

BRIDGE(b_SecKeychainCreate)
{
    if (A(c, 3) & 0xff && !interaction_allowed()) {
        R32(c, (uint32_t)errSecInteractionNotAllowed);
        return;
    }
    SecKeychainRef keychain = NULL;
    OSStatus s = SecKeychainCreate(AS(c, 0), A(c, 1), AP(c, 2), (Boolean)(A(c, 3) & 0xff), (SecAccessRef)CFA(c, 4),
                                   A(c, 5) ? &keychain : NULL);
    if (s == errSecSuccess && A(c, 5)) gw32(A(c, 5), cf_give(keychain));
    else if (keychain) CFRelease(keychain);
    R32(c, (uint32_t)s);
}

BRIDGE(b_SecKeychainUnlock)
{
    Boolean use_password = (Boolean)(A(c, 3) & 0xff);
    if (!use_password && !interaction_allowed()) {
        R32(c, (uint32_t)errSecInteractionNotAllowed);
        return;
    }
    R32(c, (uint32_t)SecKeychainUnlock((SecKeychainRef)CFA(c, 0), A(c, 1), AP(c, 2), use_password));
}

BRIDGE(b_SecKeychainSetUserInteractionAllowed)
{
    guest_interaction = (Boolean)(A(c, 0) & 0xff);
    R32(c, (uint32_t)SecKeychainSetUserInteractionAllowed(s32_headless() ? false : guest_interaction));
}

BRIDGE(b_SecKeychainGetUserInteractionAllowed)
{
    if (!A(c, 0)) {
        R32(c, (uint32_t)errSecParam);
        return;
    }
    Boolean state = false;
    OSStatus s = SecKeychainGetUserInteractionAllowed(&state);
    if (s32_headless()) state = guest_interaction;
    if (s == errSecSuccess) gw8(A(c, 0), state);
    R32(c, (uint32_t)s);
}

static int params_in(uint32_t g, SecKeyImportExportParameters *p)
{
    memset(p, 0, sizeof(*p));
    if (!g) return 0;
    p->version = gr32(g);
    p->flags = gr32(g + 4);
    p->passphrase = s32_cf_from_guest(gr32(g + 8));
    p->alertTitle = s32_cf_from_guest(gr32(g + 12));
    p->alertPrompt = s32_cf_from_guest(gr32(g + 16));
    p->accessRef = (SecAccessRef)s32_cf_from_guest(gr32(g + 20));
    p->keyUsage = gr32(g + 24);
    p->keyAttributes = gr32(g + 28);
    return 1;
}

BRIDGE(b_SecKeychainItemExport)
{
    SecKeyImportExportParameters params;
    int have = params_in(A(c, 3), &params);
    if (have && (params.flags & kSecKeySecurePassphrase) && !interaction_allowed()) {
        R32(c, (uint32_t)errSecInteractionNotAllowed);
        return;
    }
    CFDataRef exported = NULL;
    OSStatus s = SecKeychainItemExport(CFA(c, 0), A(c, 1), A(c, 2), have ? &params : NULL, A(c, 4) ? &exported : NULL);
    if (s == errSecSuccess && A(c, 4)) gw32(A(c, 4), cf_give(exported));
    else if (exported) CFRelease(exported);
    R32(c, (uint32_t)s);
}

BRIDGE(b_SecKeychainItemImport)
{
    SecKeyImportExportParameters params;
    int have = params_in(A(c, 5), &params);
    if (have && (params.flags & kSecKeySecurePassphrase) && !interaction_allowed()) {
        R32(c, (uint32_t)errSecInteractionNotAllowed);
        return;
    }
    headless_quiet();
    CFArrayRef items = NULL;
    OSStatus s = SecKeychainItemImport(CFA(c, 0), CFA(c, 1), AP(c, 2), AP(c, 3), A(c, 4), have ? &params : NULL,
                                       (SecKeychainRef)CFA(c, 6), A(c, 7) ? &items : NULL);
    if (s == errSecSuccess && A(c, 7)) gw32(A(c, 7), cf_give(items));
    else if (items) CFRelease(items);
    R32(c, (uint32_t)s);
}

/* the parameters of these name the uses of a key with an array instead of a mask */
static int item_params_in(uint32_t g, SecItemImportExportKeyParameters *p)
{
    SecKeyImportExportParameters old;
    memset(p, 0, sizeof(*p));
    if (!params_in(g, &old)) return 0;
    p->version = old.version;
    p->flags = old.flags;
    p->passphrase = old.passphrase;
    p->alertTitle = old.alertTitle;
    p->alertPrompt = old.alertPrompt;
    p->accessRef = old.accessRef;
    p->keyUsage = (CFArrayRef)s32_cf_from_guest(old.keyUsage);
    p->keyAttributes = (CFArrayRef)s32_cf_from_guest(old.keyAttributes);
    return 1;
}

BRIDGE(b_SecItemExport)
{
    SecItemImportExportKeyParameters params;
    const int have = item_params_in(A(c, 3), &params);
    CFDataRef exported = NULL;
    OSStatus s = errSecInteractionNotAllowed;
    if (!have || !(params.flags & kSecKeySecurePassphrase) || interaction_allowed())
        s = SecItemExport(CFA(c, 0), A(c, 1), A(c, 2), have ? &params : NULL, A(c, 4) ? &exported : NULL);
    if (s == errSecSuccess && A(c, 4)) gw32(A(c, 4), cf_give(exported));
    else if (exported) CFRelease(exported);
    R32(c, (uint32_t)s);
}

BRIDGE(b_SecItemImport)
{
    SecItemImportExportKeyParameters params;
    const int have = item_params_in(A(c, 5), &params);
    CFArrayRef items = NULL;
    OSStatus s = errSecInteractionNotAllowed;
    if (!have || !(params.flags & kSecKeySecurePassphrase) || interaction_allowed()) {
        headless_quiet();
        s = SecItemImport(CFA(c, 0), CFA(c, 1), AP(c, 2), AP(c, 3), A(c, 4), have ? &params : NULL, (SecKeychainRef)CFA(c, 6), A(c, 7) ? &items : NULL);
    }
    if (s == errSecSuccess && A(c, 7)) gw32(A(c, 7), cf_give(items));
    else if (items) CFRelease(items);
    R32(c, (uint32_t)s);
}

BRIDGE(b_SecKeychainSetDomainDefault)
{
    if ((SecPreferencesDomain)A(c, 0) != kSecPreferencesDomainUser) {
        R32(c, (uint32_t)errSecWrPerm);
        return;
    }
    R32(c, (uint32_t)SecKeychainSetDomainDefault(kSecPreferencesDomainUser, (SecKeychainRef)CFA(c, 1)));
}

BRIDGE(b_SecKeychainSetDomainSearchList)
{
    if ((SecPreferencesDomain)A(c, 0) != kSecPreferencesDomainUser) {
        R32(c, (uint32_t)errSecWrPerm);
        return;
    }
    R32(c, (uint32_t)SecKeychainSetDomainSearchList(kSecPreferencesDomainUser, CFA(c, 1)));
}

struct kc_callback {
    uint32_t guest;
    void *code;
    struct kc_callback *next;
};

static struct kc_callback *callbacks;
static pthread_mutex_t callback_lock = PTHREAD_MUTEX_INITIALIZER;
static ffi_cif callback_cif;
static ffi_type *callback_args[3] = {&ffi_type_uint32, &ffi_type_pointer, &ffi_type_pointer};

static void callback_entry(ffi_cif *cif, void *ret, void **args, void *data)
{
    const struct kc_callback *k = data;
    const SecKeychainCallbackInfo *info = *(SecKeychainCallbackInfo **)args[1];
    uint32_t g = info ? gcalloc(1, 16) : 0;
    if (g) {
        gw32(g, info->version);
        gw32(g + 4, s32_cf_to_guest(info->item));
        gw32(g + 8, s32_cf_to_guest(info->keychain));
        gw32(g + 12, (uint32_t)info->pid);
    }
    uint32_t words[3] = {*(uint32_t *)args[0], g, (uint32_t)(uintptr_t) * (void **)args[2]};
    uint32_t r = (uint32_t)cpu_call(k->guest, words, 3);
    if (g) gfree(g);
    *(ffi_sarg *)ret = (int32_t)r;
    (void)cif;
}

static void *callback_code(uint32_t guest, int create)
{
    pthread_mutex_lock(&callback_lock);
    struct kc_callback *k = callbacks;
    while (k && k->guest != guest) k = k->next;
    if (!k && create) {
        static int prepared;
        if (!prepared)
            prepared = ffi_prep_cif(&callback_cif, FFI_DEFAULT_ABI, 3, &ffi_type_sint32, callback_args) == FFI_OK ? 1 : -1;
        void *code = NULL;
        ffi_closure *closure = prepared > 0 ? ffi_closure_alloc(sizeof(ffi_closure), &code) : NULL;
        k = closure ? calloc(1, sizeof(*k)) : NULL;
        if (k && ffi_prep_closure_loc(closure, &callback_cif, callback_entry, k, code) == FFI_OK) {
            k->guest = guest;
            k->code = code;
            k->next = callbacks;
            callbacks = k;
        } else {
            s32_warn("security: cannot make a keychain callback for guest function 0x%08x", guest);
            if (closure) ffi_closure_free(closure);
            free(k);
            k = NULL;
        }
    }
    pthread_mutex_unlock(&callback_lock);
    return k ? k->code : NULL;
}

BRIDGE(b_SecKeychainAddCallback)
{
    void *code = A(c, 0) ? callback_code(A(c, 0), 1) : NULL;
    if (A(c, 0) && !code) {
        R32(c, (uint32_t)errSecInvalidCallback);
        return;
    }
    R32(c, (uint32_t)SecKeychainAddCallback(code, A(c, 1), (void *)(uintptr_t)A(c, 2)));
}

BRIDGE(b_SecKeychainRemoveCallback)
{
    void *code = A(c, 0) ? callback_code(A(c, 0), 0) : NULL;
    if (!code) {
        R32(c, (uint32_t)errSecInvalidCallback);
        return;
    }
    R32(c, (uint32_t)SecKeychainRemoveCallback(code));
}

/* A newer root certificate of Apple's, "Apple Root CA - G2", when a program searches for "Apple Root CA". */
static int is_newer_root(CFTypeRef item, CFStringRef wanted)
{
    CFStringRef name = NULL;
    if (CFGetTypeID(item) != SecCertificateGetTypeID() || SecCertificateCopyCommonName((SecCertificateRef)item, &name) || !name) return 0;
    CFIndex length = CFStringGetLength(wanted);
    int newer = CFStringHasPrefix(name, wanted) && CFStringFindWithOptions(name, CFSTR(" - G"), CFRangeMake(length, CFStringGetLength(name) - length), kCFCompareAnchored, NULL);
    CFRelease(name);
    return newer;
}

/* Programs from before 2014 search for the one certificate whose subject has "Apple Root CA" in it, and take the first or the
   last they get. Today there are three, in no useful order. */
static OSStatus copy_matching(CFDictionaryRef query, CFTypeRef *out)
{
    CFTypeRef wanted = query ? CFDictionaryGetValue(query, kSecMatchSubjectContains) : NULL;
    OSStatus s = SecItemCopyMatching(query, out);
    if (s != errSecSuccess || !out || !*out || !wanted || !CFEqual(wanted, CFSTR("Apple Root CA"))) return s;
    int several = CFGetTypeID(*out) == CFArrayGetTypeID();
    if (!several && !is_newer_root(*out, wanted)) return s;
    CFTypeRef found = several ? CFRetain(*out) : NULL;
    if (!several) {
        CFMutableDictionaryRef all = CFDictionaryCreateMutableCopy(NULL, 0, query);
        CFDictionarySetValue(all, kSecMatchLimit, kSecMatchLimitAll);
        if (SecItemCopyMatching(all, &found) != errSecSuccess) found = NULL;
        CFRelease(all);
        if (!found) return s;
    }
    CFMutableArrayRef kept = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    for (CFIndex k = 0; k < CFArrayGetCount(found); ++k) {
        CFTypeRef item = CFArrayGetValueAtIndex(found, k);
        if (!is_newer_root(item, wanted)) CFArrayAppendValue(kept, item);
    }
    CFRelease(found);
    if (CFArrayGetCount(kept)) {
        CFRelease(*out);
        *out = several ? CFRetain(kept) : CFRetain(CFArrayGetValueAtIndex(kept, 0));
    }
    CFRelease(kept);
    return s;
}

BRIDGE(b_SecItemCopyMatching)
{
    CFTypeRef found = NULL;
    OSStatus s = copy_matching(CFA(c, 0), A(c, 1) ? &found : NULL);
    if (A(c, 1)) gw32(A(c, 1), found ? cf_give(found) : 0);
    R32(c, (uint32_t)s);
}

static const struct bridge_def defs[] = {
    BFN("_SecKeychainFindGenericPassword", b_SecKeychainFindGenericPassword),
    BFN("_SecKeychainFindInternetPassword", b_SecKeychainFindInternetPassword),
    BFN("_SecKeychainItemCopyContent", b_SecKeychainItemCopyContent),
    BFN("_SecKeychainItemFreeContent", b_SecKeychainItemFreeContent),
    BFN("_SecKeychainItemCopyAttributesAndData", b_SecKeychainItemCopyAttributesAndData),
    BFN("_SecKeychainItemFreeAttributesAndData", b_SecKeychainItemFreeAttributesAndData),
    BFN("_SecKeychainAttributeInfoForItemID", b_SecKeychainAttributeInfoForItemID),
    BFN("_SecKeychainFreeAttributeInfo", b_SecKeychainFreeAttributeInfo),
    BFN("_SecKeychainItemModifyAttributesAndData", b_SecKeychainItemModifyAttributesAndData),
    BFN("_SecKeychainItemModifyContent", b_SecKeychainItemModifyContent),
    BFN("_SecKeychainItemCreateFromContent", b_SecKeychainItemCreateFromContent),
    BFN("_SecKeychainSearchCreateFromAttributes", b_SecKeychainSearchCreateFromAttributes),
    BFN("_SecKeychainCreate", b_SecKeychainCreate),
    BFN("_SecKeychainUnlock", b_SecKeychainUnlock),
    BFN("_SecKeychainSetUserInteractionAllowed", b_SecKeychainSetUserInteractionAllowed),
    BFN("_SecKeychainGetUserInteractionAllowed", b_SecKeychainGetUserInteractionAllowed),
    BFN("_SecKeychainItemExport", b_SecKeychainItemExport),
    BFN("_SecKeychainItemImport", b_SecKeychainItemImport),
    BFN("_SecItemExport", b_SecItemExport),
    BFN("_SecItemImport", b_SecItemImport),
    BFN("_SecItemCopyMatching", b_SecItemCopyMatching),
    BFN("_SecKeychainSetDomainDefault", b_SecKeychainSetDomainDefault),
    BFN("_SecKeychainSetDomainSearchList", b_SecKeychainSetDomainSearchList),
    BFN("_SecKeychainAddCallback", b_SecKeychainAddCallback),
    BFN("_SecKeychainRemoveCallback", b_SecKeychainRemoveCallback),
};

void sec_keychain_register(void) { bridge_register(defs, sizeof(defs) / sizeof(defs[0])); }
