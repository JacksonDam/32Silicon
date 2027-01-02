#include "cf.h"
#include "directories.h"
#include "objc.h"
#include "../host.h"
#include "../log.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

struct domain {
    CFStringRef name;
    int any_user;
    int current_host;
    CFMutableDictionaryRef values;
    CFMutableDictionaryRef users; /* the user's settings, or an installer's; read only */
    int dirty;
    struct domain *next;
};

static pthread_mutex_t lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;
static struct domain *domains;
static CFMutableDictionaryRef suites;

static CFStringRef global_name(void)
{
    return CFSTR(".GlobalPreferences");
}

static CFStringRef application_name(CFStringRef application)
{
    if (!application || CFEqual(application, kCFPreferencesCurrentApplication)) return cf_current_application();
    if (CFEqual(application, kCFPreferencesAnyApplication)) return global_name();
    return application;
}

static int is_any_user(CFStringRef user)
{
    return user && CFEqual(user, kCFPreferencesAnyUser);
}

static int is_current_host(CFStringRef host)
{
    return host && !CFEqual(host, kCFPreferencesAnyHost);
}

static int preferences_directory(char *out, size_t size)
{
    const char *home = s32_home();
    if (!home || !*home) return 0;
    int n = snprintf(out, size, "%s/Library/Application Support/32Silicon/Preferences", home);
    return n > 0 && (size_t)n < size;
}

static void file_name(const struct domain *d, char *out, size_t size)
{
    char base[PATH_MAX];
    if (!preferences_directory(base, sizeof(base))) {
        out[0] = '\0';
        return;
    }
    char name[512];
    if (!CFStringGetFileSystemRepresentation(d->name, name, sizeof(name))) snprintf(name, sizeof(name), "unnamed");
    for (char *p = name; *p; ++p)
        if (*p == '/' || *p == ':') *p = '_';
    if (name[0] == '.' && (name[1] == '\0' || (name[1] == '.' && name[2] == '\0'))) snprintf(name, sizeof(name), "unnamed");
    snprintf(out, size, "%s%s%s/%s.plist", base, d->any_user ? "/AnyUser" : "", d->current_host ? "/ByHost" : "", name);
}

static void add_language(CFMutableArrayRef out, CFStringRef language)
{
    if (!CFArrayContainsValue(out, CFRangeMake(0, CFArrayGetCount(out)), language)) CFArrayAppendValue(out, language);
}

/* AppleLanguages as macOS wrote it before 10.12: de for German, zh-Hans for Chinese, and English always somewhere in the list. */
static CFArrayRef old_languages(CFArrayRef languages)
{
    static const char *const kept[] = {"zh-Hans", "zh-Hant", "pt-PT", "en-GB", "en-AU", "en-CA", "fr-CA"};
    CFMutableArrayRef out = CFArrayCreateMutable(kCFAllocatorSystemDefault, 0, &kCFTypeArrayCallBacks);
    for (CFIndex k = 0; k < CFArrayGetCount(languages); ++k) {
        char name[64];
        CFStringRef language = CFArrayGetValueAtIndex(languages, k);
        if (CFGetTypeID(language) != CFStringGetTypeID() || !CFStringGetCString(language, name, sizeof(name), kCFStringEncodingUTF8)) continue;
        size_t length = strcspn(name, "-_");
        for (size_t i = 0; i < sizeof(kept) / sizeof(kept[0]); ++i) {
            if (!strncmp(name, kept[i], strlen(kept[i]))) length = strlen(kept[i]);
        }
        name[length] = '\0';
        CFStringRef old = CFStringCreateWithCString(kCFAllocatorSystemDefault, name, kCFStringEncodingUTF8);
        add_language(out, old);
        CFRelease(old);
    }
    add_language(out, CFSTR("en"));
    return out;
}

static CFStringRef old_locale(CFStringRef locale)
{
    char name[128];
    if (!CFStringGetCString(locale, name, sizeof(name), kCFStringEncodingUTF8)) return CFRetain(locale);
    name[strcspn(name, "@")] = '\0';
    char *script = strchr(name, '-'), *region = strchr(name, '_');
    if (script && region && script < region) memmove(script, region, strlen(region) + 1);
    return CFStringCreateWithCString(kCFAllocatorSystemDefault, name, kCFStringEncodingUTF8);
}

static CFMutableDictionaryRef users_settings(void)
{
    static const char *const names[] = {"AppleLanguages", "AppleLocale", "AppleMeasurementUnits", "AppleMetricUnits", "AppleTemperatureUnit",
        "AppleICUForce24HourTime", "AppleICUForce12HourTime", "AppleICUDateFormatStrings", "AppleICUTimeFormatStrings", "AppleFirstWeekday",
        "AppleCollationOrder", "AppleAntiAliasingThreshold", "AppleKeyboardUIMode", "KeyRepeat", "InitialKeyRepeat",
        "com.apple.mouse.doubleClickThreshold", "com.apple.keyboard.fnState"};
    CFMutableDictionaryRef out = CFDictionaryCreateMutable(kCFAllocatorSystemDefault, 0, &kCFTypeDictionaryKeyCallBacks,
                                                           &kCFTypeDictionaryValueCallBacks);
    for (size_t k = 0; k < sizeof(names) / sizeof(names[0]); ++k) {
        CFStringRef key = CFStringCreateWithCString(kCFAllocatorSystemDefault, names[k], kCFStringEncodingUTF8);
        CFPropertyListRef value = CFPreferencesCopyValue(key, kCFPreferencesAnyApplication, kCFPreferencesCurrentUser, kCFPreferencesAnyHost);
        if (value && k == 0 && s32_os_release() < 12 && CFGetTypeID(value) == CFArrayGetTypeID()) {
            CFArrayRef old = old_languages(value);
            CFRelease(value);
            value = old;
        } else if (value && k == 1 && CFGetTypeID(value) == CFStringGetTypeID()) {
            CFStringRef old = old_locale(value);
            CFRelease(value);
            value = old;
        }
        if (value) {
            CFDictionarySetValue(out, key, value);
            CFRelease(value);
        }
        CFRelease(key);
    }
    return out;
}

static CFMutableDictionaryRef read_settings(const char *path)
{
    FILE *f = path[0] ? fopen(path, "rb") : NULL;
    if (!f) return NULL;
    CFMutableDataRef data = CFDataCreateMutable(kCFAllocatorSystemDefault, 0);
    uint8_t buffer[65536];
    size_t n;
    while ((n = fread(buffer, 1, sizeof(buffer), f)) > 0) CFDataAppendBytes(data, buffer, (CFIndex)n);
    fclose(f);
    CFPropertyListRef plist = CFPropertyListCreateWithData(kCFAllocatorSystemDefault, data, kCFPropertyListImmutable, NULL, NULL);
    CFRelease(data);
    CFMutableDictionaryRef out = NULL;
    if (plist && CFGetTypeID(plist) == CFDictionaryGetTypeID()) out = CFDictionaryCreateMutableCopy(kCFAllocatorSystemDefault, 0, plist);
    else if (plist) s32_warn("preferences file %s does not hold a dictionary; ignoring it", path);
    if (plist) CFRelease(plist);
    return out;
}

/* what an installer has written to /Library/Preferences */
static CFMutableDictionaryRef installed_settings(CFStringRef name)
{
    char file[512], path[PATH_MAX];
    if (CFEqual(name, global_name()) || CFStringFind(name, CFSTR("/"), 0).length ||
        !CFStringGetFileSystemRepresentation(name, file, sizeof(file))) return NULL;
    const char *root = getenv("S32_INSTALL_ROOT");
    snprintf(path, sizeof(path), "%s/Library/Preferences/%s.plist", root ? root : "", file);
    return read_settings(path);
}

static void load(struct domain *d)
{
    if (!d->any_user && !d->current_host && CFEqual(d->name, global_name())) d->users = users_settings();
    else if (d->any_user && d->current_host) d->users = installed_settings(d->name);
    char path[PATH_MAX];
    file_name(d, path, sizeof(path));
    d->values = read_settings(path);
    if (!d->values) d->values = CFDictionaryCreateMutable(kCFAllocatorSystemDefault, 0, &kCFTypeDictionaryKeyCallBacks,
                                                          &kCFTypeDictionaryValueCallBacks);
}

static struct domain *domain_for(CFStringRef application, CFStringRef user, CFStringRef host)
{
    CFStringRef name = application_name(application);
    if (!name) return NULL;
    int any_user = is_any_user(user);
    int current_host = is_current_host(host);
    for (struct domain *d = domains; d; d = d->next) {
        if (d->any_user == any_user && d->current_host == current_host && CFEqual(d->name, name)) return d;
    }
    struct domain *d = calloc(1, sizeof(*d));
    if (!d) return NULL;
    d->name = CFStringCreateCopy(kCFAllocatorSystemDefault, name);
    d->any_user = any_user;
    d->current_host = current_host;
    load(d);
    d->next = domains;
    domains = d;
    return d;
}

static int make_directories(const char *path)
{
    char buffer[PATH_MAX];
    snprintf(buffer, sizeof(buffer), "%s", path);
    for (char *p = buffer + 1; *p; ++p) {
        if (*p != '/') continue;
        *p = '\0';
        if (mkdir(buffer, 0755) != 0 && errno != EEXIST) return -1;
        *p = '/';
    }
    return 0;
}

static int write_domain(struct domain *d)
{
    if (!d->dirty) return 1;
    char path[PATH_MAX];
    file_name(d, path, sizeof(path));
    if (!path[0]) {
        s32_warn("HOME is not set; guest preferences for this domain are not saved");
        return 0;
    }
    if (make_directories(path) != 0) {
        s32_warn("could not create the directory for %s: %s", path, strerror(errno));
        return 0;
    }
    if (!CFDictionaryGetCount(d->values)) {
        unlink(path);
        d->dirty = 0;
        return 1;
    }
    CFDataRef data = CFPropertyListCreateData(kCFAllocatorSystemDefault, d->values, kCFPropertyListXMLFormat_v1_0, 0, NULL);
    if (!data) return 0;
    char temporary[PATH_MAX];
    snprintf(temporary, sizeof(temporary), "%s.%d.tmp", path, (int)getpid());
    FILE *f = fopen(temporary, "wb");
    int ok = f && fwrite(CFDataGetBytePtr(data), 1, (size_t)CFDataGetLength(data), f) == (size_t)CFDataGetLength(data);
    if (f && fclose(f) != 0) ok = 0;
    CFRelease(data);
    if (ok && rename(temporary, path) != 0) ok = 0;
    if (!ok) {
        unlink(temporary);
        s32_warn("could not write preferences to %s", path);
        return 0;
    }
    d->dirty = 0;
    return 1;
}

static void flush_all(void)
{
    pthread_mutex_lock(&lock);
    for (struct domain *d = domains; d; d = d->next) write_domain(d);
    pthread_mutex_unlock(&lock);
}

static CFPropertyListRef copy_from(struct domain *d, CFStringRef key)
{
    if (!d) return NULL;
    CFPropertyListRef v = CFDictionaryGetValue(d->values, key);
    if (!v && d->users) v = CFDictionaryGetValue(d->users, key);
    return v ? CFRetain(v) : NULL;
}

CFPropertyListRef s32_prefs_copy_value(CFStringRef key, CFStringRef application, CFStringRef user, CFStringRef host)
{
    if (!key) return NULL;
    pthread_mutex_lock(&lock);
    CFPropertyListRef v = copy_from(domain_for(application, user, host), key);
    pthread_mutex_unlock(&lock);
    return v;
}

static CFArrayRef search_list_locked(CFStringRef application)
{
    CFMutableArrayRef names = CFArrayCreateMutable(kCFAllocatorSystemDefault, 0, &kCFTypeArrayCallBacks);
    CFStringRef app = application_name(application);
    if (app) CFArrayAppendValue(names, app);
    CFArrayRef extra = suites && app ? CFDictionaryGetValue(suites, app) : NULL;
    if (extra) CFArrayAppendArray(names, extra, CFRangeMake(0, CFArrayGetCount(extra)));
    CFArrayAppendValue(names, global_name());
    return names;
}

CFPropertyListRef s32_prefs_copy_app_value(CFStringRef key, CFStringRef application)
{
    if (!key) return NULL;
    if (!application || CFEqual(application, kCFPreferencesCurrentApplication) || CFEqual(application, s32_prefs_current_application())) {
        CFPropertyListRef given = CFDictionaryGetValue(s32_argument_domain(), key);
        if (given) return CFRetain(given);
    }
    pthread_mutex_lock(&lock);
    CFArrayRef names = search_list_locked(application);
    CFPropertyListRef v = NULL;
    for (int any_user = 0; any_user < 2 && !v; ++any_user) {
        for (CFIndex k = 0; k < CFArrayGetCount(names) && !v; ++k) {
            CFStringRef name = CFArrayGetValueAtIndex(names, k);
            CFStringRef user = any_user ? kCFPreferencesAnyUser : kCFPreferencesCurrentUser;
            v = copy_from(domain_for(name, user, kCFPreferencesCurrentHost), key);
            if (!v) v = copy_from(domain_for(name, user, kCFPreferencesAnyHost), key);
        }
    }
    CFRelease(names);
    pthread_mutex_unlock(&lock);
    return v;
}

static void set_in(const void *key, const void *value, void *out) { CFDictionarySetValue(out, key, value); }

CFDictionaryRef s32_prefs_copy_search_list(CFStringRef application)
{
    CFMutableDictionaryRef out = CFDictionaryCreateMutable(kCFAllocatorSystemDefault, 0, &kCFTypeDictionaryKeyCallBacks,
                                                           &kCFTypeDictionaryValueCallBacks);
    pthread_mutex_lock(&lock);
    CFArrayRef names = search_list_locked(application);
    for (int any_user = 1; any_user >= 0; --any_user) {
        for (CFIndex k = CFArrayGetCount(names) - 1; k >= 0; --k) {
            CFStringRef name = CFArrayGetValueAtIndex(names, k);
            CFStringRef user = any_user ? kCFPreferencesAnyUser : kCFPreferencesCurrentUser;
            for (int h = 0; h < 2; ++h) {
                struct domain *d = domain_for(name, user, h ? kCFPreferencesCurrentHost : kCFPreferencesAnyHost);
                if (!d) continue;
                if (d->users) CFDictionaryApplyFunction(d->users, set_in, out);
                CFDictionaryApplyFunction(d->values, set_in, out);
            }
        }
    }
    CFRelease(names);
    pthread_mutex_unlock(&lock);
    return out;
}

void s32_prefs_set_value(CFStringRef key, CFPropertyListRef value, CFStringRef application, CFStringRef user,
                         CFStringRef host)
{
    if (!key) return;
    CFPropertyListRef copy = NULL;
    if (value) {
        CFPropertyListRef objects = cf_plist_of_objects(value);
        copy = objects ? CFPropertyListCreateDeepCopy(kCFAllocatorSystemDefault, objects, kCFPropertyListImmutable) : NULL;
        if (objects) CFRelease(objects);
        if (!copy) {
            s32_warn("CFPreferences: the value for a key is not a property list; not stored");
            return;
        }
    }
    pthread_mutex_lock(&lock);
    struct domain *d = domain_for(application, user, host);
    if (d) {
        if (copy) CFDictionarySetValue(d->values, key, copy);
        else CFDictionaryRemoveValue(d->values, key);
        d->dirty = 1;
    }
    pthread_mutex_unlock(&lock);
    if (copy) CFRelease(copy);
}

void s32_prefs_set_app_value(CFStringRef key, CFPropertyListRef value, CFStringRef application)
{
    s32_prefs_set_value(key, value, application, kCFPreferencesCurrentUser, kCFPreferencesAnyHost);
}

Boolean s32_prefs_synchronize(CFStringRef application, CFStringRef user, CFStringRef host)
{
    pthread_mutex_lock(&lock);
    struct domain *d = domain_for(application, user, host);
    Boolean ok = d && write_domain(d);
    pthread_mutex_unlock(&lock);
    return ok;
}

Boolean s32_prefs_app_synchronize(CFStringRef application)
{
    CFStringRef name = application_name(application);
    Boolean ok = true;
    pthread_mutex_lock(&lock);
    for (struct domain *d = domains; d; d = d->next) {
        if (name && CFEqual(d->name, name) && !write_domain(d)) ok = false;
    }
    pthread_mutex_unlock(&lock);
    return ok;
}

CFArrayRef s32_prefs_copy_key_list(CFStringRef application, CFStringRef user, CFStringRef host)
{
    pthread_mutex_lock(&lock);
    struct domain *d = domain_for(application, user, host);
    CFArrayRef out = NULL;
    CFMutableDictionaryRef all = !d ? NULL : CFDictionaryCreateMutableCopy(kCFAllocatorSystemDefault, 0, d->users ? d->users : d->values);
    if (all && d->users) CFDictionaryApplyFunction(d->values, set_in, all);
    CFIndex n = all ? CFDictionaryGetCount(all) : 0;
    if (n > 0) {
        const void **keys = malloc(sizeof(void *) * (size_t)n);
        CFDictionaryGetKeysAndValues(all, keys, NULL);
        out = CFArrayCreate(cf_guest_allocator(), keys, n, &kCFTypeArrayCallBacks);
        free(keys);
    }
    if (all) CFRelease(all);
    pthread_mutex_unlock(&lock);
    return out;
}

static void *obj(struct gcall *c, unsigned i)
{
    const void *o = CFA(c, i);
    if (!o && A(c, i)) s32_warn("%s: argument %u (0x%08x) is not a CoreFoundation object", bridge_current_name(c), i, A(c, i));
    return (void *)(uintptr_t)o;
}

BRIDGE(b_CFPreferencesCopyAppValue) { RGIVE(c, s32_prefs_copy_app_value(obj(c, 0), obj(c, 1))); }
BRIDGE(b_CFPreferencesCopyValue) { RGIVE(c, s32_prefs_copy_value(obj(c, 0), obj(c, 1), obj(c, 2), obj(c, 3))); }
BRIDGE(b_CFPreferencesSetAppValue) { s32_prefs_set_app_value(obj(c, 0), obj(c, 1), obj(c, 2)); }
BRIDGE(b_CFPreferencesSetValue) { s32_prefs_set_value(obj(c, 0), obj(c, 1), obj(c, 2), obj(c, 3), obj(c, 4)); }
BRIDGE(b_CFPreferencesAppSynchronize) { RBOOL(c, s32_prefs_app_synchronize(obj(c, 0))); }
BRIDGE(b_CFPreferencesSynchronize) { RBOOL(c, s32_prefs_synchronize(obj(c, 0), obj(c, 1), obj(c, 2))); }
BRIDGE(b_CFPreferencesCopyKeyList) { RGIVE(c, s32_prefs_copy_key_list(obj(c, 0), obj(c, 1), obj(c, 2))); }
BRIDGE(b_CFPreferencesAppValueIsForced) { RBOOL(c, 0); }

static int string_is(CFStringRef s, CFStringRef what)
{
    return CFStringCompare(s, what, kCFCompareCaseInsensitive) == kCFCompareEqualTo;
}

BRIDGE(b_CFPreferencesGetAppBooleanValue)
{
    CFPropertyListRef v = s32_prefs_copy_app_value(obj(c, 0), obj(c, 1));
    int valid = 0, result = 0;
    if (v) {
        CFTypeID type = CFGetTypeID(v);
        if (type == CFBooleanGetTypeID()) {
            valid = 1;
            result = CFBooleanGetValue(v);
        } else if (type == CFNumberGetTypeID()) {
            double d = 0;
            valid = 1;
            CFNumberGetValue(v, kCFNumberDoubleType, &d);
            result = d != 0;
        } else if (type == CFStringGetTypeID()) {
            if (string_is(v, CFSTR("true")) || string_is(v, CFSTR("yes"))) valid = result = 1;
            else if (string_is(v, CFSTR("false")) || string_is(v, CFSTR("no"))) valid = 1;
        }
        CFRelease(v);
    }
    if (A(c, 2)) gw8(A(c, 2), (uint8_t)valid);
    RBOOL(c, result);
}

BRIDGE(b_CFPreferencesGetAppIntegerValue)
{
    CFPropertyListRef v = s32_prefs_copy_app_value(obj(c, 0), obj(c, 1));
    int valid = 0;
    int32_t result = 0;
    if (v) {
        CFTypeID type = CFGetTypeID(v);
        if (type == CFNumberGetTypeID()) {
            valid = 1;
            CFNumberGetValue(v, kCFNumberSInt32Type, &result);
        } else if (type == CFStringGetTypeID()) {
            char text[64];
            if (CFStringGetCString(v, text, sizeof(text), kCFStringEncodingUTF8)) {
                char *end = NULL;
                long parsed = strtol(text, &end, 10);
                if (end != text && *end == '\0') {
                    valid = 1;
                    result = (int32_t)parsed;
                }
            }
        }
        CFRelease(v);
    }
    if (A(c, 2)) gw8(A(c, 2), (uint8_t)valid);
    R32(c, (uint32_t)result);
}

BRIDGE(b_CFPreferencesCopyMultiple)
{
    CFArrayRef wanted = cf_array_of_objects(obj(c, 0));
    CFStringRef app = obj(c, 1), user = obj(c, 2), host = obj(c, 3);
    CFMutableDictionaryRef out = CFDictionaryCreateMutable(cf_guest_allocator(), 0, &kCFTypeDictionaryKeyCallBacks,
                                                           &kCFTypeDictionaryValueCallBacks);
    pthread_mutex_lock(&lock);
    struct domain *d = domain_for(app, user, host);
    if (d && wanted) {
        for (CFIndex k = 0; k < CFArrayGetCount(wanted); ++k) {
            CFStringRef key = CFArrayGetValueAtIndex(wanted, k);
            CFPropertyListRef v = CFDictionaryGetValue(d->values, key);
            if (v) CFDictionarySetValue(out, key, v);
        }
    } else if (d) {
        CFIndex n = CFDictionaryGetCount(d->values);
        const void **keys = malloc(sizeof(void *) * (size_t)(n + 1));
        const void **values = malloc(sizeof(void *) * (size_t)(n + 1));
        CFDictionaryGetKeysAndValues(d->values, keys, values);
        for (CFIndex k = 0; k < n; ++k) CFDictionarySetValue(out, keys[k], values[k]);
        free(keys);
        free(values);
    }
    pthread_mutex_unlock(&lock);
    if (wanted) CFRelease(wanted);
    RCF(c, out);
}

static void set_one(const void *key, const void *value, void *context)
{
    CFStringRef *where = context;
    s32_prefs_set_value(key, value, where[0], where[1], where[2]);
}

BRIDGE(b_CFPreferencesSetMultiple)
{
    CFDictionaryRef set = obj(c, 0);
    CFArrayRef remove = cf_array_of_objects(obj(c, 1));
    CFStringRef where[3] = {obj(c, 2), obj(c, 3), obj(c, 4)};
    if (set) CFDictionaryApplyFunction(set, set_one, where);
    if (remove) {
        for (CFIndex k = 0; k < CFArrayGetCount(remove); ++k)
            s32_prefs_set_value(CFArrayGetValueAtIndex(remove, k), NULL, where[0], where[1], where[2]);
        CFRelease(remove);
    }
}

void s32_prefs_add_suite(CFStringRef application, CFStringRef suite)
{
    CFStringRef app = application_name(application);
    if (!app || !suite) return;
    pthread_mutex_lock(&lock);
    if (!suites) suites = CFDictionaryCreateMutable(kCFAllocatorSystemDefault, 0, &kCFTypeDictionaryKeyCallBacks,
                                                    &kCFTypeDictionaryValueCallBacks);
    CFMutableArrayRef list = (CFMutableArrayRef)CFDictionaryGetValue(suites, app);
    if (!list) {
        list = CFArrayCreateMutable(kCFAllocatorSystemDefault, 0, &kCFTypeArrayCallBacks);
        CFDictionarySetValue(suites, app, list);
        CFRelease(list);
    }
    if (!CFArrayContainsValue(list, CFRangeMake(0, CFArrayGetCount(list)), suite)) CFArrayAppendValue(list, suite);
    pthread_mutex_unlock(&lock);
}

void s32_prefs_remove_suite(CFStringRef application, CFStringRef suite)
{
    CFStringRef app = application_name(application);
    if (!app || !suite) return;
    pthread_mutex_lock(&lock);
    CFMutableArrayRef list = suites ? (CFMutableArrayRef)CFDictionaryGetValue(suites, app) : NULL;
    if (list) {
        CFIndex at = CFArrayGetFirstIndexOfValue(list, CFRangeMake(0, CFArrayGetCount(list)), suite);
        if (at != kCFNotFound) CFArrayRemoveValueAtIndex(list, at);
    }
    pthread_mutex_unlock(&lock);
}

BRIDGE(b_CFPreferencesAddSuitePreferencesToApp) { s32_prefs_add_suite(obj(c, 0), obj(c, 1)); }
BRIDGE(b_CFPreferencesRemoveSuitePreferencesFromApp) { s32_prefs_remove_suite(obj(c, 0), obj(c, 1)); }

CFArrayRef s32_prefs_copy_applications(void)
{
    CFMutableArrayRef out = CFArrayCreateMutable(cf_guest_allocator(), 0, &kCFTypeArrayCallBacks);
    char base[PATH_MAX];
    if (preferences_directory(base, sizeof(base))) {
        DIR *dir = opendir(base);
        struct dirent *e;
        while (dir && (e = readdir(dir))) {
            size_t n = strlen(e->d_name);
            if (n <= 6 || strcmp(e->d_name + n - 6, ".plist") || e->d_name[0] == '.') continue;
            e->d_name[n - 6] = '\0';
            CFStringRef name = CFStringCreateWithFileSystemRepresentation(kCFAllocatorSystemDefault, e->d_name);
            if (name) {
                CFArrayAppendValue(out, name);
                CFRelease(name);
            }
        }
        if (dir) closedir(dir);
    }
    return out;
}

BRIDGE(b_CFPreferencesCopyApplicationList) { RCF(c, s32_prefs_copy_applications()); }

#define CONST_OBJECT(sym) \
    static void init_##sym(uint32_t a) \
    { \
        cf_make_immortal(sym); \
        gw32(a, s32_cf_to_guest(sym)); \
    }
#define CONST_DEF(sym) BDATA("_" #sym, 4, init_##sym),

#define CONSTANTS(X) \
    X(kCFPreferencesAnyApplication) X(kCFPreferencesCurrentApplication) X(kCFPreferencesAnyHost) \
    X(kCFPreferencesCurrentHost) X(kCFPreferencesAnyUser) X(kCFPreferencesCurrentUser)

CONSTANTS(CONST_OBJECT)

static const struct bridge_def defs[] = {
    CONSTANTS(CONST_DEF)
    BFN("_CFPreferencesCopyAppValue", b_CFPreferencesCopyAppValue),
    BFN("_CFPreferencesCopyValue", b_CFPreferencesCopyValue),
    BFN("_CFPreferencesSetAppValue", b_CFPreferencesSetAppValue),
    BFN("_CFPreferencesSetValue", b_CFPreferencesSetValue),
    BFN("_CFPreferencesAppSynchronize", b_CFPreferencesAppSynchronize),
    BFN("_CFPreferencesSynchronize", b_CFPreferencesSynchronize),
    BFN("_CFPreferencesCopyKeyList", b_CFPreferencesCopyKeyList),
    BFN("_CFPreferencesAppValueIsForced", b_CFPreferencesAppValueIsForced),
    BFN("_CFPreferencesGetAppBooleanValue", b_CFPreferencesGetAppBooleanValue),
    BFN("_CFPreferencesGetAppIntegerValue", b_CFPreferencesGetAppIntegerValue),
    BFN("_CFPreferencesCopyMultiple", b_CFPreferencesCopyMultiple),
    BFN("_CFPreferencesSetMultiple", b_CFPreferencesSetMultiple),
    BFN("_CFPreferencesAddSuitePreferencesToApp", b_CFPreferencesAddSuitePreferencesToApp),
    BFN("_CFPreferencesRemoveSuitePreferencesFromApp", b_CFPreferencesRemoveSuitePreferencesFromApp),
    BFN("_CFPreferencesCopyApplicationList", b_CFPreferencesCopyApplicationList),
};

/* Games name the files of a disk in a property list on it, and look for no other. */
void s32_note_list(const char *folder, const char *name)
{
    char path[PATH_MAX], said[1200];
    struct stat st;
    snprintf(path, sizeof(path), "%s/%s", folder, name);
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) s32_note("%s on that disk can't be read: %s", name, strerror(errno));
    if (fd < 0) return;
    size_t size = !fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size < 1 << 20 ? (size_t)st.st_size : 0, length = 0;
    UInt8 *bytes = malloc(size + 1);
    ssize_t n = read(fd, bytes, size);
    close(fd);
    CFDataRef data = CFDataCreate(NULL, bytes, n > 0 ? n : 0);
    CFPropertyListRef list = CFPropertyListCreateWithData(NULL, data, kCFPropertyListImmutable, NULL, NULL);
    CFDataRef xml = list ? CFPropertyListCreateData(NULL, list, kCFPropertyListXMLFormat_v1_0, 0, NULL) : NULL;
    const char *text = xml ? (const char *)CFDataGetBytePtr(xml) : NULL, *end = text ? text + CFDataGetLength(xml) : NULL;
    for (text = text ? strnstr(text, "<plist", (size_t)(end - text)) : NULL; text && text < end && length < sizeof(said) - 3; ++text) {
        if (*text == '<') {
            int key = !strncmp(text, "</key", 5), value = text[1] == '/' && !key && length && said[length - 1] != ' ';
            if (key || value) said[length++] = key ? ':' : ',', said[length++] = ' ';
            while (text < end && *text != '>') ++text;
        } else if (*text != '\n' && *text != '\t') {
            said[length++] = *text;
        }
    }
    said[length] = 0;
    s32_note("%s on that disk (%zd bytes) %s%s%s", name, n, list ? "says: " : "is no property list", said, text && text < end ? "..." : "");
    if (xml) CFRelease(xml);
    if (list) CFRelease(list);
    CFRelease(data);
    free(bytes);
}

void cf_prefs_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
    s32_at_exit(flush_all);
}
