#include "security.h"
#include "cf.h"
#include "../loader/loader.h"

#include <Security/Security.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* A program that asks who signed it means itself, not the runtime. macOS checks the original program's own signature here, which
   also covers the Info.plist it was signed with: a patched app keeps that in Original, laid out like a bundle around the program. */

static SecCodeRef self;       /* this process, which the program is given */
static SecStaticCodeRef own;  /* what every question about it is answered from */
static int patched;           /* own is the original of a bundle that 32Silicon changed */
static pthread_once_t once = PTHREAD_ONCE_INIT;

static CFURLRef url_of(const char *path) { return CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, (CFIndex)strlen(path), false); }

static SecStaticCodeRef code_at(const char *path)
{
    int32_t type = CPU_TYPE_I386;
    CFNumberRef number = CFNumberCreate(NULL, kCFNumberSInt32Type, &type);
    const void *keys[] = {kSecCodeAttributeArchitecture}, *values[] = {number};
    CFDictionaryRef attributes = CFDictionaryCreate(NULL, keys, values, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFURLRef url = url_of(path);
    SecStaticCodeRef code = NULL;
    if (url) SecStaticCodeCreateWithPathAndAttributes(url, kSecCSDefaultFlags, attributes, &code);
    if (url) CFRelease(url);
    CFRelease(attributes);
    CFRelease(number);
    return code;
}

static void find_own(void)
{
    char program[PATH_MAX], original[PATH_MAX];
    if (!loader_main || !realpath(loader_main->path, program)) return;
    static const char *const places[] = {"Original", "../SharedSupport/32Silicon/Original"};
    for (int k = 0; k < 2 && !own; ++k) {
        snprintf(original, sizeof(original), "%.*s/%s", (int)(strrchr(program, '/') - program), program, places[k]);
        if (access(original, R_OK) == 0) own = code_at(original);
    }
    patched = own != NULL;
    if (!own) own = code_at(program);
    if (own) SecCodeCopySelf(kSecCSDefaultFlags, &self);
}

static int is_own(CFTypeRef code) { return code && (code == (CFTypeRef)self || code == (CFTypeRef)own); }

static const char *program_path(void) { return loader_process.executable_path ? loader_process.executable_path : loader_main->path; }

/* the bundle this program is in, or the program itself if it is in none */
static CFURLRef own_url(void)
{
    const char *path = program_path(), *end = strstr(path, ".app/Contents/MacOS/");
    char bundle[PATH_MAX];
    snprintf(bundle, sizeof(bundle), "%.*s", end ? (int)(end + 4 - path) : (int)strlen(path), path);
    return CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)bundle, (CFIndex)strlen(bundle), end != NULL);
}

static int same_file(CFURLRef a, CFURLRef b)
{
    char left[PATH_MAX], right[PATH_MAX], x[PATH_MAX], y[PATH_MAX];
    return CFURLGetFileSystemRepresentation(a, true, (UInt8 *)left, sizeof(left)) && realpath(left, x) &&
           CFURLGetFileSystemRepresentation(b, true, (UInt8 *)right, sizeof(right)) && realpath(right, y) && !strcmp(x, y);
}

static int is_patched_self(CFURLRef url)
{
    pthread_once(&once, find_own);
    if (!patched || !url || CFGetTypeID(url) != CFURLGetTypeID()) return 0;
    CFURLRef bundle = own_url();
    CFURLRef program = url_of(program_path());
    int same = (bundle && same_file(url, bundle)) || (program && same_file(url, program));
    if (bundle) CFRelease(bundle);
    if (program) CFRelease(program);
    return same;
}

BRIDGE(b_SecStaticCodeCreateWithPath)
{
    CFURLRef url = (CFURLRef)CFA(c, 0);
    SecStaticCodeRef code = NULL;
    OSStatus s = errSecSuccess;
    if (!A(c, 2)) s = errSecCSObjectRequired;
    else if (is_patched_self(url)) code = (SecStaticCodeRef)CFRetain(own);
    else s = SecStaticCodeCreateWithPath(url, A(c, 1), &code);
    if (code) gw32(A(c, 2), cf_give(code));
    R32(c, (uint32_t)s);
}

BRIDGE(b_SecStaticCodeCreateWithPathAndAttributes)
{
    CFURLRef url = (CFURLRef)CFA(c, 0);
    SecStaticCodeRef code = NULL;
    OSStatus s = errSecSuccess;
    if (!A(c, 3)) s = errSecCSObjectRequired;
    else if (is_patched_self(url)) code = (SecStaticCodeRef)CFRetain(own);
    else s = SecStaticCodeCreateWithPathAndAttributes(url, A(c, 1), (CFDictionaryRef)CFA(c, 2), &code);
    if (code) gw32(A(c, 3), cf_give(code));
    R32(c, (uint32_t)s);
}

BRIDGE(b_SecCodeCopyGuestWithAttributes)
{
    pthread_once(&once, find_own);
    CFDictionaryRef attributes = (CFDictionaryRef)CFA(c, 1);
    CFNumberRef pid = attributes && CFGetTypeID(attributes) == CFDictionaryGetTypeID() ? CFDictionaryGetValue(attributes, kSecGuestAttributePid) : NULL;
    int32_t value = 0;
    if (pid && CFGetTypeID(pid) == CFNumberGetTypeID()) CFNumberGetValue(pid, kCFNumberSInt32Type, &value);
    SecCodeRef code = NULL;
    OSStatus s = errSecSuccess;
    if (!A(c, 3)) s = errSecCSObjectRequired;
    else if (self && !A(c, 0) && value == getpid()) code = (SecCodeRef)CFRetain(self);
    else s = SecCodeCopyGuestWithAttributes((SecCodeRef)CFA(c, 0), attributes, A(c, 2), &code);
    if (code) gw32(A(c, 3), cf_give(code));
    R32(c, (uint32_t)s);
}

BRIDGE(b_SecCodeCopySelf)
{
    pthread_once(&once, find_own);
    if (self && !A(c, 0) && A(c, 1)) {
        gw32(A(c, 1), cf_give(CFRetain(self)));
        R32(c, errSecSuccess);
        return;
    }
    SecCodeRef code = NULL;
    OSStatus s = A(c, 1) ? SecCodeCopySelf(A(c, 0), &code) : errSecCSObjectRequired;
    if (code) gw32(A(c, 1), cf_give(code));
    R32(c, (uint32_t)s);
}

/* like the check of a running program, it leaves out the resources */
static OSStatus check(CFTypeRef code, SecCSFlags flags, SecRequirementRef requirement, CFErrorRef *error)
{
    if (is_own(code))
        return SecStaticCodeCheckValidityWithErrors(own, (flags & (SecCSFlags)kSecCSConsiderExpiration) | kSecCSDoNotValidateResources,
                                                    requirement, error);
    return SecCodeCheckValidityWithErrors((SecCodeRef)code, flags, requirement, error);
}

static OSStatus check_bundle(CFURLRef url, SecCSFlags flags, CFErrorRef *error)
{
    SecStaticCodeRef code = NULL;
    OSStatus s = url ? SecStaticCodeCreateWithPath(url, kSecCSDefaultFlags, &code) : errSecCSStaticCodeNotFound;
    if (code) {
        s = SecStaticCodeCheckValidityWithErrors(code, flags, NULL, error);
        CFRelease(code);
    }
    if (url) CFRelease(url);
    return s;
}

/* The signature 32Silicon gave the changed bundle covers its files. In an exported app, or a helper app that was changed with
   the one around it, that is the signature of the outer one. */
static OSStatus check_files(SecCSFlags flags, CFErrorRef *error)
{
    char real[PATH_MAX];
    const char *path = realpath(program_path(), real) ? real : program_path();
    const char *outer = strstr(path, ".app/"), *inner = strstr(path, ".app/Contents/MacOS/");
    int within = outer && inner && outer < inner;
    OSStatus s = check_bundle(own_url(), flags, within ? NULL : error);
    if (s == errSecSuccess || !within) return s;
    char around[PATH_MAX];
    snprintf(around, sizeof(around), "%.*s", (int)(outer + 4 - path), path);
    return check_bundle(url_of(around), flags | kSecCSCheckNestedCode, error);
}

static OSStatus check_static(CFTypeRef code, SecCSFlags flags, SecRequirementRef requirement, CFErrorRef *error)
{
    if (!code || !patched || code != (CFTypeRef)own)
        return SecStaticCodeCheckValidityWithErrors((SecStaticCodeRef)code, flags, requirement, error);
    SecCSFlags about_files = kSecCSDoNotValidateResources | kSecCSCheckNestedCode | kSecCSStrictValidate;
    OSStatus s = SecStaticCodeCheckValidityWithErrors(own, (flags & ~about_files) | kSecCSDoNotValidateResources, requirement, error);
    return s == errSecSuccess && !(flags & kSecCSDoNotValidateResources) ? check_files(flags, error) : s;
}

BRIDGE(b_SecStaticCodeCheckValidity)
{
    R32(c, (uint32_t)check_static(CFA(c, 0), A(c, 1), (SecRequirementRef)CFA(c, 2), NULL));
}

BRIDGE(b_SecStaticCodeCheckValidityWithErrors)
{
    CFErrorRef error = NULL;
    OSStatus s = check_static(CFA(c, 0), A(c, 1), (SecRequirementRef)CFA(c, 2), A(c, 3) ? &error : NULL);
    if (error) gw32(A(c, 3), cf_give(error));
    R32(c, (uint32_t)s);
}

BRIDGE(b_SecCodeCheckValidity)
{
    R32(c, (uint32_t)check(CFA(c, 0), A(c, 1), (SecRequirementRef)CFA(c, 2), NULL));
}

BRIDGE(b_SecCodeCheckValidityWithErrors)
{
    CFErrorRef error = NULL;
    OSStatus s = check(CFA(c, 0), A(c, 1), (SecRequirementRef)CFA(c, 2), A(c, 3) ? &error : NULL);
    if (error) gw32(A(c, 3), cf_give(error));
    R32(c, (uint32_t)s);
}

BRIDGE(b_SecCodeCopyStaticCode)
{
    CFTypeRef code = CFA(c, 0);
    SecStaticCodeRef other = NULL;
    OSStatus s = errSecSuccess;
    if (is_own(code)) other = (SecStaticCodeRef)CFRetain(own);
    else s = SecCodeCopyStaticCode((SecCodeRef)code, A(c, 1), &other);
    if (other) gw32(A(c, 2), cf_give(other));
    R32(c, (uint32_t)s);
}

BRIDGE(b_SecCodeCopyPath)
{
    CFTypeRef code = CFA(c, 0);
    CFURLRef url = NULL;
    OSStatus s = errSecSuccess;
    if (is_own(code)) {
        url = own_url();
    } else {
        s = SecCodeCopyPath((SecStaticCodeRef)code, A(c, 1), &url);
    }
    if (url) gw32(A(c, 2), cf_give(url));
    R32(c, (uint32_t)s);
}

BRIDGE(b_SecCodeCopySigningInformation)
{
    CFTypeRef code = CFA(c, 0);
    CFDictionaryRef information = NULL;
    OSStatus s = SecCodeCopySigningInformation(is_own(code) ? own : (SecStaticCodeRef)code, A(c, 1), A(c, 2) ? &information : NULL);
    if (information) gw32(A(c, 2), cf_give(information));
    R32(c, (uint32_t)s);
}

static const struct bridge_def defs[] = {
    BFN("_SecCodeCopySelf", b_SecCodeCopySelf),
    BFN("_SecCodeCheckValidity", b_SecCodeCheckValidity),
    BFN("_SecCodeCheckValidityWithErrors", b_SecCodeCheckValidityWithErrors),
    BFN("_SecCodeCopyStaticCode", b_SecCodeCopyStaticCode),
    BFN("_SecCodeCopyPath", b_SecCodeCopyPath),
    BFN("_SecCodeCopySigningInformation", b_SecCodeCopySigningInformation),
    BFN("_SecCodeCopyGuestWithAttributes", b_SecCodeCopyGuestWithAttributes),
    BFN("_SecStaticCodeCreateWithPath", b_SecStaticCodeCreateWithPath),
    BFN("_SecStaticCodeCreateWithPathAndAttributes", b_SecStaticCodeCreateWithPathAndAttributes),
    BFN("_SecStaticCodeCheckValidity", b_SecStaticCodeCheckValidity),
    BFN("_SecStaticCodeCheckValidityWithErrors", b_SecStaticCodeCheckValidityWithErrors),
};

void sec_code_register(void) { bridge_register(defs, sizeof(defs) / sizeof(defs[0])); }
