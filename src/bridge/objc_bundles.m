/* NSBundle's loading, for the program's i386 bundles: Foundation can only load what this Mac's processor runs */
#import <Foundation/Foundation.h>
#import <objc/runtime.h>

#include <mach-o/loader.h>

#include "../loader/loader.h"
#include "bridge.h"
#include "cf.h"
#include "objc.h"
#include "objc_internal.h"

enum kind { THEIRS, OURS, MAIN, UNFIT };

static CFBundleRef cf_bundle(NSBundle *bundle)
{
    static char key;
    CFBundleRef held = (CFBundleRef)objc_getAssociatedObject(bundle, &key);
    if (held) return held;
    CFBundleRef found = CFBundleCreate(NULL, (CFURLRef)[bundle bundleURL]);
    if (!found) return NULL;
    cf_bundle_created(found);
    objc_setAssociatedObject(bundle, &key, (id)found, OBJC_ASSOCIATION_RETAIN);
    CFRelease(found);
    return found;
}

static enum kind kind_of(NSBundle *bundle)
{
    if (bundle == [NSBundle mainBundle]) return MAIN;
    NSString *path = [[bundle executablePath] stringByResolvingSymlinksInPath];
    if (!path || loader_is_system_path([path fileSystemRepresentation])) return THEIRS;
    NSString *home = [[[[NSBundle mainBundle] bundlePath] stringByResolvingSymlinksInPath] stringByAppendingString:@"/"];
    int inside = [path hasPrefix:home];
    if (!loader_file_has_i386([path fileSystemRepresentation])) return inside ? UNFIT : THEIRS;
#if defined(__aarch64__)
    NSInteger native = NSBundleExecutableArchitectureARM64;
#else
    NSInteger native = NSBundleExecutableArchitectureX86_64;
#endif
    return inside || ![[bundle executableArchitectures] containsObject:@(native)] ? OURS : THEIRS;
}

/* in the order of the file */
static NSArray *class_names(const struct gimage *image)
{
    NSMutableArray *names = [NSMutableArray array];
    const struct gsection *modules = image ? loader_section(image, "__OBJC", "__module_info") : NULL;
    for (uint32_t at = modules ? modules->addr : 0; modules && at + 16 <= modules->addr + modules->size; at += 16) {
        uint32_t table = gr32(at + 12);
        for (uint32_t k = 0; table && k < gr16(table + 8); ++k) {
            const char *name = (const char *)gp(gr32(gr32(table + 12 + 4 * k) + 8));
            if (name) [names addObject:[NSString stringWithUTF8String:name]];
        }
    }
    return names;
}

static IMP original_load, original_load_error, original_preflight, original_unload, original_loaded, original_principal, original_named;

static BOOL refused(NSBundle *bundle, NSError **error)
{
    if (error) *error = [NSError errorWithDomain:NSCocoaErrorDomain code:NSExecutableArchitectureMismatchError
                                        userInfo:@{@"NSBundlePath": [bundle bundlePath]}];
    return NO;
}

static BOOL load_ours(NSBundle *bundle, NSError **error)
{
    CFBundleRef b = cf_bundle(bundle);
    int fresh = b && !cf_bundle_image(b);
    struct gimage *image = b ? cf_bundle_load(b) : NULL;
    if (!image) {
        if (error) *error = [NSError errorWithDomain:NSCocoaErrorDomain code:NSExecutableLinkError userInfo:@{@"NSBundlePath": [bundle bundlePath]}];
        return NO;
    }
    if (fresh) [[NSNotificationCenter defaultCenter] postNotificationName:NSBundleDidLoadNotification object:bundle
                                                                 userInfo:@{NSLoadedClasses: class_names(image)}];
    return YES;
}

static BOOL bundle_load_error(NSBundle *self, SEL _cmd, NSError **error)
{
    switch (kind_of(self)) {
    case MAIN: return YES;
    case OURS: return load_ours(self, error);
    case UNFIT: return refused(self, error);
    default: return ((BOOL (*)(id, SEL, NSError **))original_load_error)(self, _cmd, error);
    }
}

static BOOL bundle_load(NSBundle *self, SEL _cmd)
{
    if (kind_of(self) != THEIRS) return bundle_load_error(self, _cmd, NULL);
    return ((BOOL (*)(id, SEL))original_load)(self, _cmd);
}

static BOOL bundle_preflight(NSBundle *self, SEL _cmd, NSError **error)
{
    switch (kind_of(self)) {
    case MAIN: case OURS: return YES;
    case UNFIT: return refused(self, error);
    default: return ((BOOL (*)(id, SEL, NSError **))original_preflight)(self, _cmd, error);
    }
}

static BOOL bundle_loaded(NSBundle *self, SEL _cmd)
{
    switch (kind_of(self)) {
    case MAIN: return YES;
    case OURS: return cf_bundle(self) && cf_bundle_image(cf_bundle(self));
    default: return ((BOOL (*)(id, SEL))original_loaded)(self, _cmd);
    }
}

static BOOL bundle_unload(NSBundle *self, SEL _cmd)
{
    switch (kind_of(self)) {
    case MAIN: return NO;
    case OURS:
        if (cf_bundle(self)) cf_bundle_unload(cf_bundle(self));
        return YES;
    default: return ((BOOL (*)(id, SEL))original_unload)(self, _cmd);
    }
}

static Class class_in(NSBundle *bundle, NSString *name)
{
    struct gclass *found = name && [class_names(cf_bundle_image(cf_bundle(bundle))) containsObject:name] ? gclass_named([name UTF8String]) : NULL;
    return found ? objc_class_host(found->addr) : Nil;
}

static Class bundle_principal(NSBundle *self, SEL _cmd)
{
    if (kind_of(self) != OURS) return ((Class (*)(id, SEL))original_principal)(self, _cmd);
    if (!load_ours(self, NULL)) return Nil;
    NSString *name = [self objectForInfoDictionaryKey:@"NSPrincipalClass"];
    Class found = [name isKindOfClass:[NSString class]] ? class_in(self, name) : Nil;
    if (!found && [name isKindOfClass:[NSString class]]) found = NSClassFromString(name);
    return found ? found : class_in(self, [class_names(cf_bundle_image(cf_bundle(self))) firstObject]);
}

static Class bundle_named(NSBundle *self, SEL _cmd, NSString *name)
{
    if (kind_of(self) != OURS) return ((Class (*)(id, SEL, NSString *))original_named)(self, _cmd, name);
    return load_ours(self, NULL) ? class_in(self, name) : Nil;
}

static void open_bundle(const char *path)
{
    [NSBundle bundleWithPath:[NSString stringWithUTF8String:path]];
}

@interface NSBundle (S32Loaded)
@end

@implementation NSBundle (S32Loaded)
+ (NSBundle *)s32_bundleWithIdentifier:(NSString *)identifier
{
    CFBundleRef found = cf_bundle_with_identifier((CFStringRef)identifier);
    if (found && found == cf_main_bundle()) return [self mainBundle];
    NSURL *place = found ? [(NSURL *)CFBundleCopyBundleURL(found) autorelease] : nil;
    return (place ? [self bundleWithPath:[place path]] : nil) ?: [self bundleWithIdentifier:identifier];
}

+ (NSArray *)s32_allFrameworks
{
    cf_bundle_open_frameworks(open_bundle);
    return [self allFrameworks];
}
@end

static IMP replace(SEL sel, IMP with)
{
    Method m = class_getInstanceMethod([NSBundle class], sel);
    return m ? method_setImplementation(m, with) : NULL;
}

void objc_bundles_install(void)
{
    original_load = replace(@selector(load), (IMP)bundle_load);
    original_load_error = replace(@selector(loadAndReturnError:), (IMP)bundle_load_error);
    original_preflight = replace(@selector(preflightAndReturnError:), (IMP)bundle_preflight);
    original_unload = replace(@selector(unload), (IMP)bundle_unload);
    original_loaded = replace(@selector(isLoaded), (IMP)bundle_loaded);
    original_principal = replace(@selector(principalClass), (IMP)bundle_principal);
    original_named = replace(@selector(classNamed:), (IMP)bundle_named);
}
