#include "carbon_files.h"
#include "cf.h"
#include "directories.h"
#include "shown_folder.h"
#include "../log.h"

#include <limits.h>
#include <pwd.h>
#include <unistd.h>
#include <stdlib.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

#define ALLOC(i) cf_allocator_in(A(c, i))

static void *obj(struct gcall *c, unsigned i)
{
    const void *o = CFA(c, i);
    if (!o && A(c, i)) s32_warn("%s: argument %u (0x%08x) is not a CoreFoundation object", bridge_current_name(c), i, A(c, i));
    return (void *)(uintptr_t)o;
}

/* The same URL by the link that launch.c made for an exported app's folder */
static CFURLRef shown_url(CFURLRef url)
{
    char path[PATH_MAX], shown[PATH_MAX];
    if (!url || !getenv("S32_SHOWN_FOLDER") || CFURLGetBaseURL(url) || !CFStringHasPrefix(CFURLGetString(url), CFSTR("file:")) ||
        !CFURLGetFileSystemRepresentation(url, true, (UInt8 *)path, sizeof(path)))
        return url;
    strlcpy(shown, path, sizeof(shown));
    s32_show_folder(shown, sizeof(shown));
    if (!strcmp(shown, path)) return url;
    CFURLRef made = CFURLCreateFromFileSystemRepresentation(CFGetAllocator(url), (const UInt8 *)shown, (CFIndex)strlen(shown),
                                                            CFURLHasDirectoryPath(url));
    if (made) CFRelease(url);
    return made ? made : url;
}

/* A file URL made from a path names the host in programs built with the 10.9 SDK or an older one: file://localhost/tmp. */
CFURLRef cf_path_url(CFURLRef url)
{
    if (!url) return NULL;
    url = shown_url(url);
    return s32_sdk_release() < 10 ? cf_url_with_host(url) : url;
}

CFURLRef cf_url_with_host(CFURLRef url)
{
    if (!url) return NULL;
    CFStringRef text = CFURLGetString(url);
    CFURLRef base = CFURLGetBaseURL(url), local = NULL;
    if (base) {
        CFURLRef local_base = cf_url_with_host(CFRetain(base));
        if (local_base != base) local = CFURLCreateWithString(CFGetAllocator(url), text, local_base);
        CFRelease(local_base);
    } else if (CFStringHasPrefix(text, CFSTR("file:///"))) {
        CFMutableStringRef named = CFStringCreateMutableCopy(NULL, 0, text);
        CFStringInsert(named, 7, CFSTR("localhost"));
        local = CFURLCreateWithString(CFGetAllocator(url), named, NULL);
        CFRelease(named);
    }
    if (!local) return url;
    CFRelease(url);
    return local;
}

/* For a question that a URL can answer with itself: that answer stays as the program wrote it. */
CFURLRef cf_path_url_for(CFURLRef asked, CFURLRef made)
{
    made = shown_url(made);
    return made && CFEqual(made, asked) ? made : cf_path_url(made);
}

CFArrayRef cf_path_urls(CFArrayRef urls)
{
    if (!urls) return NULL;
    CFMutableArrayRef local = CFArrayCreateMutable(CFGetAllocator(urls), 0, &kCFTypeArrayCallBacks);
    for (CFIndex k = 0; k < CFArrayGetCount(urls); ++k) {
        CFURLRef url = cf_path_url(CFRetain(CFArrayGetValueAtIndex(urls, k)));
        CFArrayAppendValue(local, url);
        CFRelease(url);
    }
    CFRelease(urls);
    return local;
}

CFStringRef cf_shown_path(CFStringRef path)
{
    char real[PATH_MAX], shown[PATH_MAX];
    if (!path || !getenv("S32_SHOWN_FOLDER") || !CFStringGetFileSystemRepresentation(path, real, sizeof(real))) return path;
    strlcpy(shown, real, sizeof(shown));
    s32_show_folder(shown, sizeof(shown));
    if (!strcmp(shown, real)) return path;
    CFRelease(path);
    return CFStringCreateWithFileSystemRepresentation(NULL, shown);
}

/* An HFS path names what a link points to, so it would lose the link that launch.c made for an exported app's folder, and get
   longer than the 255 characters that old programs have room for. */
CFStringRef cf_copy_file_system_path(CFURLRef url, CFURLPathStyle style)
{
    const char *shown = getenv("S32_SHOWN_FOLDER"), *name = shown ? strrchr(shown, '/') : NULL;
    char path[PATH_MAX];
    size_t length = shown ? strlen(shown) : 0;
    if (style == kCFURLPOSIXPathStyle) return cf_shown_path(CFURLCopyFileSystemPath(url, style));
    if (style != kCFURLHFSPathStyle || !name || name == shown || CFURLGetBaseURL(url) ||
        !CFURLGetFileSystemRepresentation(url, true, (UInt8 *)path, sizeof(path)))
        return CFURLCopyFileSystemPath(url, style);
    s32_show_folder(path, sizeof(path));
    if (strncmp(path, shown, length) || (path[length] && path[length] != '/')) return CFURLCopyFileSystemPath(url, style);
    CFURLRef parent = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)shown, name - shown, true);
    CFStringRef start = parent ? CFURLCopyFileSystemPath(parent, style) : NULL;
    for (char *p = path + (name - shown); *p; ++p) *p = *p == '/' ? ':' : *p == ':' ? '/' : *p;
    CFStringRef rest = CFStringCreateWithFileSystemRepresentation(NULL, path + (name - shown));
    CFStringRef text = start && rest ? CFStringCreateWithFormat(NULL, NULL, CFSTR("%@%@"), start, rest) : NULL;
    if (parent) CFRelease(parent);
    if (start) CFRelease(start);
    if (rest) CFRelease(rest);
    return text;
}

/* Until 10.13 everything after the first ; of a path was the URL's parameter string, not part of the path. */
static CFRange parameter_range(CFURLRef url)
{
    CFRange none = CFRangeMake(kCFNotFound, 0);
    CFStringRef text = CFURLGetString(url);
    if (!text || CFStringFind(text, CFSTR(";"), 0).location == kCFNotFound || !CFURLCanBeDecomposed(url)) return none;
    CFRange path = CFURLGetByteRangeForComponent(url, kCFURLComponentPath, NULL), found;
    if (path.location == kCFNotFound || path.location + path.length > CFStringGetLength(text) ||
        !CFStringFindWithOptions(text, CFSTR(";"), path, 0, &found))
        return none;
    return CFRangeMake(found.location, path.location + path.length - found.location);
}

CFURLRef cf_url_without_parameters(CFURLRef url, CFStringRef *parameters)
{
    CFRange range = parameter_range(url);
    if (range.location == kCFNotFound) return NULL;
    CFMutableStringRef text = CFStringCreateMutableCopy(NULL, 0, CFURLGetString(url));
    if (parameters) *parameters = CFStringCreateWithSubstring(NULL, text, range);
    CFStringDelete(text, range);
    CFURLRef base = CFURLGetBaseURL(url), bare_base = base && !CFStringGetLength(text) ? cf_url_without_parameters(base, NULL) : NULL;
    CFURLRef bare = CFURLCreateWithString(NULL, text, bare_base ? bare_base : base);
    if (bare_base) CFRelease(bare_base);
    CFRelease(text);
    if (!bare && parameters) CFRelease(*parameters);
    return bare;
}

static CFURLRef with_parameters(CFURLRef url, CFStringRef parameters)
{
    if (!url) return NULL;
    CFRange around, path = CFURLGetByteRangeForComponent(url, kCFURLComponentPath, &around);
    CFMutableStringRef text = CFStringCreateMutableCopy(NULL, 0, CFURLGetString(url));
    CFIndex at = path.location == kCFNotFound ? around.location : path.location + path.length;
    if (at >= 0 && at <= CFStringGetLength(text)) CFStringInsert(text, at, parameters);
    CFURLRef made = CFURLCreateWithString(CFGetAllocator(url), text, CFURLGetBaseURL(url));
    CFRelease(text);
    CFRelease(url);
    return made;
}

/* run a call that makes a URL from the path of another one, keeping the parameters after the path */
CFURLRef cf_url_change_path(CFURLRef url, CFURLRef (^change)(CFURLRef))
{
    CFStringRef parameters;
    CFURLRef bare = cf_url_without_parameters(url, &parameters);
    if (!bare) return change(url);
    CFURLRef made = NULL;
    if (CFStringGetLength(CFURLGetString(bare))) made = with_parameters(change(bare), parameters);
    CFRelease(bare);
    CFRelease(parameters);
    return made;
}

BRIDGE(b_CFURLGetTypeID) { R32(c, (uint32_t)CFURLGetTypeID()); }

BRIDGE(b_CFURLCreateWithBytes)
{
    int32_t n = (int32_t)A(c, 2);
    RGIVE(c, A(c, 1) && n >= 0 ? CFURLCreateWithBytes(ALLOC(0), AP(c, 1), n, A(c, 3), CFA(c, 4)) : NULL);
}

BRIDGE(b_CFURLCreateData)
{
    CFURLRef u = obj(c, 1);
    RGIVE(c, u ? CFURLCreateData(ALLOC(0), u, A(c, 2), (Boolean)A(c, 3)) : NULL);
}

BRIDGE(b_CFURLCreateWithString)
{
    CFStringRef s = obj(c, 1);
    RGIVE(c, s ? CFURLCreateWithString(ALLOC(0), s, CFA(c, 2)) : NULL);
}

BRIDGE(b_CFURLCreateAbsoluteURLWithBytes)
{
    int32_t n = (int32_t)A(c, 2);
    Boolean compatible = (Boolean)A(c, 5);
    RGIVE(c, A(c, 1) && (compatible ? n >= 0 : n > 0) ? CFURLCreateAbsoluteURLWithBytes(ALLOC(0), AP(c, 1), n, A(c, 3), CFA(c, 4), compatible)
                                                      : NULL);
}

BRIDGE(b_CFURLCreateBookmarkDataFromAliasRecord)
{
    CFDataRef record = CFA(c, 1), bookmark = NULL;
    char path[PATH_MAX];
    if (record && s32_alias_record_target(CFDataGetBytePtr(record), (uint32_t)CFDataGetLength(record), NULL, path, sizeof(path))) {
        CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, (CFIndex)strlen(path), false);
        if (url) {
            bookmark = CFURLCreateBookmarkData(ALLOC(0), url, 0, NULL, NULL, NULL);
            CFRelease(url);
        }
    }
    if (!bookmark && record) bookmark = CFURLCreateBookmarkDataFromAliasRecord(ALLOC(0), record);
    RGIVE(c, bookmark);
}

BRIDGE(b_CFURLCreateWithFileSystemPath)
{
    CFStringRef s = obj(c, 1);
    RGIVE(c, s ? cf_path_url(CFURLCreateWithFileSystemPath(ALLOC(0), s, (CFURLPathStyle)A(c, 2), (Boolean)A(c, 3))) : NULL);
}

BRIDGE(b_CFURLCreateWithFileSystemPathRelativeToBase)
{
    CFStringRef s = obj(c, 1);
    RGIVE(c, s ? cf_path_url(CFURLCreateWithFileSystemPathRelativeToBase(ALLOC(0), s, (CFURLPathStyle)A(c, 2),
                                                                         (Boolean)A(c, 3), CFA(c, 4)))
             : NULL);
}

BRIDGE(b_CFURLCreateFromFileSystemRepresentation)
{
    int32_t n = (int32_t)A(c, 2);
    RGIVE(c, A(c, 1) && n >= 0 ? cf_path_url(CFURLCreateFromFileSystemRepresentation(ALLOC(0), AP(c, 1), n, (Boolean)A(c, 3)))
                             : NULL);
}

BRIDGE(b_CFURLCreateFromFileSystemRepresentationRelativeToBase)
{
    int32_t n = (int32_t)A(c, 2);
    RCF(c, A(c, 1) && n >= 0
               ? cf_path_url(CFURLCreateFromFileSystemRepresentationRelativeToBase(ALLOC(0), AP(c, 1), n, (Boolean)A(c, 3),
                                                                                   CFA(c, 4)))
               : NULL);
}

BRIDGE(b_CFURLGetFileSystemRepresentation)
{
    CFURLRef u = obj(c, 0);
    int32_t size = (int32_t)A(c, 3);
    int ok = u && A(c, 2) && size > 0 && CFURLGetFileSystemRepresentation(u, (Boolean)A(c, 1), AP(c, 2), size);
    if (ok) s32_show_folder(AP(c, 2), (size_t)size);
    RBOOL(c, ok);
}

#define URL_GETTER(name, call) \
    BRIDGE(b_##name) \
    { \
        CFURLRef u = obj(c, 0); \
        RCF(c, u ? call(u) : NULL); \
    }

#define URL_COPY(name, call) \
    BRIDGE(b_##name) \
    { \
        CFURLRef u = obj(c, 0); \
        RGIVE(c, u ? call(u) : NULL); \
    }

#define URL_PATH_COPY(name) \
    BRIDGE(b_##name) \
    { \
        CFURLRef u = obj(c, 0), bare = u ? cf_url_without_parameters(u, NULL) : NULL; \
        RGIVE(c, u ? name(bare ? bare : u) : NULL); \
        if (bare) CFRelease(bare); \
    }

URL_COPY(CFURLCopyAbsoluteURL, CFURLCopyAbsoluteURL)
URL_GETTER(CFURLGetString, CFURLGetString)
URL_GETTER(CFURLGetBaseURL, CFURLGetBaseURL)
URL_COPY(CFURLCopyScheme, CFURLCopyScheme)
URL_COPY(CFURLCopyNetLocation, CFURLCopyNetLocation)
URL_PATH_COPY(CFURLCopyPath)

BRIDGE(b_CFURLCopyResourceSpecifier)
{
    CFURLRef u = obj(c, 0);
    CFRange range = u ? parameter_range(u) : CFRangeMake(kCFNotFound, 0);
    if (range.location == kCFNotFound) {
        RGIVE(c, u ? CFURLCopyResourceSpecifier(u) : NULL);
        return;
    }
    CFStringRef text = CFURLGetString(u);
    RGIVE(c, CFStringCreateWithSubstring(NULL, text, CFRangeMake(range.location, CFStringGetLength(text) - range.location)));
}

URL_COPY(CFURLCopyHostName, CFURLCopyHostName)
URL_COPY(CFURLCopyUserName, CFURLCopyUserName)
URL_COPY(CFURLCopyPassword, CFURLCopyPassword)
URL_PATH_COPY(CFURLCopyLastPathComponent)
URL_PATH_COPY(CFURLCopyPathExtension)

BRIDGE(b_CFURLCanBeDecomposed)
{
    CFURLRef u = obj(c, 0);
    RBOOL(c, u && CFURLCanBeDecomposed(u));
}

BRIDGE(b_CFURLHasDirectoryPath)
{
    CFURLRef u = obj(c, 0);
    CFURLRef bare = u ? cf_url_without_parameters(u, NULL) : NULL;
    RBOOL(c, u && CFURLHasDirectoryPath(bare ? bare : u));
    if (bare) CFRelease(bare);
}

BRIDGE(b_CFURLGetPortNumber)
{
    CFURLRef u = obj(c, 0);
    R32(c, u ? (uint32_t)CFURLGetPortNumber(u) : (uint32_t)-1);
}

BRIDGE(b_CFURLCopyStrictPath)
{
    CFURLRef u = obj(c, 0);
    Boolean absolute = false;
    CFURLRef bare = u ? cf_url_without_parameters(u, NULL) : NULL;
    CFStringRef s = u ? CFURLCopyStrictPath(bare ? bare : u, &absolute) : NULL;
    if (bare) CFRelease(bare);
    if (A(c, 1)) gw8(A(c, 1), absolute);
    RGIVE(c, s);
}

BRIDGE(b_CFURLCopyFileSystemPath)
{
    CFURLRef u = obj(c, 0);
    CFURLRef bare = u ? cf_url_without_parameters(u, NULL) : NULL;
    RGIVE(c, u ? cf_copy_file_system_path(bare ? bare : u, (CFURLPathStyle)A(c, 1)) : NULL);
    if (bare) CFRelease(bare);
}

BRIDGE(b_CFURLCopyParameterString)
{
    CFURLRef u = obj(c, 0);
    CFStringRef parameters = NULL, leave = CFA(c, 1);
    CFURLRef bare = u ? cf_url_without_parameters(u, &parameters) : NULL;
    if (!bare) {
        RGIVE(c, NULL);
        return;
    }
    CFStringRef raw = CFStringCreateWithSubstring(NULL, parameters, CFRangeMake(1, CFStringGetLength(parameters) - 1));
    RGIVE(c, leave ? CFURLCreateStringByReplacingPercentEscapes(NULL, raw, leave) : CFRetain(raw));
    CFRelease(raw);
    CFRelease(parameters);
    CFRelease(bare);
}

BRIDGE(b_CFURLCopyQueryString)
{
    CFURLRef u = obj(c, 0);
    RGIVE(c, u ? CFURLCopyQueryString(u, CFA(c, 1)) : NULL);
}

BRIDGE(b_CFURLCopyFragment)
{
    CFURLRef u = obj(c, 0);
    RGIVE(c, u ? CFURLCopyFragment(u, CFA(c, 1)) : NULL);
}

BRIDGE(b_CFURLCreateCopyAppendingPathComponent)
{
    CFURLRef u = obj(c, 1);
    CFStringRef s = obj(c, 2);
    RGIVE(c, u && s ? cf_url_change_path(u, ^(CFURLRef p) { return CFURLCreateCopyAppendingPathComponent(ALLOC(0), p, s, (Boolean)A(c, 3)); }) : NULL);
}

BRIDGE(b_CFURLCreateCopyDeletingLastPathComponent)
{
    CFURLRef u = obj(c, 1);
    RGIVE(c, u ? cf_url_change_path(u, ^(CFURLRef p) { return CFURLCreateCopyDeletingLastPathComponent(ALLOC(0), p); }) : NULL);
}

BRIDGE(b_CFURLCreateCopyAppendingPathExtension)
{
    CFURLRef u = obj(c, 1);
    CFStringRef s = obj(c, 2);
    RGIVE(c, u && s ? cf_url_change_path(u, ^(CFURLRef p) { return CFURLCreateCopyAppendingPathExtension(ALLOC(0), p, s); }) : NULL);
}

BRIDGE(b_CFURLCreateCopyDeletingPathExtension)
{
    CFURLRef u = obj(c, 1);
    RGIVE(c, u ? cf_url_change_path(u, ^(CFURLRef p) { return CFURLCreateCopyDeletingPathExtension(ALLOC(0), p); }) : NULL);
}

BRIDGE(b_CFURLGetBytes)
{
    CFURLRef u = obj(c, 0);
    R32(c, u ? cf_clamp_index(CFURLGetBytes(u, A(c, 1) ? AP(c, 1) : NULL, (int32_t)A(c, 2))) : (uint32_t)-1);
}

BRIDGE(b_CFURLGetByteRangeForComponent)
{
    CFURLRef u = obj(c, 0);
    CFRange with = CFRangeMake(kCFNotFound, 0);
    CFRange r = u ? CFURLGetByteRangeForComponent(u, (CFURLComponentType)A(c, 1), &with) : CFRangeMake(kCFNotFound, 0);
    uint32_t part = A(c, 1);
    CFRange parameters = u ? parameter_range(u) : CFRangeMake(kCFNotFound, 0);
    if (u && part == kCFURLComponentParameterString) {
        CFRange around, path = CFURLGetByteRangeForComponent(u, kCFURLComponentPath, &around);
        CFIndex end = path.location == kCFNotFound ? around.location : path.location + path.length;
        with = CFRangeMake(end, 0);
        if (parameters.location != kCFNotFound) {
            r = CFRangeMake(parameters.location + 1, parameters.length - 1);
            with = CFRangeMake(parameters.location, parameters.length + (around.location + around.length > end));
        }
    } else if (parameters.location != kCFNotFound && part == kCFURLComponentPath) {
        r.length = parameters.location - r.location;
        with.length = parameters.location + 1 - with.location;
        if (!r.length) r.location = kCFNotFound, with.length = 0;
    } else if (parameters.location != kCFNotFound && part == kCFURLComponentResourceSpecifier) {
        CFIndex end = CFStringGetLength(CFURLGetString(u));
        r = CFRangeMake(parameters.location + 1, end - parameters.location - 1);
        with = CFRangeMake(parameters.location, end - parameters.location);
    }
    gw_range(A(c, 2), with);
    RRANGE(c, r);
}

BRIDGE(b_CFURLCreateStringByReplacingPercentEscapes)
{
    CFStringRef s = obj(c, 1);
    RGIVE(c, s ? CFURLCreateStringByReplacingPercentEscapes(ALLOC(0), s, CFA(c, 2)) : NULL);
}

BRIDGE(b_CFURLCreateStringByReplacingPercentEscapesUsingEncoding)
{
    CFStringRef s = obj(c, 1);
    RGIVE(c, s ? CFURLCreateStringByReplacingPercentEscapesUsingEncoding(ALLOC(0), s, CFA(c, 2), A(c, 3)) : NULL);
}

BRIDGE(b_CFURLCreateStringByAddingPercentEscapes)
{
    CFStringRef s = obj(c, 1);
    RGIVE(c, s ? CFURLCreateStringByAddingPercentEscapes(ALLOC(0), s, CFA(c, 2), CFA(c, 3), A(c, 4)) : NULL);
}

static CFURLRef copy_mapped(CFURLRef url, const char *(*map)(const char *))
{
    char path[PATH_MAX];
    if (!url || !CFURLGetFileSystemRepresentation(url, true, (UInt8 *)path, sizeof(path))) return NULL;
    const char *mapped = map(path);
    if (mapped == path) return NULL;
    return CFURLCreateFromFileSystemRepresentation(kCFAllocatorSystemDefault, (const UInt8 *)mapped,
                                                   (CFIndex)strlen(mapped), false);
}

CFURLRef cf_copy_system_file_url(CFURLRef url) { return copy_mapped(url, s32_read_file); }
CFURLRef cf_copy_new_file_url(CFURLRef url) { return copy_mapped(url, s32_new_file); }

BRIDGE(b_CFURLCreateDataAndPropertiesFromResource)
{
    CFURLRef u = obj(c, 1);
    CFDataRef data = NULL;
    CFDictionaryRef properties = NULL;
    SInt32 error = 0;
    CFURLRef system = cf_copy_system_file_url(u);
    Boolean ok = u && CFURLCreateDataAndPropertiesFromResource(ALLOC(0), system ? system : u, A(c, 2) ? &data : NULL,
                                                               A(c, 3) ? &properties : NULL, CFA(c, 4), &error);
    if (system) CFRelease(system);
    if (!u) error = kCFURLUnknownError;
    if (A(c, 2)) gw32(A(c, 2), s32_cf_to_guest(data));
    if (A(c, 3)) gw32(A(c, 3), s32_cf_to_guest(properties));
    if (A(c, 5)) gw32(A(c, 5), (uint32_t)error);
    RBOOL(c, ok);
}

BRIDGE(b_CFURLWriteDataAndPropertiesToResource)
{
    CFURLRef u = obj(c, 0);
    SInt32 error = 0;
    CFURLRef file = cf_copy_new_file_url(u);
    Boolean ok = u && CFURLWriteDataAndPropertiesToResource(file ? file : u, CFA(c, 1), CFA(c, 2), &error);
    if (file) CFRelease(file);
    if (A(c, 3)) gw32(A(c, 3), (uint32_t)error);
    RBOOL(c, ok);
}

BRIDGE(b_CFURLDestroyResource)
{
    CFURLRef u = obj(c, 0);
    SInt32 error = 0;
    CFURLRef file = cf_copy_system_file_url(u);
    Boolean ok = u && CFURLDestroyResource(file ? file : u, &error);
    if (file) CFRelease(file);
    if (A(c, 1)) gw32(A(c, 1), (uint32_t)error);
    RBOOL(c, ok);
}

BRIDGE(b_CFURLCreatePropertyFromResource)
{
    CFURLRef u = obj(c, 1);
    CFStringRef p = obj(c, 2);
    SInt32 error = 0;
    CFURLRef file = cf_copy_system_file_url(u);
    CFTypeRef v = u && p ? CFURLCreatePropertyFromResource(ALLOC(0), file ? file : u, p, &error) : NULL;
    if (file) CFRelease(file);
    if (v && CFEqual(p, kCFURLFileDirectoryContents) && CFGetTypeID(v) == CFArrayGetTypeID())
        v = s32_folder_order(v);
    if (A(c, 3)) gw32(A(c, 3), (uint32_t)error);
    RGIVE(c, v);
}

BRIDGE(b_CFURLResourceIsReachable)
{
    CFURLRef u = obj(c, 0);
    CFErrorRef error = NULL;
    Boolean ok = u && CFURLResourceIsReachable(u, &error);
    if (A(c, 1)) gw32(A(c, 1), s32_cf_to_guest(error));
    else if (error) CFRelease(error);
    RBOOL(c, ok);
}

BRIDGE(b_CFURLCopyResourcePropertyForKey)
{
    CFURLRef u = obj(c, 0);
    CFStringRef key = obj(c, 1);
    CFTypeRef value = NULL;
    CFErrorRef error = NULL;
    Boolean ok = u && key && CFURLCopyResourcePropertyForKey(u, key, &value, &error);
    if (ok && value && CFGetTypeID(value) == CFURLGetTypeID()) value = cf_path_url(value);
    if (A(c, 2)) gw32(A(c, 2), s32_cf_to_guest(value));
    else if (value) CFRelease(value);
    if (A(c, 3)) gw32(A(c, 3), s32_cf_to_guest(error));
    else if (error) CFRelease(error);
    RBOOL(c, ok);
}

/* These two find out where a file is, and so what a link names. */
BRIDGE(b_CFURLCreateFilePathURL)
{
    CFURLRef u = obj(c, 1);
    CFErrorRef error = NULL;
    CFURLRef made = u ? cf_path_url_for(u, CFURLCreateFilePathURL(ALLOC(0), u, &error)) : NULL;
    if (A(c, 2)) gw32(A(c, 2), s32_cf_to_guest(error));
    else if (error) CFRelease(error);
    RGIVE(c, made);
}

BRIDGE(b_CFURLCreateByResolvingBookmarkData)
{
    CFDataRef bookmark = obj(c, 1);
    CFErrorRef error = NULL;
    Boolean stale = false;
    CFURLRef made = bookmark ? cf_path_url(CFURLCreateByResolvingBookmarkData(ALLOC(0), bookmark, A(c, 2), CFA(c, 3), CFA(c, 4), &stale, &error))
                             : NULL;
    if (A(c, 5)) gw8(A(c, 5), stale);
    if (A(c, 6)) gw32(A(c, 6), s32_cf_to_guest(error));
    else if (error) CFRelease(error);
    RGIVE(c, made);
}

static CFStringRef user_name(int full)
{
    struct passwd *pw = getpwuid(geteuid() ? geteuid() : getuid());
    const char *name = pw ? (full ? pw->pw_gecos : pw->pw_name) : NULL;
    if (!name || !*name) name = getenv("USER");
    return CFStringCreateWithCString(cf_guest_allocator(), name ? name : "", kCFStringEncodingUTF8);
}

static CFURLRef home_url(CFAllocatorRef allocator)
{
    const char *home = s32_home();
    if (!home || !*home) {
        struct passwd *pw = getpwuid(getuid());
        home = pw && pw->pw_dir ? pw->pw_dir : "/";
    }
    return cf_path_url(CFURLCreateFromFileSystemRepresentation(allocator, (const UInt8 *)home, (CFIndex)strlen(home), true));
}

BRIDGE(b_CFCopyHomeDirectoryURL) { RGIVE(c, home_url(cf_guest_allocator())); }

BRIDGE(b_CFCopyHomeDirectoryURLForUser)
{
    CFStringRef user = CFA(c, 0);
    CFStringRef me = user_name(0);
    int self = !user || (me && CFEqual(user, me));
    if (me) CFRelease(me);
    RCF(c, self ? home_url(cf_guest_allocator()) : NULL);
}

BRIDGE(b_CFCopyUserName) { RGIVE(c, user_name(0)); }
BRIDGE(b_CFCopyFullUserName) { RGIVE(c, user_name(1)); }

#define CONST_OBJECT(sym) \
    static void init_##sym(uint32_t a) \
    { \
        cf_make_immortal(sym); \
        gw32(a, s32_cf_to_guest(sym)); \
    }
#define CONST_DEF(sym) BDATA("_" #sym, 4, init_##sym),

#define CONSTANTS(X) \
    X(kCFURLFileExists) X(kCFURLFileDirectoryContents) X(kCFURLFileLength) X(kCFURLFileLastModificationTime) \
    X(kCFURLFilePOSIXMode) X(kCFURLFileOwnerID) X(kCFURLHTTPStatusCode) X(kCFURLHTTPStatusLine) X(kCFURLNameKey) \
    X(kCFURLLocalizedNameKey) X(kCFURLIsRegularFileKey) X(kCFURLIsDirectoryKey) X(kCFURLIsSymbolicLinkKey) \
    X(kCFURLIsVolumeKey) X(kCFURLIsPackageKey) X(kCFURLIsHiddenKey) X(kCFURLContentModificationDateKey) \
    X(kCFURLCreationDateKey) X(kCFURLFileSizeKey)

CONSTANTS(CONST_OBJECT)

static const struct bridge_def defs[] = {
    CONSTANTS(CONST_DEF)
    BFN("_CFURLGetTypeID", b_CFURLGetTypeID),
    BFN("_CFURLCreateWithBytes", b_CFURLCreateWithBytes),
    BFN("_CFURLCreateData", b_CFURLCreateData),
    BFN("_CFURLCreateWithString", b_CFURLCreateWithString),
    BFN("_CFURLCreateAbsoluteURLWithBytes", b_CFURLCreateAbsoluteURLWithBytes),
    BFN("_CFURLCreateBookmarkDataFromAliasRecord", b_CFURLCreateBookmarkDataFromAliasRecord),
    BFN("_CFURLCreateWithFileSystemPath", b_CFURLCreateWithFileSystemPath),
    BFN("_CFURLCreateWithFileSystemPathRelativeToBase", b_CFURLCreateWithFileSystemPathRelativeToBase),
    BFN("_CFURLCreateFromFileSystemRepresentation", b_CFURLCreateFromFileSystemRepresentation),
    BFN("_CFURLCreateFromFileSystemRepresentationRelativeToBase", b_CFURLCreateFromFileSystemRepresentationRelativeToBase),
    BFN("_CFURLGetFileSystemRepresentation", b_CFURLGetFileSystemRepresentation),
    BFN("_CFURLCopyAbsoluteURL", b_CFURLCopyAbsoluteURL),
    BFN("_CFURLGetString", b_CFURLGetString),
    BFN("_CFURLGetBaseURL", b_CFURLGetBaseURL),
    BFN("_CFURLCopyScheme", b_CFURLCopyScheme),
    BFN("_CFURLCopyNetLocation", b_CFURLCopyNetLocation),
    BFN("_CFURLCopyPath", b_CFURLCopyPath),
    BFN("_CFURLCopyResourceSpecifier", b_CFURLCopyResourceSpecifier),
    BFN("_CFURLCopyHostName", b_CFURLCopyHostName),
    BFN("_CFURLCopyUserName", b_CFURLCopyUserName),
    BFN("_CFURLCopyPassword", b_CFURLCopyPassword),
    BFN("_CFURLCopyLastPathComponent", b_CFURLCopyLastPathComponent),
    BFN("_CFURLCopyPathExtension", b_CFURLCopyPathExtension),
    BFN("_CFURLCanBeDecomposed", b_CFURLCanBeDecomposed),
    BFN("_CFURLHasDirectoryPath", b_CFURLHasDirectoryPath),
    BFN("_CFURLGetPortNumber", b_CFURLGetPortNumber),
    BFN("_CFURLCopyStrictPath", b_CFURLCopyStrictPath),
    BFN("_CFURLCopyFileSystemPath", b_CFURLCopyFileSystemPath),
    BFN("_CFURLCopyParameterString", b_CFURLCopyParameterString),
    BFN("_CFURLCopyQueryString", b_CFURLCopyQueryString),
    BFN("_CFURLCopyFragment", b_CFURLCopyFragment),
    BFN("_CFURLCreateCopyAppendingPathComponent", b_CFURLCreateCopyAppendingPathComponent),
    BFN("_CFURLCreateCopyDeletingLastPathComponent", b_CFURLCreateCopyDeletingLastPathComponent),
    BFN("_CFURLCreateCopyAppendingPathExtension", b_CFURLCreateCopyAppendingPathExtension),
    BFN("_CFURLCreateCopyDeletingPathExtension", b_CFURLCreateCopyDeletingPathExtension),
    BFN("_CFURLGetBytes", b_CFURLGetBytes),
    BFN("_CFURLGetByteRangeForComponent", b_CFURLGetByteRangeForComponent),
    BFN("_CFURLCreateStringByReplacingPercentEscapes", b_CFURLCreateStringByReplacingPercentEscapes),
    BFN("_CFURLCreateStringByReplacingPercentEscapesUsingEncoding", b_CFURLCreateStringByReplacingPercentEscapesUsingEncoding),
    BFN("_CFURLCreateStringByAddingPercentEscapes", b_CFURLCreateStringByAddingPercentEscapes),
    BFN("_CFURLCreateDataAndPropertiesFromResource", b_CFURLCreateDataAndPropertiesFromResource),
    BFN("_CFURLWriteDataAndPropertiesToResource", b_CFURLWriteDataAndPropertiesToResource),
    BFN("_CFURLDestroyResource", b_CFURLDestroyResource),
    BFN("_CFURLCreatePropertyFromResource", b_CFURLCreatePropertyFromResource),
    BFN("_CFURLResourceIsReachable", b_CFURLResourceIsReachable),
    BFN("_CFURLCopyResourcePropertyForKey", b_CFURLCopyResourcePropertyForKey),
    BFN("_CFURLCreateFilePathURL", b_CFURLCreateFilePathURL),
    BFN("_CFURLCreateByResolvingBookmarkData", b_CFURLCreateByResolvingBookmarkData),
    BFN("_CFCopyHomeDirectoryURL", b_CFCopyHomeDirectoryURL),
    BFN("_CFCopyHomeDirectoryURLForUser", b_CFCopyHomeDirectoryURLForUser),
    BFN("_CFCopyUserName", b_CFCopyUserName),
    BFN("_CFCopyFullUserName", b_CFCopyFullUserName),
};

void cf_url_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
