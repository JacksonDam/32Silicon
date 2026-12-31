#include "launch.h"
#include "log.h"
#include "bridge/shown_folder.h"

#include <CoreFoundation/CoreFoundation.h>
#include <errno.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define SHARED "/Users/Shared"

char *launch_bundle_executable(const char *path)
{
    size_t length = strlen(path);
    while (length > 1 && path[length - 1] == '/') --length;
    if (length < 4 || strncmp(path + length - 4, ".app", 4)) return NULL;
    char *bundle_path = strndup(path, length);
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)bundle_path,
                                                           (CFIndex)length, true);
    CFBundleRef bundle = url ? CFBundleCreate(NULL, url) : NULL;
    char *result = NULL;
    if (bundle) {
        CFStringRef name = CFBundleGetValueForInfoDictionaryKey(bundle, kCFBundleExecutableKey);
        char executable[PATH_MAX];
        if (name && CFGetTypeID(name) == CFStringGetTypeID() &&
            CFStringGetCString(name, executable, sizeof(executable), kCFStringEncodingUTF8)) {
            char candidate[PATH_MAX];
            snprintf(candidate, sizeof(candidate), "%s/Contents/MacOS/%s", bundle_path, executable);
            result = strdup(candidate);
        } else {
            const char *base = strrchr(bundle_path, '/');
            base = base ? base + 1 : bundle_path;
            char candidate[PATH_MAX];
            snprintf(candidate, sizeof(candidate), "%s/Contents/MacOS/%.*s", bundle_path, (int)strlen(base) - 4, base);
            if (access(candidate, F_OK) == 0) result = strdup(candidate);
        }
        CFRelease(bundle);
    }
    if (url) CFRelease(url);
    free(bundle_path);
    return result;
}

static char *info_path(CFDictionaryRef info, CFStringRef key, const char *contents)
{
    CFStringRef value = CFDictionaryGetValue(info, key);
    char relative[PATH_MAX];
    if (!value || CFGetTypeID(value) != CFStringGetTypeID() ||
        !CFStringGetCString(value, relative, sizeof(relative), kCFStringEncodingUTF8))
        return NULL;
    char *path = NULL;
    if (asprintf(&path, "%s/%s", contents, relative) < 0) return NULL;
    return path;
}

static void apply_environment(CFDictionaryRef info, const char *contents)
{
    CFDictionaryRef environment = CFDictionaryGetValue(info, CFSTR("S32Environment"));
    if (!environment || CFGetTypeID(environment) != CFDictionaryGetTypeID()) return;
    CFIndex count = CFDictionaryGetCount(environment);
    const void **keys = calloc((size_t)count, sizeof(void *)), **values = calloc((size_t)count, sizeof(void *));
    CFDictionaryGetKeysAndValues(environment, keys, values);
    for (CFIndex k = 0; k < count; ++k) {
        char name[256], value[PATH_MAX];
        if (CFGetTypeID(keys[k]) != CFStringGetTypeID() || CFGetTypeID(values[k]) != CFStringGetTypeID() ||
            !CFStringGetCString(keys[k], name, sizeof(name), kCFStringEncodingUTF8) ||
            !CFStringGetCString(values[k], value, sizeof(value), kCFStringEncodingUTF8))
            continue;
        char expanded[PATH_MAX * 2] = "";
        const char *rest = value;
        for (const char *token; (token = strstr(rest, "@contents"));) {
            strncat(expanded, rest, (size_t)(token - rest));
            strncat(expanded, contents, sizeof(expanded) - strlen(expanded) - 1);
            rest = token + 9;
        }
        strncat(expanded, rest, sizeof(expanded) - strlen(expanded) - 1);
        setenv(name, expanded, 0);
    }
    free(keys);
    free(values);
}

static void bundle_title(CFDictionaryRef info, char *title, size_t size)
{
    CFStringRef name = info ? CFDictionaryGetValue(info, kCFBundleNameKey) : NULL;
    snprintf(title, size, "32Silicon");
    if (name && CFGetTypeID(name) == CFStringGetTypeID()) CFStringGetCString(name, title, (CFIndex)size, kCFStringEncodingUTF8);
    for (char *p = title; *p; ++p)
        if (*p == '/') *p = '-';
}

static CFStringRef wrapped_image(CFDictionaryRef info, char *name, size_t size)
{
    CFDictionaryRef images = info ? CFDictionaryGetValue(info, CFSTR("S32GuestImages")) : NULL;
    if (!images || CFGetTypeID(images) != CFDictionaryGetTypeID()) return NULL;
    char executable[PATH_MAX];
    uint32_t length = sizeof(executable);
    if (_NSGetExecutablePath(executable, &length) != 0) return NULL;
    const char *base = strrchr(executable, '/');
    snprintf(name, size, "%s", base ? base + 1 : executable);
    CFStringRef key = CFStringCreateWithFileSystemRepresentation(NULL, name);
    CFStringRef image = key ? CFDictionaryGetValue(images, key) : NULL;
    if (key) CFRelease(key);
    return image && CFGetTypeID(image) == CFStringGetTypeID() ? image : NULL;
}

/* A folder for links that nobody else can change. Halo refuses to start in a folder with a dot in its path. */
static int link_place(const char *directory, const char *name, char place[PATH_MAX])
{
    char real[PATH_MAX];
    struct stat st;
    if (!realpath(directory, real) || snprintf(place, PATH_MAX, "%s/%s", real, name) >= PATH_MAX || strchr(place, '.')) return 0;
    if (mkdir(place, 0700) == 0 && !strcmp(directory, SHARED)) chflags(place, UF_HIDDEN);
    return lstat(place, &st) == 0 && S_ISDIR(st.st_mode) && st.st_uid == geteuid() && !(st.st_mode & (S_IWGRP | S_IWOTH)) &&
           access(place, W_OK | X_OK) == 0;
}

/* Old games copy paths into small buffers: Democracy has room for 127 characters, and the names of its files take up to 91.
   /Users/Shared is short whatever the user is called. A home that is not the user's keeps its links itself. */
static int shared_place(char place[PATH_MAX])
{
    const char *home = getenv("HOME"), *shared = getenv("S32_SHARED_FOLDER");
    struct passwd *user = getpwuid(geteuid());
    struct stat st;
    char name[32];
    if (!shared) {
        if (!home || !user || strcmp(home, user->pw_dir) || stat(SHARED, &st) != 0 || st.st_uid != 0 ||
            (!(st.st_mode & S_ISVTX) && (st.st_mode & (S_IWGRP | S_IWOTH))))
            return 0;
        shared = SHARED;
    }
    snprintf(name, sizeof(name), "32Silicon-%u", (unsigned)geteuid());
    return link_place(shared, name, place);
}

static int link_in(const char *place, const char *folder, char link_path[PATH_MAX])
{
    uint32_t hash = 2166136261u;
    for (const char *p = folder; *p; ++p) hash = (hash ^ (uint8_t)*p) * 16777619u;
    hash ^= hash >> 20;
    for (uint32_t k = 0; k < 16; ++k) {
        char now[PATH_MAX];
        if (snprintf(link_path, PATH_MAX, "%s/%05x", place, (hash + k) & 0xfffff) >= PATH_MAX) return 0;
        if (symlink(folder, link_path) == 0) return 1;
        ssize_t n = errno == EEXIST ? readlink(link_path, now, sizeof(now) - 1) : -1;
        if (n < 0 && errno != EINVAL) return 0;
        now[n < 0 ? 0 : n] = '\0';
        if (!strcmp(now, folder)) return 1;
    }
    return 0;
}

/* An exported app sits inside another .app, and some programs cut their path at the first ".app". A link gives each a short
   path with that one alone; shown_folder.h shows it to them. Links that earlier versions made in Application Support stay:
   saved settings may name them. */
static int show_by_link(const char *folder)
{
    char place[PATH_MAX], link_path[PATH_MAX], library[PATH_MAX];
    const char *home = getenv("HOME"), *before = getenv("S32_GUEST_FOLDER"), *shown = getenv("S32_SHOWN_FOLDER");
    if (before && shown && !strcmp(before, folder) && realpath(shown, place) && !strcmp(place, folder)) return 1;
    int found = shared_place(place) && link_in(place, folder, link_path);
    if (!found && home) {
        snprintf(library, sizeof(library), "%s/Library", home);
        mkdir(library, 0700);
        found = link_place(library, "32Silicon", place) && link_in(place, folder, link_path);
    }
    if (!found && confstr(_CS_DARWIN_USER_DIR, library, sizeof(library)))
        found = link_place(library, "32Silicon", place) && link_in(place, folder, link_path);
    if (!found) return 0;
    setenv("S32_GUEST_FOLDER", folder, 1);
    setenv("S32_SHOWN_FOLDER", link_path, 1);
    return 1;
}

static char *path_without_wrapper(char *program)
{
    char folder[PATH_MAX], real[PATH_MAX], *result = NULL;
    const char *name = strrchr(program, '/');
    if (!name) return program;
    snprintf(folder, sizeof(folder), "%.*s", (int)(name - program), program);
    if (!realpath(folder, real) || !show_by_link(real)) return program;
    return asprintf(&result, "%s%s", getenv("S32_SHOWN_FOLDER"), name) < 0 ? program : result;
}

/* Launch Services starts the programs inside an exported app by their real path, and without the app's environment. */
static char *helper_path(const char *bundle)
{
    static const char guest[] = "/Contents/SharedSupport/32Silicon/Guest";
    char real[PATH_MAX], folder[PATH_MAX];
    if (!realpath(bundle, real)) return strdup(bundle);
    char *found = strstr(real, guest);
    if (!found || found[sizeof(guest) - 1] != '/') return strdup(bundle);
    snprintf(folder, sizeof(folder), "%.*s", (int)(found - real + (long)sizeof(guest) - 1), real);
    if (!show_by_link(folder)) return strdup(bundle);
    s32_show_folder(real, sizeof(real));
    return strdup(real);
}

/* -1 when the runtime is not inside an app that was made to start another program */
int launch_from_bundle(struct launch *out)
{
    CFBundleRef main_bundle = CFBundleGetMainBundle();
    CFDictionaryRef info = main_bundle ? CFBundleGetInfoDictionary(main_bundle) : NULL;
    char wrapped_name[PATH_MAX];
    CFStringRef wrapped = wrapped_image(info, wrapped_name, sizeof(wrapped_name));
    int patched = wrapped || (info && (CFDictionaryContainsKey(info, CFSTR("S32GuestImage")) ||
                                       CFDictionaryContainsKey(info, CFSTR("S32GuestApp"))));
    if (!patched) return -1;
    if (!wrapped && launch_bare(out)) return 1;
    CFURLRef url = CFBundleCopyBundleURL(main_bundle);
    char bundle[PATH_MAX];
    int ok = url && CFURLGetFileSystemRepresentation(url, true, (UInt8 *)bundle, sizeof(bundle));
    if (url) CFRelease(url);
    if (!ok) return 0;
    char contents[PATH_MAX];
    snprintf(contents, sizeof(contents), "%s/Contents", bundle);
    char title[256];
    bundle_title(info, title, sizeof(title));
    out->helper = wrapped || strstr(bundle, ".app/Contents/");
    launch_log_to_file(title, out->helper);
    apply_environment(info, contents);
    s32_log_init();
    launch_default_record(title);
    if (wrapped) {
        char relative[PATH_MAX];
        out->bundle = helper_path(bundle);
        if (!CFStringGetFileSystemRepresentation(wrapped, relative, sizeof(relative)) ||
            asprintf(&out->program, "%s/%s", contents, relative) < 0 ||
            asprintf(&out->logical, "%s/Contents/MacOS/%s", out->bundle, wrapped_name) < 0)
            return 0;
        return 1;
    }
    out->program = info_path(info, CFSTR("S32GuestImage"), contents);
    if (out->program) {
        CFStringRef executable = CFDictionaryGetValue(info, kCFBundleExecutableKey);
        char name[PATH_MAX];
        if (!executable || CFGetTypeID(executable) != CFStringGetTypeID() ||
            !CFStringGetCString(executable, name, sizeof(name), kCFStringEncodingUTF8))
            return 0;
        out->bundle = helper_path(bundle);
        if (asprintf(&out->logical, "%s/Contents/MacOS/%s", out->bundle, name) < 0) return 0;
    } else {
        out->program = info_path(info, CFSTR("S32GuestApp"), contents);
        if (out->program) out->program = path_without_wrapper(out->program);
    }
    return out->program != NULL;
}

int launch_script_prepared(const char *bundle)
{
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)bundle, (CFIndex)strlen(bundle), true);
    CFDictionaryRef info = url ? CFBundleCopyInfoDictionaryInDirectory(url) : NULL;
    if (url) CFRelease(url);
    int prepared = info && CFDictionaryContainsKey(info, CFSTR("S32GuestImages"));
    if (info) CFRelease(info);
    return prepared;
}

static int release_in(CFDictionaryRef info, CFStringRef key, const char *before)
{
    CFTypeRef value = info && CFGetTypeID(info) == CFDictionaryGetTypeID() ? CFDictionaryGetValue(info, key) : NULL;
    char text[64];
    size_t skip = strlen(before);
    if (!value || CFGetTypeID(value) != CFStringGetTypeID() ||
        !CFStringGetCString(value, text, sizeof(text), kCFStringEncodingUTF8) || strncmp(text, before, skip))
        return 0;
    int minor = atoi(text + skip);
    return minor < 15 ? minor : 0;
}

/* N of the Mac OS X 10.N that a bundle asks for at least, and of the SDK it was made with */
void launch_bundle_releases(const char *bundle, int *least, int *sdk)
{
    static const char *const places[] = {"/Contents/SharedSupport/32Silicon/Original", ""};
    for (size_t k = 0; k < sizeof(places) / sizeof(places[0]); ++k) {
        char path[PATH_MAX];
        snprintf(path, sizeof(path), "%s%s", bundle, places[k]);
        CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, (CFIndex)strlen(path), true);
        CFDictionaryRef info = url ? CFBundleCopyInfoDictionaryInDirectory(url) : NULL;
        if (url) CFRelease(url);
        if (!info) continue;
        if (!*least) *least = release_in(CFDictionaryGetValue(info, CFSTR("LSMinimumSystemVersionByArchitecture")), CFSTR("i386"), "10.");
        if (!*least) *least = release_in(info, CFSTR("S32MinimumSystemVersion"), "10.");
        if (!*least) *least = release_in(info, CFSTR("LSMinimumSystemVersion"), "10.");
        if (!*sdk) *sdk = release_in(info, CFSTR("DTSDKName"), "macosx10.");
        CFRelease(info);
    }
}

void launch_bundle_info(const char *bundle, char *identifier, size_t identifier_size, char *version, size_t version_size)
{
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)bundle, (CFIndex)strlen(bundle), true);
    CFBundleRef b = url ? CFBundleCreate(NULL, url) : NULL;
    if (url) CFRelease(url);
    if (!b) return;
    CFStringRef id = CFBundleGetIdentifier(b);
    if (id) CFStringGetCString(id, identifier, (CFIndex)identifier_size, kCFStringEncodingUTF8);
    CFTypeRef text = CFBundleGetValueForInfoDictionaryKey(b, CFSTR("CFBundleShortVersionString"));
    if (!text || CFGetTypeID(text) != CFStringGetTypeID()) text = CFBundleGetValueForInfoDictionaryKey(b, kCFBundleVersionKey);
    if (text && CFGetTypeID(text) == CFStringGetTypeID())
        CFStringGetCString(text, version, (CFIndex)version_size, kCFStringEncodingUTF8);
    CFRelease(b);
}
