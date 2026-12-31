// sdk: 10.6
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#import <AppKit/AppKit.h>
#include <limits.h>
#include <objc/runtime.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

/* A subclass, a category and a posing class that pass a message on to super get the system's answer. */
static int depth, asked;
static const char *endless;

#define PASS(type, none, call) \
    { \
        ++asked; \
        if (depth > 20) { \
            endless = "endless"; \
            return none; \
        } \
        ++depth; \
        type answer = call; \
        --depth; \
        return answer; \
    }

static void say(const char *how, int right)
{
    printf("%s: %s, %s\n", how, endless ? endless : right ? "right" : "wrong", asked ? "asked" : "not asked");
    endless = NULL;
    asked = 0;
}

static char folder[PATH_MAX];
static NSString *in_folder(NSString *name) { return [[[NSFileManager defaultManager] stringWithFileSystemRepresentation:folder length:strlen(folder)] stringByAppendingPathComponent:name]; }

@interface Bundle : NSBundle
@end
@implementation Bundle
- (NSString *)bundlePath PASS(NSString *, nil, [super bundlePath])
- (NSString *)resourcePath PASS(NSString *, nil, [super resourcePath])
- (NSString *)executablePath PASS(NSString *, nil, [super executablePath])
- (NSString *)bundleIdentifier PASS(NSString *, nil, [super bundleIdentifier])
- (NSURL *)bundleURL PASS(NSURL *, nil, [super bundleURL])
- (NSString *)pathForResource:(NSString *)name ofType:(NSString *)type PASS(NSString *, nil, [super pathForResource:name ofType:type])
- (NSArray *)pathsForResourcesOfType:(NSString *)type inDirectory:(NSString *)place PASS(NSArray *, nil, [super pathsForResourcesOfType:type inDirectory:place])
- (NSURL *)URLForResource:(NSString *)name withExtension:(NSString *)type PASS(NSURL *, nil, [super URLForResource:name withExtension:type])
+ (NSString *)pathForResource:(NSString *)name ofType:(NSString *)type inDirectory:(NSString *)place PASS(NSString *, nil, [super pathForResource:name ofType:type inDirectory:place])
@end

@interface Files : NSFileManager
@end
@implementation Files
- (NSString *)currentDirectoryPath PASS(NSString *, nil, [super currentDirectoryPath])
- (NSArray *)contentsOfDirectoryAtPath:(NSString *)path error:(NSError **)error PASS(NSArray *, nil, [super contentsOfDirectoryAtPath:path error:error])
- (NSDictionary *)attributesOfItemAtPath:(NSString *)path error:(NSError **)error PASS(NSDictionary *, nil, [super attributesOfItemAtPath:path error:error])
@end

@interface Workspace : NSWorkspace
@end
@implementation Workspace
- (NSString *)fullPathForApplication:(NSString *)name PASS(NSString *, nil, [super fullPathForApplication:name])
- (NSArray *)launchedApplications PASS(NSArray *, nil, [super launchedApplications])
- (NSString *)absolutePathForAppBundleWithIdentifier:(NSString *)name PASS(NSString *, nil, [super absolutePathForAppBundleWithIdentifier:name])
@end

@interface Address : NSURL
@end
@implementation Address
- (NSString *)path PASS(NSString *, nil, [super path])
- (NSString *)lastPathComponent PASS(NSString *, nil, [super lastPathComponent])
- (NSURL *)URLByAppendingPathComponent:(NSString *)name PASS(NSURL *, nil, [super URLByAppendingPathComponent:name])
- (NSURL *)filePathURL PASS(NSURL *, nil, [super filePathURL])
@end

@interface Text : NSString
@end
@implementation Text
- (NSUInteger)length { return 5; }
- (unichar)characterAtIndex:(NSUInteger)index { return "/a/.."[index]; }
- (NSString *)stringByStandardizingPath PASS(NSString *, nil, [super stringByStandardizingPath])
@end

/* messages with a structure take another way */
@interface Panel : NSView
@end
@implementation Panel
- (NSTrackingRectTag)addTrackingRect:(NSRect)area owner:(id)owner userData:(void *)data assumeInside:(BOOL)inside
    PASS(NSTrackingRectTag, 0, [super addTrackingRect:area owner:owner userData:data assumeInside:inside])
- (void)removeTrackingRect:(NSTrackingRectTag)tag
{
    ++asked;
    if (depth > 20) {
        endless = "endless";
        return;
    }
    ++depth;
    [super removeTrackingRect:tag];
    --depth;
}
- (NSArray *)subviews PASS(NSArray *, nil, [super subviews])
@end

/* a method that the program puts in front of an inherited one, in a class of the system */
@interface NSMutableURLRequest (Passing)
@end
@implementation NSMutableURLRequest (Passing)
- (NSURL *)URL PASS(NSURL *, nil, [super URL])
@end

@interface NSBundle (Exchanged)
@end
@implementation NSBundle (Exchanged)
- (NSString *)other_executablePath PASS(NSString *, nil, [self other_executablePath])
@end

/* what the system's method asks self in turn is the program's again */
@interface Changed : Bundle
@end
@implementation Changed
- (NSString *)bundlePath { return [[super bundlePath] stringByAppendingString:@" and more"]; }
@end

@interface Poser : NSBundle
@end
@implementation Poser
- (NSString *)resourcePath PASS(NSString *, nil, [super resourcePath])
- (NSString *)pathForResource:(NSString *)name ofType:(NSString *)type PASS(NSString *, nil, [super pathForResource:name ofType:type])
@end

static NSString *bundle_named(NSString *name)
{
    NSString *path = in_folder(name);
    [[NSFileManager defaultManager] createDirectoryAtPath:[path stringByAppendingPathComponent:@"Contents/Resources"] withIntermediateDirectories:YES attributes:nil error:NULL];
    [[NSFileManager defaultManager] createDirectoryAtPath:[path stringByAppendingPathComponent:@"Contents/MacOS"] withIntermediateDirectories:YES attributes:nil error:NULL];
    [@"text" writeToFile:[path stringByAppendingPathComponent:@"Contents/Resources/a.txt"] atomically:NO encoding:NSUTF8StringEncoding error:NULL];
    [[NSData data] writeToFile:[path stringByAppendingPathComponent:@"Contents/MacOS/Program"] atomically:NO];
    chmod([[path stringByAppendingPathComponent:@"Contents/MacOS/Program"] fileSystemRepresentation], 0755);
    NSDictionary *info = [NSDictionary dictionaryWithObjectsAndKeys:@"example.s32.super", @"CFBundleIdentifier", @"Program", @"CFBundleExecutable", @"BNDL", @"CFBundlePackageType", nil];
    [info writeToFile:[path stringByAppendingPathComponent:@"Contents/Info.plist"] atomically:NO];
    return path;
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    char tmp[PATH_MAX];
    if (!realpath(getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp", tmp)) return 1;
    snprintf(folder, sizeof(folder), "%s/super XXXXXX", tmp);
    if (!mkdtemp(folder) || chdir(folder)) return 1;

    Bundle *bundle = [[Bundle alloc] initWithPath:bundle_named(@"One.bundle")];
    say("bundlePath", [[bundle bundlePath] hasSuffix:@"/One.bundle"]);
    say("resourcePath", [[bundle resourcePath] hasSuffix:@"/One.bundle/Contents/Resources"]);
    say("executablePath", [[bundle executablePath] hasSuffix:@"/One.bundle/Contents/MacOS/Program"]);
    say("bundleIdentifier", [[bundle bundleIdentifier] isEqualToString:@"example.s32.super"]);
    say("bundleURL", [[[bundle bundleURL] path] hasSuffix:@"/One.bundle"]);
    say("pathForResource:ofType:", [[bundle pathForResource:@"a" ofType:@"txt"] hasSuffix:@"/Contents/Resources/a.txt"]);
    say("pathsForResourcesOfType:inDirectory:", [[bundle pathsForResourcesOfType:@"txt" inDirectory:nil] count] == 1);
    say("URLForResource:withExtension:", [[[bundle URLForResource:@"a" withExtension:@"txt"] path] hasSuffix:@"/a.txt"]);
    say("+pathForResource:ofType:inDirectory:", [[Bundle pathForResource:@"a" ofType:@"txt" inDirectory:in_folder(@"One.bundle/Contents/Resources")] hasSuffix:@"/a.txt"]);

    Files *files = [[Files alloc] init];
    say("currentDirectoryPath", [[files currentDirectoryPath] length] != 0);
    say("contentsOfDirectoryAtPath:", [[files contentsOfDirectoryAtPath:in_folder(@"One.bundle") error:NULL] count] == 1);
    say("attributesOfItemAtPath:", [[[files attributesOfItemAtPath:in_folder(@"One.bundle") error:NULL] fileType] isEqualToString:NSFileTypeDirectory]);

    Workspace *workspace = [[Workspace alloc] init];
    say("fullPathForApplication:", ![workspace fullPathForApplication:@"No program has this name"]);
    say("launchedApplications", [workspace launchedApplications] != nil);
    say("absolutePathForAppBundleWithIdentifier:", ![workspace absolutePathForAppBundleWithIdentifier:@"example.s32.none"]);

    Address *address = [[Address alloc] initWithString:@"file:///usr/lib"];
    say("path", [[address path] isEqualToString:@"/usr/lib"]);
    say("lastPathComponent", [[address lastPathComponent] isEqualToString:@"lib"]);
    say("URLByAppendingPathComponent:", [[[address URLByAppendingPathComponent:@"a"] absoluteString] hasSuffix:@"/usr/lib/a"]);
    say("filePathURL", [[[address filePathURL] absoluteString] hasSuffix:@"/usr/lib"]);
    say("stringByStandardizingPath", [[[[[Text alloc] init] autorelease] stringByStandardizingPath] isEqualToString:@"/"]);

    Panel *panel = [[Panel alloc] initWithFrame:NSMakeRect(0, 0, 100, 100)];
    [panel addSubview:[[[NSView alloc] initWithFrame:NSMakeRect(0, 0, 10, 10)] autorelease]];
    asked = 0;
    NSTrackingRectTag tag = [panel addTrackingRect:NSMakeRect(1, 2, 3, 4) owner:panel userData:NULL assumeInside:NO];
    say("addTrackingRect:", 1);
    [panel removeTrackingRect:tag];
    say("removeTrackingRect:", 1);
    say("subviews", [[panel subviews] count] == 1);

    NSMutableURLRequest *request = [NSMutableURLRequest requestWithURL:[NSURL URLWithString:@"http://example.com/a"]];
    asked = 0;
    say("a category", [[[request URL] absoluteString] isEqualToString:@"http://example.com/a"]);

    IMP system = [NSBundle instanceMethodForSelector:@selector(bundlePath)];
    say("the system's code", [((NSString *(*)(id, SEL))system)(bundle, @selector(bundlePath)) hasSuffix:@"/One.bundle"] && !asked++);

    Changed *changed = [[Changed alloc] initWithPath:bundle_named(@"Two.bundle")];
    say("two classes", [[changed bundlePath] hasSuffix:@"/Two.bundle and more"]);

    method_exchangeImplementations(class_getInstanceMethod([NSBundle class], @selector(executablePath)),
                                   class_getInstanceMethod([NSBundle class], @selector(other_executablePath)));
    NSBundle *plain = [NSBundle bundleWithPath:bundle_named(@"Three.bundle")];
    say("exchanged", [[plain executablePath] hasSuffix:@"/Three.bundle/Contents/MacOS/Program"]);
    say("exchanged, by a subclass", [[bundle executablePath] hasSuffix:@"/One.bundle/Contents/MacOS/Program"] && asked == 2 && asked--);

#ifndef __LP64__
    [Poser poseAsClass:[NSBundle class]];
#define Posed NSBundle
#else
#define Posed Poser
#endif
    NSBundle *posed = [[Posed alloc] initWithPath:bundle_named(@"Four.bundle")];
    say("posing, resourcePath", [[posed resourcePath] hasSuffix:@"/Four.bundle/Contents/Resources"]);
    say("posing, pathForResource:ofType:", [[posed pathForResource:@"a" ofType:@"txt"] hasSuffix:@"/Four.bundle/Contents/Resources/a.txt"]);
    [pool drain];
    return 0;
}
