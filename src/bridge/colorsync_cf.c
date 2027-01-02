#include <ColorSync/ColorSync.h>

#include "bridge.h"
#include "cf.h"
#include "cgdisplay.h"
#include "../cpu/cpu.h"

#include <pthread.h>
#include <stdlib.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

static int is_type(CFTypeRef o, CFTypeID type) { return o && CFGetTypeID(o) == type; }

static int is_dict(CFTypeRef o) { return is_type(o, CFDictionaryGetTypeID()); }

static CFTypeRef any(struct gcall *c, unsigned i) { return A(c, i) ? s32_cf_from_guest(A(c, i)) : NULL; }

static CFTypeRef typed(struct gcall *c, unsigned i, CFTypeID type)
{
    CFTypeRef o = any(c, i);
    return is_type(o, type) ? o : NULL;
}

#define PROFILE(i) ((ColorSyncProfileRef)typed(c, i, ColorSyncProfileGetTypeID()))
#define MUTABLE(i) ((ColorSyncMutableProfileRef)typed(c, i, ColorSyncProfileGetTypeID()))
#define TRANSFORM(i) ((ColorSyncTransformRef)typed(c, i, ColorSyncTransformGetTypeID()))
#define CMM(i) ((ColorSyncCMMRef)typed(c, i, ColorSyncCMMGetTypeID()))
#define STRING(i) ((CFStringRef)typed(c, i, CFStringGetTypeID()))
#define DATA(i) ((CFDataRef)typed(c, i, CFDataGetTypeID()))
#define DICT(i) ((CFDictionaryRef)typed(c, i, CFDictionaryGetTypeID()))
#define ARRAY(i) ((CFArrayRef)typed(c, i, CFArrayGetTypeID()))
#define UUID(i) ((CFUUIDRef)typed(c, i, CFUUIDGetTypeID()))

static void put_error(uint32_t at, CFErrorRef e)
{
    if (at) gw32(at, e ? cf_give(e) : 0);
    else if (e) CFRelease(e);
}

#define ERR(i) (A(c, i) ? &err : NULL)

BRIDGE(b_ColorSyncProfileGetTypeID) { R32(c, (uint32_t)ColorSyncProfileGetTypeID()); }
BRIDGE(b_ColorSyncTransformGetTypeID) { R32(c, (uint32_t)ColorSyncTransformGetTypeID()); }
BRIDGE(b_ColorSyncCMMGetTypeID) { R32(c, (uint32_t)ColorSyncCMMGetTypeID()); }

BRIDGE(b_ColorSyncProfileCreate)
{
    CFDataRef d = DATA(0);
    CFErrorRef err = NULL;
    ColorSyncProfileRef p = d ? ColorSyncProfileCreate(d, ERR(1)) : NULL;
    put_error(A(c, 1), err);
    R32(c, cf_give(p));
}

BRIDGE(b_ColorSyncProfileCreateWithURL)
{
    CFURLRef u = (CFURLRef)typed(c, 0, CFURLGetTypeID());
    CFErrorRef err = NULL;
    ColorSyncProfileRef p = u ? ColorSyncProfileCreateWithURL(u, ERR(1)) : NULL;
    put_error(A(c, 1), err);
    R32(c, cf_give(p));
}

BRIDGE(b_ColorSyncProfileCreateWithName)
{
    CFStringRef n = STRING(0);
    R32(c, n ? cf_give(ColorSyncProfileCreateWithName(n)) : 0);
}

BRIDGE(b_ColorSyncProfileCreateWithDisplayID) { R32(c, cf_give(ColorSyncProfileCreateWithDisplayID(s32_host_display(A(c, 0))))); }

BRIDGE(b_ColorSyncProfileCreateMutable) { R32(c, cf_give(ColorSyncProfileCreateMutable())); }

BRIDGE(b_ColorSyncProfileCreateMutableCopy)
{
    ColorSyncProfileRef p = PROFILE(0);
    R32(c, p ? cf_give(ColorSyncProfileCreateMutableCopy(p)) : 0);
}

BRIDGE(b_ColorSyncProfileCreateLink)
{
    CFArrayRef info = ARRAY(0);
    CFDictionaryRef options = DICT(1);
    R32(c, info ? cf_give(ColorSyncProfileCreateLink(info, options)) : 0);
}

BRIDGE(b_ColorSyncProfileVerify)
{
    ColorSyncProfileRef p = PROFILE(0);
    CFErrorRef errors = NULL, warnings = NULL;
    bool ok = p && ColorSyncProfileVerify(p, A(c, 1) ? &errors : NULL, A(c, 2) ? &warnings : NULL);
    put_error(A(c, 1), errors);
    put_error(A(c, 2), warnings);
    R32(c, ok);
}

BRIDGE(b_ColorSyncProfileEstimateGamma)
{
    ColorSyncProfileRef p = PROFILE(0);
    CFErrorRef err = NULL;
    float g = p ? ColorSyncProfileEstimateGamma(p, ERR(1)) : 0;
    put_error(A(c, 1), err);
    RD(c, g);
}

BRIDGE(b_ColorSyncProfileEstimateGammaWithDisplayID)
{
    CFErrorRef err = NULL;
    float g = ColorSyncProfileEstimateGammaWithDisplayID((int32_t)s32_host_display(A(c, 0)), ERR(1));
    put_error(A(c, 1), err);
    RD(c, g);
}

BRIDGE(b_ColorSyncProfileGetMD5)
{
    uint32_t out = A(c, 0);
    CFTypeRef o = any(c, 1);
    ColorSyncMD5 md5;
    memset(&md5, 0, sizeof(md5));
    if (is_type(o, ColorSyncProfileGetTypeID())) md5 = ColorSyncProfileGetMD5((ColorSyncProfileRef)o);
    if (out) memcpy(g2h(out), &md5, sizeof(md5));
    c->pop = 4;
    R32(c, out);
}

BRIDGE(b_ColorSyncProfileCopyData)
{
    ColorSyncProfileRef p = PROFILE(0);
    CFErrorRef err = NULL;
    CFDataRef d = p ? ColorSyncProfileCopyData(p, ERR(1)) : NULL;
    put_error(A(c, 1), err);
    R32(c, cf_give(d));
}

BRIDGE(b_ColorSyncProfileGetURL)
{
    ColorSyncProfileRef p = PROFILE(0);
    CFErrorRef err = NULL;
    CFURLRef u = p ? ColorSyncProfileGetURL(p, ERR(1)) : NULL;
    put_error(A(c, 1), err);
    R32(c, s32_cf_to_guest(u));
}

BRIDGE(b_ColorSyncProfileCopyHeader)
{
    ColorSyncProfileRef p = PROFILE(0);
    R32(c, p ? cf_give(ColorSyncProfileCopyHeader(p)) : 0);
}

BRIDGE(b_ColorSyncProfileSetHeader)
{
    ColorSyncMutableProfileRef p = MUTABLE(0);
    CFDataRef h = DATA(1);
    if (p && h) ColorSyncProfileSetHeader(p, h);
}

BRIDGE(b_ColorSyncProfileCopyDescriptionString)
{
    ColorSyncProfileRef p = PROFILE(0);
    R32(c, p ? cf_give(ColorSyncProfileCopyDescriptionString(p)) : 0);
}

BRIDGE(b_ColorSyncProfileCopyTagSignatures)
{
    ColorSyncProfileRef p = PROFILE(0);
    R32(c, p ? cf_give(ColorSyncProfileCopyTagSignatures(p)) : 0);
}

BRIDGE(b_ColorSyncProfileContainsTag)
{
    ColorSyncProfileRef p = PROFILE(0);
    CFStringRef s = STRING(1);
    R32(c, p && s && ColorSyncProfileContainsTag(p, s));
}

BRIDGE(b_ColorSyncProfileCopyTag)
{
    ColorSyncProfileRef p = PROFILE(0);
    CFStringRef s = STRING(1);
    R32(c, p && s ? cf_give(ColorSyncProfileCopyTag(p, s)) : 0);
}

BRIDGE(b_ColorSyncProfileSetTag)
{
    ColorSyncMutableProfileRef p = MUTABLE(0);
    CFStringRef s = STRING(1);
    CFDataRef d = DATA(2);
    if (p && s && d) ColorSyncProfileSetTag(p, s, d);
}

BRIDGE(b_ColorSyncProfileRemoveTag)
{
    ColorSyncMutableProfileRef p = MUTABLE(0);
    CFStringRef s = STRING(1);
    if (p && s) ColorSyncProfileRemoveTag(p, s);
}

struct iteration {
    uint32_t callback, info;
};

static bool profile_each(CFDictionaryRef info, void *user)
{
    struct iteration *it = user;
    uint32_t args[2] = {s32_cf_to_guest(info), it->info};
    return (cpu_call(it->callback, args, 2) & 0xff) != 0;
}

static bool cmm_each(ColorSyncCMMRef cmm, void *user)
{
    struct iteration *it = user;
    uint32_t args[2] = {s32_cf_to_guest(cmm), it->info};
    return (cpu_call(it->callback, args, 2) & 0xff) != 0;
}

BRIDGE(b_ColorSyncIterateInstalledProfiles)
{
    struct iteration it = {A(c, 0), A(c, 2)};
    uint32_t seed = A(c, 1) ? gr32(A(c, 1)) : 0;
    CFErrorRef err = NULL;
    ColorSyncIterateInstalledProfiles(it.callback ? profile_each : NULL, A(c, 1) ? &seed : NULL, &it, ERR(3));
    if (A(c, 1)) gw32(A(c, 1), seed);
    put_error(A(c, 3), err);
}

BRIDGE(b_ColorSyncIterateInstalledCMMs)
{
    struct iteration it = {A(c, 0), A(c, 1)};
    if (it.callback) ColorSyncIterateInstalledCMMs(cmm_each, &it);
}

BRIDGE(b_ColorSyncCMMCreate)
{
    CFBundleRef b = (CFBundleRef)typed(c, 0, CFBundleGetTypeID());
    R32(c, b ? cf_give(ColorSyncCMMCreate(b)) : 0);
}

BRIDGE(b_ColorSyncCMMGetBundle)
{
    ColorSyncCMMRef m = CMM(0);
    R32(c, m ? s32_cf_to_guest(ColorSyncCMMGetBundle(m)) : 0);
}

BRIDGE(b_ColorSyncCMMCopyLocalizedName)
{
    ColorSyncCMMRef m = CMM(0);
    R32(c, m ? cf_give(ColorSyncCMMCopyLocalizedName(m)) : 0);
}

BRIDGE(b_ColorSyncCMMCopyCMMIdentifier)
{
    ColorSyncCMMRef m = CMM(0);
    R32(c, m ? cf_give(ColorSyncCMMCopyCMMIdentifier(m)) : 0);
}

struct device {
    CFStringRef cls;
    CFUUIDRef id;
    CFDictionaryRef info;
    CFMutableDictionaryRef custom;
    int own;
    struct device *next;
};

static struct device *devices;
static pthread_mutex_t device_lock = PTHREAD_MUTEX_INITIALIZER;

static struct device *device_find(CFStringRef cls, CFUUIDRef id, int create)
{
    for (struct device *d = devices; d; d = d->next)
        if (CFEqual(d->cls, cls) && CFEqual(d->id, id)) return d;
    if (!create) return NULL;
    struct device *d = calloc(1, sizeof(*d));
    d->cls = CFRetain(cls);
    d->id = CFRetain(id);
    d->custom = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    d->next = devices;
    devices = d;
    return d;
}

static void device_notify(CFStringRef name)
{
    CFNotificationCenterPostNotification(CFNotificationCenterGetLocalCenter(), name, NULL, NULL, true);
}

static CFTypeRef localized(CFDictionaryRef names)
{
    if (!is_dict(names)) return NULL;
    CFArrayRef langs = CFLocaleCopyPreferredLanguages();
    CFTypeRef v = NULL;
    for (CFIndex k = 0; langs && !v && k < CFArrayGetCount(langs); ++k) {
        CFStringRef id = CFLocaleCreateCanonicalLocaleIdentifierFromString(NULL, CFArrayGetValueAtIndex(langs, k));
        if (id) {
            v = CFDictionaryGetValue(names, id);
            CFRelease(id);
        }
    }
    if (langs) CFRelease(langs);
    return v ? v : CFDictionaryGetValue(names, CFSTR("en_US"));
}

static CFStringRef default_profile_id(CFDictionaryRef factory)
{
    CFTypeRef id = CFDictionaryGetValue(factory, kColorSyncDeviceDefaultProfileID);
    if (is_type(id, CFStringGetTypeID())) return id;
    CFIndex n = CFDictionaryGetCount(factory);
    const void **keys = calloc((size_t)(n ? n : 1), sizeof(void *));
    CFDictionaryGetKeysAndValues(factory, keys, NULL);
    CFStringRef only = NULL;
    for (CFIndex k = 0; k < n; ++k)
        if (!CFEqual(keys[k], kColorSyncDeviceDefaultProfileID)) only = only ? (CFStringRef)kCFNull : keys[k];
    free(keys);
    return only == (CFStringRef)kCFNull ? NULL : only;
}

static int valid_info(CFDictionaryRef info)
{
    if (!is_dict(info)) return 0;
    CFDictionaryRef names = CFDictionaryGetValue(info, kColorSyncDeviceDescriptions);
    CFDictionaryRef factory = CFDictionaryGetValue(info, kColorSyncFactoryProfiles);
    if (!is_dict(names) || !CFDictionaryGetValue(names, CFSTR("en_US")) || !is_dict(factory)) return 0;
    CFIndex n = CFDictionaryGetCount(factory);
    const void **keys = calloc((size_t)(n ? n : 1), sizeof(void *));
    const void **values = calloc((size_t)(n ? n : 1), sizeof(void *));
    CFDictionaryGetKeysAndValues(factory, keys, values);
    int ok = 1;
    for (CFIndex k = 0; ok && k < n; ++k) {
        if (CFEqual(keys[k], kColorSyncDeviceDefaultProfileID)) ok = is_type(values[k], CFStringGetTypeID()) &&
                                                                    is_dict(CFDictionaryGetValue(factory, values[k]));
        else ok = is_type(keys[k], CFStringGetTypeID()) && is_dict(values[k]);
    }
    free(keys);
    free(values);
    return ok;
}

static CFDictionaryRef host_info(CFStringRef cls, CFUUIDRef id) { return ColorSyncDeviceCopyDeviceInfo(cls, id); }

static CFDictionaryRef own_info(const struct device *d)
{
    CFMutableDictionaryRef out =
        CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(out, kColorSyncDeviceClass, d->cls);
    CFDictionarySetValue(out, kColorSyncDeviceID, d->id);
    CFTypeRef name = localized(CFDictionaryGetValue(d->info, kColorSyncDeviceDescriptions));
    if (name) CFDictionarySetValue(out, kColorSyncDeviceDescription, name);
    CFDictionaryRef factory = CFDictionaryGetValue(d->info, kColorSyncFactoryProfiles);
    CFMutableDictionaryRef profiles =
        CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFIndex n = CFDictionaryGetCount(factory);
    const void **keys = calloc((size_t)(n ? n : 1), sizeof(void *));
    const void **values = calloc((size_t)(n ? n : 1), sizeof(void *));
    CFDictionaryGetKeysAndValues(factory, keys, values);
    for (CFIndex k = 0; k < n; ++k) {
        if (CFEqual(keys[k], kColorSyncDeviceDefaultProfileID)) continue;
        CFMutableDictionaryRef p =
            CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        CFTypeRef url = CFDictionaryGetValue(values[k], kColorSyncDeviceProfileURL);
        CFDictionarySetValue(p, kColorSyncDeviceProfileURL, is_type(url, CFURLGetTypeID()) ? url : kCFNull);
        CFTypeRef mode = localized(CFDictionaryGetValue(values[k], kColorSyncDeviceModeDescriptions));
        if (mode) CFDictionarySetValue(p, kColorSyncDeviceModeDescription, mode);
        CFDictionarySetValue(profiles, keys[k], p);
        CFRelease(p);
    }
    free(keys);
    free(values);
    CFStringRef def = default_profile_id(factory);
    if (def) CFDictionarySetValue(profiles, kColorSyncDeviceDefaultProfileID, def);
    CFDictionarySetValue(out, kColorSyncFactoryProfiles, profiles);
    CFRelease(profiles);
    CFDictionarySetValue(out, kColorSyncCustomProfiles, d->custom);
    CFTypeRef user = CFDictionaryGetValue(d->info, kColorSyncDeviceUserScope);
    CFTypeRef host = CFDictionaryGetValue(d->info, kColorSyncDeviceHostScope);
    CFDictionarySetValue(out, kColorSyncDeviceUserScope, user ? user : kCFPreferencesCurrentUser);
    CFDictionarySetValue(out, kColorSyncDeviceHostScope, host ? host : kCFPreferencesCurrentHost);
    return out;
}

static CFDictionaryRef device_info(CFStringRef cls, CFUUIDRef id)
{
    struct device *d = device_find(cls, id, 0);
    if (d && d->own) return own_info(d);
    CFDictionaryRef h = host_info(cls, id);
    if (!h || !d || !CFDictionaryGetCount(d->custom)) return h;
    CFMutableDictionaryRef out = CFDictionaryCreateMutableCopy(NULL, 0, h);
    CFRelease(h);
    CFDictionaryRef old = CFDictionaryGetValue(out, kColorSyncCustomProfiles);
    CFMutableDictionaryRef custom = is_dict(old) ? CFDictionaryCreateMutableCopy(NULL, 0, old)
                                                 : CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks,
                                                                             &kCFTypeDictionaryValueCallBacks);
    CFIndex n = CFDictionaryGetCount(d->custom);
    const void **keys = calloc((size_t)(n ? n : 1), sizeof(void *));
    const void **values = calloc((size_t)(n ? n : 1), sizeof(void *));
    CFDictionaryGetKeysAndValues(d->custom, keys, values);
    for (CFIndex k = 0; k < n; ++k) CFDictionarySetValue(custom, keys[k], values[k]);
    free(keys);
    free(values);
    CFDictionarySetValue(out, kColorSyncCustomProfiles, custom);
    CFRelease(custom);
    return out;
}

BRIDGE(b_ColorSyncRegisterDevice)
{
    CFStringRef cls = STRING(0);
    CFUUIDRef id = UUID(1);
    CFDictionaryRef info = DICT(2);
    if (!cls || !id || !valid_info(info)) {
        R32(c, 0);
        return;
    }
    pthread_mutex_lock(&device_lock);
    struct device *d = device_find(cls, id, 1);
    if (d->info) CFRelease(d->info);
    d->info = CFDictionaryCreateCopy(NULL, info);
    d->own = 1;
    CFDictionaryRemoveAllValues(d->custom);
    pthread_mutex_unlock(&device_lock);
    device_notify(kColorSyncDeviceRegisteredNotification);
    R32(c, 1);
}

BRIDGE(b_ColorSyncUnregisterDevice)
{
    CFStringRef cls = STRING(0);
    CFUUIDRef id = UUID(1);
    pthread_mutex_lock(&device_lock);
    struct device **at = &devices;
    while (cls && id && *at && !((*at)->own && CFEqual((*at)->cls, cls) && CFEqual((*at)->id, id))) at = &(*at)->next;
    struct device *d = cls && id ? *at : NULL;
    if (d) *at = d->next;
    pthread_mutex_unlock(&device_lock);
    if (!d) {
        R32(c, 0);
        return;
    }
    CFRelease(d->cls);
    CFRelease(d->id);
    CFRelease(d->info);
    CFRelease(d->custom);
    free(d);
    device_notify(kColorSyncDeviceUnregisteredNotification);
    R32(c, 1);
}

BRIDGE(b_ColorSyncDeviceSetCustomProfiles)
{
    CFStringRef cls = STRING(0);
    CFUUIDRef id = UUID(1);
    CFDictionaryRef set = DICT(2);
    if (!cls || !id || !set) {
        R32(c, 0);
        return;
    }
    pthread_mutex_lock(&device_lock);
    CFDictionaryRef info = device_info(cls, id);
    CFDictionaryRef factory = info ? CFDictionaryGetValue(info, kColorSyncFactoryProfiles) : NULL;
    CFIndex n = CFDictionaryGetCount(set);
    const void **keys = calloc((size_t)(n ? n : 1), sizeof(void *));
    const void **values = calloc((size_t)(n ? n : 1), sizeof(void *));
    CFDictionaryGetKeysAndValues(set, keys, values);
    int ok = is_dict(factory);
    for (CFIndex k = 0; ok && k < n; ++k) {
        if (CFEqual(keys[k], kColorSyncProfileHostScope) || CFEqual(keys[k], kColorSyncProfileUserScope)) continue;
        ok = (CFEqual(keys[k], kColorSyncDeviceDefaultProfileID) || CFDictionaryGetValue(factory, keys[k])) &&
             (values[k] == kCFNull || is_type(values[k], CFURLGetTypeID()));
    }
    if (ok) {
        struct device *d = device_find(cls, id, 1);
        for (CFIndex k = 0; k < n; ++k) {
            if (CFEqual(keys[k], kColorSyncProfileHostScope) || CFEqual(keys[k], kColorSyncProfileUserScope)) continue;
            if (values[k] == kCFNull) CFDictionaryRemoveValue(d->custom, keys[k]);
            else CFDictionarySetValue(d->custom, keys[k], values[k]);
        }
    }
    free(keys);
    free(values);
    if (info) CFRelease(info);
    pthread_mutex_unlock(&device_lock);
    if (ok) device_notify(kColorSyncDeviceProfilesNotification);
    R32(c, ok);
}

BRIDGE(b_ColorSyncDeviceCopyDeviceInfo)
{
    CFStringRef cls = STRING(0);
    CFUUIDRef id = UUID(1);
    if (!cls || !id) {
        R32(c, 0);
        return;
    }
    pthread_mutex_lock(&device_lock);
    CFDictionaryRef info = device_info(cls, id);
    pthread_mutex_unlock(&device_lock);
    R32(c, cf_give(info));
}

static CFURLRef current_url(CFDictionaryRef info, CFStringRef profile)
{
    CFDictionaryRef custom = CFDictionaryGetValue(info, kColorSyncCustomProfiles);
    CFTypeRef u = is_dict(custom) ? CFDictionaryGetValue(custom, profile) : NULL;
    if (is_type(u, CFURLGetTypeID())) return u;
    CFDictionaryRef factory = CFDictionaryGetValue(info, kColorSyncFactoryProfiles);
    CFDictionaryRef p = is_dict(factory) ? CFDictionaryGetValue(factory, profile) : NULL;
    u = is_dict(p) ? CFDictionaryGetValue(p, kColorSyncDeviceProfileURL) : NULL;
    return is_type(u, CFURLGetTypeID()) ? u : NULL;
}

struct device_iteration {
    uint32_t callback, info;
    int stopped;
};

static int call_device(struct device_iteration *it, CFDictionaryRef d)
{
    uint32_t args[2] = {s32_cf_to_guest(d), it->info};
    int more = (cpu_call(it->callback, args, 2) & 0xff) != 0;
    if (!more) it->stopped = 1;
    return more;
}

static bool host_device_each(CFDictionaryRef d, void *user)
{
    struct device_iteration *it = user;
    CFStringRef cls = CFDictionaryGetValue(d, kColorSyncDeviceClass);
    CFUUIDRef id = CFDictionaryGetValue(d, kColorSyncDeviceID);
    CFStringRef profile = CFDictionaryGetValue(d, kColorSyncDeviceProfileID);
    struct device *own = cls && id ? device_find(cls, id, 0) : NULL;
    if (own && own->own) return true;
    CFTypeRef custom = own && profile ? CFDictionaryGetValue(own->custom, profile) : NULL;
    if (!custom) return call_device(it, d);
    CFMutableDictionaryRef copy = CFDictionaryCreateMutableCopy(NULL, 0, d);
    CFDictionarySetValue(copy, kColorSyncDeviceProfileIsCurrent, kCFBooleanFalse);
    int more = call_device(it, copy);
    if (more) {
        CFDictionarySetValue(copy, kColorSyncDeviceProfileURL, custom);
        CFDictionarySetValue(copy, kColorSyncDeviceProfileIsFactory, kCFBooleanFalse);
        CFDictionarySetValue(copy, kColorSyncDeviceProfileIsCurrent, kCFBooleanTrue);
        more = call_device(it, copy);
    }
    CFRelease(copy);
    return more;
}

BRIDGE(b_ColorSyncIterateDeviceProfiles)
{
    struct device_iteration it = {A(c, 0), A(c, 1), 0};
    if (!it.callback) return;
    ColorSyncIterateDeviceProfiles(host_device_each, &it);
    pthread_mutex_lock(&device_lock);
    for (struct device *d = devices; d && !it.stopped; d = d->next) {
        if (!d->own) continue;
        CFDictionaryRef info = own_info(d);
        CFDictionaryRef factory = CFDictionaryGetValue(info, kColorSyncFactoryProfiles);
        CFStringRef def = CFDictionaryGetValue(factory, kColorSyncDeviceDefaultProfileID);
        CFIndex n = CFDictionaryGetCount(factory);
        const void **keys = calloc((size_t)(n ? n : 1), sizeof(void *));
        const void **values = calloc((size_t)(n ? n : 1), sizeof(void *));
        CFDictionaryGetKeysAndValues(factory, keys, values);
        for (CFIndex k = 0; k < n && !it.stopped; ++k) {
            if (CFEqual(keys[k], kColorSyncDeviceDefaultProfileID)) continue;
            CFMutableDictionaryRef p =
                CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
            CFDictionarySetValue(p, kColorSyncDeviceClass, d->cls);
            CFDictionarySetValue(p, kColorSyncDeviceID, d->id);
            CFTypeRef name = CFDictionaryGetValue(info, kColorSyncDeviceDescription);
            if (name) CFDictionarySetValue(p, kColorSyncDeviceDescription, name);
            CFTypeRef mode = CFDictionaryGetValue(values[k], kColorSyncDeviceModeDescription);
            if (mode) CFDictionarySetValue(p, kColorSyncDeviceModeDescription, mode);
            CFDictionarySetValue(p, kColorSyncDeviceProfileID, keys[k]);
            CFTypeRef url = CFDictionaryGetValue(values[k], kColorSyncDeviceProfileURL);
            CFDictionarySetValue(p, kColorSyncDeviceProfileURL, url ? url : kCFNull);
            int is_default = def && CFEqual(def, keys[k]);
            CFTypeRef custom = CFDictionaryGetValue(d->custom, keys[k]);
            if (custom) CFRetain(custom);
            CFDictionarySetValue(p, kColorSyncDeviceProfileIsFactory, kCFBooleanTrue);
            CFDictionarySetValue(p, kColorSyncDeviceProfileIsDefault, is_default ? kCFBooleanTrue : kCFBooleanFalse);
            CFDictionarySetValue(p, kColorSyncDeviceProfileIsCurrent, custom ? kCFBooleanFalse : kCFBooleanTrue);
            pthread_mutex_unlock(&device_lock);
            if (call_device(&it, p) && custom) {
                CFDictionarySetValue(p, kColorSyncDeviceProfileURL, custom);
                CFDictionarySetValue(p, kColorSyncDeviceProfileIsFactory, kCFBooleanFalse);
                CFDictionarySetValue(p, kColorSyncDeviceProfileIsCurrent, kCFBooleanTrue);
                call_device(&it, p);
            }
            if (custom) CFRelease(custom);
            pthread_mutex_lock(&device_lock);
            CFRelease(p);
        }
        free(keys);
        free(values);
        CFRelease(info);
    }
    pthread_mutex_unlock(&device_lock);
}

BRIDGE(b_ColorSyncProfileCreateDeviceProfile)
{
    CFStringRef cls = STRING(0);
    CFUUIDRef id = UUID(1);
    CFTypeRef profile = any(c, 2);
    if (!cls || !id || !profile) {
        R32(c, 0);
        return;
    }
    pthread_mutex_lock(&device_lock);
    struct device *d = device_find(cls, id, 0);
    CFDictionaryRef info = d ? device_info(cls, id) : NULL;
    pthread_mutex_unlock(&device_lock);
    if (CFEqual(profile, kColorSyncDeviceDefaultProfileID) && info) {
        CFDictionaryRef factory = CFDictionaryGetValue(info, kColorSyncFactoryProfiles);
        CFTypeRef def = is_dict(factory) ? CFDictionaryGetValue(factory, kColorSyncDeviceDefaultProfileID) : NULL;
        if (def) profile = def;
    }
    CFURLRef url = info && is_type(profile, CFStringGetTypeID()) ? current_url(info, profile) : NULL;
    ColorSyncProfileRef p = url ? ColorSyncProfileCreateWithURL(url, NULL)
                          : d && d->own ? NULL
                                        : ColorSyncProfileCreateDeviceProfile(cls, id, profile);
    if (info) CFRelease(info);
    R32(c, cf_give(p));
}

BRIDGE(b_ColorSyncTransformCreate)
{
    CFArrayRef seq = ARRAY(0);
    R32(c, seq ? cf_give(ColorSyncTransformCreate(seq, DICT(1))) : 0);
}

BRIDGE(b_ColorSyncTransformCopyProperty)
{
    ColorSyncTransformRef t = TRANSFORM(0);
    CFTypeRef key = any(c, 1);
    R32(c, t && key ? cf_give(ColorSyncTransformCopyProperty(t, key, DICT(2))) : 0);
}

BRIDGE(b_ColorSyncTransformSetProperty)
{
    ColorSyncTransformRef t = TRANSFORM(0);
    CFTypeRef key = any(c, 1);
    if (t && key) ColorSyncTransformSetProperty(t, key, any(c, 2));
}

BRIDGE(b_ColorSyncTransformConvert)
{
    ColorSyncTransformRef t = TRANSFORM(0);
    if (!t || !A(c, 3) || !A(c, 7)) {
        R32(c, 0);
        return;
    }
    R32(c, ColorSyncTransformConvert(t, A(c, 1), A(c, 2), AP(c, 3), (ColorSyncDataDepth)A(c, 4), A(c, 5), A(c, 6),
                                     AP(c, 7), (ColorSyncDataDepth)A(c, 8), A(c, 9), A(c, 10), DICT(11)));
}

BRIDGE(b_CMCalibrateDisplay)
{
    uint32_t info = A(c, 0);
    if (!info) {
        R32(c, (uint32_t)-50);
        return;
    }
    gw8(info + 20, 0);
    R32(c, noErr);
}

static const struct bridge_def defs[] = {
    BFN("_ColorSyncProfileGetTypeID", b_ColorSyncProfileGetTypeID),
    BFN("_ColorSyncTransformGetTypeID", b_ColorSyncTransformGetTypeID),
    BFN("_ColorSyncCMMGetTypeID", b_ColorSyncCMMGetTypeID),
    BFN("_ColorSyncProfileCreate", b_ColorSyncProfileCreate),
    BFN("_ColorSyncProfileCreateWithURL", b_ColorSyncProfileCreateWithURL),
    BFN("_ColorSyncProfileCreateWithName", b_ColorSyncProfileCreateWithName),
    BFN("_ColorSyncProfileCreateWithDisplayID", b_ColorSyncProfileCreateWithDisplayID),
    BFN("_ColorSyncProfileCreateDeviceProfile", b_ColorSyncProfileCreateDeviceProfile),
    BFN("_ColorSyncProfileCreateMutable", b_ColorSyncProfileCreateMutable),
    BFN("_ColorSyncProfileCreateMutableCopy", b_ColorSyncProfileCreateMutableCopy),
    BFN("_ColorSyncProfileCreateLink", b_ColorSyncProfileCreateLink),
    BFN("_ColorSyncProfileVerify", b_ColorSyncProfileVerify),
    BFN("_ColorSyncProfileEstimateGamma", b_ColorSyncProfileEstimateGamma),
    BFN("_ColorSyncProfileEstimateGammaWithDisplayID", b_ColorSyncProfileEstimateGammaWithDisplayID),
    BFN("_ColorSyncProfileGetMD5", b_ColorSyncProfileGetMD5),
    BFN("_ColorSyncProfileCopyData", b_ColorSyncProfileCopyData),
    BFN("_ColorSyncProfileGetURL", b_ColorSyncProfileGetURL),
    BFN("_ColorSyncProfileCopyHeader", b_ColorSyncProfileCopyHeader),
    BFN("_ColorSyncProfileSetHeader", b_ColorSyncProfileSetHeader),
    BFN("_ColorSyncProfileCopyDescriptionString", b_ColorSyncProfileCopyDescriptionString),
    BFN("_ColorSyncProfileCopyTagSignatures", b_ColorSyncProfileCopyTagSignatures),
    BFN("_ColorSyncProfileContainsTag", b_ColorSyncProfileContainsTag),
    BFN("_ColorSyncProfileCopyTag", b_ColorSyncProfileCopyTag),
    BFN("_ColorSyncProfileSetTag", b_ColorSyncProfileSetTag),
    BFN("_ColorSyncProfileRemoveTag", b_ColorSyncProfileRemoveTag),
    BFN("_ColorSyncIterateInstalledProfiles", b_ColorSyncIterateInstalledProfiles),
    BFN("_ColorSyncIterateDeviceProfiles", b_ColorSyncIterateDeviceProfiles),
    BFN("_ColorSyncIterateInstalledCMMs", b_ColorSyncIterateInstalledCMMs),
    BFN("_ColorSyncCMMCreate", b_ColorSyncCMMCreate),
    BFN("_ColorSyncCMMGetBundle", b_ColorSyncCMMGetBundle),
    BFN("_ColorSyncCMMCopyLocalizedName", b_ColorSyncCMMCopyLocalizedName),
    BFN("_ColorSyncCMMCopyCMMIdentifier", b_ColorSyncCMMCopyCMMIdentifier),
    BFN("_ColorSyncRegisterDevice", b_ColorSyncRegisterDevice),
    BFN("_ColorSyncUnregisterDevice", b_ColorSyncUnregisterDevice),
    BFN("_ColorSyncDeviceSetCustomProfiles", b_ColorSyncDeviceSetCustomProfiles),
    BFN("_ColorSyncDeviceCopyDeviceInfo", b_ColorSyncDeviceCopyDeviceInfo),
    BFN("_ColorSyncTransformCreate", b_ColorSyncTransformCreate),
    BFN("_ColorSyncTransformCopyProperty", b_ColorSyncTransformCopyProperty),
    BFN("_ColorSyncTransformSetProperty", b_ColorSyncTransformSetProperty),
    BFN("_ColorSyncTransformConvert", b_ColorSyncTransformConvert),
    BFN("_CMCalibrateDisplay", b_CMCalibrateDisplay),
    BFN("_NewCalibrateEventUPP", bridge_upp_new),
    BFN("_NewCalibrateUPP", bridge_upp_new),
    BFN("_NewCanCalibrateUPP", bridge_upp_new),
    BFN("_DisposeCalibrateEventUPP", bridge_upp_dispose),
    BFN("_DisposeCalibrateUPP", bridge_upp_dispose),
    BFN("_DisposeCanCalibrateUPP", bridge_upp_dispose),
    BFN("_InvokeCalibrateEventUPP", bridge_upp_invoke1),
    BFN("_InvokeCalibrateUPP", bridge_upp_invoke1),
    BFN("_InvokeCanCalibrateUPP", bridge_upp_invoke2),
};

void colorsync_cf_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
