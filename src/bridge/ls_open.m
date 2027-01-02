#include "ls_open.h"
#include "bridge.h"
#include "carbon_files.h"
#include "cf.h"
#include "cfm.h"
#include "handles.h"
#include "objc.h"
#include "window.h"
#include "../cpu/cpu.h"
#include "../loader/loader.h"
#include "../log.h"

#import <AppKit/AppKit.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

extern OSStatus host_GetProcessPID(const ProcessSerialNumber *, pid_t *) __asm("_GetProcessPID");
extern OSStatus host_LSOpenApplication(const LSApplicationParameters *, ProcessSerialNumber *) __asm("_LSOpenApplication");
extern OSStatus host_FSPathMakeRef(const UInt8 *, FSRef *, Boolean *) __asm("_FSPathMakeRef");

#define FAIL(c, v)                      \
    do {                                \
        R32(c, (uint32_t)(int32_t)(v)); \
        return;                         \
    } while (0)

struct launch {
    NSURL *app;
    NSArray *items;
    NSArray *arguments;
    NSDictionary *environment;
    LSLaunchFlags flags;
    int by_url;
    NSURL *launched;
    uint32_t number;
};

static NSURL *ref_url(uint32_t ref, OSStatus *err)
{
    const char *path = ref ? s32_fsref_path(ref) : NULL;
    if (!path) {
        *err = ref ? nsvErr : paramErr;
        return nil;
    }
    return [NSURL fileURLWithPath:[NSString stringWithUTF8String:path]];
}

/* Arrays and dictionaries made without callbacks hold guest references. */
static OSStatus containers(struct launch *l, uint32_t items, uint32_t arguments, uint32_t environment)
{
    if (items) l->items = [(NSArray *)cf_array_of_objects(s32_cf_from_guest(items)) autorelease];
    if (arguments) l->arguments = [(NSArray *)cf_array_of_objects(s32_cf_from_guest(arguments)) autorelease];
    if (environment) l->environment = [(NSDictionary *)cf_plist_of_objects(s32_cf_from_guest(environment)) autorelease];
    return (items && !l->items) || (arguments && !l->arguments) || (environment && !l->environment) ? paramErr : noErr;
}

static int exists(NSURL *url) { return ![url isFileURL] || access([url fileSystemRepresentation], F_OK) == 0; }

OSStatus s32_ls_check_items(CFArrayRef urls)
{
    for (NSURL *url in (NSArray *)urls) {
        if (!exists(url)) return fnfErr;
        CFURLRef app = LSCopyDefaultApplicationURLForURL((CFURLRef)url, kLSRolesAll, NULL);
        if (!app) return kLSApplicationNotFoundErr;
        CFRelease(app);
    }
    return noErr;
}

static NSURL *enclosing_bundle(NSURL *file)
{
    NSString *folder = [[file path] stringByDeletingLastPathComponent];
    if (![[folder lastPathComponent] isEqualToString:@"MacOS"]) return nil;
    folder = [folder stringByDeletingLastPathComponent];
    if (![[folder lastPathComponent] isEqualToString:@"Contents"]) return nil;
    return [NSURL fileURLWithPath:[folder stringByDeletingLastPathComponent]];
}

static OSStatus find_program(struct launch *l, char program[PATH_MAX])
{
    struct stat st;
    if (stat([l->app fileSystemRepresentation], &st)) return fnfErr;
    if (!S_ISDIR(st.st_mode)) l->app = enclosing_bundle(l->app);
    if (!l->app) return kLSUnknownErr;
    CFBundleRef bundle = CFBundleCreate(NULL, (CFURLRef)l->app);
    CFURLRef url = bundle ? CFBundleCopyExecutableURL(bundle) : NULL;
    int found = url && CFURLGetFileSystemRepresentation(url, true, (UInt8 *)program, PATH_MAX) && !access(program, X_OK);
    if (url) CFRelease(url);
    if (bundle) CFRelease(bundle);
    return found ? noErr : kLSNoExecutableErr;
}

enum { ONLY_NOTED = 0x40000000 }; /* headless, the first number of an application of the host: nothing runs */

static struct {
    pthread_mutex_t lock;
    struct {
        uint32_t number;
        char *app;
    } programs[64];
    unsigned next;
} opened = {.lock = PTHREAD_MUTEX_INITIALIZER};

static void note_opened(uint32_t number, NSURL *app)
{
    pthread_mutex_lock(&opened.lock);
    unsigned k = 0;
    while (k < 64 && opened.programs[k].number != number) ++k;
    if (k == 64) k = opened.next++ % 64;
    free(opened.programs[k].app);
    opened.programs[k].number = number;
    opened.programs[k].app = strdup([app fileSystemRepresentation]);
    pthread_mutex_unlock(&opened.lock);
}

static OSStatus start_guest(struct launch *l, const char *program)
{
    if ([l->items count]) s32_warn("%s is started without the documents it was asked to open", program);
    NSMutableArray *words = [NSMutableArray arrayWithObject:[NSString stringWithUTF8String:program]];
    if (l->arguments) [words addObjectsFromArray:l->arguments];
    else [words addObject:[NSString stringWithFormat:@"-psn_0_%d", getpid()]];
    NSMutableDictionary *values = [[[[NSProcessInfo processInfo] environment] mutableCopy] autorelease];
    if (l->environment) [values addEntriesFromDictionary:l->environment];
    char **argv = calloc([words count] + 1, sizeof(*argv)), **envp = calloc([values count] + 1, sizeof(*envp));
    size_t n = 0;
    for (id word in words) argv[n++] = (char *)[[word description] UTF8String];
    n = 0;
    for (NSString *key in values)
        envp[n++] = (char *)[[NSString stringWithFormat:@"%@=%@", key, [values objectForKey:key]] UTF8String];
    pid_t pid = 0;
    int err = s32_start_program(program, argv, envp, &pid);
    free(argv);
    free(envp);
    if (err) return kLSUnknownErr;
    l->number = (uint32_t)pid;
    note_opened(l->number, l->app);
    return noErr;
}

static int noted_app(uint32_t number, char app[PATH_MAX])
{
    int found = 0;
    pthread_mutex_lock(&opened.lock);
    for (int k = 0; k < 64 && number && !found; ++k) {
        if (opened.programs[k].number != number) continue;
        found = 1;
        if (app) strlcpy(app, opened.programs[k].app, PATH_MAX);
    }
    pthread_mutex_unlock(&opened.lock);
    return found;
}

static pid_t opened_process(uint32_t number, int signal)
{
    if (s32_started_program((pid_t)number, signal)) return (pid_t)number;
    ProcessSerialNumber host = {0, number};
    pid_t pid = 0;
    return noted_app(number, NULL) && !host_GetProcessPID(&host, &pid) && pid > 0 && !kill(pid, signal) ? pid : 0;
}

pid_t s32_opened_process(uint32_t psn, int signal)
{
    uint32_t number = psn && !gr32(psn) ? gr32(psn + 4) : 0;
    return number ? opened_process(number, signal) : 0;
}

static int runs(uint32_t number) { return number >= ONLY_NOTED ? s32_headless() : number && opened_process(number, 0); }

int s32_opened_app(uint32_t number, char app[PATH_MAX]) { return runs(number) && noted_app(number, app); }

uint32_t s32_next_opened(uint32_t number)
{
    uint32_t numbers[64];
    pthread_mutex_lock(&opened.lock);
    for (int k = 0; k < 64; ++k) numbers[k] = opened.programs[k].number;
    pthread_mutex_unlock(&opened.lock);
    int k = 0;
    while (number && k < 64 && numbers[k++] != number) {}
    for (; k < 64; ++k)
        if (runs(numbers[k])) return numbers[k];
    return 0;
}

uint32_t s32_opened_number(pid_t pid)
{
    uint32_t number = 0;
    while (pid > 0 && (number = s32_next_opened(number)) && (number >= ONLY_NOTED || opened_process(number, 0) != pid)) {}
    return pid > 0 ? number : 0;
}

int s32_opened_program(uint32_t number, char program[PATH_MAX])
{
    char app[PATH_MAX];
    if (!s32_opened_app(number, app)) return 0;
    @autoreleasepool {
        struct launch l = {.app = [NSURL fileURLWithPath:[NSString stringWithUTF8String:app]]};
        return find_program(&l, program) == noErr;
    }
}

static OSStatus start_host(struct launch *l)
{
    if (s32_headless()) {
        static _Atomic uint32_t noted = ONLY_NOTED;
        s32_warn("headless: not opening %s with %ld items%s%s", l->app ? [[l->app path] UTF8String] : "the default application",
                 (long)[l->items count], [l->items count] ? ": " : "", [[l->items componentsJoinedByString:@" "] UTF8String] ?: "");
        if (l->app && ![l->items count]) note_opened(l->number = noted++, l->app);
        return noErr;
    }
    if (l->by_url && !l->app && [l->items count] == 1)
        return [[NSWorkspace sharedWorkspace] openURL:[l->items objectAtIndex:0]] ? noErr : kLSUnknownErr;
    if ([l->items count] || !l->app) {
        LSLaunchURLSpec spec = {(CFURLRef)l->app, (CFArrayRef)l->items, NULL, l->flags, NULL};
        return LSOpenFromURLSpec(&spec, NULL);
    }
    FSRef ref;
    if (host_FSPathMakeRef((const UInt8 *)[l->app fileSystemRepresentation], &ref, NULL)) return fnfErr;
    LSApplicationParameters p = {0, l->flags, &ref, NULL, (CFDictionaryRef)l->environment, (CFArrayRef)l->arguments, NULL};
    ProcessSerialNumber number = {0, 0};
    OSStatus err = host_LSOpenApplication(&p, &number);
    l->number = number.lowLongOfPSN;
    if (!err) note_opened(l->number, l->app);
    return err;
}

/* Launch Services hands the documents over without asking the user whether this program may control the other one. */
OSStatus s32_open_documents(uint32_t number, const AppleEvent *event)
{
    char app[PATH_MAX];
    AEDescList list = {typeNull, NULL};
    long n = 0;
    if (s32_started_program((pid_t)number, 0) || !s32_opened_app(number, app)) return procNotFound;
    NSMutableArray *items = [NSMutableArray array];
    if (!AEGetParamDesc(event, keyDirectObject, typeAEList, &list)) AECountItems(&list, &n);
    for (long k = 1; k <= n; ++k) {
        AEKeyword key;
        AEDesc item = {typeNull, NULL};
        if (!AEGetNthDesc(&list, k, typeFileURL, &key, &item)) {
            NSMutableData *text = [NSMutableData dataWithLength:(NSUInteger)AEGetDescDataSize(&item)];
            AEGetDescData(&item, [text mutableBytes], (Size)[text length]);
            NSURL *url = [(NSURL *)CFURLCreateWithBytes(NULL, [text bytes], (CFIndex)[text length], kCFStringEncodingUTF8, NULL) autorelease];
            if (url) [items addObject:url];
        }
        AEDisposeDesc(&item);
    }
    AEDisposeDesc(&list);
    if (![items count]) return errAECoercionFail;
    struct launch l = {.app = [NSURL fileURLWithPath:[NSString stringWithUTF8String:app]], .items = items, .flags = kLSLaunchDefaults};
    return start_host(&l);
}

static OSStatus start(struct launch *l)
{
    if (!l->app && ![l->items count]) return paramErr;
    for (NSURL *item in l->items) {
        if (!exists(item)) return fnfErr;
    }
    if (!l->app) {
        NSURL *item = [l->items objectAtIndex:0];
        CFURLRef app = LSCopyDefaultApplicationURLForURL((CFURLRef)item, kLSRolesAll, NULL);
        int is_app = [item isFileURL] && [[[item pathExtension] lowercaseString] isEqualToString:@"app"];
        l->launched = is_app ? item : [(NSURL *)app autorelease];
        if (!l->launched) return kLSApplicationNotFoundErr;
        if (!is_app) return start_host(l);
        l->app = item;
        l->items = nil;
    }
    char program[PATH_MAX], why[64];
    OSStatus err = find_program(l, program);
    if (!err) {
        l->launched = l->app;
        err = s32_is_guest_program(program) ? start_guest(l, program) : start_host(l);
    } else {
        snprintf(program, sizeof(program), "%s", [[l->app path] fileSystemRepresentation] ?: "");
    }
    const char *kind = loader_foreign_code(program);
    snprintf(why, sizeof(why), "error %d", (int)err);
    if (err || (kind && !strcmp(kind, "PowerPC"))) s32_not_started(program, why);
    return err;
}

static void give_url(struct launch *l, uint32_t out)
{
    if (out) gw32(out, cf_give(CFRetain((CFURLRef)l->launched)));
}

static void give_ref(struct launch *l, uint32_t out)
{
    if (out) s32_fsref_store(out, [l->launched fileSystemRepresentation]);
}

BRIDGE(b_LSOpenCFURLRef)
{
    NSURL *url = (NSURL *)s32_cf_from_guest(A(c, 0));
    if (!url) FAIL(c, paramErr);
    struct launch l = {.items = @[url], .by_url = 1, .flags = kLSLaunchDefaults};
    OSStatus err = start(&l);
    if (!err) give_url(&l, A(c, 1));
    R32(c, (uint32_t)err);
}

BRIDGE(b_LSOpenFSRef)
{
    OSStatus err = noErr;
    NSURL *url = ref_url(A(c, 0), &err);
    if (!url) FAIL(c, err);
    struct launch l = {.items = @[url], .by_url = 1, .flags = kLSLaunchDefaults};
    err = start(&l);
    if (!err) give_ref(&l, A(c, 1));
    R32(c, (uint32_t)err);
}

BRIDGE(b_LSOpenFromURLSpec)
{
    uint32_t spec = A(c, 0);
    if (!spec) FAIL(c, paramErr);
    if (gr32(spec + 8)) s32_warn("LSOpenFromURLSpec: the pass-through Apple event parameters are not passed on");
    struct launch l = {.app = (NSURL *)s32_cf_from_guest(gr32(spec)),
                       .flags = gr32(spec + 12)};
    OSStatus err = containers(&l, gr32(spec + 4), 0, 0);
    if (!err) err = start(&l);
    if (!err) give_url(&l, A(c, 1));
    R32(c, (uint32_t)err);
}

BRIDGE(b_LSOpenFromRefSpec)
{
    uint32_t spec = A(c, 0);
    if (!spec) FAIL(c, paramErr);
    if (gr32(spec + 12)) s32_warn("LSOpenFromRefSpec: the pass-through Apple event parameters are not passed on");
    OSStatus err = noErr;
    struct launch l = {.flags = gr32(spec + 16)};
    if (gr32(spec) && !(l.app = ref_url(gr32(spec), &err))) FAIL(c, err);
    NSMutableArray *items = [NSMutableArray array];
    for (uint32_t k = 0; gr32(spec + 8) && k < gr32(spec + 4); ++k) {
        NSURL *item = ref_url(gr32(spec + 8) + 80 * k, &err);
        if (!item) FAIL(c, err);
        [items addObject:item];
    }
    l.items = items;
    err = start(&l);
    if (!err) give_ref(&l, A(c, 1));
    R32(c, (uint32_t)err);
}

BRIDGE(b_LSOpenApplication)
{
    uint32_t p = A(c, 0);
    if (!p || !gr32(p + 8)) FAIL(c, paramErr);
    if (gr32(p + 24)) s32_warn("LSOpenApplication: the initial Apple event is not passed on");
    OSStatus err = noErr;
    struct launch l = {.app = ref_url(gr32(p + 8), &err),
                       .flags = gr32(p + 4)};
    if (!l.app || (err = containers(&l, 0, gr32(p + 20), gr32(p + 16)))) FAIL(c, err);
    err = start(&l);
    if (!err && A(c, 1)) {
        gw32(A(c, 1), 0);
        gw32(A(c, 1) + 4, l.number);
    }
    R32(c, (uint32_t)err);
}

BRIDGE(b_LaunchApplication)
{
    uint32_t pb = A(c, 0);
    if (!pb) FAIL(c, paramErr);
    char path[PATH_MAX];
    int16_t e = s32_spec_path(gr32(pb + 16), path, sizeof(path));
    if (e) FAIL(c, e);
    struct launch l = {.app = [NSURL fileURLWithPath:[NSString stringWithUTF8String:path]], .flags = kLSLaunchDefaults};
    OSStatus err = start(&l);
    if (!err) {
        gw32(pb + 20, 0);
        gw32(pb + 24, l.number);
    }
    R32(c, (uint32_t)err);
}

@interface S32StartedApplication : NSRunningApplication {
    pid_t _pid;
    NSBundle *_bundle;
}
@end

@implementation S32StartedApplication
- (id)initWithPid:(pid_t)pid bundle:(NSBundle *)bundle
{
    if (!(self = [super init])) return nil;
    _pid = pid;
    _bundle = [bundle retain];
    return self;
}
- (void)dealloc
{
    [_bundle release];
    [super dealloc];
}
- (pid_t)processIdentifier { return _pid; }
- (NSURL *)bundleURL { return [_bundle bundleURL]; }
- (NSURL *)executableURL { return [_bundle executableURL]; }
- (NSString *)bundleIdentifier { return [_bundle bundleIdentifier]; }
- (NSString *)localizedName { return [[_bundle bundlePath] lastPathComponent]; }
- (NSInteger)executableArchitecture { return NSBundleExecutableArchitectureI386; }
- (BOOL)isFinishedLaunching { return YES; }
- (BOOL)isTerminated { return kill(_pid, 0) != 0; }
- (BOOL)terminate { return kill(_pid, SIGTERM) == 0; }
- (BOOL)forceTerminate { return kill(_pid, SIGKILL) == 0; }
@end

static BOOL open_quietly(NSURL *app, NSURL *item, int by_url)
{
    struct launch l = {.app = app, .items = item ? @[item] : nil, .by_url = by_url, .flags = kLSLaunchDefaults};
    return start(&l) == noErr;
}

@implementation NSWorkspace (S32Launch)
- (NSURL *)s32_applicationNamed:(NSString *)name
{
    NSString *path = [name isAbsolutePath] ? name : [self fullPathForApplication:name];
    return path ? [NSURL fileURLWithPath:path] : nil;
}
- (BOOL)s32_launchApplication:(NSString *)name
{
    NSURL *app = name ? [self s32_applicationNamed:name] : nil;
    return app && open_quietly(app, nil, 0);
}
- (BOOL)s32_launchApplication:(NSString *)name showIcon:(BOOL)show autolaunch:(BOOL)automatic
{
    return [self s32_launchApplication:name];
}
- (BOOL)s32_openFile:(NSString *)path { return path && open_quietly(nil, [NSURL fileURLWithPath:path], 1); }
- (BOOL)s32_openFile:(NSString *)path withApplication:(NSString *)name
{
    if (!name) return [self s32_openFile:path];
    NSURL *app = [self s32_applicationNamed:name];
    return app && path && open_quietly(app, [NSURL fileURLWithPath:path], 0);
}
- (BOOL)s32_openURL:(NSURL *)url { return url && open_quietly(nil, url, 1); }
- (NSRunningApplication *)s32_launchApplicationAtURL:(NSURL *)url
                                             options:(NSWorkspaceLaunchOptions)options
                                       configuration:(NSDictionary *)configuration
                                               error:(NSError **)error
{
    char program[PATH_MAX];
    struct launch l = {.app = url,
                       .arguments = [configuration objectForKey:NSWorkspaceLaunchConfigurationArguments],
                       .environment = [configuration objectForKey:NSWorkspaceLaunchConfigurationEnvironment]};
    if (url && find_program(&l, program) == noErr && s32_is_guest_program(program)) {
        if (start_guest(&l, program) == noErr)
            return [[[S32StartedApplication alloc] initWithPid:(pid_t)l.number bundle:[NSBundle bundleWithURL:l.app]] autorelease];
    } else if (!s32_headless() && url && exists(url)) {
        return [self launchApplicationAtURL:url options:options configuration:configuration error:error];
    }
    if (error) *error = [NSError errorWithDomain:NSCocoaErrorDomain code:NSFileNoSuchFileError userInfo:nil];
    return nil;
}
@end

/* To macOS an exported app is the one around the program, with another identifier. The program knows only itself. */
NSURL *s32_own_application(NSString *identifier, NSString *name)
{
    const char *path = s32_guest_bundle_path();
    if (!path) return nil;
    NSURL *url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:path] isDirectory:YES];
    NSString *file = [url lastPathComponent];
    if ([identifier length] ? [identifier isEqualToString:[[NSBundle mainBundle] bundleIdentifier]]
                            : [name length] && ([name isEqualToString:file] || [name isEqualToString:[file stringByDeletingPathExtension]]))
        return url;
    return nil;
}

static NSDictionary *known_application(NSDictionary *application)
{
    const char *path = s32_guest_bundle_path();
    if (!path || [[application objectForKey:@"NSApplicationProcessIdentifier"] intValue] != getpid()) return application;
    NSMutableDictionary *known = [[application mutableCopy] autorelease];
    [known setObject:[NSString stringWithUTF8String:path] forKey:@"NSApplicationPath"];
    NSString *identifier = [[NSBundle mainBundle] bundleIdentifier];
    if (identifier) [known setObject:identifier forKey:@"NSApplicationBundleIdentifier"];
    return known;
}

@implementation NSWorkspace (S32Known)
- (NSArray *)s32_launchedApplications
{
    NSMutableArray *known = [NSMutableArray array];
    for (NSDictionary *application in [self launchedApplications]) [known addObject:known_application(application)];
    return known;
}
- (NSDictionary *)s32_activeApplication { return known_application([self activeApplication]); }
- (NSURL *)s32_URLForApplicationWithBundleIdentifier:(NSString *)identifier
{
    return s32_own_application(identifier, nil) ?: [self URLForApplicationWithBundleIdentifier:identifier];
}
- (NSString *)s32_absolutePathForAppBundleWithIdentifier:(NSString *)identifier
{
    return [s32_own_application(identifier, nil) path] ?: [self absolutePathForAppBundleWithIdentifier:identifier];
}
- (NSString *)s32_fullPathForApplication:(NSString *)name
{
    return [s32_own_application(nil, name) path] ?: [self fullPathForApplication:name];
}
@end

@implementation NSRunningApplication (S32Known)
- (NSBundle *)s32_ownBundle { return s32_guest_bundle_path() && [self processIdentifier] == getpid() ? [NSBundle mainBundle] : nil; }
- (NSURL *)s32_bundleURL
{
    NSBundle *own = [self s32_ownBundle];
    return own ? s32_own_application([own bundleIdentifier], [[own bundlePath] lastPathComponent]) : [self bundleURL];
}
- (NSURL *)s32_executableURL
{
    return [self s32_ownBundle] ? [NSURL fileURLWithPath:[NSString stringWithUTF8String:loader_process.executable_path]] : [self executableURL];
}
- (NSString *)s32_bundleIdentifier { return [[self s32_ownBundle] bundleIdentifier] ?: [self bundleIdentifier]; }

+ (NSArray *)s32_runningApplicationsWithBundleIdentifier:(NSString *)identifier
{
    NSString *known = s32_own_application(identifier, nil) ? [[self currentApplication] bundleIdentifier] : nil;
    return [self runningApplicationsWithBundleIdentifier:known ?: identifier];
}
@end

@implementation NSTask (S32Launch)
- (void)s32_launch
{
    NSString *path = [self launchPath];
    const char *program = [path fileSystemRepresentation];
    if (program && s32_is_guest_program(program) && access(program, X_OK) == 0) {
        NSDictionary *own = [[NSProcessInfo processInfo] environment];
        NSMutableDictionary *values = [[([self environment] ?: own) mutableCopy] autorelease];
        for (NSString *key in own) {
            if ([key hasPrefix:@"S32_"] && ![values objectForKey:key]) [values setObject:[own objectForKey:key] forKey:key];
        }
        for (NSString *key in [values allKeys]) {
            if (![key hasPrefix:@"DYLD_"]) continue;
            [values setObject:[values objectForKey:key] forKey:[@S32_CHILD_DYLD stringByAppendingString:key]];
            [values removeObjectForKey:key];
        }
        [values setObject:cpu_current_kind() == CPU_COMPAT32 ? @"compat32" : @"interp" forKey:@"S32_CHILD_CPU"];
        [values setObject:path forKey:@"S32_CHILD_PROGRAM"];
        [values setObject:path forKey:@"S32_CHILD_NAME"];
        [self setEnvironment:values];
        [self setLaunchPath:[NSString stringWithUTF8String:s32_runtime_path()]];
    }
    [self launch];
}
+ (NSTask *)s32_launchedTaskWithLaunchPath:(NSString *)path arguments:(NSArray *)arguments
{
    NSTask *task = [[[NSTask alloc] init] autorelease];
    [task setLaunchPath:path];
    [task setArguments:arguments];
    [task s32_launch];
    return task;
}
@end

static const struct bridge_def defs[] = {
    BFN("_LSOpenCFURLRef", b_LSOpenCFURLRef),
    BFN("_LSOpenFSRef", b_LSOpenFSRef),
    BFN("_LSOpenFromURLSpec", b_LSOpenFromURLSpec),
    BFN("_LSOpenFromRefSpec", b_LSOpenFromRefSpec),
    BFN("_LSOpenApplication", b_LSOpenApplication),
    BFN("_LaunchApplication", b_LaunchApplication),
};

void ls_open_register(void) { bridge_register(defs, sizeof(defs) / sizeof(defs[0])); }
