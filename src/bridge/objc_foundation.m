#include "objc_internal.h"
#include "handles.h"
#include "cf.h"
#include "panels.h"
#include "ui_threads.h"
#include "window.h"
#include "cgdisplay.h"
#include "cocoa_display.h"
#include "../log.h"
#include "../record.h"
#include "thread_alert.h"
#include "longtail.h"

#import <AppKit/AppKit.h>

#include <xlocale.h>
#include <dlfcn.h>
#include <mach-o/loader.h>
#include <libgen.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

const char *s32_guest_bundle_path(void)
{
    static char *path;
    static int done;
    if (done) return path;
    const char *exe = loader_process.executable_path;
    if (!exe) return NULL;
    done = 1;
    char copy[PATH_MAX];
    snprintf(copy, sizeof(copy), "%s", exe);
    char *slash = strrchr(copy, '/');
    if (!slash) return NULL;
    *slash = '\0';
    size_t n = strlen(copy);
    if (n >= 15 && !strcmp(copy + n - 15, "/Contents/MacOS")) {
        copy[n - 15] = '\0';
        path = strdup(copy);
    }
    return path;
}

static NSString *home_path(void)
{
    const char *home = s32_home();
    return home && home[0] ? [NSString stringWithUTF8String:home] : NSHomeDirectory();
}

static NSString *user_directory(NSSearchPathDirectory directory, BOOL expand)
{
    NSString *relative = nil;
    switch (directory) {
    case NSApplicationDirectory: relative = @"Applications"; break;
    case NSDemoApplicationDirectory: relative = @"Applications/Demos"; break;
    case NSDeveloperApplicationDirectory: relative = @"Developer/Applications"; break;
    case NSAdminApplicationDirectory: relative = @"Applications/Utilities"; break;
    case NSLibraryDirectory: relative = @"Library"; break;
    case NSDeveloperDirectory: relative = @"Developer"; break;
    case NSDocumentationDirectory: relative = @"Library/Documentation"; break;
    case NSDocumentDirectory: relative = @"Documents"; break;
    case NSAutosavedInformationDirectory: relative = @"Library/Autosave Information"; break;
    case NSDesktopDirectory: relative = @"Desktop"; break;
    case NSCachesDirectory: relative = @"Library/Caches"; break;
    case NSApplicationSupportDirectory: relative = @"Library/Application Support"; break;
    case NSDownloadsDirectory: relative = @"Downloads"; break;
    case NSInputMethodsDirectory: relative = @"Library/Input Methods"; break;
    case NSMoviesDirectory: relative = @"Movies"; break;
    case NSMusicDirectory: relative = @"Music"; break;
    case NSPicturesDirectory: relative = @"Pictures"; break;
    case NSSharedPublicDirectory: relative = @"Public"; break;
    case NSPreferencePanesDirectory: relative = @"Library/PreferencePanes"; break;
    case NSTrashDirectory: relative = @".Trash"; break;
    default: return nil;
    }
    return expand ? [home_path() stringByAppendingPathComponent:relative] : [@"~" stringByAppendingPathComponent:relative];
}

static NSArray *search_paths(NSSearchPathDirectory directory, NSSearchPathDomainMask domains, BOOL expand)
{
    NSMutableArray *result = [NSMutableArray array];
    NSSearchPathDirectory list[3] = {directory, 0, 0};
    int count = 1;
    if (directory == NSAllApplicationsDirectory) {
        list[0] = NSApplicationDirectory;
        list[1] = NSAdminApplicationDirectory;
        list[2] = NSDeveloperApplicationDirectory;
        count = 3;
    } else if (directory == NSAllLibrariesDirectory) {
        list[0] = NSLibraryDirectory;
        list[1] = NSDeveloperDirectory;
        count = 2;
    }
    if (domains & NSUserDomainMask) {
        for (int k = 0; k < count; ++k) {
            NSString *path = user_directory(list[k], expand);
            if (path) [result addObject:path];
        }
    }
    NSSearchPathDomainMask others = domains & ~NSUserDomainMask;
    if (others) [result addObjectsFromArray:NSSearchPathForDirectoriesInDomains(directory, others, expand)];
    return result;
}

@interface NSString (S32Home)
- (NSString *)s32_stringByExpandingTildeInPath;
- (NSString *)s32_stringByAbbreviatingWithTildeInPath;
@end

@implementation NSString (S32Home)
- (NSString *)s32_stringByExpandingTildeInPath
{
    if ([self isEqualToString:@"~"]) return home_path();
    if ([self hasPrefix:@"~/"]) return [home_path() stringByAppendingPathComponent:[self substringFromIndex:2]];
    return [self stringByExpandingTildeInPath];
}

- (NSString *)s32_stringByAbbreviatingWithTildeInPath
{
    NSString *home = home_path();
    if ([self isEqualToString:home]) return @"~";
    NSString *prefix = [home stringByAppendingString:@"/"];
    if ([self hasPrefix:prefix]) return [@"~/" stringByAppendingString:[self substringFromIndex:[prefix length]]];
    return self;
}
@end

static NSURL *path_url(NSURL *url)
{
    return url ? [(NSURL *)cf_path_url((CFURLRef)[url retain]) autorelease] : nil;
}

static NSArray *path_urls(NSArray *urls)
{
    return urls ? [(NSArray *)cf_path_urls((CFArrayRef)[urls retain]) autorelease] : nil;
}

@implementation NSURL (S32Path)
+ (NSURL *)s32_fileURLWithPath:(NSString *)path
{
    return path_url([self fileURLWithPath:path]);
}

+ (NSURL *)s32_fileURLWithPath:(NSString *)path isDirectory:(BOOL)directory
{
    return path_url([self fileURLWithPath:path isDirectory:directory]);
}

- (id)s32_initFileURLWithPath:(NSString *)path
{
    return (id)cf_path_url((CFURLRef)[self initFileURLWithPath:path]);
}

- (id)s32_initFileURLWithPath:(NSString *)path isDirectory:(BOOL)directory
{
    return (id)cf_path_url((CFURLRef)[self initFileURLWithPath:path isDirectory:directory]);
}

- (NSString *)s32_parameterString
{
    CFStringRef parameters;
    CFURLRef bare = cf_url_without_parameters((CFURLRef)self, &parameters);
    if (!bare) return nil;
    CFRelease(bare);
    return [[(NSString *)parameters autorelease] substringFromIndex:1];
}

#define URL_PATH_PART(name) \
    - (NSString *)s32_##name \
    { \
        CFURLRef bare = cf_url_without_parameters((CFURLRef)self, NULL); \
        return objc_shown_path(bare ? [[(NSURL *)bare autorelease] name] : [self name]); \
    }
URL_PATH_PART(path)
URL_PATH_PART(relativePath)
URL_PATH_PART(lastPathComponent)
URL_PATH_PART(pathExtension)

- (NSURL *)s32_changePath:(NSURL *(^)(NSURL *))change
{
    return [(NSURL *)cf_url_change_path((CFURLRef)self, ^(CFURLRef url) { return (CFURLRef)[change((NSURL *)url) retain]; }) autorelease];
}

- (NSURL *)s32_URLByAppendingPathComponent:(NSString *)name
{
    return [self s32_changePath:^(NSURL *url) { return [url URLByAppendingPathComponent:name]; }];
}

- (NSURL *)s32_URLByAppendingPathExtension:(NSString *)name
{
    return [self s32_changePath:^(NSURL *url) { return [url URLByAppendingPathExtension:name]; }];
}

- (NSURL *)s32_URLByDeletingLastPathComponent
{
    return [self s32_changePath:^(NSURL *url) { return [url URLByDeletingLastPathComponent]; }];
}

- (NSURL *)s32_URLByDeletingPathExtension
{
    return [self s32_changePath:^(NSURL *url) { return [url URLByDeletingPathExtension]; }];
}

- (NSURL *)s32_URLByStandardizingPath { return path_url([self URLByStandardizingPath]); }
- (NSURL *)s32_filePathURL { return [(NSURL *)cf_path_url_for((CFURLRef)self, (CFURLRef)[[self filePathURL] retain]) autorelease]; }

- (BOOL)s32_getResourceValue:(out id *)value forKey:(NSString *)key error:(out NSError **)error
{
    BOOL found = [self getResourceValue:value forKey:key error:error];
    if (found && value && [*value isKindOfClass:[NSURL class]]) *value = path_url(*value);
    return found;
}

+ (id)s32_URLByResolvingBookmarkData:(NSData *)bookmark
                             options:(NSURLBookmarkResolutionOptions)options
                       relativeToURL:(NSURL *)base
                 bookmarkDataIsStale:(BOOL *)stale
                               error:(NSError **)error
{
    return path_url([self URLByResolvingBookmarkData:bookmark options:options relativeToURL:base bookmarkDataIsStale:stale error:error]);
}

- (id)s32_initByResolvingBookmarkData:(NSData *)bookmark
                              options:(NSURLBookmarkResolutionOptions)options
                        relativeToURL:(NSURL *)base
                  bookmarkDataIsStale:(BOOL *)stale
                                error:(NSError **)error
{
    return (id)cf_path_url((CFURLRef)[self initByResolvingBookmarkData:bookmark options:options relativeToURL:base bookmarkDataIsStale:stale error:error]);
}
@end

@implementation NSBundle (S32Path)
#define BUNDLE_PATH(name) \
    - (NSString *)s32_##name \
    { \
        return objc_shown_path([self name]); \
    }
BUNDLE_PATH(bundlePath)
BUNDLE_PATH(resourcePath)
BUNDLE_PATH(executablePath)
BUNDLE_PATH(privateFrameworksPath)
BUNDLE_PATH(sharedFrameworksPath)
BUNDLE_PATH(sharedSupportPath)
BUNDLE_PATH(builtInPlugInsPath)

- (NSString *)s32_pathForAuxiliaryExecutable:(NSString *)name { return objc_shown_path([self pathForAuxiliaryExecutable:name]); }
- (NSString *)s32_pathForImageResource:(NSString *)name { return objc_shown_path([self pathForImageResource:name]); }
- (NSString *)s32_pathForSoundResource:(NSString *)name { return objc_shown_path([self pathForSoundResource:name]); }

- (NSString *)s32_pathForResource:(NSString *)name ofType:(NSString *)type
{
    return objc_shown_path([self pathForResource:name ofType:type]);
}

+ (NSString *)s32_pathForResource:(NSString *)name ofType:(NSString *)type inDirectory:(NSString *)folder
{
    return objc_shown_path([self pathForResource:name ofType:type inDirectory:folder]);
}

- (NSString *)s32_pathForResource:(NSString *)name ofType:(NSString *)type inDirectory:(NSString *)folder
{
    return objc_shown_path([self pathForResource:name ofType:type inDirectory:folder]);
}

- (NSString *)s32_pathForResource:(NSString *)name
                           ofType:(NSString *)type
                      inDirectory:(NSString *)folder
                  forLocalization:(NSString *)localization
{
    return objc_shown_path([self pathForResource:name ofType:type inDirectory:folder forLocalization:localization]);
}

#define BUNDLE_URL(name) \
    - (NSURL *)s32_##name \
    { \
        return path_url([self name]); \
    }
BUNDLE_URL(bundleURL)
BUNDLE_URL(resourceURL)
BUNDLE_URL(executableURL)
BUNDLE_URL(privateFrameworksURL)
BUNDLE_URL(sharedFrameworksURL)
BUNDLE_URL(sharedSupportURL)
BUNDLE_URL(builtInPlugInsURL)

- (NSURL *)s32_URLForAuxiliaryExecutable:(NSString *)name
{
    return path_url([self URLForAuxiliaryExecutable:name]);
}

- (NSURL *)s32_URLForResource:(NSString *)name withExtension:(NSString *)extension
{
    return path_url([self URLForResource:name withExtension:extension]);
}

- (NSURL *)s32_URLForResource:(NSString *)name withExtension:(NSString *)extension subdirectory:(NSString *)folder
{
    return path_url([self URLForResource:name withExtension:extension subdirectory:folder]);
}

- (NSURL *)s32_URLForResource:(NSString *)name
                withExtension:(NSString *)extension
                 subdirectory:(NSString *)folder
                 localization:(NSString *)localization
{
    return path_url([self URLForResource:name withExtension:extension subdirectory:folder localization:localization]);
}

@end

@implementation NSTimeZone (S32Names)
/* one for good, however often a program releases it */
+ (NSTimeZone *)s32_localTimeZone
{
    static NSTimeZone *local;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        local = [[NSTimeZone localTimeZone] retain];
        cf_make_immortal(local);
    });
    return local;
}

- (NSString *)s32_abbreviationForDate:(NSDate *)date
{
    return [(NSString *)cf_zone_abbreviation((CFTimeZoneRef)self, [date timeIntervalSinceReferenceDate]) autorelease];
}

- (NSString *)s32_abbreviation
{
    return [self s32_abbreviationForDate:[NSDate date]];
}
@end

/* Old programs add and remove objects of an array while an enumerator walks over it, which went by index then. Today's reads
   16 objects ahead without keeping them, and throws when the array has changed. */
@interface S32ArrayEnumerator : NSEnumerator {
    NSArray *array;
    NSUInteger next;
}
@end

@implementation S32ArrayEnumerator
- (id)initWithArray:(NSArray *)list
{
    if ((self = [super init])) array = [list retain];
    return self;
}
- (id)nextObject
{
    if (next < [array count]) return [array objectAtIndex:next++];
    [array release];
    array = nil;
    return nil;
}
- (void)dealloc
{
    [array release];
    [super dealloc];
}
@end

@implementation NSArray (S32Enumerator)
- (NSEnumerator *)s32_objectEnumerator
{
    if (![self isKindOfClass:[NSMutableArray class]]) return [self objectEnumerator];
    return [[[S32ArrayEnumerator alloc] initWithArray:self] autorelease];
}
@end

/* walks over a dictionary whose keys are whole numbers, in the order of the keys */
@interface S32NumberEnumerator : NSEnumerator {
    NSDictionary *dictionary;
    NSArray *keys;
    NSUInteger next;
    BOOL wants_keys;
}
@end

@implementation S32NumberEnumerator
- (id)initWithDictionary:(NSDictionary *)d keys:(NSArray *)list wantsKeys:(BOOL)wants
{
    if ((self = [super init])) dictionary = [d retain], keys = [list retain], wants_keys = wants;
    return self;
}
- (id)nextObject
{
    while (next < [keys count]) {
        id key = [keys objectAtIndex:next++], object = [dictionary objectForKey:key];
        if (object) return wants_keys ? key : object;
    }
    return nil;
}
- (void)dealloc
{
    [dictionary release];
    [keys release];
    [super dealloc];
}
@end

static NSArray *number_keys(NSDictionary *d)
{
    if (gclass_for_host_class(object_getClass(d))) return nil;
    return [(NSArray *)cf_copy_number_keys((CFDictionaryRef)d) autorelease];
}

@implementation NSDictionary (S32Enumerator)
- (NSEnumerator *)s32_objectEnumerator
{
    NSArray *keys = number_keys(self);
    return keys ? [[[S32NumberEnumerator alloc] initWithDictionary:self keys:keys wantsKeys:NO] autorelease] : [self objectEnumerator];
}
- (NSEnumerator *)s32_keyEnumerator
{
    NSArray *keys = number_keys(self);
    return keys ? [[[S32NumberEnumerator alloc] initWithDictionary:self keys:keys wantsKeys:YES] autorelease] : [self keyEnumerator];
}
- (NSArray *)s32_allKeys
{
    return number_keys(self) ?: [self allKeys];
}
- (NSArray *)s32_allValues
{
    NSArray *keys = number_keys(self);
    return keys ? [self objectsForKeys:keys notFoundMarker:[NSNull null]] : [self allValues];
}
@end

@implementation NSSavePanel (S32Path)
- (NSURL *)s32_URL
{
    return path_url([self URL]);
}
@end

@implementation NSOpenPanel (S32Path)
- (NSArray *)s32_URLs
{
    return path_urls([self URLs]);
}
@end

/* WebKit kept the host of a local page's address until 10.12: once a program shows a file://localhost page,
   the addresses it gets back name the host too. */
static int web_names_host;

void objc_note_web_address(id address)
{
    if ([address isKindOfClass:[NSURLRequest class]]) address = [address URL];
    if ([address isKindOfClass:[NSURL class]]) address = [address absoluteString];
    if (![address isKindOfClass:[NSString class]] || ![[address lowercaseString] hasPrefix:@"file:"]) return;
    int names = s32_os_release() < 12 && [[address lowercaseString] hasPrefix:@"file://localhost/"];
    __atomic_store_n(&web_names_host, names, __ATOMIC_RELEASE);
}

static NSURL *web_url(NSURL *url)
{
    if (!url || !__atomic_load_n(&web_names_host, __ATOMIC_ACQUIRE)) return url;
    return [(NSURL *)cf_url_with_host((CFURLRef)[path_url(url) retain]) autorelease];
}

static NSString *web_text(NSString *address)
{
    if (!__atomic_load_n(&web_names_host, __ATOMIC_ACQUIRE) || ![address isKindOfClass:[NSString class]] || ![address hasPrefix:@"file:///"]) return address;
    return [@"file://localhost" stringByAppendingString:[address substringFromIndex:7]];
}

id objc_web_action(id action)
{
    NSURL *url = [action objectForKey:@"WebActionOriginalURLKey"], *named = web_url(url);
    if (named == url) return action;
    NSMutableDictionary *copy = [[action mutableCopy] autorelease];
    [copy setObject:named forKey:@"WebActionOriginalURLKey"];
    return copy;
}

@implementation NSURLRequest (S32Web)
- (NSURL *)s32_URL
{
    return web_url([self URL]);
}

- (NSURL *)s32_mainDocumentURL
{
    return web_url([self mainDocumentURL]);
}
@end

@implementation NSURLResponse (S32Web)
- (NSURL *)s32_URL
{
    return web_url([self URL]);
}
@end

@interface NSObject (S32WebNames)
- (NSString *)mainFrameURL;
@end

@implementation NSObject (S32Web)
- (NSString *)s32_mainFrameURL
{
    return web_text([self mainFrameURL]);
}
@end

@interface NSFileManager (S32Home)
- (NSArray *)s32_URLsForDirectory:(NSSearchPathDirectory)directory inDomains:(NSSearchPathDomainMask)domains;
- (NSURL *)s32_URLForDirectory:(NSSearchPathDirectory)directory
                      inDomain:(NSSearchPathDomainMask)domain
             appropriateForURL:(NSURL *)url
                        create:(BOOL)create
                         error:(NSError **)error;
@end

@implementation NSFileManager (S32Home)
- (NSArray *)s32_URLsForDirectory:(NSSearchPathDirectory)directory inDomains:(NSSearchPathDomainMask)domains
{
    NSMutableArray *urls = [NSMutableArray array];
    for (NSString *path in search_paths(directory, domains, YES)) [urls addObject:path_url([NSURL fileURLWithPath:path isDirectory:YES])];
    return urls;
}

- (NSURL *)s32_URLForDirectory:(NSSearchPathDirectory)directory
                      inDomain:(NSSearchPathDomainMask)domain
             appropriateForURL:(NSURL *)url
                        create:(BOOL)create
                         error:(NSError **)error
{
    if (!(domain & NSUserDomainMask)) {
        return path_url([self URLForDirectory:directory inDomain:domain appropriateForURL:url create:create error:error]);
    }
    NSString *path = user_directory(directory, YES);
    if (!path) return path_url([self URLForDirectory:directory inDomain:domain appropriateForURL:url create:create error:error]);
    if (create && ![self createDirectoryAtPath:path withIntermediateDirectories:YES attributes:nil error:error]) return nil;
    return path_url([NSURL fileURLWithPath:path isDirectory:YES]);
}
@end

@interface NSProcessInfo (S32Arguments)
- (NSArray *)s32_guestArguments;
@end

@implementation NSProcessInfo (S32Arguments)
- (NSString *)s32_guestSystemVersion
{
    int minor, bugfix;
    s32_os_version(&minor, &bugfix);
    return [NSString stringWithFormat:@"Version 10.%d.%d (Build %s)", minor, bugfix, s32_os_build()];
}

- (NSArray *)s32_guestArguments
{
    NSMutableArray *list = [NSMutableArray array];
    uint32_t argv = loader_process.argv;
    for (uint32_t k = 0; argv && k < loader_process.argc; ++k) {
        uint32_t s = gr32(argv + 4 * k);
        if (s) [list addObject:[NSString stringWithUTF8String:g2h(s)] ?: @""];
    }
    return list;
}
@end

static NSString *preferences_domain(void)
{
    return (NSString *)s32_prefs_current_application();
}

static NSDictionary *given_arguments;

/* -key value among what the program was started with */
CFDictionaryRef s32_argument_domain(void)
{
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        NSArray *given = [[NSProcessInfo processInfo] s32_guestArguments];
        NSMutableDictionary *found = [[NSMutableDictionary alloc] init];
        for (NSUInteger k = 1; k + 1 < [given count]; ++k) {
            NSString *key = [given objectAtIndex:k], *text = [given objectAtIndex:k + 1];
            if (![key hasPrefix:@"-"] || [key length] < 2 || [text hasPrefix:@"-"]) continue;
            id value = nil;
            @try {
                value = [text propertyList];
            } @catch (NSException *e) {
                value = nil;
            }
            ++k;
            if (!value && [text length] && strchr("({<\"", [text characterAtIndex:0] & 0x7f)) continue;
            [found setObject:value ?: text forKey:[key substringFromIndex:1]];
        }
        given_arguments = found;
    });
    return (CFDictionaryRef)given_arguments;
}

static NSDictionary *argument_domain(void) { return (NSDictionary *)s32_argument_domain(); }

@interface S32UserDefaults : NSObject {
    NSString *domain;
}
@end

static S32UserDefaults *standard_defaults;

/* What every instance has in common: the registered values and the domains that are never saved. A dictionary that
   others may be reading is replaced, not changed. */
static NSDictionary *registered;
static NSMutableDictionary *volatile_domains;
static pthread_mutex_t defaults_lock = PTHREAD_MUTEX_INITIALIZER;

static NSDictionary *registration(void)
{
    pthread_mutex_lock(&defaults_lock);
    NSDictionary *now = [registered retain];
    pthread_mutex_unlock(&defaults_lock);
    return [now autorelease] ?: @{};
}

static void set_registration(NSDictionary *values)
{
    NSDictionary *copy = [values copy];
    pthread_mutex_lock(&defaults_lock);
    [registered autorelease];
    registered = copy;
    pthread_mutex_unlock(&defaults_lock);
}

@implementation S32UserDefaults
+ (id)standardUserDefaults
{
    @synchronized(self) {
        if (!standard_defaults) standard_defaults = [[S32UserDefaults alloc] initWithSuiteName:nil];
    }
    return standard_defaults;
}

+ (void)resetStandardUserDefaults
{
    [standard_defaults synchronize];
}

- (id)init
{
    return [self initWithSuiteName:nil];
}

- (id)initWithSuiteName:(NSString *)name
{
    if ((self = [super init])) domain = [(name ?: preferences_domain()) copy];
    return self;
}

+ (BOOL)automaticallyNotifiesObserversForKey:(NSString *)key
{
    return NO;
}

/* The keys are those that somebody watches and that get another value. */
- (void)change:(NSArray *)keys by:(void (^)(void))change
{
    if (![self observationInfo]) keys = nil;
    for (NSString *key in keys) [self willChangeValueForKey:key];
    change();
    for (NSString *key in [keys reverseObjectEnumerator]) [self didChangeValueForKey:key];
    [[NSNotificationCenter defaultCenter] postNotificationName:NSUserDefaultsDidChangeNotification object:self];
}

- (NSArray *)keysOf:(NSDictionary *)values
{
    NSMutableArray *keys = [NSMutableArray array];
    for (NSString *key in [self observationInfo] ? values : nil) {
        if (![[self objectForKey:key] isEqual:[values objectForKey:key]]) [keys addObject:key];
    }
    return keys;
}

- (id)initWithUser:(NSString *)user
{
    return [self initWithSuiteName:nil];
}

- (void)dealloc
{
    [domain release];
    [super dealloc];
}

- (id)objectForKey:(NSString *)key
{
    if (!key) return nil;
    id value = [argument_domain() objectForKey:key];
    if (!value) value = [(id)s32_prefs_copy_app_value((CFStringRef)key, (CFStringRef)domain) autorelease];
    if (!value && [key hasPrefix:@"NS"]) value = [(NSDictionary *)s32_language_settings() objectForKey:key];
    return value ?: [registration() objectForKey:key];
}

- (void)setObject:(id)value forKey:(NSString *)key
{
    if (!key) return;
    const BOOL watched = [self observationInfo] && ![argument_domain() objectForKey:key];
    id old = watched ? [self objectForKey:key] : nil;
    [self change:watched && old != value && ![old isEqual:value] ? @[key] : nil by:^{
        s32_prefs_set_app_value((CFStringRef)key, (CFPropertyListRef)value, (CFStringRef)domain);
    }];
}

- (void)removeObjectForKey:(NSString *)key
{
    [self setObject:nil forKey:key];
}

- (id)valueForKey:(NSString *)key { return [self objectForKey:key]; }

- (void)setValue:(id)value forKey:(NSString *)key { [self setObject:value forKey:key]; }

- (NSString *)stringForKey:(NSString *)key
{
    id v = [self objectForKey:key];
    if ([v isKindOfClass:[NSString class]]) return v;
    return [v isKindOfClass:[NSNumber class]] ? [v stringValue] : nil;
}

- (NSArray *)arrayForKey:(NSString *)key
{
    id v = [self objectForKey:key];
    return [v isKindOfClass:[NSArray class]] ? v : nil;
}

- (NSDictionary *)dictionaryForKey:(NSString *)key
{
    id v = [self objectForKey:key];
    return [v isKindOfClass:[NSDictionary class]] ? v : nil;
}

- (NSData *)dataForKey:(NSString *)key
{
    id v = [self objectForKey:key];
    return [v isKindOfClass:[NSData class]] ? v : nil;
}

- (NSArray *)stringArrayForKey:(NSString *)key
{
    NSArray *v = [self arrayForKey:key];
    for (id item in v) {
        if (![item isKindOfClass:[NSString class]]) return nil;
    }
    return v;
}

- (NSInteger)integerForKey:(NSString *)key
{
    id v = [self objectForKey:key];
    return [v respondsToSelector:@selector(integerValue)] ? [v integerValue] : 0;
}

- (float)floatForKey:(NSString *)key
{
    id v = [self objectForKey:key];
    return [v respondsToSelector:@selector(floatValue)] ? [v floatValue] : 0;
}

- (double)doubleForKey:(NSString *)key
{
    id v = [self objectForKey:key];
    return [v respondsToSelector:@selector(doubleValue)] ? [v doubleValue] : 0;
}

- (BOOL)boolForKey:(NSString *)key
{
    id v = [self objectForKey:key];
    if ([v isKindOfClass:[NSString class]]) {
        NSString *s = [v lowercaseString];
        return [s isEqualToString:@"yes"] || [s isEqualToString:@"true"] || [s integerValue] != 0;
    }
    return [v respondsToSelector:@selector(boolValue)] ? [v boolValue] : NO;
}

- (NSURL *)URLForKey:(NSString *)key
{
    id v = [self objectForKey:key];
    if ([v isKindOfClass:[NSString class]]) return [NSURL fileURLWithPath:[v s32_stringByExpandingTildeInPath]];
    id kept = nil;
    @try {
        kept = [v isKindOfClass:[NSData class]] ? [NSKeyedUnarchiver unarchiveObjectWithData:v] : nil;
    } @catch (NSException *e) {
        kept = nil;
    }
    return [kept isKindOfClass:[NSURL class]] ? kept : nil;
}

- (void)setInteger:(NSInteger)value forKey:(NSString *)key
{
    [self setObject:[NSNumber numberWithInteger:value] forKey:key];
}

- (void)setFloat:(float)value forKey:(NSString *)key
{
    [self setObject:[NSNumber numberWithFloat:value] forKey:key];
}

- (void)setDouble:(double)value forKey:(NSString *)key
{
    [self setObject:[NSNumber numberWithDouble:value] forKey:key];
}

- (void)setBool:(BOOL)value forKey:(NSString *)key
{
    [self setObject:[NSNumber numberWithBool:value] forKey:key];
}

- (void)setURL:(NSURL *)url forKey:(NSString *)key
{
    [self setObject:[url isFileURL] ? [url path] : url ? [NSKeyedArchiver archivedDataWithRootObject:url] : nil forKey:key];
}

- (void)registerDefaults:(NSDictionary *)defaults
{
    NSMutableArray *keys = [NSMutableArray array];
    for (NSString *key in [self observationInfo] ? defaults : nil) {
        id now = [self objectForKey:key];
        if (!now || now == [registration() objectForKey:key]) [keys addObject:key];
    }
    [self change:keys by:^{
        NSMutableDictionary *all = [NSMutableDictionary dictionaryWithDictionary:registration()];
        [all addEntriesFromDictionary:defaults];
        set_registration(all);
    }];
}

- (BOOL)synchronize
{
    return s32_prefs_app_synchronize((CFStringRef)domain);
}

- (NSDictionary *)persistentDomainForName:(NSString *)name
{
    NSMutableDictionary *result = [NSMutableDictionary dictionary];
    NSArray *keys = [(NSArray *)s32_prefs_copy_key_list((CFStringRef)name, kCFPreferencesCurrentUser, kCFPreferencesAnyHost) autorelease];
    for (NSString *key in keys) {
        id value = [(id)s32_prefs_copy_value((CFStringRef)key, (CFStringRef)name, kCFPreferencesCurrentUser, kCFPreferencesAnyHost) autorelease];
        if (value) [result setObject:value forKey:key];
    }
    return result;
}

- (void)setPersistentDomain:(NSDictionary *)values forName:(NSString *)name
{
    [self change:[name isEqual:domain] ? [self keysOf:values] : nil by:^{
        [self clearDomain:name];
        for (NSString *key in values) s32_prefs_set_app_value((CFStringRef)key, (CFPropertyListRef)[values objectForKey:key], (CFStringRef)name);
    }];
}

- (void)removePersistentDomainForName:(NSString *)name
{
    NSArray *keys = [self observationInfo] && [name isEqual:domain] ? [[self persistentDomainForName:name] allKeys] : nil;
    [self change:keys by:^{ [self clearDomain:name]; }];
}

- (NSArray *)persistentDomainNames
{
    return [(NSArray *)s32_prefs_copy_applications() autorelease];
}

- (void)clearDomain:(NSString *)name
{
    NSArray *keys = [(NSArray *)s32_prefs_copy_key_list((CFStringRef)name, kCFPreferencesCurrentUser, kCFPreferencesAnyHost) autorelease];
    for (NSString *key in keys) s32_prefs_set_app_value((CFStringRef)key, NULL, (CFStringRef)name);
}

- (NSDictionary *)dictionaryRepresentation
{
    NSMutableDictionary *result = [NSMutableDictionary dictionaryWithDictionary:registration()];
    [result addEntriesFromDictionary:(NSDictionary *)s32_language_settings()];
    [result addEntriesFromDictionary:[(NSDictionary *)s32_prefs_copy_search_list((CFStringRef)domain) autorelease]];
    [result addEntriesFromDictionary:argument_domain()];
    return result;
}

- (NSArray *)volatileDomainNames
{
    pthread_mutex_lock(&defaults_lock);
    NSArray *more = [volatile_domains allKeys];
    pthread_mutex_unlock(&defaults_lock);
    return [@[NSArgumentDomain, NSRegistrationDomain] arrayByAddingObjectsFromArray:more];
}

- (NSDictionary *)volatileDomainForName:(NSString *)name
{
    if ([name isEqual:NSArgumentDomain]) return argument_domain();
    if ([name isEqual:NSRegistrationDomain]) return registration();
    pthread_mutex_lock(&defaults_lock);
    NSDictionary *values = [[volatile_domains objectForKey:name] retain];
    pthread_mutex_unlock(&defaults_lock);
    return [values autorelease] ?: @{};
}

- (void)setVolatileDomain:(NSDictionary *)values forName:(NSString *)name
{
    if (!name) return;
    const BOOL arguments = [name isEqual:NSArgumentDomain], registers = [name isEqual:NSRegistrationDomain];
    [self change:arguments || registers ? [self keysOf:values] : nil by:^{
        if (registers) {
            set_registration(values);
            return;
        }
        if (arguments) argument_domain();
        NSDictionary *copy = [values copy];
        pthread_mutex_lock(&defaults_lock);
        if (arguments) {
            [given_arguments autorelease];
            given_arguments = [copy retain];
        } else {
            if (!volatile_domains) volatile_domains = [[NSMutableDictionary alloc] init];
            [volatile_domains setObject:copy ?: @{} forKey:name];
        }
        pthread_mutex_unlock(&defaults_lock);
        [copy release];
    }];
}

- (void)removeVolatileDomainForName:(NSString *)name
{
    [self change:nil by:^{
        pthread_mutex_lock(&defaults_lock);
        if (name) [volatile_domains removeObjectForKey:name];
        pthread_mutex_unlock(&defaults_lock);
    }];
}

- (void)addSuiteNamed:(NSString *)name
{
    s32_prefs_add_suite((CFStringRef)domain, (CFStringRef)name);
}

- (void)removeSuiteNamed:(NSString *)name
{
    s32_prefs_remove_suite((CFStringRef)domain, (CFStringRef)name);
}

- (BOOL)objectIsForcedForKey:(NSString *)key inDomain:(NSString *)name
{
    return NO;
}

- (BOOL)objectIsForcedForKey:(NSString *)key
{
    return NO;
}
@end

@interface NSUserDefaults (S32Store)
+ (id)s32_standardUserDefaults;
@end

@implementation NSUserDefaults (S32Store)
+ (id)s32_standardUserDefaults
{
    return [S32UserDefaults standardUserDefaults];
}
@end

/* What a program binds its controls to has to be the store it reads. */
static id shared_defaults_controller(id self, SEL _cmd)
{
    static NSUserDefaultsController *shared;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        shared = [[NSUserDefaultsController alloc] initWithDefaults:(NSUserDefaults *)[S32UserDefaults standardUserDefaults] initialValues:nil];
    });
    return shared;
}

static NSApplicationActivationPolicy wanted_policy(void)
{
    if (s32_headless()) return NSApplicationActivationPolicyProhibited;
    if (!s32_guest_bundle_path()) return [NSApp activationPolicy];
    NSBundle *bundle = [NSBundle mainBundle];
    if ([[bundle objectForInfoDictionaryKey:@"LSBackgroundOnly"] boolValue]) return NSApplicationActivationPolicyProhibited;
    if ([[bundle objectForInfoDictionaryKey:@"LSUIElement"] boolValue]) return NSApplicationActivationPolicyAccessory;
    return NSApplicationActivationPolicyRegular;
}

static IMP original_set_policy;

static void apply_policy(void)
{
    if (!NSApp) return;
    NSApplicationActivationPolicy policy = wanted_policy();
    if (original_set_policy) ((BOOL(*)(id, SEL, NSApplicationActivationPolicy))original_set_policy)(NSApp, @selector(setActivationPolicy:), policy);
    else [NSApp setActivationPolicy:policy];
}

static uint32_t app_cell;
static id synced_app;

static NSString *dump_name(NSWindow *window)
{
    static NSMapTable *indexes;
    static unsigned next;
    if (!indexes) indexes = [[NSMapTable alloc] initWithKeyOptions:NSPointerFunctionsOpaqueMemory | NSPointerFunctionsOpaquePersonality
                                                       valueOptions:NSPointerFunctionsStrongMemory capacity:0];
    NSNumber *index = [indexes objectForKey:window];
    if (!index) {
        index = [NSNumber numberWithUnsignedInt:++next];
        [indexes setObject:index forKey:window];
    }
    NSMutableString *title = [NSMutableString string];
    for (NSUInteger k = 0; k < [[window title] length] && [title length] < 40; ++k) {
        unichar ch = [[window title] characterAtIndex:k];
        [title appendString:(ch < 128 && (isalnum(ch) || ch == '-' || ch == '.')) ? [NSString stringWithCharacters:&ch length:1] : @"_"];
    }
    return [NSString stringWithFormat:@"window-%02u%@%@", [index unsignedIntValue], [title length] ? @"-" : @"", title];
}

static void dump_cocoa_windows(const char *dir)
{
    static unsigned round;
    ++round;
    @autoreleasepool {
        for (NSWindow *window in [NSApp windows]) {
            NSView *view = [[window contentView] superview] ? [[window contentView] superview] : [window contentView];
            NSRect bounds = [view bounds];
            if (!view || bounds.size.width < 1 || bounds.size.height < 1 || s32_display_is_shield(window)) continue;
            NSBitmapImageRep *rep = [view bitmapImageRepForCachingDisplayInRect:bounds];
            if (!rep) continue;
            [view cacheDisplayInRect:bounds toBitmapImageRep:rep];
            NSData *png = [rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
            NSString *path = [NSString stringWithFormat:@"%s/%@-%04u.png", dir, dump_name(window), round];
            [png writeToFile:path atomically:YES];
        }
    }
}

static void start_cocoa_dump(void)
{
    static dispatch_source_t timer;
    const char *dir = getenv("S32_COCOA_DUMP");
    if (timer || !dir || !*dir) return;
    char *copy = strdup(dir);
    timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_main_queue());
    dispatch_source_set_timer(timer, dispatch_time(DISPATCH_TIME_NOW, 2 * NSEC_PER_SEC), 2 * NSEC_PER_SEC, NSEC_PER_SEC / 10);
    dispatch_source_set_event_handler(timer, ^{ dump_cocoa_windows(copy); });
    dispatch_resume(timer);
}

/* AppKit makes its appearances once, and methods that the program replaced run meanwhile. Without an application objc_sync_app asks for
   none of them there, which would wait for itself. */
void s32_before_app(void)
{
    if (!NSApp) [NSAppearance appearanceNamed:NSAppearanceNameAqua];
}

void objc_sync_app(void)
{
    id app = NSApp;
    if (app == synced_app) return;
    synced_app = app;
    if (!app_cell) app_cell = bridge_lookup("_NSApp");
    if (app_cell) gw32(app_cell, objc_to_guest(app));
    if (app) {
        apply_policy();
        [app setAppearance:[NSAppearance appearanceNamed:NSAppearanceNameAqua]];
        start_cocoa_dump();
    }
}

static int app_was_active;

int s32_never_active(void) { return !app_was_active && ![NSApp isActive]; }

/* In front for macOS while AppKit has not heard of it: no click brings the news then, and the program waits in the background for good */
static int in_front_unnoticed(void)
{
    ProcessSerialNumber front, self = {0, kCurrentProcess};
    Boolean same = 0;
    return ![NSApp isActive] && !GetFrontProcess(&front) && !SameProcess(&front, &self, &same) && same;
}

static void see_that_it_is_active(int rounds, int ask)
{
    static int newest;
    int mine = ++newest;
    s32_main_turn_after(0.25, ^{
        static int unnoticed;
        if (mine != newest) return;
        if ([NSApp isActive] || (ask && app_was_active)) {
            unnoticed = 0;
            return;
        }
        if (!in_front_unnoticed()) {
            unnoticed = 0;
            if (ask) [NSApp activateIgnoringOtherApps:YES];
        } else if (++unnoticed == 4) {
            unnoticed = 0;
            s32_debug("appkit: in front, but the program was not told; telling it");
            carbon_post_quietly([NSEvent otherEventWithType:NSEventTypeAppKitDefined location:NSZeroPoint modifierFlags:0 timestamp:0
                                               windowNumber:0 context:nil subtype:NSEventSubtypeApplicationActivated data1:0 data2:0], 0);
        }
        if (rounds > 1) see_that_it_is_active(rounds - 1, ask);
    });
}

/* macOS drops a request made while the app is still being launched, so ask again until it was in front once. */
static void ask_to_be_active(int again)
{
    s32_debug("appkit: asking to be the active app");
    /* -[NSApplication activate] is refused while another app that didn't start this one, such as Steam, is in front. */
    [NSApp activateIgnoringOtherApps:YES];
    if (again && [NSApp activationPolicy] == NSApplicationActivationPolicyRegular) see_that_it_is_active(again, 1);
}

void s32_request_activation(void)
{
    if (s32_headless() || !NSApp) return;
    static int asked;
    ask_to_be_active(asked++ ? 0 : 12);
}

/* macOS turns a program down that has no window yet, and its next request as well if that counts as older than the user's last click
   or key. A game that loads once its window is there does not come back to ask for many seconds, so a new request goes out with it. */
static void ask_with_window(NSWindow *window)
{
    static const void *asked_with; /* only compared */
    static int asked;
    if (window == asked_with || !s32_never_active() || ![window isVisible] ||
        [NSApp activationPolicy] != NSApplicationActivationPolicyRegular) return;
    asked_with = window;
    ask_to_be_active(asked++ ? 0 : 12);
}

void s32_app_ensure(void)
{
    s32_before_app();
    if (!NSApp) [NSApplication sharedApplication];
    objc_sync_app();
}

static void init_app_cell(uint32_t address)
{
    app_cell = address;
    gw32(address, objc_to_guest(NSApp));
}

/* Up to the 10.7 SDK a number described for a locale got its decimal point and nothing else from it. */
static NSString *number_for_locale(NSNumber *number, id locale)
{
    if (!locale || s32_sdk_release() >= 8 || [number isKindOfClass:[NSDecimalNumber class]]) return [number descriptionWithLocale:locale];
    NSString *point = [locale respondsToSelector:@selector(objectForKey:)] ? [locale objectForKey:[locale isKindOfClass:[NSLocale class]] ? NSLocaleDecimalSeparator : @"NSDecimalSeparator"] : nil;
    NSString *text = [number description];
    return point ? [text stringByReplacingOccurrencesOfString:@"." withString:point] : text;
}

@implementation NSNumber (S32Description)
- (NSString *)s32_guestDescriptionWithLocale:(id)locale { return number_for_locale(self, locale); }
@end

static CFStringRef describe(uint32_t value, int localized, id locale)
{
    id object = objc_from_guest(value);
    if (!object) return NULL;
    @try {
        NSString *description = [object isKindOfClass:[NSString class]] ? object
            : localized && [object isKindOfClass:[NSNumber class]] ? number_for_locale(object, locale)
            : localized && [object respondsToSelector:@selector(descriptionWithLocale:)] ? [object descriptionWithLocale:locale]
            : [object description];
        return (CFStringRef)(description ? [description copy] : @"(null)");
    } @catch (id e) {
        return (CFStringRef)@"<description raised>";
    }
}

CFStringRef s32_guest_object_description(uint32_t value) { return describe(value, 0, nil); }
CFStringRef s32_guest_object_formatted(uint32_t value, const void *locale) { return describe(value, 1, (id)locale); }

CFStringRef s32_objc_create_string_with_format(uint32_t format, struct gva *va, const void *locale)
{
    id object = objc_from_guest(format);
    if (![object isKindOfClass:[NSString class]]) return (CFStringRef)@"";
    return cf_format_objects((CFStringRef)object, va->p, locale);
}

BRIDGE(b_NSLog)
{
    struct gva va = {c->sp + 8};
    CFStringRef s = s32_objc_create_string_with_format(A(c, 0), &va, nil);
    NSLog(@"%@", (NSString *)s);
    CFRelease(s);
}

BRIDGE(b_NSLogv)
{
    struct gva va = {A(c, 1)};
    CFStringRef s = s32_objc_create_string_with_format(A(c, 0), &va, nil);
    NSLog(@"%@", (NSString *)s);
    CFRelease(s);
}

BRIDGE(b_NSStringFromClass)
{
    uint32_t cls = A(c, 0);
    R32(c, cls ? objc_to_guest([NSString stringWithUTF8String:g2h(gr32(cls + GC_NAME))]) : 0);
}

static NSString *guest_string_object(uint32_t value)
{
    id object = objc_from_guest(value);
    return [object isKindOfClass:[NSString class]] ? object : nil;
}

BRIDGE(b_NSClassFromString)
{
    NSString *name = guest_string_object(A(c, 0));
    R32(c, name ? objc_guest_class_named([name UTF8String]) : 0);
}

BRIDGE(b_NSSelectorFromString)
{
    NSString *name = guest_string_object(A(c, 0));
    R32(c, name ? sel_guest_name([name UTF8String]) : 0);
}

BRIDGE(b_NSStringFromSelector)
{
    R32(c, A(c, 0) ? objc_to_guest([NSString stringWithUTF8String:g2h(A(c, 0))]) : 0);
}

BRIDGE(b_NSStringFromProtocol)
{
    uint32_t p = A(c, 0);
    R32(c, p && gr32(p + 4) ? objc_to_guest([NSString stringWithUTF8String:g2h(gr32(p + 4))]) : 0);
}

BRIDGE(b_NSHomeDirectory)
{
    R32(c, objc_to_guest(home_path()));
}

BRIDGE(b_NSHomeDirectoryForUser)
{
    NSString *user = guest_string_object(A(c, 0));
    if (!user || [user isEqualToString:NSUserName()]) R32(c, objc_to_guest(home_path()));
    else R32(c, objc_to_guest(NSHomeDirectoryForUser(user)));
}

BRIDGE(b_NSTemporaryDirectory)
{
    R32(c, objc_to_guest(NSTemporaryDirectory()));
}

BRIDGE(b_NSUserName)
{
    R32(c, objc_to_guest(NSUserName()));
}

BRIDGE(b_NSFullUserName)
{
    R32(c, objc_to_guest(NSFullUserName()));
}

BRIDGE(b_NSSearchPathForDirectoriesInDomains)
{
    R32(c, objc_to_guest(search_paths((NSSearchPathDirectory)A(c, 0), (NSSearchPathDomainMask)A(c, 1), A(c, 2) != 0)));
}

BRIDGE(b_NSAllocateMemoryPages)
{
    uint32_t size = (A(c, 0) + 4095) & ~4095u;
    uint32_t p = gmemalign(4096, size ? size : 4096);
    if (p) memset(g2h(p), 0, size);
    R32(c, p);
}

BRIDGE(b_NSDeallocateMemoryPages)
{
    if (A(c, 0)) gfree(A(c, 0));
}

BRIDGE(b_NSCopyMemoryPages)
{
    memmove(AP(c, 1), AP(c, 0), A(c, 2));
}

BRIDGE(b_NSPageSize)
{
    R32(c, 4096);
}

BRIDGE(b_NSLogPageSize)
{
    R32(c, 12);
}

BRIDGE(b_NSRoundUpToMultipleOfPageSize)
{
    R32(c, (A(c, 0) + 4095) & ~4095u);
}

BRIDGE(b_NSRoundDownToMultipleOfPageSize)
{
    R32(c, A(c, 0) & ~4095u);
}

BRIDGE(b_NSRealMemoryAvailable)
{
    unsigned long long bytes = [[NSProcessInfo processInfo] physicalMemory];
    R32(c, bytes > 0xffffffffull ? 0xffffffffu : (uint32_t)bytes);
}

struct grect {
    float x, y, w, h;
};

static struct grect rect_at(const struct gcall *c, unsigned i)
{
    struct grect r = {AF(c, i), AF(c, i + 1), AF(c, i + 2), AF(c, i + 3)};
    return r;
}

static void return_rect(struct gcall *c, struct grect r)
{
    memcpy(g2h(A(c, 0)), &r, sizeof(r));
    R32(c, A(c, 0));
    c->pop = 4;
}

static int empty(struct grect r)
{
    return !(r.w > 0 && r.h > 0);
}

BRIDGE(b_NSPointInRect)
{
    float x = AF(c, 0), y = AF(c, 1);
    struct grect r = rect_at(c, 2);
    R32(c, x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h);
}

BRIDGE(b_NSMouseInRect)
{
    float x = AF(c, 0), y = AF(c, 1);
    struct grect r = rect_at(c, 2);
    int flipped = A(c, 6) & 0xff;
    int inside = flipped ? (x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h)
                         : (x >= r.x && y > r.y && x < r.x + r.w && y <= r.y + r.h);
    R32(c, inside);
}

BRIDGE(b_NSEqualRects)
{
    struct grect a = rect_at(c, 0), b = rect_at(c, 4);
    R32(c, a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h);
}

BRIDGE(b_NSEqualPoints)
{
    R32(c, AF(c, 0) == AF(c, 2) && AF(c, 1) == AF(c, 3));
}

BRIDGE(b_NSIsEmptyRect)
{
    R32(c, empty(rect_at(c, 0)));
}

BRIDGE(b_NSIntersectsRect)
{
    struct grect a = rect_at(c, 0), b = rect_at(c, 4);
    R32(c, !empty(a) && !empty(b) && a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h);
}

BRIDGE(b_NSContainsRect)
{
    struct grect a = rect_at(c, 0), b = rect_at(c, 4);
    R32(c, !empty(b) && b.x >= a.x && b.y >= a.y && b.x + b.w <= a.x + a.w && b.y + b.h <= a.y + a.h);
}

BRIDGE(b_NSIntersectionRect)
{
    struct grect a = rect_at(c, 1), b = rect_at(c, 5), r = {0, 0, 0, 0};
    float x0 = a.x > b.x ? a.x : b.x, y0 = a.y > b.y ? a.y : b.y;
    float x1 = a.x + a.w < b.x + b.w ? a.x + a.w : b.x + b.w;
    float y1 = a.y + a.h < b.y + b.h ? a.y + a.h : b.y + b.h;
    if (x1 > x0 && y1 > y0) r = (struct grect){x0, y0, x1 - x0, y1 - y0};
    return_rect(c, r);
}

BRIDGE(b_NSUnionRect)
{
    struct grect a = rect_at(c, 1), b = rect_at(c, 5);
    if (empty(a)) {
        return_rect(c, empty(b) ? (struct grect){0, 0, 0, 0} : b);
        return;
    }
    if (empty(b)) {
        return_rect(c, a);
        return;
    }
    float x0 = a.x < b.x ? a.x : b.x, y0 = a.y < b.y ? a.y : b.y;
    float x1 = a.x + a.w > b.x + b.w ? a.x + a.w : b.x + b.w;
    float y1 = a.y + a.h > b.y + b.h ? a.y + a.h : b.y + b.h;
    return_rect(c, (struct grect){x0, y0, x1 - x0, y1 - y0});
}

BRIDGE(b_NSInsetRect)
{
    struct grect r = rect_at(c, 1);
    float dx = AF(c, 5), dy = AF(c, 6);
    return_rect(c, (struct grect){r.x + dx, r.y + dy, r.w - 2 * dx, r.h - 2 * dy});
}

BRIDGE(b_NSDivideRect)
{
    struct grect r = rect_at(c, 0);
    NSRect slice, rest;
    NSDivideRect(NSMakeRect(r.x, r.y, r.w, r.h), &slice, &rest, AF(c, 6), (NSRectEdge)A(c, 7));
    struct grect gs = {(float)slice.origin.x, (float)slice.origin.y, (float)slice.size.width, (float)slice.size.height};
    struct grect gr = {(float)rest.origin.x, (float)rest.origin.y, (float)rest.size.width, (float)rest.size.height};
    if (A(c, 4)) memcpy(g2h(A(c, 4)), &gs, sizeof(gs));
    if (A(c, 5)) memcpy(g2h(A(c, 5)), &gr, sizeof(gr));
}

BRIDGE(b_NSOffsetRect)
{
    struct grect r = rect_at(c, 1);
    return_rect(c, (struct grect){r.x + AF(c, 5), r.y + AF(c, 6), r.w, r.h});
}

BRIDGE(b_NSIntegralRect)
{
    NSRect r = NSIntegralRect(NSMakeRect(AF(c, 1), AF(c, 2), AF(c, 3), AF(c, 4)));
    return_rect(c, (struct grect){(float)r.origin.x, (float)r.origin.y, (float)r.size.width, (float)r.size.height});
}

static uint32_t pair_string(const char *format, const float *v)
{
    char text[160];
    snprintf_l(text, sizeof(text), NULL, format, v[0], v[1], v[2], v[3]);
    return objc_to_guest([NSString stringWithUTF8String:text]);
}

BRIDGE(b_NSStringFromRect)
{
    struct grect r = rect_at(c, 0);
    R32(c, pair_string("{{%.8g, %.8g}, {%.8g, %.8g}}", (const float[4]){r.x, r.y, r.w, r.h}));
}

BRIDGE(b_NSStringFromPoint) { R32(c, pair_string("{%.8g, %.8g}", (const float[4]){AF(c, 0), AF(c, 1)})); }

BRIDGE(b_NSStringFromRange)
{
    R32(c, objc_to_guest(NSStringFromRange(NSMakeRange(A(c, 0), A(c, 1)))));
}

BRIDGE(b_NSRectFromString)
{
    NSRect r = NSRectFromString(guest_string_object(A(c, 1)) ?: @"");
    return_rect(c, (struct grect){(float)r.origin.x, (float)r.origin.y, (float)r.size.width, (float)r.size.height});
}

BRIDGE(b_NSPointFromString)
{
    NSPoint p = NSPointFromString(guest_string_object(A(c, 0)) ?: @"");
    float x = (float)p.x, y = (float)p.y;
    memcpy(&c->eax, &x, 4);
    memcpy(&c->edx, &y, 4);
}

BRIDGE(b_NSSizeFromString)
{
    NSSize s = NSSizeFromString(guest_string_object(A(c, 0)) ?: @"");
    float w = (float)s.width, h = (float)s.height;
    memcpy(&c->eax, &w, 4);
    memcpy(&c->edx, &h, 4);
}

BRIDGE(b_NSBeep)
{
    if (!s32_headless() && !s32_muted()) NSBeep();
}

BRIDGE(b_NSRectFill)
{
    struct grect r = rect_at(c, 0);
    NSRectFill(NSMakeRect(r.x, r.y, r.w, r.h));
}

static NSRect ns_rect_at(struct gcall *c, unsigned index)
{
    struct grect r = rect_at(c, index);
    return NSMakeRect(r.x, r.y, r.w, r.h);
}

static NSRect *ns_rect_list(uint32_t list, uint32_t count)
{
    NSRect *rects = calloc(count ? count : 1, sizeof(NSRect));
    for (uint32_t k = 0; rects && k < count; ++k) {
        float f[4];
        memcpy(f, g2h(list + 16 * k), sizeof(f));
        rects[k] = NSMakeRect(f[0], f[1], f[2], f[3]);
    }
    return rects;
}

BRIDGE(b_NSRectFillUsingOperation) { NSRectFillUsingOperation(ns_rect_at(c, 0), (NSCompositingOperation)A(c, 4)); }
BRIDGE(b_NSFrameRectWithWidth) { NSFrameRectWithWidth(ns_rect_at(c, 0), AF(c, 4)); }
BRIDGE(b_NSFrameRectWithWidthUsingOperation)
{
    NSFrameRectWithWidthUsingOperation(ns_rect_at(c, 0), AF(c, 4), (NSCompositingOperation)A(c, 5));
}
BRIDGE(b_NSEraseRect) { NSEraseRect(ns_rect_at(c, 0)); }
BRIDGE(b_NSRectClip) { NSRectClip(ns_rect_at(c, 0)); }

BRIDGE(b_NSRectFillList)
{
    uint32_t count = A(c, 1) > 0x10000 ? 0 : A(c, 1);
    NSRect *rects = A(c, 0) ? ns_rect_list(A(c, 0), count) : NULL;
    if (rects) NSRectFillList(rects, count);
    free(rects);
}

BRIDGE(b_NSRectFillListUsingOperation)
{
    uint32_t count = A(c, 1) > 0x10000 ? 0 : A(c, 1);
    NSRect *rects = A(c, 0) ? ns_rect_list(A(c, 0), count) : NULL;
    if (rects) NSRectFillListUsingOperation(rects, count, (NSCompositingOperation)A(c, 2));
    free(rects);
}

BRIDGE(b_NSRectClipList)
{
    uint32_t count = A(c, 1) > 0x10000 ? 0 : A(c, 1);
    NSRect *rects = A(c, 0) ? ns_rect_list(A(c, 0), count) : NULL;
    if (rects) NSRectClipList(rects, count);
    free(rects);
}

BRIDGE(b_NSFrameRect)
{
    struct grect r = rect_at(c, 0);
    NSFrameRect(NSMakeRect(r.x, r.y, r.w, r.h));
}

BRIDGE(b_NSDeallocateObject)
{
    id object = objc_from_guest(A(c, 0));
    if (object) objc_dispose(object);
}

BRIDGE(b_NSIncrementExtraRefCount)
{
    [objc_from_guest(A(c, 0)) retain];
}

BRIDGE(b_NSDecrementExtraRefCountWasZero)
{
    id object = objc_from_guest(A(c, 0));
    if (!object) {
        R32(c, 0);
        return;
    }
    NSUInteger count = [object retainCount];
    if (count <= 1) {
        R32(c, 1);
        return;
    }
    [object release];
    R32(c, 0);
}

BRIDGE(b_NSExtraRefCount)
{
    id object = objc_from_guest(A(c, 0));
    R32(c, object ? (uint32_t)[object retainCount] - 1 : 0);
}


static uint32_t default_zone(void)
{
    static uint32_t standard;
    if (!standard) standard = cpu_call(bridge_lookup("_malloc_default_zone"), NULL, 0);
    return standard;
}

BRIDGE(b_NSShouldRetainWithZone)
{
    uint32_t zone = A(c, 1);
    R32(c, !zone || handle_is(zone) || zone == default_zone());
}

/* a zone that came from a Cocoa object is this Mac's own and stands for the default one */
static uint32_t in_zone(const char *name, uint32_t zone, uint32_t a, uint32_t b, int count)
{
    const uint32_t args[] = {zone && !handle_is(zone) ? zone : default_zone(), a, b};
    return count ? cpu_call(bridge_lookup(name), args, count) : default_zone();
}

BRIDGE(b_NSDefaultMallocZone) { R32(c, in_zone(NULL, 0, 0, 0, 0)); }
BRIDGE(b_NSZoneMalloc) { R32(c, in_zone("_malloc_zone_malloc", A(c, 0), A(c, 1), 0, 2)); }
BRIDGE(b_NSZoneCalloc) { R32(c, in_zone("_malloc_zone_calloc", A(c, 0), A(c, 1), A(c, 2), 3)); }
BRIDGE(b_NSZoneRealloc) { R32(c, in_zone("_malloc_zone_realloc", A(c, 0), A(c, 1), A(c, 2), 3)); }
BRIDGE(b_NSZoneFree)
{
    if (A(c, 1)) in_zone("_malloc_zone_free", A(c, 0), A(c, 1), 0, 2);
}

BRIDGE(b_NSZoneFromPointer)
{
    const uint32_t args[] = {A(c, 0)};
    R32(c, cpu_call(bridge_lookup("_malloc_zone_from_ptr"), args, 1));
}

BRIDGE(b_identity)
{
    R32(c, A(c, 0));
}

struct legacy_buttons {
    int32_t codes[3];
    int count;
};

static NSString *alert_message(uint32_t format, uint32_t varargs)
{
    struct gva va = {varargs};
    return guest_string_object(format) ? [(NSString *)s32_objc_create_string_with_format(format, &va, nil) autorelease] : @"";
}

static NSAlert *legacy_alert(NSAlertStyle style, NSString *title, NSString *message, const uint32_t buttons[3],
                             const char *standard, struct legacy_buttons *out)
{
    static const int32_t returns[3] = {NSAlertDefaultReturn, NSAlertAlternateReturn, NSAlertOtherReturn};
    NSAlert *alert = [[[NSAlert alloc] init] autorelease];
    [alert setAlertStyle:style];
    if (title) [alert setMessageText:title];
    [alert setInformativeText:message];
    out->count = 0;
    for (int k = 0; k < 3; ++k) {
        NSString *button = guest_string_object(buttons[k]);
        if (!button && k == 0 && !buttons[0] && standard) button = [NSString stringWithUTF8String:standard];
        if (!button) continue;
        [alert addButtonWithTitle:button];
        out->codes[out->count++] = returns[k];
    }
    return alert;
}

static int32_t legacy_return(NSModalResponse response, const struct legacy_buttons *buttons)
{
    NSInteger k = response - NSAlertFirstButtonReturn;
    return k >= 0 && k < buttons->count ? buttons->codes[k] : NSAlertErrorReturn;
}

static void run_panel(struct gcall *c, NSAlertStyle style, int fixed)
{
    NSString *title = guest_string_object(A(c, 0));
    NSString *message = alert_message(A(c, 1), c->sp + 4 + 4 * (uint32_t)fixed);
    if (s32_headless()) {
        s32_warn("alert (headless, answering the default button): %s: %s", [title UTF8String] ?: "",
                 [message UTF8String] ?: "");
        R32(c, 1);
        return;
    }
    const uint32_t buttons[3] = {A(c, 2), A(c, 3), A(c, 4)};
    if (!pthread_main_np()) {
        static const int32_t returns[3] = {NSAlertDefaultReturn, NSAlertAlternateReturn, NSAlertOtherReturn};
        NSMutableArray *names = [NSMutableArray arrayWithObject:guest_string_object(buttons[0]) ?: @"OK"];
        int32_t codes[3] = {returns[0]};
        for (int k = 1; k < 3; ++k) {
            NSString *name = guest_string_object(buttons[k]);
            if (!name) continue;
            codes[names.count] = returns[k];
            [names addObject:name];
        }
        R32(c, (uint32_t)codes[s32_thread_alert(title, message, names, (int)style)]);
        return;
    }
    s32_app_ensure();
    struct legacy_buttons codes;
    NSAlert *alert = legacy_alert(style, title, message, buttons, "OK", &codes);
    R32(c, (uint32_t)legacy_return([alert runModal], &codes));
}

BRIDGE(b_NSRunAlertPanel)
{
    run_panel(c, NSAlertStyleWarning, 5);
}

BRIDGE(b_NSRunCriticalAlertPanel)
{
    run_panel(c, NSAlertStyleCritical, 5);
}

BRIDGE(b_NSRunInformationalAlertPanel)
{
    run_panel(c, NSAlertStyleInformational, 5);
}

BRIDGE(b_NSRunAlertPanelRelativeToWindow)
{
    run_panel(c, NSAlertStyleWarning, 6);
}

BRIDGE(b_NSRunCriticalAlertPanelRelativeToWindow)
{
    run_panel(c, NSAlertStyleCritical, 6);
}

BRIDGE(b_NSRunInformationalAlertPanelRelativeToWindow)
{
    run_panel(c, NSAlertStyleInformational, 6);
}

static void sheet_callback(uint32_t delegate, uint32_t sel, uint32_t sheet, int32_t code, uint32_t context)
{
    if (!delegate || !sel) return;
    uint32_t imp = objc_lookup_imp(delegate, sel, 0);
    if (!imp) return;
    const uint32_t args[] = {delegate, sel, sheet, (uint32_t)code, context};
    cpu_call(imp, args, 5);
}

static void begin_sheet(struct gcall *c, NSAlertStyle style)
{
    NSString *title = guest_string_object(A(c, 0));
    const uint32_t buttons[3] = {A(c, 1), A(c, 2), A(c, 3)};
    id window = objc_from_guest(A(c, 4));
    uint32_t delegate = A(c, 5), did_end = A(c, 6), did_dismiss = A(c, 7), context = A(c, 8);
    NSString *message = alert_message(A(c, 9), c->sp + 4 + 4 * 10);
    s32_record_alert([title UTF8String] ?: "", [message UTF8String] ?: "");
    s32_app_ensure();
    struct legacy_buttons codes;
    NSAlert *alert = [legacy_alert(style, title, message, buttons, "OK", &codes) retain];
    uint32_t sheet = objc_to_guest([alert window]);
    void (^finish)(NSModalResponse) = ^(NSModalResponse response) {
        int32_t code = legacy_return(response, &codes);
        sheet_callback(delegate, did_end, sheet, code, context);
        [[alert window] orderOut:nil];
        sheet_callback(delegate, did_dismiss, sheet, code, context);
        [alert release];
    };
    if (s32_headless()) {
        s32_warn("alert sheet (headless, answering the default button): %s: %s", [title UTF8String] ?: "",
                 [message UTF8String] ?: "");
        s32_main_turn(^{ finish(NSAlertFirstButtonReturn); });
    } else if ([window isKindOfClass:[NSWindow class]]) {
        [alert beginSheetModalForWindow:window completionHandler:finish];
    } else {
        s32_main_turn(^{ finish([alert runModal]); });
    }
}

BRIDGE(b_NSBeginAlertSheet)
{
    begin_sheet(c, NSAlertStyleWarning);
}

BRIDGE(b_NSBeginCriticalAlertSheet)
{
    begin_sheet(c, NSAlertStyleCritical);
}

BRIDGE(b_NSBeginInformationalAlertSheet)
{
    begin_sheet(c, NSAlertStyleInformational);
}

@interface S32AlertPanelTarget : NSObject
@end

@implementation S32AlertPanelTarget
- (void)answer:(NSButton *)sender
{
    [NSApp stopModalWithCode:[sender tag]];
}
@end

static char panel_alert_key;

static void get_panel(struct gcall *c, NSAlertStyle style)
{
    static S32AlertPanelTarget *target;
    NSString *title = guest_string_object(A(c, 0)) ?: @"Alert";
    NSString *message = alert_message(A(c, 1), c->sp + 4 + 4 * 5);
    s32_record_alert([title UTF8String] ?: "", [message UTF8String] ?: "");
    s32_app_ensure();
    if (!target) target = [[S32AlertPanelTarget alloc] init];
    const uint32_t buttons[3] = {A(c, 2), A(c, 3), A(c, 4)};
    struct legacy_buttons codes;
    NSAlert *alert = legacy_alert(style, title, message, buttons, NULL, &codes);
    [alert layout];
    for (int k = 0; k < codes.count; ++k) {
        NSButton *button = [[alert buttons] objectAtIndex:(NSUInteger)k];
        [button setTag:codes.codes[k]];
        [button setTarget:target];
        [button setAction:@selector(answer:)];
    }
    if (!codes.count) {
        for (NSButton *button in [alert buttons]) {
            [button setTitle:@""];
            [button setHidden:YES];
            [button setKeyEquivalent:@""];
        }
    }
    NSWindow *panel = [[alert window] retain];
    objc_setAssociatedObject(panel, &panel_alert_key, alert, OBJC_ASSOCIATION_RETAIN);
    R32(c, objc_to_guest(panel));
}

BRIDGE(b_NSGetAlertPanel) { get_panel(c, NSAlertStyleWarning); }
BRIDGE(b_NSGetCriticalAlertPanel) { get_panel(c, NSAlertStyleCritical); }
BRIDGE(b_NSGetInformationalAlertPanel) { get_panel(c, NSAlertStyleInformational); }

BRIDGE(b_NSReleaseAlertPanel)
{
    NSWindow *panel = objc_from_guest(A(c, 0));
    if (!panel || !objc_getAssociatedObject(panel, &panel_alert_key)) return;
    [panel orderOut:nil];
    objc_setAssociatedObject(panel, &panel_alert_key, nil, OBJC_ASSOCIATION_RETAIN);
    [panel release];
}

ON_MAIN(b_NSBeginAlertSheet)
ON_MAIN(b_NSBeginCriticalAlertSheet)
ON_MAIN(b_NSBeginInformationalAlertSheet)
ON_MAIN(b_NSGetAlertPanel)
ON_MAIN(b_NSGetCriticalAlertPanel)
ON_MAIN(b_NSGetInformationalAlertPanel)
ON_MAIN(b_NSReleaseAlertPanel)

BRIDGE(b_CPSGetCurrentProcess)
{
    if (A(c, 0)) {
        gw32(A(c, 0), 0);
        gw32(A(c, 0) + 4, 2);
    }
    R32(c, 0);
}

BRIDGE(b_CPSEnableForegroundOperation)
{
    s32_app_ensure();
    R32(c, 0);
}

BRIDGE(b_CPSSetFrontProcess)
{
    s32_app_ensure();
    if (!s32_headless()) [NSApp activateIgnoringOtherApps:YES];
    R32(c, 0);
}

BRIDGE(b_NSApplicationLoad)
{
    s32_app_ensure();
    R32(c, 1);
}

BRIDGE(b_NSApplicationMain)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    NSBundle *bundle = [NSBundle mainBundle];
    NSString *principal = [bundle objectForInfoDictionaryKey:@"NSPrincipalClass"];
    Class cls = principal ? NSClassFromString(principal) : Nil;
    if (!cls) cls = [NSApplication class];
    s32_before_app();
    [cls sharedApplication];
    objc_sync_app();
    NSString *nib = [bundle objectForInfoDictionaryKey:@"NSMainNibFile"];
    if ([[nib pathExtension] isEqualToString:@"nib"]) nib = [nib stringByDeletingPathExtension];
    if ([nib length]) {
        NSArray *objects = nil;
        if ([bundle loadNibNamed:nib owner:NSApp topLevelObjects:&objects]) [objects retain];
        else s32_warn("NSApplicationMain: unable to load nib file %s; continuing without it", [nib UTF8String]);
    }
    [pool release];
    @try {
        [NSApp run];
    } @catch (id exception) {
        objc_throw_to_guest(c, exception);
        return;
    }
    R32(c, 0);
}

static void write_constant(uint32_t address, const char *name)
{
    id *symbol = dlsym(RTLD_DEFAULT, name);
    gw32(address, symbol && *symbol ? objc_to_guest(*symbol) : 0);
}

static const struct section_64 *host_section_of(const void *address)
{
    Dl_info info;
    if (!address || !dladdr(address, &info) || !info.dli_fbase) return NULL;
    const struct mach_header_64 *header = info.dli_fbase;
    if (header->magic != MH_MAGIC_64) return NULL;
    uintptr_t slide = 0;
    const struct load_command *command = (const void *)(header + 1);
    for (uint32_t k = 0; k < header->ncmds; ++k) {
        if (command->cmd == LC_SEGMENT_64) {
            const struct segment_command_64 *segment = (const void *)command;
            if (!strncmp(segment->segname, "__TEXT", 16)) slide = (uintptr_t)header - segment->vmaddr;
        }
        command = (const void *)((const char *)command + command->cmdsize);
    }
    uintptr_t target = (uintptr_t)address;
    command = (const void *)(header + 1);
    for (uint32_t k = 0; k < header->ncmds; ++k) {
        if (command->cmd == LC_SEGMENT_64) {
            const struct segment_command_64 *segment = (const void *)command;
            const struct section_64 *section = (const void *)(segment + 1);
            for (uint32_t i = 0; i < segment->nsects; ++i, ++section) {
                if (target >= section->addr + slide && target < section->addr + slide + section->size) return section;
            }
        }
        command = (const void *)((const char *)command + command->cmdsize);
    }
    return NULL;
}

static void *const *host_string_constant(const char *name)
{
    if (name[0] != '_') return NULL;
    void *const *symbol = dlsym(RTLD_DEFAULT, name + 1);
    const struct section_64 *home = host_section_of(symbol);
    if (!home || (strncmp(home->segname, "__DATA", 6) && strncmp(home->segname, "__AUTH", 6))) return NULL;
    const struct section_64 *target = host_section_of(*symbol);
    if (!target || strncmp(target->sectname, "__cfstring", 10)) return NULL; /* CFNetwork calls its section __cfstring_CFN */
    return symbol;
}

/* constants of 10.7 and later that are numbers: g is a CGFloat, and the others are the same in 32 and 64 bits */
static const struct number_constant {
    const char *name;
    char kind;
    uint8_t count;
} number_constants[] = {
    {"_NSFontWeightUltraLight", 'g', 1}, {"_NSFontWeightThin", 'g', 1},     {"_NSFontWeightLight", 'g', 1},
    {"_NSFontWeightRegular", 'g', 1},    {"_NSFontWeightMedium", 'g', 1},   {"_NSFontWeightSemibold", 'g', 1},
    {"_NSFontWeightBold", 'g', 1},       {"_NSFontWeightHeavy", 'g', 1},    {"_NSFontWeightBlack", 'g', 1},
    {"_NSEdgeInsetsZero", 'g', 4},       {"_NSURLSessionTaskPriorityDefault", 'f', 1}, {"_NSURLSessionTaskPriorityLow", 'f', 1},
    {"_NSURLSessionTaskPriorityHigh", 'f', 1}, {"_NSURLSessionTransferSizeUnknown", 'q', 1}, {"_AVCoreAnimationBeginTimeAtZero", 'd', 1},
    {"_kCLLocationCoordinate2DInvalid", 'd', 2}, {"_kCMTimingInfoInvalid", 'f', 18}, {"_kCMTimeMappingInvalid", 'f', 24},
    {"_GLKQuaternionIdentity", 'f', 4},  {"_GLKMatrix3Identity", 'f', 9},   {"_GLKMatrix4Identity", 'f', 16},
    {"_SCNVector3Zero", 'g', 3},         {"_SCNVector4Zero", 'g', 4},       {"_SCNMatrix4Identity", 'g', 16},
    {"_GKTurnTimeoutDefault", 'd', 1},   {"_GKTurnTimeoutNone", 'd', 1},    {"_GKExchangeTimeoutDefault", 'd', 1},
    {"_GKExchangeTimeoutNone", 'd', 1},
};

static uint32_t number_constant(const char *name, int only_ask)
{
    static uint32_t cells[sizeof(number_constants) / sizeof(number_constants[0])];
    const struct number_constant *n = NULL;
    for (size_t k = 0; !n && k < sizeof(number_constants) / sizeof(number_constants[0]); ++k)
        if (!strcmp(number_constants[k].name, name)) n = &number_constants[k];
    const void *symbol = n ? dlsym(RTLD_DEFAULT, name + 1) : NULL;
    if (!symbol || only_ask) return symbol != NULL;
    uint32_t *known = &cells[n - number_constants];
    if (*known) return *known;
    const uint32_t size = n->count * (n->kind == 'g' || n->kind == 'f' ? 4u : 8u), cell = bridge_data_alloc(size);
    if (n->kind == 'g') {
        for (int k = 0; k < n->count; ++k) ((float *)g2h(cell))[k] = (float)((const CGFloat *)symbol)[k];
    } else {
        memcpy(g2h(cell), symbol, size);
    }
    return *known = cell;
}

int s32_objc_is_host_string_constant(const char *name)
{
    return host_string_constant(name) != NULL || number_constant(name, 1);
}

uint32_t s32_objc_host_string_constant(const char *name)
{
    void *const *symbol = host_string_constant(name);
    if (!symbol) return number_constant(name, 0);
    uint32_t cell = bridge_data_alloc(4);
    gw32(cell, objc_to_guest((id)*symbol));
    s32_debug("bridge: %s is the host's constant string \"%s\"", name, [(NSString *)*symbol UTF8String]);
    return cell;
}

#define NSCONST(name) \
    static void init_##name(uint32_t address) { write_constant(address, #name); }
#define NSCONST_ENTRY(name) BDATA("_" #name, 4, init_##name),

#define CONSTANTS(X) \
    X(NSDefaultRunLoopMode) X(NSRunLoopCommonModes) X(NSModalPanelRunLoopMode) X(NSEventTrackingRunLoopMode) \
    X(NSConnectionReplyMode) \
    X(NSApplicationDidFinishLaunchingNotification) X(NSApplicationWillFinishLaunchingNotification) \
    X(NSApplicationDidBecomeActiveNotification) X(NSApplicationDidResignActiveNotification) \
    X(NSApplicationWillBecomeActiveNotification) X(NSApplicationWillResignActiveNotification) \
    X(NSApplicationWillTerminateNotification) X(NSApplicationDidHideNotification) \
    X(NSApplicationDidUnhideNotification) X(NSApplicationWillHideNotification) \
    X(NSApplicationWillUnhideNotification) X(NSApplicationDidChangeScreenParametersNotification) \
    X(NSApplicationDidUpdateNotification) X(NSApplicationWillUpdateNotification) \
    X(NSWindowDidBecomeKeyNotification) X(NSWindowDidResignKeyNotification) \
    X(NSWindowDidBecomeMainNotification) X(NSWindowDidResignMainNotification) X(NSWindowWillCloseNotification) \
    X(NSWindowDidResizeNotification) X(NSWindowDidMoveNotification) X(NSWindowDidMiniaturizeNotification) \
    X(NSWindowDidDeminiaturizeNotification) X(NSWindowDidEnterFullScreenNotification) \
    X(NSWindowDidExitFullScreenNotification) X(NSWindowDidChangeScreenNotification) \
    X(NSWindowDidExposeNotification) X(NSWindowDidUpdateNotification) \
    X(NSViewFrameDidChangeNotification) X(NSViewBoundsDidChangeNotification) \
    X(NSViewGlobalFrameDidChangeNotification) X(NSMenuDidSendActionNotification) \
    X(NSDeviceRGBColorSpace) X(NSCalibratedRGBColorSpace) X(NSDeviceWhiteColorSpace) \
    X(NSCalibratedWhiteColorSpace) X(NSDeviceCMYKColorSpace) \
    X(NSFullScreenModeAllScreens) X(NSFullScreenModeSetting) X(NSFullScreenModeWindowLevel) \
    X(NSFullScreenModeApplicationPresentationOptions) \
    X(NSStringPboardType) X(NSFilenamesPboardType) X(NSTIFFPboardType) X(NSPasteboardTypeString) \
    X(NSPasteboardTypeTIFF) X(NSPasteboardTypePNG) X(NSGeneralPboard) \
    X(NSDeviceSize) X(NSDeviceResolution) X(NSDeviceIsScreen) X(NSDeviceColorSpaceName) X(NSDeviceBitsPerSample) \
    X(NSFontAttributeName) X(NSForegroundColorAttributeName) X(NSBackgroundColorAttributeName) \
    X(NSParagraphStyleAttributeName) X(NSUnderlineStyleAttributeName) \
    X(NSFileSize) X(NSFileType) X(NSFileTypeDirectory) X(NSFileTypeRegular) X(NSFileModificationDate) \
    X(NSFileCreationDate) X(NSFilePosixPermissions) X(NSFileOwnerAccountName) X(NSFileBusy) \
    X(NSLocalizedDescriptionKey) X(NSLocalizedFailureReasonErrorKey) X(NSUnderlyingErrorKey) \
    X(NSFilePathErrorKey) X(NSCocoaErrorDomain) X(NSPOSIXErrorDomain) X(NSOSStatusErrorDomain) \
    X(NSMachErrorDomain) \
    X(NSGenericException) X(NSRangeException) X(NSInvalidArgumentException) \
    X(NSInternalInconsistencyException) X(NSMallocException) X(NSObjectInaccessibleException) \
    X(NSFileHandleOperationException) X(NSDestinationInvalidException) X(NSInvalidReceivePortException) \
    X(NSUserDefaultsDidChangeNotification) X(NSCurrentLocaleDidChangeNotification) \
    X(NSSystemTimeZoneDidChangeNotification) X(NSThreadWillExitNotification) \
    X(NSWillBecomeMultiThreadedNotification) X(NSBundleDidLoadNotification) X(NSLoadedClasses) \
    X(NSWorkspaceDidActivateApplicationNotification) X(NSWorkspaceDidDeactivateApplicationNotification) \
    X(NSWorkspaceDidLaunchApplicationNotification) X(NSWorkspaceDidTerminateApplicationNotification) \
    X(NSWorkspaceWillSleepNotification) X(NSWorkspaceDidWakeNotification) X(NSWorkspaceApplicationKey) \
    X(NSWorkspaceScreensDidSleepNotification) X(NSWorkspaceScreensDidWakeNotification) \
    X(NSApplicationLaunchIsDefaultLaunchKey) X(NSApplicationLaunchUserNotificationKey) \
    X(NSImageNameApplicationIcon) X(NSAlertPanel) \
    X(NSTextDidChangeNotification) X(NSControlTextDidChangeNotification) X(NSControlTextDidEndEditingNotification) \
    X(NSURLFileScheme) X(NSURLIsDirectoryKey) X(NSURLNameKey) X(NSURLFileSizeKey) \
    X(NSMetadataQueryDidFinishGatheringNotification) X(NSPersistentDomainNotFound) \
    X(NSArgumentDomain) X(NSGlobalDomain) X(NSRegistrationDomain)

CONSTANTS(NSCONST)

static void init_appkit_version(uint32_t address)
{
    double cf, foundation, appkit;
    s32_framework_versions(&cf, &foundation, &appkit);
    memcpy(g2h(address), &appkit, 8);
}

static void init_core_data_version(uint32_t address)
{
    double v = 251;
    memcpy(g2h(address), &v, 8);
}

static void init_font_identity(uint32_t address)
{
    static const float identity[] = {1, 0, 0, 1, 0, 0};
    uint32_t matrix = bridge_data_alloc(sizeof(identity));
    memcpy(g2h(matrix), identity, sizeof(identity));
    gw32(address, matrix);
}

static void init_foundation_version(uint32_t address)
{
    double cf, foundation, appkit;
    s32_framework_versions(&cf, &foundation, &appkit);
    memcpy(g2h(address), &foundation, 8);
}

static const struct bridge_def objc_foundation_bridges[] = {
    BDATA("_NSApp", 4, init_app_cell),
    BDATA("_NSAppKitVersionNumber", 8, init_appkit_version),
    BDATA("_NSFoundationVersionNumber", 8, init_foundation_version),
    BDATA("_NSCoreDataVersionNumber", 8, init_core_data_version),
    BDATA("_NSFontIdentityMatrix", 4, init_font_identity),
    BDATA("_NSKeepAllocationStatistics", 1, NULL),
    BDATA("_NSZeroPoint", 8, NULL),
    BDATA("_NSZeroSize", 8, NULL),
    BDATA("_NSZeroRect", 16, NULL),
    BDATA("__NSConstantStringClassReference", 16, NULL),
    CONSTANTS(NSCONST_ENTRY)
    BFN("_NSLog", b_NSLog),
    BFN("_NSLogv", b_NSLogv),
    BFN("_NSApplicationMain", b_NSApplicationMain),
    BFN("_NSApplicationLoad", b_NSApplicationLoad),
    BFN("_NSStringFromClass", b_NSStringFromClass),
    BFN("_NSClassFromString", b_NSClassFromString),
    BFN("_NSSelectorFromString", b_NSSelectorFromString),
    BFN("_NSStringFromSelector", b_NSStringFromSelector),
    BFN("_NSStringFromProtocol", b_NSStringFromProtocol),
    BFN("_NSHomeDirectory", b_NSHomeDirectory),
    BFN("_NSHomeDirectoryForUser", b_NSHomeDirectoryForUser),
    BFN("_NSTemporaryDirectory", b_NSTemporaryDirectory),
    BFN("_NSUserName", b_NSUserName),
    BFN("_NSFullUserName", b_NSFullUserName),
    BFN("_NSSearchPathForDirectoriesInDomains", b_NSSearchPathForDirectoriesInDomains),
    BFN("_NSAllocateMemoryPages", b_NSAllocateMemoryPages),
    BFN("_NSDeallocateMemoryPages", b_NSDeallocateMemoryPages),
    BFN("_NSCopyMemoryPages", b_NSCopyMemoryPages),
    BFN("_NSPageSize", b_NSPageSize),
    BFN("_NSLogPageSize", b_NSLogPageSize),
    BFN("_NSRoundUpToMultipleOfPageSize", b_NSRoundUpToMultipleOfPageSize),
    BFN("_NSRoundDownToMultipleOfPageSize", b_NSRoundDownToMultipleOfPageSize),
    BFN("_NSRealMemoryAvailable", b_NSRealMemoryAvailable),
    BFN("_NSPointInRect", b_NSPointInRect),
    BFN("_NSMouseInRect", b_NSMouseInRect),
    BFN("_NSEqualRects", b_NSEqualRects),
    BFN("_NSEqualPoints", b_NSEqualPoints),
    BFN("_NSEqualSizes", b_NSEqualPoints),
    BFN("_NSIsEmptyRect", b_NSIsEmptyRect),
    BFN("_NSIntersectsRect", b_NSIntersectsRect),
    BFN("_NSContainsRect", b_NSContainsRect),
    BFN("_NSIntersectionRect", b_NSIntersectionRect),
    BFN("_NSUnionRect", b_NSUnionRect),
    BFN("_NSDivideRect", b_NSDivideRect),
    BFN("_NSInsetRect", b_NSInsetRect),
    BFN("_NSOffsetRect", b_NSOffsetRect),
    BFN("_NSIntegralRect", b_NSIntegralRect),
    BFN("_NSStringFromRect", b_NSStringFromRect),
    BFN("_NSStringFromPoint", b_NSStringFromPoint),
    BFN("_NSStringFromSize", b_NSStringFromPoint),
    BFN("_NSStringFromRange", b_NSStringFromRange),
    BFN("_NSRectFromString", b_NSRectFromString),
    BFN("_NSPointFromString", b_NSPointFromString),
    BFN("_NSSizeFromString", b_NSSizeFromString),
    BFN("_NSBeep", b_NSBeep),
    BFN("_NSRectFill", b_NSRectFill),
    BFN("_NSFrameRect", b_NSFrameRect),
    BFN("_NSRectFillUsingOperation", b_NSRectFillUsingOperation),
    BFN("_NSFrameRectWithWidth", b_NSFrameRectWithWidth),
    BFN("_NSFrameRectWithWidthUsingOperation", b_NSFrameRectWithWidthUsingOperation),
    BFN("_NSEraseRect", b_NSEraseRect),
    BFN("_NSRectClip", b_NSRectClip),
    BFN("_NSRectFillList", b_NSRectFillList),
    BFN("_NSRectFillListUsingOperation", b_NSRectFillListUsingOperation),
    BFN("_NSRectClipList", b_NSRectClipList),
    BFN("_NSDeallocateObject", b_NSDeallocateObject),
    BFN("_NSIncrementExtraRefCount", b_NSIncrementExtraRefCount),
    BFN("_NSDecrementExtraRefCountWasZero", b_NSDecrementExtraRefCountWasZero),
    BFN("_NSExtraRefCount", b_NSExtraRefCount),
    BFN("_NSShouldRetainWithZone", b_NSShouldRetainWithZone),
    BFN("_NSDefaultMallocZone", b_NSDefaultMallocZone),
    BFN("_NSZoneMalloc", b_NSZoneMalloc),
    BFN("_NSZoneCalloc", b_NSZoneCalloc),
    BFN("_NSZoneRealloc", b_NSZoneRealloc),
    BFN("_NSZoneFree", b_NSZoneFree),
    BFN("_NSZoneFromPointer", b_NSZoneFromPointer),
    BFN("_NSMakeCollectable", b_identity),
    BFN("_NSRunAlertPanel", b_NSRunAlertPanel),
    BFN("_NSRunCriticalAlertPanel", b_NSRunCriticalAlertPanel),
    BFN("_NSRunInformationalAlertPanel", b_NSRunInformationalAlertPanel),
    BFN("_NSRunAlertPanelRelativeToWindow", b_NSRunAlertPanelRelativeToWindow),
    BFN("_NSRunCriticalAlertPanelRelativeToWindow", b_NSRunCriticalAlertPanelRelativeToWindow),
    BFN("_NSRunInformationalAlertPanelRelativeToWindow", b_NSRunInformationalAlertPanelRelativeToWindow),
    BFN("_NSBeginAlertSheet", b_NSBeginAlertSheet_main),
    BFN("_NSBeginCriticalAlertSheet", b_NSBeginCriticalAlertSheet_main),
    BFN("_NSBeginInformationalAlertSheet", b_NSBeginInformationalAlertSheet_main),
    BFN("_NSGetAlertPanel", b_NSGetAlertPanel_main),
    BFN("_NSGetCriticalAlertPanel", b_NSGetCriticalAlertPanel_main),
    BFN("_NSGetInformationalAlertPanel", b_NSGetInformationalAlertPanel_main),
    BFN("_NSReleaseAlertPanel", b_NSReleaseAlertPanel_main),
    BFN("_CPSGetCurrentProcess", b_CPSGetCurrentProcess),
    BFN("_CPSEnableForegroundOperation", b_CPSEnableForegroundOperation),
    BFN("_CPSSetFrontProcess", b_CPSSetFrontProcess),
};

static NSBundle *guest_bundle;
static IMP original_main_bundle;

static NSBundle *main_bundle(id self, SEL _cmd)
{
    if (!guest_bundle) {
        const char *path = s32_guest_bundle_path();
        if (path) guest_bundle = [[NSBundle alloc] initWithPath:[NSString stringWithUTF8String:path]];
    }
    return guest_bundle ? guest_bundle : ((NSBundle * (*)(id, SEL)) original_main_bundle)(self, _cmd);
}

static IMP original_bundle_for_class;

static NSString *enclosing_bundle(const char *image_path)
{
    char path[PATH_MAX];
    strlcpy(path, image_path, sizeof(path));
    static const char *const suffixes[] = {".framework", ".bundle", ".plugin", ".app", NULL};
    for (char *slash = strrchr(path, '/'); slash; slash = strrchr(path, '/')) {
        *slash = '\0';
        size_t n = strlen(path);
        for (int k = 0; suffixes[k]; ++k) {
            size_t m = strlen(suffixes[k]);
            if (n > m && !strcmp(path + n - m, suffixes[k])) return [NSString stringWithUTF8String:path];
        }
        if (n > 15 && !strcmp(path + n - 15, "/Contents/MacOS")) {
            path[n - 15] = '\0';
            return [NSString stringWithUTF8String:path];
        }
    }
    return nil;
}

static NSBundle *bundle_for_class(id self, SEL _cmd, Class cls)
{
    if (cls && class_isMetaClass(cls)) cls = objc_getClass(class_getName(cls));
    struct gclass *g = gclass_for_host_class(cls);
    if (!g || !g->image || !g->image->path)
        return ((NSBundle * (*)(id, SEL, Class)) original_bundle_for_class)(self, _cmd, cls);
    NSBundle *main = [NSBundle mainBundle];
    NSString *path = objc_shown_path(enclosing_bundle(g->image->path));
    if (!path || [[path stringByStandardizingPath] isEqualToString:[[main bundlePath] stringByStandardizingPath]])
        return main;
    NSBundle *bundle = [NSBundle bundleWithPath:path];
    return bundle ? bundle : main;
}

static void no_op(id self, SEL _cmd)
{
}

static void no_op_arg(id self, SEL _cmd, id arg)
{
}

static const char headless_fullscreen_key = 0;
static IMP original_style_mask, original_set_style_mask;

static void headless_toggle_fullscreen(id self, SEL _cmd, id sender)
{
    static const char key = 0;
    BOOL entering = ![objc_getAssociatedObject(self, &key) boolValue];
    objc_setAssociatedObject(self, &key, @(entering), OBJC_ASSOCIATION_RETAIN);
    s32_main_turn(^{
        NSNotificationCenter *center = [NSNotificationCenter defaultCenter];
        id<NSWindowDelegate> delegate = [(NSWindow *)self delegate];
        if (entering && [delegate respondsToSelector:@selector(window:willUseFullScreenContentSize:)])
            [delegate window:self willUseFullScreenContentSize:s32_screen_area([[NSScreen screens] firstObject]).size];
        [center postNotificationName:entering ? NSWindowWillEnterFullScreenNotification : NSWindowWillExitFullScreenNotification
                              object:self];
        objc_setAssociatedObject(self, &headless_fullscreen_key, entering ? @YES : nil, OBJC_ASSOCIATION_RETAIN);
        [center postNotificationName:entering ? NSWindowDidEnterFullScreenNotification : NSWindowDidExitFullScreenNotification
                              object:self];
    });
}

static NSWindowStyleMask headless_style_mask(id self, SEL _cmd)
{
    NSWindowStyleMask mask = ((NSWindowStyleMask(*)(id, SEL))original_style_mask)(self, _cmd);
    return objc_getAssociatedObject(self, &headless_fullscreen_key) ? mask | NSWindowStyleMaskFullScreen : mask;
}

static void headless_set_style_mask(id self, SEL _cmd, NSWindowStyleMask mask)
{
    ((void (*)(id, SEL, NSWindowStyleMask))original_set_style_mask)(self, _cmd, mask & ~NSWindowStyleMaskFullScreen);
}

static NSHashTable *headless_shown;
static NSPointerArray *headless_order;
static NSWindow *headless_key, *headless_main;

static void set_key(NSWindow *window)
{
    if (window == headless_key) return;
    NSWindow *old = headless_key;
    headless_key = window;
    [old resignKeyWindow];
    [window becomeKeyWindow];
}

static void set_main(NSWindow *window)
{
    if (window == headless_main) return;
    NSWindow *old = headless_main;
    headless_main = window;
    [old resignMainWindow];
    [window becomeMainWindow];
}

/* AppKit only lets a window that is on screen become main. */
static BOOL can_be_main(NSWindow *w)
{
    if ([w canBecomeMainWindow]) return YES;
    if ([w methodForSelector:@selector(canBecomeMainWindow)] != [NSWindow instanceMethodForSelector:@selector(canBecomeMainWindow)])
        return NO;
    return [headless_shown containsObject:w] && ![w isKindOfClass:[NSPanel class]] &&
           ([w styleMask] & (NSWindowStyleMaskTitled | NSWindowStyleMaskResizable));
}

static NSWindow *front_shown(BOOL key)
{
    [headless_order compact];
    for (NSInteger k = (NSInteger)[headless_order count] - 1; k >= 0; --k) {
        NSWindow *w = [headless_order pointerAtIndex:(NSUInteger)k];
        if (w && [headless_shown containsObject:w] && (key ? [w canBecomeKeyWindow] : can_be_main(w))) return w;
    }
    return nil;
}

static void mark_shown(id window, BOOL visible)
{
    if (visible) {
        s32_window_give_device(window); /* on screen it gets one as it is ordered in, and shows nothing without */
        s32_nsopengl_window_appears(window);
    }
    if (!headless_shown) {
        headless_shown = [[NSHashTable weakObjectsHashTable] retain];
        headless_order = [[NSPointerArray weakObjectsPointerArray] retain];
    }
    for (NSUInteger k = 0; k < [headless_order count]; ++k) {
        if ([headless_order pointerAtIndex:k] == window) {
            [headless_order removePointerAtIndex:k];
            break;
        }
    }
    if (visible) {
        [headless_shown addObject:window];
        [headless_order addPointer:window];
        return;
    }
    [headless_shown removeObject:window];
    if (window == headless_key) set_key(front_shown(YES));
    if (window == headless_main) set_main(front_shown(NO));
}

static void record_window(NSWindow *window)
{
    static char counted;
    if ([@[ @"S32CarbonWindow", @"S32BlackWindow" ] containsObject:[window className]] || objc_getAssociatedObject(window, &counted)) return;
    objc_setAssociatedObject(window, &counted, @YES, OBJC_ASSOCIATION_RETAIN);
    s32_record_window([[window title] UTF8String], (int)[[window contentView] frame].size.width, (int)[[window contentView] frame].size.height);
}

static void shown(id self, SEL _cmd)
{
    mark_shown(self, YES);
    record_window(self);
}

static void shown_arg(id self, SEL _cmd, id arg)
{
    mark_shown(self, YES);
    record_window(self);
}

static void make_key_and_front(id self, SEL _cmd, id arg)
{
    mark_shown(self, YES);
    if ([self canBecomeKeyWindow]) set_key(self);
    if (can_be_main(self)) set_main(self);
    record_window(self);
}

static void make_key(id self, SEL _cmd)
{
    if ([self canBecomeKeyWindow]) set_key(self);
}

static void make_main(id self, SEL _cmd)
{
    if (can_be_main(self)) set_main(self);
}

static const char miniaturized_key = 0;

static void post_window(NSString *name, id window)
{
    [[NSNotificationCenter defaultCenter] postNotificationName:name object:window];
}

static BOOL is_miniaturized(id self, SEL _cmd) { return objc_getAssociatedObject(self, &miniaturized_key) != nil; }

static void miniaturize(id self, SEL _cmd, id sender)
{
    if (is_miniaturized(self, _cmd)) return;
    post_window(NSWindowWillMiniaturizeNotification, self);
    objc_setAssociatedObject(self, &miniaturized_key, @1, OBJC_ASSOCIATION_RETAIN);
    BOOL was_main = self == headless_main;
    if (was_main) {
        headless_main = nil;
        [self resignMainWindow];
    }
    mark_shown(self, NO);
    if (was_main) set_main(front_shown(NO));
    post_window(NSWindowDidMiniaturizeNotification, self);
}

static void deminiaturize(id self, SEL _cmd, id sender)
{
    if (!is_miniaturized(self, _cmd)) return;
    objc_setAssociatedObject(self, &miniaturized_key, nil, OBJC_ASSOCIATION_RETAIN);
    mark_shown(self, YES);
    if ([self canBecomeKeyWindow]) set_key(self);
    if (can_be_main(self)) set_main(self);
    post_window(NSWindowDidDeminiaturizeNotification, self);
}

static BOOL is_key(id self, SEL _cmd) { return self == headless_key; }
static BOOL is_main(id self, SEL _cmd) { return self == headless_main; }
static id app_key_window(id self, SEL _cmd) { return headless_key; }
static id app_main_window(id self, SEL _cmd) { return headless_main; }

static IMP original_app_send_event;

static void app_send_event(id self, SEL _cmd, NSEvent *event)
{
    NSEventType type = [event type];
    int plain = type == NSEventTypeKeyUp || (type == NSEventTypeKeyDown && !([event modifierFlags] & NSEventModifierFlagCommand));
    carbon_cocoa_event(event, ^{
        if (plain && headless_key) [headless_key sendEvent:event];
        else ((void (*)(id, SEL, id))original_app_send_event)(self, _cmd, event);
    });
}

static const char guest_alpha_key = 0, guest_ignores_key = 0;
static IMP original_init_window, original_set_alpha, original_set_ignores;
static int ordering_out;

static id init_window(id self, SEL _cmd, NSRect content, NSWindowStyleMask mask, NSBackingStoreType backing, BOOL defer)
{
    self = ((id (*)(id, SEL, NSRect, NSWindowStyleMask, NSBackingStoreType, BOOL))original_init_window)(self, _cmd, content, mask, backing, defer);
    if (!self) return nil;
    /* runModalSession: puts its window on the screen by itself */
    ((void (*)(id, SEL, CGFloat))original_set_alpha)(self, @selector(setAlphaValue:), 0);
    ((void (*)(id, SEL, BOOL))original_set_ignores)(self, @selector(setIgnoresMouseEvents:), YES);
    return self;
}

static void set_alpha(id self, SEL _cmd, CGFloat alpha)
{
    objc_setAssociatedObject(self, &guest_alpha_key, [NSNumber numberWithDouble:alpha], OBJC_ASSOCIATION_RETAIN);
}

static CGFloat guest_alpha(id self, SEL _cmd)
{
    NSNumber *alpha = objc_getAssociatedObject(self, &guest_alpha_key);
    if (ordering_out) return 0; /* AppKit hands this to the window server again */
    return alpha ? [alpha doubleValue] : 1;
}

static void set_ignores(id self, SEL _cmd, BOOL ignores)
{
    objc_setAssociatedObject(self, &guest_ignores_key, ignores ? @YES : nil, OBJC_ASSOCIATION_RETAIN);
}

static BOOL guest_ignores(id self, SEL _cmd) { return objc_getAssociatedObject(self, &guest_ignores_key) != nil; }

static IMP original_order_window;
static IMP original_set_visible;

static void order_window(id self, SEL _cmd, NSWindowOrderingMode place, NSInteger other)
{
    if (place == NSWindowOut && original_order_window) {
        ordering_out++;
        ((void (*)(id, SEL, NSWindowOrderingMode, NSInteger))original_order_window)(self, _cmd, place, other);
        ordering_out--;
    }
    mark_shown(self, place != NSWindowOut);
}

static void set_visible(id self, SEL _cmd, BOOL visible)
{
    mark_shown(self, visible);
    if (visible || !original_set_visible) return;
    ordering_out++;
    ((void (*)(id, SEL, BOOL))original_set_visible)(self, _cmd, visible);
    ordering_out--;
}

static BOOL headless_is_visible(id self, SEL _cmd)
{
    return [headless_shown containsObject:self];
}

static void display_shown_windows(void)
{
    static CFAbsoluteTime last;
    static int waiting;
    CFAbsoluteTime now = CFAbsoluteTimeGetCurrent();
    if (now - last < 1.0 / 30) {
        if (waiting) return;
        waiting = 1;
        CFRunLoopTimerRef timer = CFRunLoopTimerCreateWithHandler(NULL, last + 1.0 / 30, 0, 0, 0, ^(CFRunLoopTimerRef t) { waiting = 0; });
        CFRunLoopAddTimer(CFRunLoopGetMain(), timer, kCFRunLoopCommonModes);
        CFRelease(timer);
        return;
    }
    last = now;
    for (NSWindow *window in [headless_shown allObjects]) {
        if ([window viewsNeedDisplay]) [window displayIfNeeded];
    }
}

static BOOL refuse_bool(id self, SEL _cmd, id a, id b)
{
    return NO;
}

static BOOL set_policy(id self, SEL _cmd, NSApplicationActivationPolicy policy)
{
    return ((BOOL(*)(id, SEL, NSApplicationActivationPolicy))original_set_policy)(self, _cmd,
                                                                                  NSApplicationActivationPolicyProhibited);
}

static const char panel_answer_key = 0;

static NSModalResponse apply_panel_answer(id panel, struct panel_answer *a)
{
    const char *kind = object_getClassName(panel);
    NSModalResponse code = NSModalResponseCancel;
    if (a->kind == PANEL_PATHS) {
        NSMutableArray *urls = [NSMutableArray array];
        for (int k = 0; k < a->count; ++k) [urls addObject:[NSURL fileURLWithPath:[NSString stringWithUTF8String:a->paths[k]]]];
        objc_setAssociatedObject(panel, &panel_answer_key, urls, OBJC_ASSOCIATION_RETAIN);
        s32_debug("appkit: %s answered with %s", kind, a->paths[0]);
        code = NSModalResponseOK;
    } else if (a->kind == PANEL_OK) {
        code = NSModalResponseOK;
    } else if (a->kind != PANEL_CANCEL) {
        panel_unfit(kind, a);
    }
    panel_free(a);
    return code;
}

static NSModalResponse modal_cancel(id self, SEL _cmd)
{
    struct panel_answer a;
    if (!panel_next(object_getClassName(self), &a, NULL)) return NSModalResponseCancel;
    return apply_panel_answer(self, &a);
}

static NSModalResponse modal_cancel_with(id self, SEL _cmd, id a, id b)
{
    return modal_cancel(self, _cmd);
}

static NSModalResponse modal_cancel_with3(id self, SEL _cmd, id a, id b, id c)
{
    return modal_cancel(self, _cmd);
}

struct sheet_end {
    id panel, delegate;
    SEL did_end;
    void *context;
};

static void end_sheet(struct sheet_end *e, NSModalResponse code)
{
    if (e->delegate && e->did_end) {
        s32_main_turn(^{
            ((void (*)(id, SEL, id, NSInteger, void *))objc_msgSend)(e->delegate, e->did_end, e->panel, code, e->context);
            [e->panel release];
            [e->delegate release];
            free(e);
        });
        return;
    }
    [e->panel release];
    [e->delegate release];
    free(e);
}

static void sheet_answered(struct panel_waiter *w)
{
    struct sheet_end *e = w->context;
    NSModalResponse code = apply_panel_answer(e->panel, &w->answer);
    free(w);
    end_sheet(e, code);
}

static void answer_sheet(id panel, id delegate, SEL did_end, void *context)
{
    struct sheet_end *e = calloc(1, sizeof(*e));
    e->panel = [panel retain];
    e->delegate = [delegate retain];
    e->did_end = did_end;
    e->context = context;
    struct panel_answer a;
    if (panel_take(object_getClassName(panel), &a)) {
        end_sheet(e, apply_panel_answer(panel, &a));
    } else if (panel_script_pending()) {
        struct panel_waiter *w = calloc(1, sizeof(*w));
        w->kind = object_getClassName(panel);
        w->answered = sheet_answered;
        w->context = e;
        panel_waiter_add(w);
    } else {
        end_sheet(e, NSModalResponseCancel);
    }
}

static void open_sheet(id self, SEL _cmd, id directory, id file, id types, id window, id delegate, SEL did_end, void *context)
{
    answer_sheet(self, delegate, did_end, context);
}

static void open_modeless(id self, SEL _cmd, id directory, id file, id types, id delegate, SEL did_end, void *context)
{
    answer_sheet(self, delegate, did_end, context);
}

static void save_sheet(id self, SEL _cmd, id directory, id file, id window, id delegate, SEL did_end, void *context)
{
    answer_sheet(self, delegate, did_end, context);
}

static IMP original_panel_url, original_panel_urls;

static NSURL *panel_url(id self, SEL _cmd)
{
    NSArray *answer = objc_getAssociatedObject(self, &panel_answer_key);
    return [answer count] ? [answer objectAtIndex:0] : ((NSURL * (*)(id, SEL))original_panel_url)(self, _cmd);
}

static NSArray *panel_urls(id self, SEL _cmd)
{
    NSArray *answer = objc_getAssociatedObject(self, &panel_answer_key);
    return [answer count] ? answer : ((NSArray * (*)(id, SEL))original_panel_urls)(self, _cmd);
}

@interface NSSavePanel (S32PanelAnswers)
- (NSString *)s32_answeredFilename;
@end

@implementation NSSavePanel (S32PanelAnswers)
- (NSString *)s32_answeredFilename
{
    return [[self URL] path];
}
@end

@interface NSOpenPanel (S32PanelAnswers)
- (NSArray *)s32_answeredFilenames;
@end

@implementation NSOpenPanel (S32PanelAnswers)
- (NSArray *)s32_answeredFilenames
{
    NSMutableArray *paths = [NSMutableArray array];
    for (NSURL *url in [self URLs]) [paths addObject:[url path]];
    return paths;
}
@end

static NSModalResponse modal_window(id self, SEL _cmd, id window)
{
    NSAlert *alert = window ? objc_getAssociatedObject(window, &panel_alert_key) : nil;
    if (!alert) return NSModalResponseAbort;
    make_key_and_front(window, _cmd, nil);
    for (NSButton *button in [alert buttons])
        if (![button isHidden]) return [button tag];
    return NSModalResponseAbort;
}

static IMP original_begin_session;

static NSModalSession begin_session(id self, SEL _cmd, id window)
{
    if (window) make_key_and_front(window, _cmd, nil);
    return ((NSModalSession(*)(id, SEL, id))original_begin_session)(self, _cmd, window);
}

static NSModalResponse alert_modal(id self, SEL _cmd)
{
    s32_record_alert([[self messageText] UTF8String], [[self informativeText] UTF8String]);
    return NSAlertFirstButtonReturn;
}

static IMP replace(Class cls, SEL sel, IMP imp)
{
    Method m = objc_find_method_quietly(cls, sel);
    if (!m) return NULL;
    IMP old = method_getImplementation(m);
    class_replaceMethod(cls, sel, imp, method_getTypeEncoding(m));
    return old;
}

static NSMutableDictionary *view_tags;
static NSInteger next_view_tag;

static NSInteger guest_tag_for(NSInteger host)
{
    @synchronized([NSView class]) {
        if (!view_tags) view_tags = [[NSMutableDictionary alloc] init];
        NSInteger guest = ++next_view_tag;
        [view_tags setObject:[NSNumber numberWithInteger:host] forKey:[NSNumber numberWithInteger:guest]];
        return guest;
    }
}

static NSNumber *take_host_tag(NSInteger guest)
{
    @synchronized([NSView class]) {
        NSNumber *host = [[[view_tags objectForKey:[NSNumber numberWithInteger:guest]] retain] autorelease];
        if (host) [view_tags removeObjectForKey:[NSNumber numberWithInteger:guest]];
        return host;
    }
}

@implementation NSView (S32GuestTags)
- (NSTrackingRectTag)s32_guestAddTrackingRect:(NSRect)rect owner:(id)owner userData:(void *)data assumeInside:(BOOL)inside
{
    return guest_tag_for([self addTrackingRect:rect owner:owner userData:data assumeInside:inside]);
}
- (void)s32_guestRemoveTrackingRect:(NSTrackingRectTag)tag
{
    NSNumber *host = take_host_tag(tag);
    if (host) [self removeTrackingRect:[host integerValue]];
}
- (NSToolTipTag)s32_guestAddToolTipRect:(NSRect)rect owner:(id)owner userData:(void *)data
{
    return guest_tag_for([self addToolTipRect:rect owner:owner userData:data]);
}
- (void)s32_guestRemoveToolTip:(NSToolTipTag)tag
{
    NSNumber *host = take_host_tag(tag);
    if (host) [self removeToolTip:[host integerValue]];
}
@end

/* Once AppKit of macOS 27 has laid out a slider or stepper with its plain cell, a cell with a trackMouse: method that
   comes later gets no clicks, unless another plain one is laid out in between. */
static void set_cell(NSControl *control, NSCell *cell, Class plain)
{
    IMP usual = class_getMethodImplementation(plain, @selector(trackMouse:inRect:ofView:untilMouseUp:));
    BOOL tracks = [cell isKindOfClass:plain] && class_getMethodImplementation(object_getClass(cell), @selector(trackMouse:inRect:ofView:untilMouseUp:)) != usual;
    NSCell *now = [control cell];
    if (tracks && now && class_getMethodImplementation(object_getClass(now), @selector(trackMouse:inRect:ofView:untilMouseUp:)) == usual) {
        IMP set = objc_native_imp(control, @selector(setCell:));
        NSCell *between = [[plain alloc] init];
        [[cell retain] autorelease];
        if (set) ((void (*)(id, SEL, id))set)(control, @selector(setCell:), between);
        [between release];
        [control setNeedsLayout:YES];
        [control layoutSubtreeIfNeeded];
    }
    [control setCell:cell];
}

@implementation NSSlider (S32Cell)
- (void)s32_setCell:(NSCell *)cell { set_cell(self, cell, [NSSliderCell class]); }
@end

@implementation NSStepper (S32Cell)
- (void)s32_setCell:(NSCell *)cell { set_cell(self, cell, [NSStepperCell class]); }
@end

/* Real macOS starts a program as the active one, but says so only after it has finished launching and
   done what it queued on the main thread by then. */
enum { NOT_LAUNCHING, LAUNCHING, LAUNCHED };
static int launch;
static NSEvent *early_activation;

/* AppKit chooses the key window as the program becomes active. One that ran an event loop before it had launched was active
   then, and the window it shows since would get no keys. */
static void choose_key_window(void)
{
    NSWindow *found = s32_headless() ? front_shown(YES) : nil;
    if (!s32_headless() && [NSApp isActive]) {
        for (NSWindow *window in [NSApp orderedWindows]) {
            if (!found && [window isVisible] && [window canBecomeKeyWindow]) found = window;
        }
    }
    if (!found || [NSApp keyWindow]) return;
    [found makeKeyWindow];
    if (![NSApp mainWindow]) [found makeMainWindow];
}

@implementation NSApplication (S32Guest)
- (BOOL)s32_guestIsActive
{
    return s32_headless() || launch == LAUNCHING ? YES : [self isActive];
}
- (void)s32_launched:(NSNumber *)rounds
{
    if (launch == LAUNCHED) return;
    if ([rounds intValue]) {
        [self performSelectorOnMainThread:@selector(s32_launched:) withObject:@([rounds intValue] - 1) waitUntilDone:NO];
        return;
    }
    launch = LAUNCHED;
    if (early_activation) [self postEvent:early_activation atStart:YES];
    else choose_key_window();
    [early_activation release];
    early_activation = nil;
}
@end

static void watch_launch(void)
{
    [[NSNotificationCenter defaultCenter] addObserverForName:NSApplicationDidFinishLaunchingNotification object:nil
                                                       queue:nil
                                                  usingBlock:^(NSNotification *note) {
                                                      (void)note;
                                                      [NSApp s32_launched:@1];
                                                  }];
}

/* A program that switches between a window and the full screen hides its window, and may ask whether that is the key one before it
   shows it again. Zuma's Revenge takes a no for being inactive: it stops drawing, or ignores the mouse, for good. The window that
   was key last still answers yes until the run loop turns. setFullScreen of an NSOpenGLContext had no window of its own either:
   while ours has the keys, the program's answers for it. */
static const void *last_key_window; /* only compared */
static int key_window_left;

static int is_full_screen_window(NSWindow *window)
{
    return window && [window isKindOfClass:objc_getClass("S32FullScreenWindow")];
}

/* A program may also hide its key window for good while a full screen context shows its picture, as Zuma's Revenge does when its
   options close. AppKit gives the keys to no other window then, and the next click would only make ours the key one. */
static void full_screen_window_takes_keys(void)
{
    if (![NSApp isActive] || [NSApp keyWindow]) return;
    for (NSWindow *window in [NSApp orderedWindows]) {
        if (!is_full_screen_window(window) || ![window isVisible]) continue;
        s32_debug("appkit: the full screen window takes the keys, no other has them");
        [window makeKeyWindow];
        return;
    }
}

@implementation NSWindow (S32Key)
- (BOOL)s32_isKeyWindow
{
    BOOL key = ((BOOL(*)(id, SEL))class_getMethodImplementation([NSWindow class], @selector(isKeyWindow)))(self, @selector(isKeyWindow));
    if (key || self != last_key_window || ![NSApp isActive]) return key;
    NSWindow *now = [NSApp keyWindow];
    if (now ? !is_full_screen_window(now) : !key_window_left) return key;
    s32_debug("appkit: the window that was key last still is, %s", now ? "for the full screen one" : "until the run loop turns");
    return YES;
}
@end

static IMP original_send_event;

static void send_event(id self, SEL _cmd, NSEvent *event)
{
    if (launch == LAUNCHING && [event type] == NSEventTypeAppKitDefined) {
        if ([event subtype] == NSEventSubtypeApplicationActivated) {
            s32_debug("appkit: active before the program has launched; it is told later");
            [early_activation release];
            early_activation = [event retain];
            return;
        }
        if ([event subtype] == NSEventSubtypeApplicationDeactivated && early_activation) {
            [early_activation release];
            early_activation = nil;
            return;
        }
    }
    carbon_cocoa_event(event, ^{ ((void (*)(id, SEL, NSEvent *))original_send_event)(self, _cmd, event); });
}

static void quiet_no_responder(id self, SEL _cmd, SEL event)
{
    static int announced;
    if (!announced++) s32_debug("appkit: nothing handled %s; not beeping", sel_getName(event));
}

static IMP original_finish_launching;

static IMP original_make_key_front;
static void finish_launching(id self, SEL _cmd);

/* Some games bring themselves to the front in every frame, and the window server takes milliseconds to answer. */
static int is_in_front(NSWindow *self)
{
    if (![NSApp isActive] || ![self isKeyWindow] || ![self isVisible] || [self isMiniaturized] || ![self isOnActiveSpace]) return 0;
    for (NSWindow *other in [NSApp windows])
        if (other != self && [other isVisible] && [other level] >= [self level]) return 0;
    return 1;
}

static IMP original_activate;

static void activate_on_screen(id self, SEL _cmd, BOOL ignoring)
{
    if ([self isActive] && ![self isHidden]) return;
    ((void (*)(id, SEL, BOOL))original_activate)(self, _cmd, ignoring);
}

static IMP original_order_front, original_order_regardless, original_order_on_screen;

static void order_front_on_screen(id self, SEL _cmd, id sender)
{
    s32_nsopengl_window_appears(self);
    ((void (*)(id, SEL, id))original_order_front)(self, _cmd, sender);
    ask_with_window(self);
}

static void order_regardless_on_screen(id self, SEL _cmd)
{
    s32_nsopengl_window_appears(self);
    ((void (*)(id, SEL))original_order_regardless)(self, _cmd);
    ask_with_window(self);
}

static void order_on_screen(id self, SEL _cmd, NSWindowOrderingMode place, NSInteger other)
{
    if (place != NSWindowOut) s32_nsopengl_window_appears(self);
    ((void (*)(id, SEL, NSWindowOrderingMode, NSInteger))original_order_on_screen)(self, _cmd, place, other);
    ask_with_window(self);
}

static void make_key_front_on_screen(id self, SEL _cmd, id sender)
{
    if (is_in_front(self)) return;
    s32_nsopengl_window_appears(self);
    ((void (*)(id, SEL, id))original_make_key_front)(self, _cmd, sender);
    if (s32_never_active()) [self orderFrontRegardless];
    ask_with_window(self);
}

/* A view may answer AppKit's question which part of it does not move the window, as Firefox does for its tab strip.
   10.7's window server went by the answer. Now the program hands the drag over itself. */
static IMP original_window_event;
static struct {
    NSInteger window;
    NSEvent *down;
    NSPoint pointer, origin;
    NSTimeInterval handed_over;
    int alone, served;
} drag;

static int moves_window(NSWindow *window, NSEvent *event)
{
    typedef bool (*inside_fn)(CFTypeRef, const CGPoint *);
    static inside_fn inside;
    if (!inside) inside = (inside_fn)dlsym(RTLD_DEFAULT, "CGSPointInRegion");
    if (!inside || ![window isMovable] || ![window isMovableByWindowBackground] || ([event modifierFlags] & NSEventModifierFlagControl) ||
        ([window styleMask] & NSWindowStyleMaskFullScreen)) return 0;
    NSPoint at = [event locationInWindow];
    NSView *top = [window contentView] ?: objc_lost_content_view(window);
    while ([top superview]) top = [top superview];
    NSView *hit = [top hitTest:at];
    SEL ask = sel_registerName("_regionForOpaqueDescendants:forMove:");
    if (!hit || ![hit respondsToSelector:ask] || [hit methodForSelector:ask] == [NSView instanceMethodForSelector:ask] ||
        ![hit mouseDownCanMoveWindow]) return 0;
    CFTypeRef fixed = ((CFTypeRef (*)(id, SEL, NSRect, BOOL))objc_msgSend)(hit, ask, [hit bounds], YES);
    CGPoint from_top = {at.x, [window frame].size.height - at.y};
    return fixed && !inside(fixed, &from_top);
}

static int still_there(NSWindow *window)
{
    const void *number = (const void *)(uintptr_t)[window windowNumber];
    CFArrayRef one = CFArrayCreate(NULL, &number, 1, NULL), found = CGWindowListCreateDescriptionFromArray(one);
    CGRect now = CGRectNull;
    if (found && CFArrayGetCount(found)) {
        CFDictionaryRef bounds = CFDictionaryGetValue(CFArrayGetValueAtIndex(found, 0), kCGWindowBounds);
        if (bounds) CGRectMakeWithDictionaryRepresentation(bounds, &now);
    }
    if (found) CFRelease(found);
    CFRelease(one);
    CGFloat top = CGRectGetHeight(CGDisplayBounds(CGMainDisplayID())) - drag.origin.y - [window frame].size.height;
    return !CGRectIsNull(now) && fabs(now.origin.x - drag.origin.x) < 1 && fabs(now.origin.y - top) < 1;
}

/* Only for a window server that leaves the drag alone: a window moved from both sides shakes. */
static void drag_alone(NSWindow *window, NSEvent *event)
{
    NSPoint now = [NSEvent mouseLocation];
    CGFloat x = now.x - drag.pointer.x, y = now.y - drag.pointer.y;
    if (!drag.alone) {
        if (drag.served || (drag.served = !still_there(window)) || [event timestamp] - drag.handed_over < 0.4 || hypot(x, y) < 24) return;
        drag.alone = 1;
        s32_warn("appkit: the window server does not move the window; it is moved here");
    }
    [window setFrameOrigin:NSMakePoint(drag.origin.x + x, drag.origin.y + y)];
}

static void window_event(NSWindow *self, SEL _cmd, NSEvent *event)
{
    void (*pass)(id, SEL, NSEvent *) = (void (*)(id, SEL, NSEvent *))original_window_event;
    NSEventType type = [event type];
    if (type == NSEventTypeLeftMouseDown && in_front_unnoticed()) see_that_it_is_active(8, 0);
    if (type != NSEventTypeLeftMouseDown && type != NSEventTypeLeftMouseDragged && type != NSEventTypeLeftMouseUp) {
        pass(self, _cmd, event);
        return;
    }
    int mine = drag.down && drag.window == [self windowNumber];
    if (type == NSEventTypeLeftMouseDragged && mine) {
        if (drag.handed_over) {
            drag_alone(self, event);
            return;
        }
        drag.handed_over = [[NSProcessInfo processInfo] systemUptime];
        NSEvent *down = [[drag.down retain] autorelease];
        /* the server may keep the button's release for itself */
        pass(self, _cmd, [NSEvent mouseEventWithType:NSEventTypeLeftMouseUp location:[down locationInWindow]
                                       modifierFlags:[event modifierFlags] timestamp:[event timestamp] windowNumber:[self windowNumber]
                                             context:nil eventNumber:[down eventNumber] clickCount:[down clickCount] pressure:0]);
        [self performWindowDragWithEvent:down];
        return;
    }
    if (type != NSEventTypeLeftMouseDragged) {
        int over = mine && drag.handed_over;
        [drag.down release];
        memset(&drag, 0, sizeof(drag));
        if (type == NSEventTypeLeftMouseUp && over) return;
    }
    if (type != NSEventTypeLeftMouseDown || !moves_window(self, event)) {
        pass(self, _cmd, event);
        return;
    }
    drag.down = [event retain];
    drag.window = [self windowNumber];
    drag.pointer = [self convertPointToScreen:[event locationInWindow]];
    drag.origin = [self frame].origin;
    pass(self, _cmd, event);
}

static void install_on_screen(void)
{
    s32_cursor_image_start();
    original_window_event = replace(objc_getClass("NSWindow"), @selector(sendEvent:), (IMP)window_event);
    original_finish_launching = replace(objc_getClass("NSApplication"), @selector(finishLaunching), (IMP)finish_launching);
    original_send_event = replace(objc_getClass("NSApplication"), @selector(sendEvent:), (IMP)send_event);
    watch_launch();
    original_make_key_front = replace(objc_getClass("NSWindow"), @selector(makeKeyAndOrderFront:),
                                      (IMP)make_key_front_on_screen);
    Class window = objc_getClass("NSWindow");
    original_order_front = replace(window, @selector(orderFront:), (IMP)order_front_on_screen);
    original_order_regardless = replace(window, @selector(orderFrontRegardless), (IMP)order_regardless_on_screen);
    original_order_on_screen = replace(window, @selector(orderWindow:relativeTo:), (IMP)order_on_screen);
    original_activate = replace(objc_getClass("NSApplication"), @selector(activateIgnoringOtherApps:), (IMP)activate_on_screen);
    [[NSNotificationCenter defaultCenter] addObserverForName:NSApplicationDidBecomeActiveNotification object:nil
                                                       queue:nil
                                                  usingBlock:^(NSNotification *note) {
                                                      (void)note;
                                                      app_was_active = 1;
                                                      s32_record_front(1);
                                                  }];
    [[NSNotificationCenter defaultCenter] addObserverForName:NSApplicationDidResignActiveNotification object:nil
                                                       queue:nil
                                                  usingBlock:^(NSNotification *note) {
                                                      (void)note;
                                                      s32_record_front(0);
                                                  }];
    [[NSNotificationCenter defaultCenter] addObserverForName:NSWindowDidResignKeyNotification object:nil
                                                       queue:nil
                                                  usingBlock:^(NSNotification *note) {
                                                      if (is_full_screen_window([note object])) return;
                                                      last_key_window = [note object];
                                                      ++key_window_left;
                                                      s32_main_turn(^{
                                                          if (!--key_window_left) full_screen_window_takes_keys();
                                                      });
                                                  }];
}

static void finish_launching(id self, SEL _cmd)
{
    s32_ui_launched();
    if (launch == NOT_LAUNCHING) {
        launch = LAUNCHING;
        s32_main_turn_after(2, ^{ [NSApp s32_launched:@0]; });
    }
    ((void (*)(id, SEL))original_finish_launching)(self, _cmd);
    static int requested;
    if (!requested++) s32_request_activation();
    s32_nsopengl_launched();
}

static IMP original_set_presentation, original_presentation, original_set_menu_bar;
static NSApplicationPresentationOptions asked_locks, asked_bar;

static const NSApplicationPresentationOptions locks =
    NSApplicationPresentationDisableProcessSwitching | NSApplicationPresentationDisableForceQuit |
    NSApplicationPresentationDisableSessionTermination | NSApplicationPresentationDisableHideApplication;

unsigned long s32_unlocked_presentation(unsigned long options)
{
    if (options & locks) s32_debug("presentation options 0x%lx: leaving app switching and force quit enabled", options);
    return options & ~locks;
}

static char floated_key;
static IMP original_set_level;
static int moving_aside;

/* A program that sets the level while another one is in front has made its own choice: leaving full screen, for one. */
static void set_level(id self, SEL _cmd, NSInteger level)
{
    if (!moving_aside) objc_setAssociatedObject(self, &floated_key, nil, OBJC_ASSOCIATION_RETAIN);
    ((void (*)(id, SEL, NSInteger))original_set_level)(self, _cmd, level);
}

static BOOL covers_display(NSWindow *window)
{
    if (s32_mode_window_fills(window) || (s32_display_captured() && s32_display_covered_by(window))) return YES;
    return (asked_locks & NSApplicationPresentationDisableProcessSwitching) && [window screen] &&
           NSContainsRect([window frame], s32_screen_area([window screen]));
}

/* A game that turns app switching off, captures the display or switches its mode never expects to be left, and keeps its full
   screen window above every other program's. */
static void step_aside(void)
{
    for (NSWindow *w in [NSApp windows]) {
        NSInteger level = [w level];
        if (![w isVisible] || level <= NSNormalWindowLevel || [w hidesOnDeactivate] || s32_display_is_shield(w)) continue;
        if (!covers_display(w)) continue;
        objc_setAssociatedObject(w, &floated_key, [NSNumber numberWithInteger:level], OBJC_ASSOCIATION_RETAIN);
        ++moving_aside;
        [w setLevel:NSNormalWindowLevel];
        --moving_aside;
        [w orderBack:nil];
    }
}

static void come_back(void)
{
    BOOL raised = NO;
    for (NSWindow *w in [NSApp windows]) {
        NSNumber *level = objc_getAssociatedObject(w, &floated_key);
        if (!level) continue;
        [w setLevel:[level integerValue]];
        raised = YES;
    }
    if (raised) s32_display_order_cover();
}

void s32_make_room_when_left(void)
{
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        Method m = class_getInstanceMethod([NSWindow class], @selector(setLevel:));
        original_set_level = method_getImplementation(m);
        method_setImplementation(m, (IMP)set_level);
        NSNotificationCenter *center = [NSNotificationCenter defaultCenter];
        [center addObserverForName:NSApplicationDidResignActiveNotification object:nil queue:nil usingBlock:^(NSNotification *n) { (void)n; step_aside(); }];
        [center addObserverForName:NSApplicationDidBecomeActiveNotification object:nil queue:nil usingBlock:^(NSNotification *n) { (void)n; come_back(); }];
    });
}

static void set_presentation(id self, SEL _cmd, NSApplicationPresentationOptions options)
{
    if (options & NSApplicationPresentationDisableProcessSwitching) s32_make_room_when_left();
    ((void (*)(id, SEL, NSApplicationPresentationOptions))original_set_presentation)(self, _cmd,
                                                                                     s32_unlocked_presentation(options));
    asked_locks = options & locks;
    asked_bar = options & (NSApplicationPresentationHideMenuBar | NSApplicationPresentationAutoHideMenuBar);
    s32_display_check_cover();
}

static void set_menu_bar(id self, SEL _cmd, BOOL visible)
{
    ((void (*)(id, SEL, BOOL))original_set_menu_bar)(self, _cmd, visible);
    asked_bar = visible ? 0 : NSApplicationPresentationHideMenuBar;
    s32_display_check_cover();
}

/* AppKit's answers also count the user's setting that hides it in every program. */
int s32_menu_bar_hidden_by_program(void)
{
    return asked_bar != 0;
}

static NSApplicationPresentationOptions presentation(id self, SEL _cmd)
{
    return ((NSApplicationPresentationOptions(*)(id, SEL))original_presentation)(self, _cmd) | asked_locks;
}

static IMP original_enter_full_screen, original_exit_full_screen;
static char full_screen_state, full_screen_content, full_screen_mode, full_screen_before, full_screen_whole;

static BOOL headless_enter_full_screen(NSView *self, SEL _cmd, id screen, id options)
{
    uint32_t w = 0, h = 0;
    s32_display_mode(&w, &h, NULL);
    if (!objc_getAssociatedObject(self, &full_screen_before))
        objc_setAssociatedObject(self, &full_screen_before, [NSValue valueWithRect:[self frame]], OBJC_ASSOCIATION_RETAIN);
    [self setFrame:NSMakeRect(0, 0, w, h)];
    return YES;
}

static void headless_exit_full_screen(NSView *self, SEL _cmd, id options)
{
    NSValue *before = objc_getAssociatedObject(self, &full_screen_before);
    if (!before) return;
    [self setFrame:[before rectValue]];
    objc_setAssociatedObject(self, &full_screen_before, nil, OBJC_ASSOCIATION_RETAIN);
}

/* The mode comes from our CGDisplay functions, so the switch is the emulated one too. */
static BOOL switch_full_screen_mode(NSView *view, NSDictionary **options)
{
    NSDictionary *mode = [*options objectForKey:NSFullScreenModeSetting];
    if (!mode) return NO;
    NSMutableDictionary *rest = [[*options mutableCopy] autorelease];
    [rest removeObjectForKey:NSFullScreenModeSetting];
    *options = rest;
    if (![mode isKindOfClass:[NSDictionary class]]) return NO;
    uint32_t width = [[mode objectForKey:@"Width"] unsignedIntValue], height = [[mode objectForKey:@"Height"] unsignedIntValue];
    uint32_t w = 0, h = 0, depth = 0;
    s32_display_mode(&w, &h, &depth);
    if (width < 160 || height < 120 || width > 8192 || height > 8192) return NO;
    if (!objc_getAssociatedObject(view, &full_screen_mode))
        objc_setAssociatedObject(view, &full_screen_mode, @[ @(w), @(h), @(depth) ], OBJC_ASSOCIATION_RETAIN);
    s32_display_switch(width, height, [[mode objectForKey:@"BitsPerPixel"] unsignedIntValue]);
    return YES;
}

static void restore_full_screen_mode(NSView *view)
{
    NSArray *mode = [[objc_getAssociatedObject(view, &full_screen_mode) retain] autorelease];
    if (!mode) return;
    objc_setAssociatedObject(view, &full_screen_mode, nil, OBJC_ASSOCIATION_RETAIN);
    s32_display_switch([mode[0] unsignedIntValue], [mode[1] unsignedIntValue], [mode[2] unsignedIntValue]);
}

static void fill_whole(NSView *view, BOOL on)
{
    if (!s32_display_retina() || (objc_getAssociatedObject(view, &full_screen_whole) != nil) == on) return;
    objc_setAssociatedObject(view, &full_screen_whole, on ? @YES : nil, OBJC_ASSOCIATION_RETAIN);
    s32_mode_view_fills(on ? 1 : -1);
}

static void forget_full_screen(NSView *view, NSWindow *window)
{
    fill_whole(view, NO);
    objc_setAssociatedObject(view, &full_screen_state, nil, OBJC_ASSOCIATION_RETAIN);
    if (window && objc_getAssociatedObject(window, &full_screen_content) == view)
        objc_setAssociatedObject(window, &full_screen_content, nil, OBJC_ASSOCIATION_RETAIN);
}

/* AppKit leaves out the camera's place, which is not always as high as the screen says. */
static void fit_full_screen(NSView *view)
{
    NSWindow *window = [view window];
    NSRect area = s32_screen_area([window screen] ?: [[NSScreen screens] firstObject]);
    NSSize size = [view frame].size;
    if (!s32_display_strip() || !window || NSEqualSizes(size, area.size)) return;
    s32_debug("appkit: the full screen view of %.0fx%.0f gets %.0fx%.0f", size.width, size.height, area.size.width, area.size.height);
    [view setFrame:[[view superview] convertRect:[window convertRectFromScreen:area] fromView:nil]];
}

/* With the camera's place in use, the view covers that too: AppKit's window ends below it, with a black one above. */
static void cover_camera_place(NSView *view)
{
    NSWindow *window = [view window];
    NSScreen *screen = [window screen] ?: [[NSScreen screens] firstObject];
    NSRect all = [screen frame];
    if (!window || !NSEqualRects(s32_screen_area(screen), all) || NSEqualRects([window frame], all)) return;
    s32_debug("appkit: the full screen window of %.0fx%.0f gets %.0fx%.0f", [window frame].size.width, [window frame].size.height,
              all.size.width, all.size.height);
    [window setFrame:all display:YES];
    [view setFrame:[[view superview] convertRect:[window convertRectFromScreen:all] fromView:nil]];
    [window orderFront:nil];
}

static BOOL enter_full_screen(NSView *self, SEL _cmd, NSScreen *screen, NSDictionary *options)
{
    NSWindow *window = [self window];
    BOOL already = objc_getAssociatedObject(self, &full_screen_state) != nil;
    BOOL content = !already && window && [window contentView] == self;
    if (!already && (!screen || [screen isEqual:[[NSScreen screens] firstObject]])) fill_whole(self, YES);
    switch_full_screen_mode(self, &options);
    int hides = s32_display_mode_switched() && !s32_headless();
    if (hides) s32_mode_hide(1);
    BOOL entered = ((BOOL(*)(id, SEL, NSScreen *, NSDictionary *))original_enter_full_screen)(self, _cmd, screen, options);
    if (hides) s32_mode_hide(0);
    if (!entered && !already) {
        restore_full_screen_mode(self);
        fill_whole(self, NO);
    } else if (hides && [self window] != window) s32_mode_window_fill([self window], self);
    else if (entered && !already && !s32_headless()) {
        fit_full_screen(self);
        cover_camera_place(self);
    }
    if (entered) {
        objc_setAssociatedObject(self, &full_screen_state, @1, OBJC_ASSOCIATION_RETAIN);
        if (content) objc_setAssociatedObject(window, &full_screen_content, self, OBJC_ASSOCIATION_RETAIN);
    }
    s32_display_check_cover();
    return entered;
}

static void exit_full_screen(NSView *self, SEL _cmd, NSDictionary *options)
{
    NSWindow *source = nil;
    if (objc_getAssociatedObject(self, &full_screen_state)) {
        for (NSWindow *window in [NSApp windows]) {
            if (objc_getAssociatedObject(window, &full_screen_content) == self) source = window;
        }
    }
    s32_mode_window_leave([self window]);
    ((void (*)(id, SEL, NSDictionary *))original_exit_full_screen)(self, _cmd, options);
    restore_full_screen_mode(self);
    if (source && [source contentView] != self) [source setContentView:self];
    forget_full_screen(self, source);
    s32_display_check_cover();
}

int objc_full_screen_state(id view)
{
    int state = [objc_getAssociatedObject(view, &full_screen_state) intValue];
    if (!state) return -1;
    if ([view isInFullScreenMode]) {
        if (state == 1) objc_setAssociatedObject(view, &full_screen_state, @2, OBJC_ASSOCIATION_RETAIN);
        return 1;
    }
    if (state == 1) return 1;
    forget_full_screen(view, nil);
    return 0;
}

id objc_full_screen_content_view(id window)
{
    NSView *view = objc_getAssociatedObject(window, &full_screen_content);
    if (!view) return nil;
    if (objc_full_screen_state(view) == 1) return [view window] != window ? view : nil;
    objc_setAssociatedObject(window, &full_screen_content, nil, OBJC_ASSOCIATION_RETAIN);
    return nil;
}

static void install_full_screen(void)
{
    Class view = objc_getClass("NSView");
    if (!objc_find_method_quietly(view, @selector(enterFullScreenMode:withOptions:)) ||
        !objc_find_method_quietly(view, @selector(exitFullScreenModeWithOptions:)))
        return;
    IMP enter = replace(view, @selector(enterFullScreenMode:withOptions:), (IMP)enter_full_screen);
    IMP exit = replace(view, @selector(exitFullScreenModeWithOptions:), (IMP)exit_full_screen);
    original_enter_full_screen = s32_headless() ? (IMP)headless_enter_full_screen : enter;
    original_exit_full_screen = s32_headless() ? (IMP)headless_exit_full_screen : exit;
}

/* Titled windows have an NSThemeFrame around their content view, borderless ones an NSNextStepFrame */
static struct {
    Class cls;
    IMP will_remove, add, add_at, add_known;
} frames[2];
static char lost_content;
static IMP original_set_content;

static int frame_kind(NSView *frame) { return frames[0].cls && [frame isKindOfClass:frames[0].cls] ? 0 : 1; }

/* Current AppKit forgets a content view that is taken out of its window. On 10.7 it stays the content view, wherever it is,
   until the window is given another. */
id objc_lost_content_view(id window)
{
    return objc_getAssociatedObject(window, &lost_content);
}

/* Up to 10.9 a title bar was drawn by the frame view, below its subviews, so a content view as large as the window hid all but the
   buttons. Now it is a separate view above the content. */
static char covered_title;

static void title_bar_follows(NSWindow *window)
{
    NSView *content = [window contentView] ?: objc_lost_content_view(window), *frame = [content superview];
    NSUInteger style = [window styleMask];
    if (s32_os_release() >= 10 || !(style & NSWindowStyleMaskTitled) || (style & (NSWindowStyleMaskFullSizeContentView | NSWindowStyleMaskFullScreen))) return;
    NSRect all = [frame bounds], own = [content frame];
    int covers = frame && ![frame superview] && [frame window] == window && NSMaxY(own) >= NSMaxY(all) - 0.5 &&
                 NSMinX(own) <= 0.5 && NSMaxX(own) >= NSMaxX(all) - 0.5 && all.size.height > 0;
    NSNumber *before = objc_getAssociatedObject(window, &covered_title);
    if (covers == (before != nil)) return;
    if (covers) {
        objc_setAssociatedObject(window, &covered_title, @([window titlebarAppearsTransparent] | [window titleVisibility] << 1), OBJC_ASSOCIATION_RETAIN);
        [window setTitlebarAppearsTransparent:YES];
        [window setTitleVisibility:NSWindowTitleHidden];
    } else {
        int old = [before intValue];
        objc_setAssociatedObject(window, &covered_title, nil, OBJC_ASSOCIATION_RETAIN);
        [window setTitlebarAppearsTransparent:old & 1];
        [window setTitleVisibility:old >> 1];
    }
}

/* In full screen 10.7 had only the menu bar come down over such a window, no title bar */
static const char bar_hidden = 0;
static IMP original_hide_bar;

static void hide_bar(NSView *self, SEL _cmd, BOOL hidden)
{
    ((void (*)(id, SEL, BOOL))original_hide_bar)(self, _cmd, hidden || objc_getAssociatedObject(self, &bar_hidden));
}

static void full_screen_title_bar(NSWindow *window, int entering)
{
    if (entering && !objc_getAssociatedObject(window, &covered_title)) return;
    NSView *bar = [[[window standardWindowButton:NSWindowCloseButton] superview] superview];
    Class container = objc_getClass("NSTitlebarContainerView");
    if (!container || ![bar isKindOfClass:container]) return;
    if (!original_hide_bar) original_hide_bar = replace(container, @selector(setHidden:), (IMP)hide_bar);
    if (!entering && !objc_getAssociatedObject(bar, &bar_hidden)) return;
    objc_setAssociatedObject(bar, &bar_hidden, entering ? @YES : nil, OBJC_ASSOCIATION_RETAIN);
    [bar setHidden:entering];
}

@interface S32ContentWatcher : NSObject
@end
@implementation S32ContentWatcher
+ (void)contentMoved:(NSNotification *)note
{
    NSView *view = [note object];
    NSWindow *window = [view window];
    if (window && ([window contentView] == view || objc_lost_content_view(window) == view)) title_bar_follows(window);
}
@end

static void watch_content(NSWindow *window, NSView *view)
{
    if (!view) return;
    NSNotificationCenter *center = [NSNotificationCenter defaultCenter];
    [center removeObserver:[S32ContentWatcher class] name:NSViewFrameDidChangeNotification object:view];
    [center addObserver:[S32ContentWatcher class] selector:@selector(contentMoved:) name:NSViewFrameDidChangeNotification object:view];
    title_bar_follows(window);
}

static void frame_will_remove(NSView *self, SEL _cmd, NSView *view)
{
    NSWindow *window = [self window];
    if (window && [window contentView] == view) objc_setAssociatedObject(window, &lost_content, view, OBJC_ASSOCIATION_RETAIN);
    ((void (*)(id, SEL, NSView *))frames[frame_kind(self)].will_remove)(self, _cmd, view);
}

static void set_content(NSWindow *self, SEL _cmd, NSView *view)
{
    NSView *lost = [[objc_lost_content_view(self) retain] autorelease];
    objc_setAssociatedObject(self, &lost_content, nil, OBJC_ASSOCIATION_RETAIN);
    if (lost != view) [lost removeFromSuperview];
    ((void (*)(id, SEL, NSView *))original_set_content)(self, _cmd, view);
    objc_setAssociatedObject(self, &lost_content, nil, OBJC_ASSOCIATION_RETAIN);
    watch_content(self, view);
}

static void resize_lost_content(NSNotification *note)
{
    NSWindow *window = [note object];
    [objc_lost_content_view(window) setFrameSize:[window contentRectForFrameRect:[window frame]].size];
    title_bar_follows(window);
}

static void content_returns(NSView *frame, NSView *view)
{
    NSWindow *window = [frame window];
    if (view && window && ![view superview] && objc_lost_content_view(window) == view) set_content(window, @selector(setContentView:), view);
}

static void frame_add(NSView *self, SEL _cmd, NSView *view)
{
    content_returns(self, view);
    ((void (*)(id, SEL, NSView *))frames[frame_kind(self)].add)(self, _cmd, view);
}

/* The lowest view of a window is now AppKit's backdrop, which would cover whatever goes below it */
static void frame_add_at(NSView *self, SEL _cmd, NSView *view, NSWindowOrderingMode place, NSView *other)
{
    int kind = frame_kind(self);
    content_returns(self, view);
    NSView *lowest = [[self subviews] count] ? [[self subviews] objectAtIndex:0] : nil;
    if (place == NSWindowBelow && (!other || other == lowest) && [lowest isMemberOfClass:[NSVisualEffectView class]]) {
        place = NSWindowAbove;
        other = lowest;
    }
    ((void (*)(id, SEL, NSView *, NSWindowOrderingMode, NSView *))(
        _cmd == @selector(addSubview:positioned:relativeTo:) ? frames[kind].add_at : frames[kind].add_known))(self, _cmd, view, place, other);
}

static void install_window_frames(void)
{
    static const char *const names[] = {"NSThemeFrame", "NSNextStepFrame"};
    for (int k = 0; k < 2; ++k) {
        Class cls = objc_getClass(names[k]);
        if (!cls) continue;
        frames[k].cls = cls;
        frames[k].will_remove = replace(cls, @selector(willRemoveSubview:), (IMP)frame_will_remove);
        frames[k].add = replace(cls, @selector(addSubview:), (IMP)frame_add);
        frames[k].add_at = replace(cls, @selector(addSubview:positioned:relativeTo:), (IMP)frame_add_at);
        frames[k].add_known = replace(cls, sel_registerName("_addKnownSubview:positioned:relativeTo:"), (IMP)frame_add_at);
    }
    original_set_content = replace(objc_getClass("NSWindow"), @selector(setContentView:), (IMP)set_content);
    [[NSNotificationCenter defaultCenter] addObserverForName:NSWindowDidResizeNotification object:nil queue:nil
                                                  usingBlock:^(NSNotification *note) { resize_lost_content(note); }];
    /* up to 10.7 a clip view that doesn't copy had everything in it drawn again */
    [[NSNotificationCenter defaultCenter] addObserverForName:NSViewBoundsDidChangeNotification object:nil queue:nil usingBlock:^(NSNotification *note) {
        NSClipView *clip = [note object];
        if (![clip isKindOfClass:[NSClipView class]] || [clip copiesOnScroll]) return;
        NSView *page = [clip documentView];
        [page setNeedsDisplayInRect:[page visibleRect]];
    }];
    for (NSNotificationName name in @[ NSWindowWillEnterFullScreenNotification, NSWindowDidEnterFullScreenNotification, NSWindowDidExitFullScreenNotification ])
        [[NSNotificationCenter defaultCenter] addObserverForName:name object:nil queue:nil usingBlock:^(NSNotification *note) {
            full_screen_title_bar([note object], name != NSWindowDidExitFullScreenNotification);
        }];
    if (s32_headless()) return;
    for (NSNotificationName name in @[ NSWindowDidChangeOcclusionStateNotification, NSWindowDidBecomeKeyNotification ])
        [[NSNotificationCenter defaultCenter] addObserverForName:name object:nil queue:nil usingBlock:^(NSNotification *note) {
            if ([[note object] isVisible]) record_window([note object]);
        }];
}

static NSPasteboard *hidden_boards[2];
static IMP original_board_with_name;

static void drop_hidden_boards(void)
{
    for (int k = 0; k < 2; ++k) [hidden_boards[k] releaseGlobally];
}

/* a hidden run leaves the user's clipboard alone; the names are PasteboardCreate's in hi_more.c */
static NSPasteboard *hidden_board(int find)
{
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        CFStringRef names[2] = {kPasteboardClipboard, kPasteboardFind};
        for (int k = 0; k < 2; ++k) {
            NSString *name = [NSString stringWithFormat:@"com.32silicon.%d.%@", (int)getpid(), (NSString *)names[k]];
            hidden_boards[k] = [((id (*)(id, SEL, id))original_board_with_name)([NSPasteboard class], @selector(pasteboardWithName:), name) retain];
        }
        atexit(drop_hidden_boards);
    });
    return hidden_boards[find];
}

static id hidden_general_board(id self, SEL _cmd) { return hidden_board(0); }

static id hidden_board_with_name(id self, SEL _cmd, NSString *name)
{
    if ([name isEqualToString:NSPasteboardNameGeneral]) return hidden_board(0);
    if ([name isEqualToString:NSPasteboardNameFind]) return hidden_board(1);
    return ((id (*)(id, SEL, id))original_board_with_name)(self, _cmd, name);
}

static void finish_launching_hidden(id self, SEL _cmd)
{
    s32_ui_launched();
    ((void (*)(id, SEL))original_finish_launching)(self, _cmd);
    s32_nsopengl_launched();
}

static void answer_panels(void)
{
    replace(objc_getClass("NSSavePanel"), @selector(runModal), (IMP)modal_cancel);
    Class save = objc_getClass("NSSavePanel"), open = objc_getClass("NSOpenPanel");
    original_panel_url = replace(save, @selector(URL), (IMP)panel_url);
    original_panel_urls = replace(open, @selector(URLs), (IMP)panel_urls);
    SEL legacy_save = sel_registerName("runModalForDirectory:file:"), legacy_open = sel_registerName("runModalForDirectory:file:types:");
    if (class_getInstanceMethod(save, legacy_save)) replace(save, legacy_save, (IMP)modal_cancel_with);
    else class_addMethod(save, legacy_save, (IMP)modal_cancel_with, "q@:@@");
    if (class_getInstanceMethod(open, legacy_open)) replace(open, legacy_open, (IMP)modal_cancel_with3);
    else class_addMethod(open, legacy_open, (IMP)modal_cancel_with3, "q@:@@@");
    struct { Class cls; const char *name; IMP imp; const char *types; } sheets[] = {
        {open, "beginSheetForDirectory:file:types:modalForWindow:modalDelegate:didEndSelector:contextInfo:", (IMP)open_sheet, "v@:@@@@@:^v"},
        {open, "beginForDirectory:file:types:modelessDelegate:didEndSelector:contextInfo:", (IMP)open_modeless, "v@:@@@@:^v"},
        {save, "beginSheetForDirectory:file:modalForWindow:modalDelegate:didEndSelector:contextInfo:", (IMP)save_sheet, "v@:@@@@:^v"},
    };
    for (size_t k = 0; k < sizeof(sheets) / sizeof(sheets[0]); ++k) {
        SEL sel = sel_registerName(sheets[k].name);
        if (class_getInstanceMethod(sheets[k].cls, sel)) replace(sheets[k].cls, sel, sheets[k].imp);
        else class_addMethod(sheets[k].cls, sel, sheets[k].imp, sheets[k].types);
    }
    if (!class_getInstanceMethod(save, sel_registerName("filename")))
        class_addMethod(save, sel_registerName("filename"), class_getMethodImplementation(save, @selector(s32_answeredFilename)), "@@:");
    if (!class_getInstanceMethod(open, sel_registerName("filenames")))
        class_addMethod(open, sel_registerName("filenames"), class_getMethodImplementation(open, @selector(s32_answeredFilenames)), "@@:");
}

static void install_headless(void)
{
    watch_launch();
    original_finish_launching = replace(objc_getClass("NSApplication"), @selector(finishLaunching), (IMP)finish_launching_hidden);
    Class board = object_getClass(objc_getClass("NSPasteboard"));
    original_board_with_name = replace(board, @selector(pasteboardWithName:), (IMP)hidden_board_with_name);
    replace(board, @selector(generalPasteboard), (IMP)hidden_general_board);
    Class window = objc_getClass("NSWindow");
    replace(window, @selector(makeKeyAndOrderFront:), (IMP)make_key_and_front);
    replace(window, @selector(orderFront:), (IMP)shown_arg);
    replace(window, @selector(orderFrontRegardless), (IMP)shown);
    replace(window, @selector(makeKeyWindow), (IMP)make_key);
    replace(window, @selector(makeMainWindow), (IMP)make_main);
    replace(window, @selector(isKeyWindow), (IMP)is_key);
    replace(window, @selector(isMainWindow), (IMP)is_main);
    replace(objc_getClass("NSApplication"), @selector(keyWindow), (IMP)app_key_window);
    replace(objc_getClass("NSApplication"), @selector(mainWindow), (IMP)app_main_window);
    original_app_send_event = replace(objc_getClass("NSApplication"), @selector(sendEvent:), (IMP)app_send_event);
    replace(window, @selector(toggleFullScreen:), (IMP)headless_toggle_fullscreen);
    original_style_mask = replace(window, @selector(styleMask), (IMP)headless_style_mask);
    original_set_style_mask = replace(window, @selector(setStyleMask:), (IMP)headless_set_style_mask);
    replace(window, @selector(miniaturize:), (IMP)miniaturize);
    replace(window, @selector(deminiaturize:), (IMP)deminiaturize);
    replace(window, @selector(isMiniaturized), (IMP)is_miniaturized);
    original_set_alpha = replace(window, @selector(setAlphaValue:), (IMP)set_alpha);
    replace(window, @selector(alphaValue), (IMP)guest_alpha);
    original_set_ignores = replace(window, @selector(setIgnoresMouseEvents:), (IMP)set_ignores);
    replace(window, @selector(ignoresMouseEvents), (IMP)guest_ignores);
    original_init_window = replace(window, @selector(initWithContentRect:styleMask:backing:defer:), (IMP)init_window);
    original_order_window = replace(window, @selector(orderWindow:relativeTo:), (IMP)order_window);
    original_set_visible = replace(window, @selector(setIsVisible:), (IMP)set_visible);
    replace(window, @selector(isVisible), (IMP)headless_is_visible);
    CFRunLoopObserverRef display = CFRunLoopObserverCreateWithHandler(NULL, kCFRunLoopBeforeWaiting, true, 0,
                                                                      ^(CFRunLoopObserverRef o, CFRunLoopActivity a) {
        @autoreleasepool {
            display_shown_windows();
        }
    });
    CFRunLoopAddObserver(CFRunLoopGetMain(), display, kCFRunLoopCommonModes);
    Class app = objc_getClass("NSApplication");
    replace(app, @selector(activateIgnoringOtherApps:), (IMP)no_op_arg);
    replace(app, sel_registerName("activate"), (IMP)no_op);
    replace(app, @selector(unhide:), (IMP)no_op_arg);
    replace(app, @selector(arrangeInFront:), (IMP)no_op_arg);
    replace(app, @selector(runModalForWindow:), (IMP)modal_window);
    original_begin_session = replace(app, @selector(beginModalSessionForWindow:), (IMP)begin_session);
    Method policy = objc_find_method_quietly(app, @selector(setActivationPolicy:));
    if (policy) {
        original_set_policy = method_getImplementation(policy);
        class_replaceMethod(app, @selector(setActivationPolicy:), (IMP)set_policy, method_getTypeEncoding(policy));
    }
    replace(objc_getClass("NSRunningApplication"), @selector(activateWithOptions:), (IMP)refuse_bool);
    Class cursor = objc_getClass("NSCursor");
    replace(cursor, @selector(set), (IMP)no_op);
    replace(cursor, @selector(push), (IMP)no_op);
    replace(cursor, @selector(pop), (IMP)no_op);
    replace(object_getClass((id)cursor), @selector(hide), (IMP)no_op);
    replace(object_getClass((id)cursor), @selector(unhide), (IMP)no_op);
    replace(object_getClass((id)cursor), @selector(setHiddenUntilMouseMoves:), (IMP)no_op_arg);
    replace(object_getClass((id)cursor), @selector(pop), (IMP)no_op);
    replace(objc_getClass("NSAlert"), @selector(runModal), (IMP)alert_modal);
    answer_panels();
    [[NSNotificationCenter defaultCenter] addObserverForName:NSApplicationDidHideNotification object:nil queue:nil
                                                  usingBlock:^(NSNotification *note) {
        s32_main_turn(^{ [NSApp unhideWithoutActivation]; });
    }];
    [[NSNotificationCenter defaultCenter] addObserverForName:NSApplicationDidFinishLaunchingNotification object:nil
                                                       queue:nil usingBlock:^(NSNotification *note) {
        s32_main_turn(^{
            static int activated;
            if (activated++) return;
            NSNotificationCenter *center = [NSNotificationCenter defaultCenter];
            [center postNotificationName:NSApplicationWillBecomeActiveNotification object:NSApp];
            [center postNotificationName:NSApplicationDidBecomeActiveNotification object:NSApp];
        });
    }];
}

/* macOS now puts the language it picked for the program into the user's locale (a German program on a British Mac gets de_GB), and
   it decides once. Up to 10.7 the locale was the user's own, whatever the program spoke. */
static void keep_users_locale(void)
{
    CFBundleRef bundle = cf_main_bundle();
    CFMutableDictionaryRef info = bundle ? (CFMutableDictionaryRef)CFBundleGetInfoDictionary(bundle) : NULL;
    CFStringRef key = CFSTR("CFBundleAllowMixedLocalizations");
    if (!info || !CFDictionaryGetCount(info) || CFDictionaryContainsKey(info, key)) return;
    CFDictionarySetValue(info, key, kCFBooleanTrue);
    CFLocaleRef locale = CFLocaleCopyCurrent();
    if (locale) CFRelease(locale);
    [NSLocale currentLocale];
    CFDictionaryRemoveValue(info, key);
}

/* App Transport Security refuses addresses with http: to programs built with the 10.11 SDK or later. */
static void allow_plain_http(void)
{
    CFBundleRef bundle = CFBundleGetMainBundle();
    CFMutableDictionaryRef info = bundle ? (CFMutableDictionaryRef)CFBundleGetInfoDictionary(bundle) : NULL;
    if (!info || !CFDictionaryGetCount(info) || s32_sdk_release() >= 11) return;
    CFDictionarySetValue(info, CFSTR("NSAppTransportSecurity"), @{@"NSAllowsArbitraryLoads" : @YES});
}

static void observe_main(struct gimage *image)
{
    static int done;
    if (done || image != loader_main) return;
    done = 1;
    const char *exe = loader_process.executable_path;
    if (exe) {
        const char *base = strrchr(exe, '/');
        base = base ? base + 1 : exe;
        [[NSProcessInfo processInfo] setProcessName:[NSString stringWithUTF8String:base]];
        setprogname(base);
    }
    keep_users_locale();
    allow_plain_http();
}

static int picture_at(const unsigned char *p, NSUInteger length, NSUInteger offset)
{
    if (length < offset + 14) return 0;
    const unsigned char *v = p + offset + 10;
    return (v[0] == 0x00 && v[1] == 0x11 && v[2] == 0x02 && v[3] == 0xFF) || (v[0] == 0x11 && v[1] == 0x01);
}

static NSData *picture_file_data(NSData *data)
{
    if (![data isKindOfClass:[NSData class]]) return data;
    const unsigned char *p = [data bytes];
    NSUInteger length = [data length];
    if (!picture_at(p, length, 0) || picture_at(p, length, 512)) return data;
    NSMutableData *file = [NSMutableData dataWithLength:512];
    [file appendData:data];
    return file;
}

static IMP original_pict_init, original_pict_rep;

static id pict_init(id self, SEL _cmd, NSData *data)
{
    return ((id(*)(id, SEL, NSData *))original_pict_init)(self, _cmd, picture_file_data(data));
}

static IMP original_pict_draw;

static BOOL pict_draw(NSPICTImageRep *self, SEL _cmd)
{
    extern int qd_picture_to_cg(CGContextRef ctx, CGRect rect, const uint8_t *bytes, size_t size, int width, int height);
    NSData *data = [self PICTRepresentation];
    CGContextRef context = [[NSGraphicsContext currentContext] CGContext];
    const unsigned char *p = [data bytes];
    NSUInteger length = [data length], start = picture_at(p, length, 0) ? 0 : 512;
    CGRect rect = CGRectMake(0, 0, [self size].width, [self size].height);
    if (context && picture_at(p, length, start)) {
        CGRect device = CGContextConvertRectToDeviceSpace(context, rect);
        int width = (int)ceil(fabs(device.size.width)), height = (int)ceil(fabs(device.size.height));
        if (qd_picture_to_cg(context, rect, p + start, length - start, width, height)) return YES;
    }
    return ((BOOL (*)(id, SEL))original_pict_draw)(self, _cmd);
}

/* S32_NO_NETWORK for what Foundation loads */
@interface S32ClosedNetwork : NSURLProtocol
@end

@implementation S32ClosedNetwork
+ (BOOL)canInitWithRequest:(NSURLRequest *)request
{
    NSURL *url = [request URL];
    NSString *scheme = [[url scheme] lowercaseString];
    return ([scheme isEqual:@"http"] || [scheme isEqual:@"https"] || [scheme isEqual:@"ftp"]) &&
           !s32_host_is_loopback([url host] ? [[url host] UTF8String] : "");
}
+ (NSURLRequest *)canonicalRequestForRequest:(NSURLRequest *)request { return request; }
- (void)startLoading
{
    [[self client] URLProtocol:self
              didFailWithError:[NSError errorWithDomain:NSURLErrorDomain code:NSURLErrorNotConnectedToInternet
                                               userInfo:@{NSURLErrorFailingURLErrorKey: [[self request] URL]}]];
}
- (void)stopLoading {}
@end

static IMP original_image_encode, original_image_decode;

static void image_encode(NSImage *self, SEL _cmd, NSCoder *coder)
{
    if ([coder allowsKeyedCoding]) {
        ((void (*)(id, SEL, NSCoder *))original_image_encode)(self, _cmd, coder);
        return;
    }
    int version = 1;
    float width = (float)[self size].width, height = (float)[self size].height;
    [coder encodeValueOfObjCType:@encode(int) at:&version];
    [coder encodeValueOfObjCType:@encode(float) at:&width];
    [coder encodeValueOfObjCType:@encode(float) at:&height];
    [coder encodeObject:[self TIFFRepresentation]];
}

static id image_decode(NSImage *self, SEL _cmd, NSCoder *coder)
{
    if ([coder allowsKeyedCoding]) return ((id (*)(id, SEL, NSCoder *))original_image_decode)(self, _cmd, coder);
    int version = 0;
    float width = 0, height = 0;
    [coder decodeValueOfObjCType:@encode(int) at:&version];
    [coder decodeValueOfObjCType:@encode(float) at:&width];
    [coder decodeValueOfObjCType:@encode(float) at:&height];
    NSData *tiff = [coder decodeObject];
    NSImage *image = [tiff isKindOfClass:[NSData class]] && [tiff length] ? [self initWithData:tiff]
                                                                         : [self initWithSize:NSMakeSize(width, height)];
    if (image && width > 0 && height > 0) [image setSize:NSMakeSize(width, height)];
    return image;
}

static id pict_rep(id self, SEL _cmd, NSData *data)
{
    return ((id(*)(id, SEL, NSData *))original_pict_rep)(self, _cmd, picture_file_data(data));
}

static IMP original_operation_start;

static void operation_start(id self, SEL _cmd)
{
    int entered = s32_main_queue_enter();
    ((void (*)(id, SEL))original_operation_start)(self, _cmd);
    s32_main_queue_leave(entered);
}

// Text in a property list used to be allowed to run on past a zero character. macOS now turns the whole list down when it
// is written as XML, so a game that counts the terminator in its text's length (Zuma's Revenge) saves nothing at all. Only
// then is the list written again, with each text ending where C code reading it back would end it.
static id plist_ending_text_at_zero(id value, BOOL *cut)
{
    if ([value isKindOfClass:[NSString class]]) {
        NSUInteger length = [value length], end = 0;
        while (end < length && [value characterAtIndex:end]) ++end;
        if (end == length) return value;
        *cut = YES;
        return [value substringToIndex:end];
    }
    if ([value isKindOfClass:[NSArray class]]) {
        NSMutableArray *copy = [NSMutableArray arrayWithCapacity:[value count]];
        for (id item in value) [copy addObject:plist_ending_text_at_zero(item, cut)];
        return copy;
    }
    if ([value isKindOfClass:[NSDictionary class]]) {
        NSMutableDictionary *copy = [NSMutableDictionary dictionaryWithCapacity:[value count]];
        for (id key in value) [copy setObject:plist_ending_text_at_zero([value objectForKey:key], cut)
                                       forKey:plist_ending_text_at_zero(key, cut)];
        return copy;
    }
    return value;
}

static IMP original_plist_data, original_plist_data_old;

static NSData *plist_data(id self, SEL _cmd, id list, NSPropertyListFormat format, NSUInteger options, NSError **error)
{
    NSData *(*write)(id, SEL, id, NSPropertyListFormat, NSUInteger, NSError **) = (void *)original_plist_data;
    NSData *data = write(self, _cmd, list, format, options, error);
    if (data || format != NSPropertyListXMLFormat_v1_0) return data;
    BOOL cut = NO;
    id copy = plist_ending_text_at_zero(list, &cut);
    if (!cut) return nil;
    data = write(self, _cmd, copy, format, options, NULL);
    if (data && error) *error = nil;
    return data;
}

static NSData *plist_data_old(id self, SEL _cmd, id list, NSPropertyListFormat format, NSString **error)
{
    NSData *(*write)(id, SEL, id, NSPropertyListFormat, NSString **) = (void *)original_plist_data_old;
    NSString *why = nil;
    NSData *data = write(self, _cmd, list, format, &why);
    if (!data && format == NSPropertyListXMLFormat_v1_0) {
        BOOL cut = NO;
        id copy = plist_ending_text_at_zero(list, &cut);
        NSString *again = nil;
        if (cut) data = write(self, _cmd, copy, format, &again);
    }
    if (error) *error = data ? nil : why;
    return data;
}

void objc_foundation_register(void)
{
    bridge_register(objc_foundation_bridges, sizeof(objc_foundation_bridges) / sizeof(objc_foundation_bridges[0]));
    original_operation_start = replace(objc_getClass("NSOperation"), @selector(start), (IMP)operation_start);
    Method bundle = objc_find_method_quietly(object_getClass((id)objc_getClass("NSBundle")), @selector(mainBundle));
    if (bundle) {
        original_main_bundle = method_getImplementation(bundle);
        method_setImplementation(bundle, (IMP)main_bundle);
    }
    Method for_class = objc_find_method_quietly(object_getClass((id)objc_getClass("NSBundle")), @selector(bundleForClass:));
    if (for_class) {
        original_bundle_for_class = method_getImplementation(for_class);
        method_setImplementation(for_class, (IMP)bundle_for_class);
    }
    Class lists = object_getClass((id)objc_getClass("NSPropertyListSerialization"));
    original_plist_data = replace(lists, @selector(dataWithPropertyList:format:options:error:), (IMP)plist_data);
    original_plist_data_old = replace(lists, @selector(dataFromPropertyList:format:errorDescription:), (IMP)plist_data_old);
    Class controller = objc_getClass("NSUserDefaultsController");
    if (controller) replace(object_getClass((id)controller), @selector(sharedUserDefaultsController), (IMP)shared_defaults_controller);
    Class pict = objc_getClass("NSPICTImageRep");
    if (pict) {
        original_pict_init = replace(pict, @selector(initWithData:), (IMP)pict_init);
        original_pict_draw = replace(pict, @selector(draw), (IMP)pict_draw);
        original_pict_rep = replace(object_getClass((id)pict), @selector(imageRepWithData:), (IMP)pict_rep);
    }
    Class image = objc_getClass("NSImage");
    if (image) {
        original_image_encode = replace(image, @selector(encodeWithCoder:), (IMP)image_encode);
        original_image_decode = replace(image, @selector(initWithCoder:), (IMP)image_decode);
    }
    original_set_presentation = replace(objc_getClass("NSApplication"), @selector(setPresentationOptions:),
                                        (IMP)set_presentation);
    original_presentation = replace(objc_getClass("NSApplication"), @selector(presentationOptions), (IMP)presentation);
    original_set_menu_bar = replace(object_getClass(objc_getClass("NSMenu")), @selector(setMenuBarVisible:), (IMP)set_menu_bar);
    install_full_screen();
    install_window_frames();
    objc_defaults_install();
    objc_memory_install();
    objc_bundles_install();
    if (s32_network_disabled()) [NSURLProtocol registerClass:[S32ClosedNetwork class]];
    s32_silent_servers_install();
    s32_ui_threads_install();
    s32_label_width_install();
    if (s32_headless()) install_headless();
    else if (getenv("S32_PANEL_ANSWERS")) answer_panels();
    else install_on_screen();
    if (s32_headless() || s32_muted()) {
        replace(objc_getClass("NSResponder"), @selector(noResponderFor:), (IMP)quiet_no_responder);
        replace(objc_getClass("NSWindow"), @selector(noResponderFor:), (IMP)quiet_no_responder);
    }
    loader_add_image_observer(observe_main);
}
