#include "carbon_files.h"
#include "cf.h"
#include "directories.h"
#include "../loader/loader.h"
#include "../log.h"
#include "../record.h"

#include <dirent.h>
#include <limits.h>
#include <mach-o/loader.h>
#include <pthread.h>
#include <stdlib.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

void bridge_notify_image_added(struct gimage *image);

#define ALLOC(i) cf_allocator_in(A(c, i))

static CFBundleRef main_bundle;
static pthread_once_t main_once = PTHREAD_ONCE_INIT;
static pthread_mutex_t bundle_lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;
static CFMutableDictionaryRef by_identifier;

static int ends_with(const char *s, size_t n, const char *suffix)
{
    size_t k = strlen(suffix);
    return n >= k && !strncmp(s + n - k, suffix, k);
}

static void make_main_bundle(void)
{
    const char *exe = loader_process.executable_path;
    if (!exe) return;
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s", exe);
    char *slash = strrchr(path, '/');
    if (!slash) return;
    *slash = '\0';
    size_t n = strlen(path);
    if (ends_with(path, n, "/Contents/MacOS")) path[n - strlen("/Contents/MacOS")] = '\0';
    CFURLRef url = cf_path_url(CFURLCreateFromFileSystemRepresentation(kCFAllocatorSystemDefault, (const UInt8 *)path,
                                                                       (CFIndex)strlen(path), true));
    if (!url) return;
    main_bundle = CFBundleCreate(kCFAllocatorSystemDefault, url);
    CFRelease(url);
    if (main_bundle) cf_make_immortal(main_bundle);
}

CFBundleRef cf_main_bundle(void)
{
    pthread_once(&main_once, make_main_bundle);
    return main_bundle;
}

static CFStringRef application_name;
static pthread_once_t application_once = PTHREAD_ONCE_INIT;

static void make_application_name(void)
{
    CFBundleRef b = cf_main_bundle();
    CFStringRef id = b ? CFBundleGetIdentifier(b) : NULL;
    if (id && CFStringGetLength(id)) {
        application_name = CFRetain(id);
        return;
    }
    const char *exe = loader_process.executable_path ? loader_process.executable_path : "32silicon";
    const char *base = strrchr(exe, '/');
    application_name = CFStringCreateWithFileSystemRepresentation(kCFAllocatorSystemDefault, base ? base + 1 : exe);
}

CFStringRef cf_current_application(void)
{
    pthread_once(&application_once, make_application_name);
    return application_name;
}

static int bundle_path(CFBundleRef b, char *out, size_t size)
{
    CFURLRef url = CFBundleCopyBundleURL(b);
    if (!url) return 0;
    Boolean ok = CFURLGetFileSystemRepresentation(url, true, (UInt8 *)out, (CFIndex)size);
    CFRelease(url);
    if (!ok) return 0;
    char resolved[PATH_MAX];
    if (realpath(out, resolved)) snprintf(out, size, "%s", resolved);
    return 1;
}

static int system_path(const char *path)
{
    return !strncmp(path, "/System/", 8) || !strncmp(path, "/usr/lib/", 9);
}

static struct gimage *image_in(const char *directory)
{
    size_t n = strlen(directory);
    for (struct gimage *image = loader_images; image; image = image->next) {
        if (!image->path || image->runtime) continue;
        if (!strncmp(image->path, directory, n) && image->path[n] == '/') return image;
    }
    return NULL;
}

static int executable_path(CFBundleRef b, char *out, size_t size)
{
    CFURLRef exe = CFBundleCopyExecutableURL(b);
    if (!exe) return 0;
    Boolean ok = CFURLGetFileSystemRepresentation(exe, true, (UInt8 *)out, (CFIndex)size);
    CFRelease(exe);
    char resolved[PATH_MAX];
    if (ok && realpath(out, resolved)) snprintf(out, size, "%s", resolved);
    return ok;
}

struct gimage *cf_bundle_image(CFBundleRef b)
{
    char path[PATH_MAX];
    if (b == cf_main_bundle()) return loader_main;
    if (!executable_path(b, path, sizeof(path))) return bundle_path(b, path, sizeof(path)) ? image_in(path) : NULL;
    for (struct gimage *image = loader_images; image; image = image->next)
        if (image->path && !strcmp(image->path, path)) return image;
    return NULL;
}

static int bundles_loaded;

struct gimage *cf_bundle_load(CFBundleRef b)
{
    char path[PATH_MAX];
    loader_lock();
    struct gimage *image = cf_bundle_image(b);
    int created = 0;
    if (!image && executable_path(b, path, sizeof(path))) image = loader_dlopen(path, loader_main, &created);
    if (image && image != loader_main && !image->by_bundle) {
        image->by_bundle = 1;
        ++image->opened;
        __atomic_add_fetch(&bundles_loaded, 1, __ATOMIC_RELAXED);
    }
    if (created) {
        loader_run_initializers(image);
        bridge_notify_image_added(image);
    }
    loader_unlock();
    return image;
}

/* CoreFoundation unloads libraries, unlike what is a bundle by its file type, only for programs made for 10.5 or later. */
void cf_bundle_unload(CFBundleRef b)
{
    enum { LEOPARD_SYSTEM = 111 << 16 };
    loader_lock();
    struct gimage *image = cf_bundle_image(b);
    if (image && image->by_bundle && (image->filetype != MH_DYLIB || s32_linked_version(loader_main, "System") >= LEOPARD_SYSTEM)) {
        image->by_bundle = 0;
        __atomic_sub_fetch(&bundles_loaded, 1, __ATOMIC_RELAXED);
        loader_dlclose(image);
    }
    loader_unlock();
}

/* macOS keeps every bundle for good now. In the time of these programs a bundle went with its last reference, and its
   executable with it, unless it was a plug-in, which its factories hold. */
static CFIndex held_by_macos = INT32_MAX;

void cf_bundle_created(CFBundleRef b)
{
    CFIndex others = CFGetRetainCount(b) - 1;
    pthread_mutex_lock(&bundle_lock);
    if (others < held_by_macos) held_by_macos = others;
    pthread_mutex_unlock(&bundle_lock);
}

static int last_reference(CFBundleRef b)
{
    return CFGetRetainCount(b) - 1 == held_by_macos && !cf_is_immortal(b) &&
           !CFBundleGetValueForInfoDictionaryKey(b, CFSTR("CFPlugInFactories")) &&
           !CFBundleGetValueForInfoDictionaryKey(b, CFSTR("CFPlugInDynamicRegistration"));
}

void cf_bundle_releasing(const void *object)
{
    if (!__atomic_load_n(&bundles_loaded, __ATOMIC_RELAXED) || CFGetTypeID(object) != CFBundleGetTypeID()) return;
    CFBundleRef b = (CFBundleRef)(uintptr_t)object;
    if (last_reference(b)) cf_bundle_unload(b);
}

static int is_system_bundle(CFBundleRef b)
{
    char path[PATH_MAX];
    if (!bundle_path(b, path, sizeof(path))) return 0;
    return system_path(path) && !image_in(path);
}

static void remember(CFStringRef identifier, CFBundleRef b)
{
    if (!identifier || !b) return;
    pthread_mutex_lock(&bundle_lock);
    if (!by_identifier)
        by_identifier = CFDictionaryCreateMutable(kCFAllocatorSystemDefault, 0, &kCFTypeDictionaryKeyCallBacks,
                                                  &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(by_identifier, identifier, b);
    pthread_mutex_unlock(&bundle_lock);
    cf_make_immortal(b);
}

static CFBundleRef bundle_at(const char *path)
{
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(kCFAllocatorSystemDefault, (const UInt8 *)path,
                                                           (CFIndex)strlen(path), true);
    if (!url) return NULL;
    CFBundleRef b = CFBundleCreate(kCFAllocatorSystemDefault, url);
    CFRelease(url);
    return b;
}

static CFBundleRef matches(CFBundleRef b, CFStringRef identifier)
{
    if (!b) return NULL;
    CFStringRef id = CFBundleGetIdentifier(b);
    if (id && CFStringCompare(id, identifier, kCFCompareCaseInsensitive) == kCFCompareEqualTo) {
        remember(identifier, b);
        return b;
    }
    CFRelease(b);
    return NULL;
}

static int folder_of(const struct gimage *image, char *path, size_t size)
{
    if (!image->path || image->runtime) return 0;
    snprintf(path, size, "%s", image->path);
    for (char *slash = strrchr(path, '/'); slash; slash = strrchr(path, '/')) {
        *slash = '\0';
        size_t n = strlen(path);
        if (ends_with(path, n, ".framework") || ends_with(path, n, ".bundle") || ends_with(path, n, ".plugin")) return 1;
    }
    return 0;
}

static CFBundleRef guest_bundle_with_identifier(CFStringRef identifier)
{
    char path[PATH_MAX];
    for (struct gimage *image = loader_images; image; image = image->next) {
        CFBundleRef b = folder_of(image, path, sizeof(path)) ? matches(bundle_at(path), identifier) : NULL;
        if (b) return b;
    }
    return NULL;
}

/* macOS lists a framework once it has loaded it or somebody has opened its bundle. Ours come from our loader. */
void cf_bundle_open_frameworks(void (*open)(const char *path))
{
    char path[PATH_MAX];
    loader_lock();
    for (struct gimage *image = loader_images; image; image = image->next)
        if (folder_of(image, path, sizeof(path)) && ends_with(path, strlen(path), ".framework")) open(path);
    loader_unlock();
}

static void open_for_good(const char *path)
{
    CFBundleRef b = bundle_at(path);
    if (!b) return;
    cf_make_immortal(b);
    CFRelease(b);
}

static CFBundleRef system_bundle_with_identifier(CFStringRef identifier)
{
    static const char *roots[] = {"/System/Library/Frameworks", "/System/Library/PrivateFrameworks"};
    for (size_t r = 0; r < sizeof(roots) / sizeof(roots[0]); ++r) {
        DIR *dir = opendir(roots[r]);
        if (!dir) continue;
        struct dirent *e;
        while ((e = readdir(dir))) {
            size_t n = strlen(e->d_name);
            if (!ends_with(e->d_name, n, ".framework")) continue;
            char name[256];
            snprintf(name, sizeof(name), "%.*s", (int)(n - 10), e->d_name);
            CFStringRef stem = CFStringCreateWithCString(kCFAllocatorSystemDefault, name, kCFStringEncodingUTF8);
            CFRange found = stem ? CFStringFind(identifier, stem, kCFCompareCaseInsensitive | kCFCompareBackwards)
                                 : CFRangeMake(kCFNotFound, 0);
            if (stem) CFRelease(stem);
            if (found.location == kCFNotFound) continue;
            char path[PATH_MAX];
            snprintf(path, sizeof(path), "%s/%s", roots[r], e->d_name);
            CFBundleRef b = matches(bundle_at(path), identifier);
            if (b) {
                closedir(dir);
                return b;
            }
        }
        closedir(dir);
    }
    return NULL;
}

CFBundleRef cf_bundle_with_identifier(CFStringRef identifier)
{
    if (!identifier) return NULL;
    CFBundleRef main = cf_main_bundle();
    CFStringRef main_id = main ? CFBundleGetIdentifier(main) : NULL;
    if (main_id && CFEqual(main_id, identifier)) return main;
    pthread_mutex_lock(&bundle_lock);
    CFBundleRef b = by_identifier ? (CFBundleRef)CFDictionaryGetValue(by_identifier, identifier) : NULL;
    pthread_mutex_unlock(&bundle_lock);
    if (b) return b;
    b = guest_bundle_with_identifier(identifier);
    if (b) return b;
    b = CFBundleGetBundleWithIdentifier(identifier);
    if (b) {
        CFRetain(b);
        remember(identifier, b);
        return b;
    }
    return system_bundle_with_identifier(identifier);
}

static void *obj(struct gcall *c, unsigned i)
{
    const void *o = CFA(c, i);
    if (!o && A(c, i)) s32_warn("%s: argument %u (0x%08x) is not a CoreFoundation object", bridge_current_name(c), i, A(c, i));
    return (void *)(uintptr_t)o;
}

#define BUNDLE(i) ((CFBundleRef)obj(c, i))

BRIDGE(b_CFBundleGetTypeID) { R32(c, (uint32_t)CFBundleGetTypeID()); }
BRIDGE(b_CFBundleGetMainBundle) { RCF(c, cf_main_bundle()); }
BRIDGE(b_CFBundleGetBundleWithIdentifier) { RCF(c, cf_bundle_with_identifier(obj(c, 0))); }
BRIDGE(b_CFBundleGetAllBundles)
{
    cf_bundle_open_frameworks(open_for_good);
    RCF(c, CFBundleGetAllBundles());
}

BRIDGE(b_CFBundleCreate)
{
    CFURLRef url = obj(c, 1);
    CFBundleRef b = url ? CFBundleCreate(ALLOC(0), url) : NULL;
    if (b) cf_bundle_created(b);
    if (b) cf_bundle_releasing(b);
    RGIVE(c, b);
}

BRIDGE(b_CFBundleCreateBundlesFromDirectory)
{
    CFURLRef url = obj(c, 1);
    RGIVE(c, url ? s32_folder_order(CFBundleCreateBundlesFromDirectory(ALLOC(0), url, CFA(c, 2))) : NULL);
}

#define BUNDLE_GET(name) \
    BRIDGE(b_##name) \
    { \
        CFBundleRef b = BUNDLE(0); \
        RCF(c, b ? name(b) : NULL); \
    }

#define BUNDLE_COPY_URL(name) \
    BRIDGE(b_##name) \
    { \
        CFBundleRef b = BUNDLE(0); \
        RGIVE(c, b ? cf_path_url(name(b)) : NULL); \
    }

#define BUNDLE_COPY(name) \
    BRIDGE(b_##name) \
    { \
        CFBundleRef b = BUNDLE(0); \
        RGIVE(c, b ? name(b) : NULL); \
    }

BUNDLE_COPY_URL(CFBundleCopyBundleURL)

BRIDGE(b_CFBundleCopyExecutableURL)
{
    CFBundleRef b = BUNDLE(0);
    const char *exe = loader_process.executable_path;
    if (b && b == cf_main_bundle() && exe) {
        RGIVE(c, cf_path_url(CFURLCreateFromFileSystemRepresentation(kCFAllocatorSystemDefault, (const UInt8 *)exe,
                                                                     (CFIndex)strlen(exe), false)));
        return;
    }
    RGIVE(c, b ? cf_path_url(CFBundleCopyExecutableURL(b)) : NULL);
}

BUNDLE_COPY_URL(CFBundleCopyResourcesDirectoryURL)
BUNDLE_COPY_URL(CFBundleCopyPrivateFrameworksURL)
BUNDLE_COPY_URL(CFBundleCopySharedFrameworksURL)
BUNDLE_COPY_URL(CFBundleCopySharedSupportURL)
BUNDLE_COPY_URL(CFBundleCopyBuiltInPlugInsURL)
BUNDLE_GET(CFBundleGetIdentifier)
BUNDLE_GET(CFBundleGetInfoDictionary)
BUNDLE_GET(CFBundleGetLocalInfoDictionary)
BUNDLE_GET(CFBundleGetDevelopmentRegion)
BUNDLE_COPY(CFBundleCopyBundleLocalizations)
BUNDLE_COPY(CFBundleCopyExecutableArchitectures)

BRIDGE(b_CFBundleCopyAuxiliaryExecutableURL)
{
    CFBundleRef b = BUNDLE(0);
    CFStringRef name = obj(c, 1);
    RGIVE(c, b && name ? cf_path_url(CFBundleCopyAuxiliaryExecutableURL(b, name)) : NULL);
}

static void note_no_resource(CFStringRef name, CFStringRef type)
{
    char text[256] = "", kind[64] = "";
    if (!name || CFGetTypeID(name) != CFStringGetTypeID()) return;
    CFStringGetCString(name, text, sizeof(text), kCFStringEncodingUTF8);
    if (type && CFGetTypeID(type) == CFStringGetTypeID()) CFStringGetCString(type, kind, sizeof(kind), kCFStringEncodingUTF8);
    s32_record_note("looked for the resource %s%s%s, which is not in its bundle", text, kind[0] && kind[0] != '.' ? "." : "", kind);
}

BRIDGE(b_CFBundleCopyResourceURL)
{
    CFBundleRef b = BUNDLE(0);
    CFURLRef url = b ? CFBundleCopyResourceURL(b, CFA(c, 1), CFA(c, 2), CFA(c, 3)) : NULL;
    if (!url && b) note_no_resource(CFA(c, 1), CFA(c, 2));
    RGIVE(c, url ? cf_path_url(url) : NULL);
}

BRIDGE(b_CFBundleCopyResourceURLsOfType)
{
    CFBundleRef b = BUNDLE(0);
    RGIVE(c, b ? cf_path_urls(s32_folder_order(CFBundleCopyResourceURLsOfType(b, CFA(c, 1), CFA(c, 2)))) : NULL);
}

BRIDGE(b_CFBundleCopyResourceURLForLocalization)
{
    CFBundleRef b = BUNDLE(0);
    RGIVE(c, b ? cf_path_url(CFBundleCopyResourceURLForLocalization(b, CFA(c, 1), CFA(c, 2), CFA(c, 3), CFA(c, 4))) : NULL);
}

BRIDGE(b_CFBundleCopyResourceURLsOfTypeForLocalization)
{
    CFBundleRef b = BUNDLE(0);
    RGIVE(c, b ? cf_path_urls(s32_folder_order(CFBundleCopyResourceURLsOfTypeForLocalization(b, CFA(c, 1), CFA(c, 2), CFA(c, 3)))) : NULL);
}

BRIDGE(b_CFBundleCopyResourceURLInDirectory)
{
    CFURLRef u = obj(c, 0);
    RGIVE(c, u ? cf_path_url(CFBundleCopyResourceURLInDirectory(u, CFA(c, 1), CFA(c, 2), CFA(c, 3))) : NULL);
}

BRIDGE(b_CFBundleCopyResourceURLsOfTypeInDirectory)
{
    CFURLRef u = obj(c, 0);
    RGIVE(c, u ? cf_path_urls(s32_folder_order(CFBundleCopyResourceURLsOfTypeInDirectory(u, CFA(c, 1), CFA(c, 2)))) : NULL);
}

BRIDGE(b_CFBundleGetValueForInfoDictionaryKey)
{
    CFBundleRef b = BUNDLE(0);
    CFStringRef key = obj(c, 1);
    RCF(c, b && key ? CFBundleGetValueForInfoDictionaryKey(b, key) : NULL);
}

BRIDGE(b_CFBundleGetVersionNumber)
{
    CFBundleRef b = BUNDLE(0);
    R32(c, b ? CFBundleGetVersionNumber(b) : 0);
}

BRIDGE(b_CFBundleGetPackageInfo)
{
    CFBundleRef b = BUNDLE(0);
    UInt32 type = 0, creator = 0;
    if (b) CFBundleGetPackageInfo(b, &type, &creator);
    if (A(c, 1)) gw32(A(c, 1), type);
    if (A(c, 2)) gw32(A(c, 2), creator);
}

BRIDGE(b_CFBundleGetPackageInfoInDirectory)
{
    CFURLRef u = obj(c, 0);
    UInt32 type = 0, creator = 0;
    Boolean ok = u && CFBundleGetPackageInfoInDirectory(u, &type, &creator);
    if (A(c, 1)) gw32(A(c, 1), type);
    if (A(c, 2)) gw32(A(c, 2), creator);
    RBOOL(c, ok);
}

BRIDGE(b_CFBundleCopyLocalizedString)
{
    CFBundleRef b = BUNDLE(0);
    CFStringRef key = CFA(c, 1), value = CFA(c, 2);
    if (!b || !key) {
        CFStringRef fallback = value ? value : key ? key : CFSTR("");
        RGIVE(c, CFRetain(fallback));
        return;
    }
    RGIVE(c, CFBundleCopyLocalizedString(b, key, value, CFA(c, 3)));
}

BRIDGE(b_CFBundleCopyPreferredLocalizationsFromArray)
{
    CFArrayRef a = cf_array_of_objects(obj(c, 0));
    RGIVE(c, a ? CFBundleCopyPreferredLocalizationsFromArray(a) : NULL);
    if (a) CFRelease(a);
}

BRIDGE(b_CFBundleCopyLocalizationsForPreferences)
{
    CFArrayRef a = cf_array_of_objects(obj(c, 0)), wanted = cf_array_of_objects(CFA(c, 1));
    RGIVE(c, a ? CFBundleCopyLocalizationsForPreferences(a, wanted) : NULL);
    if (a) CFRelease(a);
    if (wanted) CFRelease(wanted);
}

BRIDGE(b_CFBundleCopyInfoDictionaryInDirectory)
{
    CFURLRef u = obj(c, 0);
    RGIVE(c, u ? CFBundleCopyInfoDictionaryInDirectory(u) : NULL);
}

BRIDGE(b_CFBundleCopyInfoDictionaryForURL)
{
    CFURLRef u = obj(c, 0);
    RGIVE(c, u ? CFBundleCopyInfoDictionaryForURL(u) : NULL);
}

BRIDGE(b_CFBundleCopyLocalizationsForURL)
{
    CFURLRef u = obj(c, 0);
    RGIVE(c, u ? CFBundleCopyLocalizationsForURL(u) : NULL);
}

BRIDGE(b_CFBundleIsExecutableLoaded)
{
    CFBundleRef b = BUNDLE(0);
    if (!b) {
        RBOOL(c, 0);
        return;
    }
    RBOOL(c, is_system_bundle(b) || cf_bundle_image(b));
}

BRIDGE(b_CFBundleLoadExecutable)
{
    CFBundleRef b = BUNDLE(0);
    RBOOL(c, b && (is_system_bundle(b) || cf_bundle_load(b)));
}

BRIDGE(b_CFBundleLoadExecutableAndReturnError)
{
    CFBundleRef b = BUNDLE(0);
    int ok = b && (is_system_bundle(b) || cf_bundle_load(b));
    if (A(c, 1)) {
        CFErrorRef error = ok ? NULL : CFErrorCreate(cf_guest_allocator(), kCFErrorDomainCocoa, 3587, NULL);
        gw32(A(c, 1), s32_cf_to_guest(error));
    }
    RBOOL(c, ok);
}

BRIDGE(b_CFBundleUnloadExecutable)
{
    CFBundleRef b = BUNDLE(0);
    if (b) cf_bundle_unload(b);
}

static uint32_t symbol_in(CFBundleRef b, CFStringRef name, int data)
{
    if (!b || !name) return 0;
    char symbol[1024];
    symbol[0] = '_';
    if (!CFStringGetCString(name, symbol + 1, sizeof(symbol) - 1, kCFStringEncodingUTF8)) return 0;
    if (is_system_bundle(b)) {
        uint32_t address = loader_lookup_support(symbol);
        if (!address) address = bridge_lookup(symbol);
        if (address) return address;
        char path[PATH_MAX];
        if (!bundle_path(b, path, sizeof(path))) path[0] = '\0';
        if (strstr(path, "/JavaVM.framework")) return 0;
        void *host = data ? CFBundleGetDataPointerForName(b, name) : CFBundleGetFunctionPointerForName(b, name);
        if (!host) return 0;
        return bridge_resolve(symbol, path, 0);
    }
    struct gimage *image = cf_bundle_load(b);
    return image ? loader_lookup(image, symbol) : 0;
}

static void symbols_in(struct gcall *c, int data)
{
    CFBundleRef b = BUNDLE(0);
    CFArrayRef names = A(c, 2) ? cf_array_of_objects(obj(c, 1)) : NULL;
    if (!names) return;
    CFIndex n = CFArrayGetCount(names);
    for (CFIndex k = 0; k < n; ++k) {
        CFStringRef name = CFArrayGetValueAtIndex(names, k);
        gw32(A(c, 2) + 4 * (uint32_t)k, symbol_in(b, name, data));
    }
    CFRelease(names);
}

BRIDGE(b_CFBundleGetFunctionPointerForName) { R32(c, symbol_in(BUNDLE(0), obj(c, 1), 0)); }
BRIDGE(b_CFBundleGetDataPointerForName) { R32(c, symbol_in(BUNDLE(0), obj(c, 1), 1)); }
BRIDGE(b_CFBundleGetFunctionPointersForNames) { symbols_in(c, 0); }
BRIDGE(b_CFBundleGetDataPointersForNames) { symbols_in(c, 1); }

/* The plain resource file has the name of the bundle's program, the localized one is Localized.rsrc. */
int cf_bundle_resource_file(CFBundleRef b, int localized, char *path, size_t size)
{
    CFStringRef name = localized ? CFSTR("Localized") : CFBundleGetValueForInfoDictionaryKey(b, kCFBundleExecutableKey);
    CFURLRef bundle = CFBundleCopyBundleURL(b), url = NULL;
    CFURLRef stem = name || !bundle ? NULL : CFURLCreateCopyDeletingPathExtension(NULL, bundle);
    CFStringRef stem_name = stem ? CFURLCopyLastPathComponent(stem) : NULL;
    if (!name) name = stem_name;
    if (name && CFGetTypeID(name) == CFStringGetTypeID()) url = CFBundleCopyResourceURL(b, name, CFSTR("rsrc"), NULL);
    int found = url && CFURLGetFileSystemRepresentation(url, true, (UInt8 *)path, (CFIndex)size);
    if (url) CFRelease(url);
    if (stem_name) CFRelease(stem_name);
    if (stem) CFRelease(stem);
    if (bundle) CFRelease(bundle);
    return found;
}

BRIDGE(b_CFBundleOpenBundleResourceMap)
{
    CFBundleRef b = BUNDLE(0);
    R32(c, (uint32_t)(int32_t)(b ? s32_bundle_resources_open(b, NULL) : -1));
}

BRIDGE(b_CFBundleCloseBundleResourceMap)
{
    if ((int16_t)A(c, 1) > 0) s32_resource_file_close((int16_t)A(c, 1));
}

BRIDGE(b_CFBundleOpenBundleResourceFiles)
{
    CFBundleRef b = BUNDLE(0);
    int16_t localized = -1, plain = b ? s32_bundle_resources_open(b, &localized) : -1;
    if (A(c, 1)) gw16(A(c, 1), (uint16_t)plain);
    if (A(c, 2)) gw16(A(c, 2), (uint16_t)localized);
    R32(c, plain < 0 && localized < 0 ? (uint32_t)-193 : 0);
}

#define CONST_OBJECT(sym) \
    static void init_##sym(uint32_t a) \
    { \
        cf_make_immortal(sym); \
        gw32(a, s32_cf_to_guest(sym)); \
    }
#define CONST_DEF(sym) BDATA("_" #sym, 4, init_##sym),

#define CONSTANTS(X) \
    X(kCFBundleInfoDictionaryVersionKey) X(kCFBundleExecutableKey) X(kCFBundleIdentifierKey) \
    X(kCFBundleVersionKey) X(kCFBundleDevelopmentRegionKey) X(kCFBundleNameKey) X(kCFBundleLocalizationsKey)

CONSTANTS(CONST_OBJECT)

static const struct bridge_def defs[] = {
    CONSTANTS(CONST_DEF)
    BFN("_CFBundleGetTypeID", b_CFBundleGetTypeID),
    BFN("_CFBundleGetMainBundle", b_CFBundleGetMainBundle),
    BFN("_CFBundleGetBundleWithIdentifier", b_CFBundleGetBundleWithIdentifier),
    BFN("_CFBundleGetAllBundles", b_CFBundleGetAllBundles),
    BFN("_CFBundleCreate", b_CFBundleCreate),
    BFN("_CFBundleCreateBundlesFromDirectory", b_CFBundleCreateBundlesFromDirectory),
    BFN("_CFBundleCopyBundleURL", b_CFBundleCopyBundleURL),
    BFN("_CFBundleCopyExecutableURL", b_CFBundleCopyExecutableURL),
    BFN("_CFBundleCopyResourcesDirectoryURL", b_CFBundleCopyResourcesDirectoryURL),
    BFN("_CFBundleCopyPrivateFrameworksURL", b_CFBundleCopyPrivateFrameworksURL),
    BFN("_CFBundleCopySharedFrameworksURL", b_CFBundleCopySharedFrameworksURL),
    BFN("_CFBundleCopySharedSupportURL", b_CFBundleCopySharedSupportURL),
    BFN("_CFBundleCopyBuiltInPlugInsURL", b_CFBundleCopyBuiltInPlugInsURL),
    BFN("_CFBundleCopyAuxiliaryExecutableURL", b_CFBundleCopyAuxiliaryExecutableURL),
    BFN("_CFBundleGetIdentifier", b_CFBundleGetIdentifier),
    BFN("_CFBundleGetInfoDictionary", b_CFBundleGetInfoDictionary),
    BFN("_CFBundleGetLocalInfoDictionary", b_CFBundleGetLocalInfoDictionary),
    BFN("_CFBundleGetDevelopmentRegion", b_CFBundleGetDevelopmentRegion),
    BFN("_CFBundleCopyBundleLocalizations", b_CFBundleCopyBundleLocalizations),
    BFN("_CFBundleCopyExecutableArchitectures", b_CFBundleCopyExecutableArchitectures),
    BFN("_CFBundleCopyResourceURL", b_CFBundleCopyResourceURL),
    BFN("_CFBundleCopyResourceURLsOfType", b_CFBundleCopyResourceURLsOfType),
    BFN("_CFBundleCopyResourceURLForLocalization", b_CFBundleCopyResourceURLForLocalization),
    BFN("_CFBundleCopyResourceURLsOfTypeForLocalization", b_CFBundleCopyResourceURLsOfTypeForLocalization),
    BFN("_CFBundleCopyResourceURLInDirectory", b_CFBundleCopyResourceURLInDirectory),
    BFN("_CFBundleCopyResourceURLsOfTypeInDirectory", b_CFBundleCopyResourceURLsOfTypeInDirectory),
    BFN("_CFBundleGetValueForInfoDictionaryKey", b_CFBundleGetValueForInfoDictionaryKey),
    BFN("_CFBundleGetVersionNumber", b_CFBundleGetVersionNumber),
    BFN("_CFBundleGetPackageInfo", b_CFBundleGetPackageInfo),
    BFN("_CFBundleGetPackageInfoInDirectory", b_CFBundleGetPackageInfoInDirectory),
    BFN("_CFBundleCopyLocalizedString", b_CFBundleCopyLocalizedString),
    BFN("_CFBundleCopyPreferredLocalizationsFromArray", b_CFBundleCopyPreferredLocalizationsFromArray),
    BFN("_CFBundleCopyLocalizationsForPreferences", b_CFBundleCopyLocalizationsForPreferences),
    BFN("_CFBundleCopyInfoDictionaryInDirectory", b_CFBundleCopyInfoDictionaryInDirectory),
    BFN("_CFBundleCopyInfoDictionaryForURL", b_CFBundleCopyInfoDictionaryForURL),
    BFN("_CFBundleCopyLocalizationsForURL", b_CFBundleCopyLocalizationsForURL),
    BFN("_CFBundleIsExecutableLoaded", b_CFBundleIsExecutableLoaded),
    BFN("_CFBundleLoadExecutable", b_CFBundleLoadExecutable),
    BFN("_CFBundleLoadExecutableAndReturnError", b_CFBundleLoadExecutableAndReturnError),
    BFN("_CFBundleUnloadExecutable", b_CFBundleUnloadExecutable),
    BFN("_CFBundleGetFunctionPointerForName", b_CFBundleGetFunctionPointerForName),
    BFN("_CFBundleGetFunctionPointersForNames", b_CFBundleGetFunctionPointersForNames),
    BFN("_CFBundleGetDataPointerForName", b_CFBundleGetDataPointerForName),
    BFN("_CFBundleGetDataPointersForNames", b_CFBundleGetDataPointersForNames),
    BFN("_CFBundleOpenBundleResourceMap", b_CFBundleOpenBundleResourceMap),
    BFN("_CFBundleCloseBundleResourceMap", b_CFBundleCloseBundleResourceMap),
    BFN("_CFBundleOpenBundleResourceFiles", b_CFBundleOpenBundleResourceFiles),
};

void cf_bundle_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
