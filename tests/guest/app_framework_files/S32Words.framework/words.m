// sdk: 10.6
#import <Foundation/Foundation.h>
#import <CoreServices/CoreServices.h>
#include <stdio.h>

@interface S32Words : NSObject
+ (void)look;
@end

static long size_at(const char *path)
{
    FILE *f = path ? fopen(path, "rb") : NULL;
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fclose(f);
    return size;
}

static void paths(const char *from, NSString *path)
{
    char buffer[1024] = "";
    printf("%s: %s\n", from, [[path lastPathComponent] UTF8String]);
    printf("  UTF8String %ld\n", size_at([path UTF8String]));
    printf("  fileSystemRepresentation %ld\n", size_at([path fileSystemRepresentation]));
    printf("  cString %ld\n", size_at([path cString]));
    printf("  lossyCString %ld\n", size_at([path lossyCString]));
    printf("  getCString %ld\n", [path getCString:buffer maxLength:sizeof buffer encoding:NSMacOSRomanStringEncoding] ? size_at(buffer) : -2);
    printf("  getFileSystemRepresentation %ld\n", [path getFileSystemRepresentation:buffer maxLength:sizeof buffer] ? size_at(buffer) : -2);
    printf("  CFStringGetCString %ld\n", CFStringGetCString((CFStringRef)path, buffer, sizeof buffer, kCFStringEncodingMacRoman) ? size_at(buffer) : -2);
    const char *quick = CFStringGetCStringPtr((CFStringRef)path, kCFStringEncodingMacRoman);
    printf("  CFStringGetCStringPtr %ld\n", quick ? size_at(quick) : -2);
    printf("  in UTF-8 %d, in the system's encoding %d\n", CFStringGetCStringPtr((CFStringRef)path, kCFStringEncodingUTF8) != NULL,
           CFStringGetCStringPtr((CFStringRef)path, CFStringGetSystemEncoding()) != NULL);
}

static void urls(const char *from, CFURLRef url)
{
    printf("%s: %d\n", from, url != NULL);
    if (!url) return;
    UInt8 buffer[1024];
    printf("  representation %ld\n", CFURLGetFileSystemRepresentation(url, true, buffer, sizeof buffer) ? size_at((char *)buffer) : -2);
    printf("  relative representation %d\n", CFURLGetFileSystemRepresentation(url, false, buffer, sizeof buffer));
    FSRef ref;
    Boolean made = CFURLGetFSRef(url, &ref);
    printf("  FSRef %ld\n", made && !FSRefMakePath(&ref, buffer, sizeof buffer) ? size_at((char *)buffer) : -2);
    CFURLRef absolute = CFURLCopyAbsoluteURL(url);
    CFStringRef path = CFURLCopyFileSystemPath(absolute, kCFURLPOSIXPathStyle);
    printf("  copied path %ld\n", size_at([(NSString *)path fileSystemRepresentation]));
    CFDataRef data = NULL;
    SInt32 error = 0;
    CFURLCreateDataAndPropertiesFromResource(NULL, url, &data, NULL, NULL, &error);
    printf("  data %ld\n", data ? (long)CFDataGetLength(data) : -1L);
}

@implementation S32Words
+ (void)look
{
    NSBundle *mine = [NSBundle bundleForClass:self];
    NSBundle *named = [NSBundle bundleWithIdentifier:[mine bundleIdentifier]];
    printf("the same bundle %d\n", named == mine);
    paths("bundleForClass", [mine pathForResource:@"Words To Find" ofType:@"plist"]);
    paths("bundleWithIdentifier", [named pathForResource:@"Words To Find" ofType:@"plist"]);
    paths("whole name", [mine pathForResource:@"Words To Find.plist" ofType:nil]);
    paths("resourcePath", [[mine resourcePath] stringByAppendingPathComponent:@"Words To Find.plist"]);
    paths("bundlePath", [[mine bundlePath] stringByAppendingPathComponent:@"Resources/Words To Find.plist"]);
    CFBundleRef core = CFBundleGetBundleWithIdentifier((CFStringRef)[mine bundleIdentifier]);
    printf("core bundle %d\n", core != NULL);
    urls("resource", core ? CFBundleCopyResourceURL(core, CFSTR("Words To Find"), CFSTR("plist"), NULL) : NULL);
    urls("resource with its ending", core ? CFBundleCopyResourceURL(core, CFSTR("Words To Find.plist"), NULL, NULL) : NULL);
    NSDictionary *words = [NSDictionary dictionaryWithContentsOfFile:[mine pathForResource:@"Words To Find" ofType:@"plist"]];
    printf("words %lu\n", (unsigned long)[words count]);
}
@end

__attribute__((constructor)) static void early(void)
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    NSBundle *named = [NSBundle bundleWithIdentifier:@"com.example.s32.S32Words"]; /* nothing has asked for this bundle yet */
    printf("before main by NSBundle's identifier %ld\n", size_at([[named pathForResource:@"Words To Find" ofType:@"plist"] fileSystemRepresentation]));
    NSBundle *mine = [NSBundle bundleForClass:[S32Words class]];
    printf("before main %ld\n", size_at([[mine pathForResource:@"Words To Find" ofType:@"plist"] fileSystemRepresentation]));
    CFBundleRef core = CFBundleGetBundleWithIdentifier(CFSTR("com.example.s32.S32Words"));
    CFURLRef url = core ? CFBundleCopyResourceURL(core, CFSTR("Words To Find"), CFSTR("plist"), NULL) : NULL;
    UInt8 buffer[1024];
    printf("before main by identifier %ld\n", url && CFURLGetFileSystemRepresentation(url, true, buffer, sizeof buffer) ? size_at((char *)buffer) : -1);
    [pool release];
}
