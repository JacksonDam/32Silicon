#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include "directories.h"

#import <Foundation/Foundation.h>

#include "bridge.h"
#include "cf.h"
#include "objc_internal.h"
#include "shown_folder.h"

#include <string.h>
#include <sys/stat.h>

/* In HFS+ order: decomposed, then lowercase. What is no UTF-8 keeps the ASCII characters before it, already in the key. */
size_t s32_fold_name(const char *name, size_t length, uint16_t *key, size_t room)
{
    CFStringRef s = CFStringCreateWithBytes(NULL, (const UInt8 *)name, (CFIndex)length, kCFStringEncodingUTF8, false);
    size_t n = 0;
    while (!s && n < length && !(name[n] & 0x80)) ++n;
    if (!s) return n;
    CFMutableStringRef folded = CFStringCreateMutableCopy(NULL, 0, s);
    CFStringNormalize(folded, kCFStringNormalizationFormD);
    CFStringLowercase(folded, NULL);
    CFIndex count = CFStringGetLength(folded);
    if (count > (CFIndex)room) count = (CFIndex)room;
    CFStringGetCharacters(folded, CFRangeMake(0, count), key);
    CFRelease(folded);
    CFRelease(s);
    return (size_t)count;
}

static int dots(const char *name) { return !strcmp(name, ".") || !strcmp(name, ".."); }

/* Paths, URLs or bundles, by name within each folder; the folders keep their order. */
static NSArray *folder_order(NSArray *items)
{
    NSUInteger count = [items count];
    if (count < 2) return items;
    NSMutableArray *folders = [NSMutableArray array], *entries = [NSMutableArray arrayWithCapacity:count];
    for (id item in items) {
        NSURL *url = CFGetTypeID((CFTypeRef)item) == CFBundleGetTypeID()
                         ? [(NSURL *)CFBundleCopyBundleURL((CFBundleRef)item) autorelease]
                         : item;
        NSString *path = [url isKindOfClass:[NSURL class]] ? [url path] : (NSString *)url;
        NSString *folder = [path stringByDeletingLastPathComponent];
        if (![folders containsObject:folder]) [folders addObject:folder];
        [entries addObject:@[ item, @([folders indexOfObject:folder]), [path lastPathComponent] ]];
    }
    [entries sortUsingComparator:^NSComparisonResult(NSArray *x, NSArray *y) {
      NSComparisonResult r = [x[1] compare:y[1]];
      if (r != NSOrderedSame) return r;
      int order = s32_name_order([x[2] UTF8String] ?: "", [y[2] UTF8String] ?: "");
      return order < 0 ? NSOrderedAscending : order > 0 ? NSOrderedDescending : NSOrderedSame;
    }];
    NSMutableArray *sorted = [NSMutableArray arrayWithCapacity:count];
    for (NSArray *entry in entries) [sorted addObject:entry[0]];
    return sorted;
}

const struct __CFArray *s32_folder_order(const struct __CFArray *items)
{
    if (!items) return NULL;
    @autoreleasepool {
        CFArrayRef sorted = (CFArrayRef)[folder_order((NSArray *)items) retain];
        CFRelease(items);
        return sorted;
    }
}

static NSArray *names_in(NSString *path)
{
    struct s32_dir *d = s32_opendir(s32_system_file([path fileSystemRepresentation]));
    if (!d) return nil;
    NSMutableArray *names = [NSMutableArray array];
    for (const struct dirent *e; (e = s32_readdir(d));) {
        if (dots(e->d_name)) continue;
        NSString *name = [[NSFileManager defaultManager] stringWithFileSystemRepresentation:e->d_name length:e->d_namlen];
        if (name) [names addObject:name];
    }
    s32_closedir(d);
    return names;
}

static NSString *library_path(NSString *path)
{
    const char *asked = [path length] ? [path fileSystemRepresentation] : NULL, *file = s32_system_file(asked);
    return file != asked ? [[NSFileManager defaultManager] stringWithFileSystemRepresentation:file length:strlen(file)] : path;
}

static NSString *behind_link(NSString *path)
{
    const char *folder = getenv("S32_GUEST_FOLDER");
    if (![path length]) return path;
    const char *asked = [path fileSystemRepresentation];
    const char *file = folder && s32_is_shown_folder(asked) ? folder : s32_read_file(asked);
    return file != asked ? [[NSFileManager defaultManager] stringWithFileSystemRepresentation:file length:strlen(file)] : path;
}

/* and what a program finds there besides */
static NSArray *with_urls_behind(NSFileManager *files, NSURL *url, NSArray *items, NSArray *keys, NSDirectoryEnumerationOptions options)
{
    char path[PATH_MAX], behind[PATH_MAX];
    NSMutableArray *all = nil;
    if (!items || ![url isFileURL] || ![url getFileSystemRepresentation:path maxLength:sizeof(path)]) return items;
    while (s32_library_behind(path, behind, sizeof(behind))) {
        if (!all) all = [[items mutableCopy] autorelease];
        NSSet *names = [NSSet setWithArray:[all valueForKey:@"lastPathComponent"]];
        NSURL *folder = [(NSURL *)CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)behind, (CFIndex)strlen(behind), true) autorelease];
        for (NSURL *item in [files contentsOfDirectoryAtURL:folder includingPropertiesForKeys:keys options:options error:NULL])
            if (![names containsObject:[item lastPathComponent]]) [all addObject:item];
        strlcpy(path, behind, sizeof(path));
    }
    return all ?: items;
}

static NSArray *urls_in(NSFileManager *files, NSURL *url, NSArray *keys, NSDirectoryEnumerationOptions options, NSError **error)
{
    NSString *path = [url isFileURL] ? [url path] : nil, *folder = behind_link(path);
    if (folder != path) url = [NSURL fileURLWithPath:folder isDirectory:YES];
    NSArray *items = [files contentsOfDirectoryAtURL:url includingPropertiesForKeys:keys options:options error:error];
    items = with_urls_behind(files, url, items, keys, options);
    const char *link = getenv("S32_SHOWN_FOLDER");
    const char *name = link && [path length] ? [path fileSystemRepresentation] : NULL;
    if (!name || ![items count] || !(s32_within(name, link) || s32_within(name, s32_without_private(link)))) return items;
    NSMutableArray *shown = [NSMutableArray arrayWithCapacity:[items count]];
    for (NSURL *item in items)
        [shown addObject:[NSURL fileURLWithPath:[path stringByAppendingPathComponent:[item lastPathComponent]]
                                    isDirectory:CFURLHasDirectoryPath((CFURLRef)item)]];
    return shown;
}

typedef BOOL (^url_error_handler)(NSURL *url, NSError *error);

/* Enumerates paths relative to a root path, or URLs below a root URL. */
@interface S32DirectoryEnumerator : NSDirectoryEnumerator {
  @public
    NSMutableArray *levels;
    NSString *root;
    NSString *current;
    NSURL *current_url;
    NSUInteger current_level;
    BOOL descend;
    NSArray *keys;
    NSDirectoryEnumerationOptions options;
    url_error_handler handler;
}
@end

@implementation S32DirectoryEnumerator
- (void)dealloc
{
    [levels release];
    [root release];
    [current release];
    [current_url release];
    [keys release];
    [handler release];
    [super dealloc];
}

- (void)push:(NSArray *)items
{
    [levels addObject:[[items reverseObjectEnumerator].allObjects.mutableCopy autorelease]];
}

- (void)pushURL:(NSURL *)url
{
    NSError *error = nil;
    NSArray *items = urls_in([NSFileManager defaultManager], url, keys, options & NSDirectoryEnumerationSkipsHiddenFiles, &error);
    if (items) [self push:folder_order(items)];
    else if (handler && !handler(url, error)) [levels removeAllObjects];
}

- (void)enter
{
    if (!descend) return;
    descend = NO;
    if (root) {
        NSArray *names = names_in([root stringByAppendingPathComponent:current]);
        NSMutableArray *paths = [NSMutableArray arrayWithCapacity:[names count]];
        for (NSString *name in names) [paths addObject:[current stringByAppendingPathComponent:name]];
        [self push:paths];
    } else {
        [self pushURL:current_url];
    }
}

- (BOOL)isFolder
{
    if (root) {
        struct stat st;
        const char *path = s32_system_file([[root stringByAppendingPathComponent:current] fileSystemRepresentation]);
        return lstat(path, &st) == 0 && S_ISDIR(st.st_mode);
    }
    NSNumber *folder = nil, *package = nil;
    [current_url getResourceValue:&folder forKey:NSURLIsDirectoryKey error:NULL];
    if (![folder boolValue] || (options & NSDirectoryEnumerationSkipsSubdirectoryDescendants)) return NO;
    if (options & NSDirectoryEnumerationSkipsPackageDescendants)
        [current_url getResourceValue:&package forKey:NSURLIsPackageKey error:NULL];
    return ![package boolValue];
}

- (id)nextObject
{
    [self enter];
    while ([levels count] && ![[levels lastObject] count]) [levels removeLastObject];
    id item = [[[levels lastObject] lastObject] retain];
    [current release];
    [current_url release];
    current = root ? item : nil;
    current_url = root ? nil : item;
    current_level = [levels count];
    if (!item) return nil;
    [[levels lastObject] removeLastObject];
    descend = [self isFolder];
    return [[item retain] autorelease];
}

- (void)skipDescendents { descend = NO; }
- (void)skipDescendants { descend = NO; }
- (NSUInteger)level { return current_level; }

- (NSDictionary *)fileAttributes
{
    NSString *path = root ? current ? [root stringByAppendingPathComponent:current] : nil : [current_url path];
    return path ? [[NSFileManager defaultManager] attributesOfItemAtPath:path error:NULL] : nil;
}

- (NSDictionary *)directoryAttributes
{
    return root ? [[NSFileManager defaultManager] attributesOfItemAtPath:behind_link(root) error:NULL] : nil;
}
@end

static S32DirectoryEnumerator *path_enumerator(NSString *path)
{
    path = library_path(path);
    NSArray *names = names_in(path);
    if (!names) return nil;
    S32DirectoryEnumerator *e = [[[S32DirectoryEnumerator alloc] init] autorelease];
    e->levels = [[NSMutableArray alloc] init];
    e->root = [path copy];
    [e push:names];
    return e;
}

static S32DirectoryEnumerator *url_enumerator(NSURL *url, NSArray *keys, NSDirectoryEnumerationOptions options,
                                              url_error_handler handler)
{
    struct stat st;
    NSURL *file = [(NSURL *)cf_copy_system_file_url((CFURLRef)url) autorelease];
    if (file) url = file;
    if (![url isFileURL] || s32_lstat([[url path] fileSystemRepresentation], &st) != 0 || !S_ISDIR(st.st_mode)) return nil;
    S32DirectoryEnumerator *e = [[[S32DirectoryEnumerator alloc] init] autorelease];
    e->levels = [[NSMutableArray alloc] init];
    e->keys = [keys copy];
    e->options = options;
    e->handler = [handler copy];
    [e pushURL:url];
    return e;
}

@interface NSFileManager (S32Order)
@end

@implementation NSFileManager (S32Order)
- (NSArray *)s32_contentsOfDirectoryAtPath:(NSString *)path error:(NSError **)error
{
    NSArray *names = path ? names_in(path) : nil;
    return names ?: [self contentsOfDirectoryAtPath:path error:error];
}

- (NSArray *)s32_directoryContentsAtPath:(NSString *)path { return path ? names_in(path) : nil; }

- (NSArray *)s32_subpathsAtPath:(NSString *)path
{
    return path ? [path_enumerator(path) allObjects] : nil;
}

- (NSArray *)s32_subpathsOfDirectoryAtPath:(NSString *)path error:(NSError **)error
{
    NSDirectoryEnumerator *e = path ? path_enumerator(path) : nil;
    return e ? [e allObjects] : [self subpathsOfDirectoryAtPath:path error:error];
}

- (NSDirectoryEnumerator *)s32_enumeratorAtPath:(NSString *)path
{
    return (path ? path_enumerator(path) : nil) ?: [self enumeratorAtPath:path];
}

- (NSArray *)s32_contentsOfDirectoryAtURL:(NSURL *)url
               includingPropertiesForKeys:(NSArray *)keys
                                  options:(NSDirectoryEnumerationOptions)options
                                    error:(NSError **)error
{
    return folder_order(urls_in(self, url, keys, options, error));
}

- (NSDictionary *)s32_attributesOfItemAtPath:(NSString *)path error:(NSError **)error
{
    return [self attributesOfItemAtPath:behind_link(path) error:error];
}

- (NSDictionary *)s32_fileAttributesAtPath:(NSString *)path traverseLink:(BOOL)traverse
{
    return [self fileAttributesAtPath:behind_link(path) traverseLink:traverse];
}

- (NSString *)s32_destinationOfSymbolicLinkAtPath:(NSString *)path error:(NSError **)error
{
    return [self destinationOfSymbolicLinkAtPath:behind_link(path) error:error];
}

- (NSString *)s32_pathContentOfSymbolicLinkAtPath:(NSString *)path
{
    return [self pathContentOfSymbolicLinkAtPath:behind_link(path)];
}

- (NSDirectoryEnumerator *)s32_enumeratorAtURL:(NSURL *)url
                    includingPropertiesForKeys:(NSArray *)keys
                                       options:(NSDirectoryEnumerationOptions)options
                                  errorHandler:(BOOL (^)(NSURL *url, NSError *error))handler
{
    return url_enumerator(url, keys, options, handler)
               ?: [self enumeratorAtURL:url includingPropertiesForKeys:keys options:options errorHandler:handler];
}
@end

NSString *objc_shown_path(NSString *path) { return [(NSString *)cf_shown_path((CFStringRef)[path retain]) autorelease]; }

static NSString *shown_path(NSString *path)
{
    if (!getenv("S32_SHOWN_FOLDER") || ![path length]) return path;
    char real[PATH_MAX], shown[PATH_MAX];
    if (!realpath([path fileSystemRepresentation], real)) strlcpy(real, [path fileSystemRepresentation], sizeof(real));
    strlcpy(shown, real, sizeof(shown));
    s32_show_folder(shown, sizeof(shown));
    return strcmp(shown, real) ? [[NSFileManager defaultManager] stringWithFileSystemRepresentation:shown length:strlen(shown)] : path;
}

@interface NSString (S32Shown)
@end

@implementation NSString (S32Shown)
- (NSString *)s32_stringByResolvingSymlinksInPath { return shown_path([self stringByResolvingSymlinksInPath]); }

- (NSString *)s32_stringByStandardizingPath { return objc_shown_path([self stringByStandardizingPath]); }
@end

@implementation NSFileManager (S32Shown)
- (NSString *)s32_currentDirectoryPath { return objc_shown_path([self currentDirectoryPath]); }
@end

@implementation NSTask (S32Shown)
- (NSString *)s32_currentDirectoryPath { return objc_shown_path([self currentDirectoryPath]); }
@end

@interface NSURL (S32Shown)
@end

@implementation NSURL (S32Shown)
- (NSURL *)s32_URLByResolvingSymlinksInPath
{
    NSURL *url = [self URLByResolvingSymlinksInPath];
    NSString *path = [url isFileURL] ? [url path] : nil, *shown = shown_path(path);
    return shown == path ? url : [NSURL fileURLWithPath:shown isDirectory:CFURLHasDirectoryPath((CFURLRef)url)];
}
@end

@interface NSBundle (S32Order)
@end

static NSArray *url_order(NSArray *urls)
{
    return [(NSArray *)cf_path_urls((CFArrayRef)[folder_order(urls) retain]) autorelease];
}

@implementation NSBundle (S32Order)
+ (NSArray *)s32_pathsForResourcesOfType:(NSString *)type inDirectory:(NSString *)path
{
    return folder_order([self pathsForResourcesOfType:type inDirectory:path]);
}

- (NSArray *)s32_pathsForResourcesOfType:(NSString *)type inDirectory:(NSString *)path
{
    return folder_order([self pathsForResourcesOfType:type inDirectory:path]);
}

- (NSArray *)s32_pathsForResourcesOfType:(NSString *)type inDirectory:(NSString *)path forLocalization:(NSString *)name
{
    return folder_order([self pathsForResourcesOfType:type inDirectory:path forLocalization:name]);
}

+ (NSArray *)s32_URLsForResourcesWithExtension:(NSString *)type subdirectory:(NSString *)path inBundleWithURL:(NSURL *)url
{
    return url_order([self URLsForResourcesWithExtension:type subdirectory:path inBundleWithURL:url]);
}

- (NSArray *)s32_URLsForResourcesWithExtension:(NSString *)type subdirectory:(NSString *)path
{
    return url_order([self URLsForResourcesWithExtension:type subdirectory:path]);
}

- (NSArray *)s32_URLsForResourcesWithExtension:(NSString *)type
                                  subdirectory:(NSString *)path
                                  localization:(NSString *)name
{
    return url_order([self URLsForResourcesWithExtension:type subdirectory:path localization:name]);
}
@end

BRIDGE(b_CFURLEnumeratorCreateForDirectoryURL)
{
    NSURL *url = (NSURL *)CFA(c, 1);
    CFURLEnumeratorOptions wanted = A(c, 2);
    NSDirectoryEnumerationOptions options = 0;
    if (!(wanted & kCFURLEnumeratorDescendRecursively)) options |= NSDirectoryEnumerationSkipsSubdirectoryDescendants;
    if (wanted & kCFURLEnumeratorSkipInvisibles) options |= NSDirectoryEnumerationSkipsHiddenFiles;
    if (wanted & kCFURLEnumeratorSkipPackageContents) options |= NSDirectoryEnumerationSkipsPackageDescendants;
    const CFURLEnumeratorOptions known =
        kCFURLEnumeratorDescendRecursively | kCFURLEnumeratorSkipInvisibles | kCFURLEnumeratorSkipPackageContents;
    NSArray *keys = (NSArray *)CFA(c, 3);
    id e = wanted & ~known || !url ? nil : [url_enumerator(url, keys, options, nil) retain];
    if (!e && url) e = (id)CFURLEnumeratorCreateForDirectoryURL(NULL, (CFURLRef)url, wanted, (CFArrayRef)keys);
    RGIVE(c, (CFTypeRef)e);
}

static S32DirectoryEnumerator *ours(CFTypeRef e)
{
    return [(id)e isKindOfClass:[S32DirectoryEnumerator class]] ? (S32DirectoryEnumerator *)e : nil;
}

BRIDGE(b_CFURLEnumeratorGetNextURL)
{
    CFTypeRef e = CFA(c, 0);
    CFURLRef url = NULL;
    CFErrorRef error = NULL;
    CFURLEnumeratorResult r = kCFURLEnumeratorEnd;
    if (ours(e)) {
        @autoreleasepool {
            [ours(e) nextObject];
        }
        url = (CFURLRef)ours(e)->current_url;
        if (url) r = kCFURLEnumeratorSuccess;
    } else if (e) {
        r = CFURLEnumeratorGetNextURL((CFURLEnumeratorRef)e, &url, &error);
    }
    if (A(c, 1)) gw32(A(c, 1), s32_cf_to_guest(url));
    if (A(c, 2)) gw32(A(c, 2), s32_cf_to_guest(error));
    else if (error) CFRelease(error);
    R32(c, (uint32_t)r);
}

BRIDGE(b_CFURLEnumeratorSkipDescendents)
{
    CFTypeRef e = CFA(c, 0);
    if (ours(e)) [ours(e) skipDescendents];
    else if (e) CFURLEnumeratorSkipDescendents((CFURLEnumeratorRef)e);
}

BRIDGE(b_CFURLEnumeratorGetDescendentLevel)
{
    CFTypeRef e = CFA(c, 0);
    R32(c, (uint32_t)(ours(e) ? (CFIndex)[ours(e) level] : e ? CFURLEnumeratorGetDescendentLevel((CFURLEnumeratorRef)e) : 0));
}

BRIDGE(b_CFURLEnumeratorGetSourceDidChange) { R32(c, 0); }

static const struct bridge_def defs[] = {
    BFN("_CFURLEnumeratorCreateForDirectoryURL", b_CFURLEnumeratorCreateForDirectoryURL),
    BFN("_CFURLEnumeratorGetNextURL", b_CFURLEnumeratorGetNextURL),
    BFN("_CFURLEnumeratorSkipDescendents", b_CFURLEnumeratorSkipDescendents),
    BFN("_CFURLEnumeratorGetDescendentLevel", b_CFURLEnumeratorGetDescendentLevel),
    BFN("_CFURLEnumeratorGetSourceDidChange", b_CFURLEnumeratorGetSourceDidChange),
};

void directories_register(void) { bridge_register(defs, sizeof(defs) / sizeof(defs[0])); }
