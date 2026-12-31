#import <Foundation/Foundation.h>
#import <objc/runtime.h>

#include "call.h"
#include "load.h"

#include <dlfcn.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <string.h>

/* Bundles with code for Intel: Foundation and CoreFoundation can only load what this Mac's processor runs. */

@interface X64ProcessInfoBeforeSwift : NSProcessInfo
@end
@implementation X64ProcessInfoBeforeSwift
+ (NSProcessInfo *)processInfo
{
    static id one;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ one = [[self alloc] init]; });
    return one;
}
- (NSOperatingSystemVersion)operatingSystemVersion { return (NSOperatingSystemVersion){10, 14, 3}; }
- (BOOL)isOperatingSystemAtLeastVersion:(NSOperatingSystemVersion)v
{
    return v.majorVersion < 10 || (v.majorVersion == 10 && (v.minorVersion < 14 || (v.minorVersion == 14 && v.patchVersion <= 3)));
}
@end

uint64_t x64_before_swift(void) { return (uint64_t)[X64ProcessInfoBeforeSwift class]; }

/* Without tagged pointers (main.c) Foundation makes some for method signatures all the same, and then the runtime does not
   know their class. */
static void repair_signatures(void)
{
    const uintptr_t *mask = dlsym(RTLD_DEFAULT, "objc_debug_taggedpointer_mask");
    Class *plain = dlsym(RTLD_DEFAULT, "objc_debug_taggedpointer_classes"), *more = dlsym(RTLD_DEFAULT, "objc_debug_taggedpointer_ext_classes");
    uintptr_t signature = (uintptr_t)[NSMethodSignature signatureWithObjCTypes:"v@:"];
    if (!mask || *mask || !plain || !more || !(signature >> 63) || (signature & 7) != 7) return;
    if (!plain[7]) plain[7] = objc_getClass("__NSUnrecognizedTaggedPointer");
    if (!more[signature >> 55 & 0xff]) more[signature >> 55 & 0xff] = [NSMethodSignature class];
}

/* The bundles around the program's libraries, so that they are found by their identifiers. They are kept. */
void x64_bundle_of(const char *path)
{
    static const char *const kinds[] = {".framework", ".bundle", ".plugin", ".xpc", ".app"};
    char folder[PATH_MAX];
    snprintf(folder, sizeof(folder), "%s", path);
    for (char *slash; (slash = strrchr(folder, '/')) && slash > folder;) {
        *slash = '\0';
        const char *dot = strrchr(folder, '.');
        for (unsigned k = 0; dot && k < sizeof(kinds) / sizeof(kinds[0]); ++k) {
            if (strcmp(dot, kinds[k])) continue;
            CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)folder, (CFIndex)strlen(folder), true);
            if (url && k < 4) CFBundleCreate(NULL, url);
            if (url) CFRelease(url);
            return;
        }
    }
}

static int intel_path(CFBundleRef b, char path[PATH_MAX])
{
    CFURLRef url = b && b != CFBundleGetMainBundle() ? CFBundleCopyExecutableURL(b) : NULL;
    if (!url) return 0;
    Boolean ok = CFURLGetFileSystemRepresentation(url, true, (UInt8 *)path, PATH_MAX);
    CFRelease(url);
    return ok && !x64_is_system(path) && x64_has_code(path);
}

static int is_intel(NSBundle *bundle, char path[PATH_MAX])
{
    NSString *executable = bundle == [NSBundle mainBundle] ? nil : [bundle executablePath];
    return executable && [executable getFileSystemRepresentation:path maxLength:PATH_MAX] && !x64_is_system(path) && x64_has_code(path);
}

static struct x64_image *loaded(const char *path)
{
    int there;
    return x64_loaded(path, NULL, &there);
}

static struct x64_image *load(const char *path, int *fresh)
{
    x64_loader_lock(1);
    struct x64_image *image = loaded(path);
    *fresh = !image;
    if (!image && (image = x64_load(path, x64_program, NULL))) x64_initialise(image);
    x64_loader_lock(0);
    return image;
}

static NSArray *class_names(const struct x64_image *image)
{
    NSMutableArray *names = [NSMutableArray array];
    static const char *const segments[] = {"__DATA", "__DATA_CONST"};
    for (unsigned k = 0; k < 2; ++k) {
        const struct section_64 *s = x64_section(image, segments[k], "__objc_classlist");
        for (uint64_t n = 0; s && n < s->size / 8; ++n) [names addObject:NSStringFromClass(((Class *)(s->addr + (uint64_t)image->slide))[n])];
    }
    return names;
}

static IMP before_load, before_load_error, before_preflight, before_unload, before_loaded, before_principal, before_named;

static BOOL load_error(NSBundle *self, SEL _cmd, NSError **error)
{
    char path[PATH_MAX];
    int fresh;
    if (!is_intel(self, path)) return ((BOOL (*)(id, SEL, NSError **))before_load_error)(self, _cmd, error);
    struct x64_image *image = load(path, &fresh);
    if (!image) {
        if (error) *error = [NSError errorWithDomain:NSCocoaErrorDomain code:NSExecutableLinkError
                                            userInfo:@{@"NSBundlePath": [self bundlePath], @"NSDebugDescription": @(x64_load_error)}];
        return NO;
    }
    if (fresh) [[NSNotificationCenter defaultCenter] postNotificationName:NSBundleDidLoadNotification object:self userInfo:@{NSLoadedClasses: class_names(image)}];
    return YES;
}

static BOOL just_load(NSBundle *self, SEL _cmd)
{
    char path[PATH_MAX];
    return is_intel(self, path) ? load_error(self, _cmd, NULL) : ((BOOL (*)(id, SEL))before_load)(self, _cmd);
}

static BOOL preflight(NSBundle *self, SEL _cmd, NSError **error)
{
    char path[PATH_MAX];
    return is_intel(self, path) || ((BOOL (*)(id, SEL, NSError **))before_preflight)(self, _cmd, error);
}

static BOOL is_loaded(NSBundle *self, SEL _cmd)
{
    char path[PATH_MAX];
    return is_intel(self, path) ? loaded(path) != NULL : ((BOOL (*)(id, SEL))before_loaded)(self, _cmd);
}

static BOOL unload(NSBundle *self, SEL _cmd)
{
    char path[PATH_MAX];
    return is_intel(self, path) ? NO : ((BOOL (*)(id, SEL))before_unload)(self, _cmd);
}

static Class named(NSBundle *self, SEL _cmd, NSString *name)
{
    char path[PATH_MAX];
    if (!is_intel(self, path)) return ((Class (*)(id, SEL, NSString *))before_named)(self, _cmd, name);
    if (!load_error(self, _cmd, NULL)) return Nil;
    return [class_names(loaded(path)) containsObject:name] ? NSClassFromString(name) : Nil;
}

static Class principal(NSBundle *self, SEL _cmd)
{
    char path[PATH_MAX];
    if (!is_intel(self, path)) return ((Class (*)(id, SEL))before_principal)(self, _cmd);
    if (!load_error(self, _cmd, NULL)) return Nil;
    NSString *name = [self objectForInfoDictionaryKey:@"NSPrincipalClass"];
    Class found = [name isKindOfClass:[NSString class]] ? NSClassFromString(name) : Nil;
    if (!found && (name = [class_names(loaded(path)) firstObject])) found = NSClassFromString(name);
    return found;
}

static IMP replace(Class class, SEL selector, IMP with)
{
    Method m = class_getInstanceMethod(class, selector);
    return m ? method_setImplementation(m, with) : NULL;
}

/* A task that starts an Intel program starts x64silicon with it. */
static IMP before_launch, before_launch_error;

static void prepare_task(NSTask *task)
{
    char here[PATH_MAX];
    uint32_t size = sizeof(here);
    NSString *program = [task launchPath];
    if (!program || !x64_is_intel([program fileSystemRepresentation]) || _NSGetExecutablePath(here, &size)) return;
    [task setArguments:[@[program] arrayByAddingObjectsFromArray:[task arguments] ?: @[]]];
    [task setLaunchPath:@(here)];
}

static void launch(NSTask *self, SEL _cmd)
{
    prepare_task(self);
    ((void (*)(id, SEL))before_launch)(self, _cmd);
}

static BOOL launch_error(NSTask *self, SEL _cmd, NSError **error)
{
    prepare_task(self);
    return ((BOOL (*)(id, SEL, NSError **))before_launch_error)(self, _cmd, error);
}

void x64_bundles_start(void)
{
    repair_signatures();
    Class task = NSClassFromString(@"NSConcreteTask");
    before_launch = replace(task, @selector(launch), (IMP)launch);
    before_launch_error = replace(task, @selector(launchAndReturnError:), (IMP)launch_error);
    before_load = replace([NSBundle class], @selector(load), (IMP)just_load);
    before_load_error = replace([NSBundle class], @selector(loadAndReturnError:), (IMP)load_error);
    before_preflight = replace([NSBundle class], @selector(preflightAndReturnError:), (IMP)preflight);
    before_unload = replace([NSBundle class], @selector(unload), (IMP)unload);
    before_loaded = replace([NSBundle class], @selector(isLoaded), (IMP)is_loaded);
    before_principal = replace([NSBundle class], @selector(principalClass), (IMP)principal);
    before_named = replace([NSBundle class], @selector(classNamed:), (IMP)named);
}

/* The functions of CoreFoundation */

static int give(struct x64_cpu *c, uint64_t value)
{
    c->r[X_RAX] = value;
    return 0;
}

static int run_load(struct x64_cpu *c)
{
    CFBundleRef b = (CFBundleRef)c->r[X_RDI];
    char path[PATH_MAX];
    int fresh;
    if (!intel_path(b, path)) return give(c, CFBundleLoadExecutable(b));
    return give(c, load(path, &fresh) != NULL);
}

static int run_load_error(struct x64_cpu *c)
{
    CFBundleRef b = (CFBundleRef)c->r[X_RDI];
    CFErrorRef *error = (CFErrorRef *)c->r[X_RSI];
    char path[PATH_MAX];
    int fresh;
    if (!intel_path(b, path)) return give(c, CFBundleLoadExecutableAndReturnError(b, error));
    if (load(path, &fresh)) return give(c, 1);
    if (error) *error = CFErrorCreate(NULL, kCFErrorDomainCocoa, NSExecutableLinkError, NULL);
    return give(c, 0);
}

static int run_preflight(struct x64_cpu *c)
{
    char path[PATH_MAX];
    CFBundleRef b = (CFBundleRef)c->r[X_RDI];
    return give(c, intel_path(b, path) || CFBundlePreflightExecutable(b, (CFErrorRef *)c->r[X_RSI]));
}

static int run_is_loaded(struct x64_cpu *c)
{
    char path[PATH_MAX];
    CFBundleRef b = (CFBundleRef)c->r[X_RDI];
    return give(c, intel_path(b, path) ? loaded(path) != NULL : CFBundleIsExecutableLoaded(b));
}

static int run_unload(struct x64_cpu *c)
{
    char path[PATH_MAX];
    CFBundleRef b = (CFBundleRef)c->r[X_RDI];
    if (!intel_path(b, path)) CFBundleUnloadExecutable(b);
    return 0;
}

static uint64_t symbol(CFBundleRef b, CFStringRef name, int data)
{
    char path[PATH_MAX], text[1024] = "_";
    int fresh;
    if (!name || !CFStringGetCString(name, text + 1, sizeof(text) - 1, kCFStringEncodingUTF8)) return 0;
    if (b == CFBundleGetMainBundle()) return x64_export(x64_program, text);
    if (intel_path(b, path)) {
        struct x64_image *image = load(path, &fresh);
        return image ? x64_export(image, text) : 0;
    }
    uint64_t found = x64_replaced(text);
    if (found) return found;
    found = (uint64_t)(data ? CFBundleGetDataPointerForName(b, name) : CFBundleGetFunctionPointerForName(b, name));
    return found && !data ? x64_by_name(text + 1, found) : found;
}

static int symbols(struct x64_cpu *c, int data)
{
    CFArrayRef names = (CFArrayRef)c->r[X_RSI];
    uint64_t *table = (uint64_t *)c->r[X_RDX];
    for (CFIndex k = 0; k < CFArrayGetCount(names); ++k) table[k] = symbol((CFBundleRef)c->r[X_RDI], CFArrayGetValueAtIndex(names, k), data);
    return 0;
}

static int run_function(struct x64_cpu *c) { return give(c, symbol((CFBundleRef)c->r[X_RDI], (CFStringRef)c->r[X_RSI], 0)); }
static int run_data(struct x64_cpu *c) { return give(c, symbol((CFBundleRef)c->r[X_RDI], (CFStringRef)c->r[X_RSI], 1)); }
static int run_functions(struct x64_cpu *c) { return symbols(c, 0); }
static int run_datas(struct x64_cpu *c) { return symbols(c, 1); }

const struct x64_replacement x64_bundle_functions[] = {
    {"_CFBundleLoadExecutable", run_load},
    {"_CFBundleLoadExecutableAndReturnError", run_load_error},
    {"_CFBundlePreflightExecutable", run_preflight},
    {"_CFBundleIsExecutableLoaded", run_is_loaded},
    {"_CFBundleUnloadExecutable", run_unload},
    {"_CFBundleGetFunctionPointerForName", run_function},
    {"_CFBundleGetDataPointerForName", run_data},
    {"_CFBundleGetFunctionPointersForNames", run_functions},
    {"_CFBundleGetDataPointersForNames", run_datas},
    {NULL, NULL},
};
