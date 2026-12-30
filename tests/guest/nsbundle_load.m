// NSBundle loads a program's plug-ins, finds their classes and tells of them, and unloads what has no classes
#import <Foundation/Foundation.h>
#include <mach-o/loader.h>
#include <stdio.h>
#include <stdlib.h>

@interface NSObject (PlugMethods)
- (int)answer;
- (int)plugged;
@end

@interface Watcher : NSObject
@end
@implementation Watcher
- (void)loaded:(NSNotification *)note
{
    NSArray *classes = [[[note userInfo] objectForKey:@"NSLoadedClasses"] sortedArrayUsingSelector:@selector(compare:)];
    printf("  loaded %s with classes %s\n", [[[[note object] bundlePath] lastPathComponent] UTF8String],
           [[classes componentsJoinedByString:@" "] UTF8String]);
}
@end

static NSString *root;

static NSBundle *make(NSString *name, NSString *from, NSString *principal)
{
    NSFileManager *files = [NSFileManager defaultManager];
    NSString *contents = [root stringByAppendingFormat:@"/%@.bundle/Contents", name];
    NSString *folder = [contents stringByAppendingPathComponent:@"MacOS"];
    [files createDirectoryAtPath:folder withIntermediateDirectories:YES attributes:nil error:NULL];
    if (from) {
        NSString *path = [[files currentDirectoryPath] stringByAppendingFormat:@"/plug_objc/%@.dylib", from];
        NSMutableData *data = [NSMutableData dataWithContentsOfFile:path];
        if (!data) exit(1);
        ((struct mach_header *)[data mutableBytes])->filetype = MH_BUNDLE;
        [data writeToFile:[folder stringByAppendingPathComponent:name] atomically:NO];
        [files setAttributes:[NSDictionary dictionaryWithObject:[NSNumber numberWithInt:0755] forKey:NSFilePosixPermissions]
                ofItemAtPath:[folder stringByAppendingPathComponent:name] error:NULL];
    }
    NSMutableDictionary *info = [NSMutableDictionary dictionary];
    [info setObject:name forKey:@"CFBundleExecutable"];
    [info setObject:@"BNDL" forKey:@"CFBundlePackageType"];
    [info setObject:[@"org.s32.test." stringByAppendingString:name] forKey:@"CFBundleIdentifier"];
    if (principal) [info setObject:principal forKey:@"NSPrincipalClass"];
    [info writeToFile:[contents stringByAppendingPathComponent:@"Info.plist"] atomically:NO];
    return [NSBundle bundleWithPath:[root stringByAppendingFormat:@"/%@.bundle", name]];
}

static const char *named(Class class) { return class ? [NSStringFromClass(class) UTF8String] : "none"; }

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    char folder[] = "/tmp/s32-nsbundle-XXXXXX";
    setvbuf(stdout, NULL, _IONBF, 0);
    root = [NSString stringWithUTF8String:mkdtemp(folder)];
    [[NSNotificationCenter defaultCenter] addObserver:[[Watcher alloc] init] selector:@selector(loaded:) name:NSBundleDidLoadNotification object:nil];

    printf("main bundle loaded %d load %d\n", [[NSBundle mainBundle] isLoaded], [[NSBundle mainBundle] load]);

    NSBundle *plug = make(@"Plug", @"first", @"PlugSecond");
    printf("loaded %d\n", [plug isLoaded]);
    printf("class %s\n", named([plug classNamed:@"PlugSecond"]));
    printf("loaded %d again %d principal %s\n", [plug isLoaded], [plug load], named([plug principalClass]));
    printf("answer %d plugged %d\n", [[[[plug principalClass] alloc] init] answer], [(id)@"abc" plugged]);
    printf("its bundle %s\n", [[[[NSBundle bundleForClass:[plug principalClass]] bundlePath] lastPathComponent] UTF8String]);
    printf("another library's class %s\n", named([plug classNamed:@"NSString"]));

    NSBundle *wrong = make(@"Wrong", @"second", @"NoSuchClass");
    printf("principal %s\n", named([wrong principalClass]));

    NSBundle *plain = make(@"Plain", @"plain", nil);
    for (int round = 0; round < 3; ++round) {
        NSError *error = nil;
        printf("preflight %d", [plain preflightAndReturnError:&error]);
        printf(" loaded %d\n", [plain isLoaded]);
        printf("load %d\n", [plain loadAndReturnError:&error]);
        printf("loaded %d error %d\n", [plain isLoaded], error != nil);
        CFBundleRef same = CFBundleCreate(NULL, (CFURLRef)[NSURL fileURLWithPath:[plain bundlePath]]);
        printf("CFBundle loaded %d\n", CFBundleIsExecutableLoaded(same));
        CFRelease(same);
        printf("loaded %d\n", [plain isLoaded]);
        printf("unload %d\n", [plain unload]);
        printf("loaded %d\n", [plain isLoaded]);
    }

    NSBundle *none = make(@"None", nil, nil);
    NSError *error = nil;
    printf("without a program: load %d", [none loadAndReturnError:&error]);
    printf(" error %s %d\n", [[error domain] UTF8String], (int)[error code]);
    printf("preflight %d loaded %d\n", [none preflightAndReturnError:NULL], [none isLoaded]);

    NSBundle *needs = make(@"Needs", @"../plug_unload/top", nil);
    NSData *base = [NSData dataWithContentsOfFile:@"plug_unload/base.dylib"];
    [[base subdataWithRange:NSMakeRange(0, 600)] writeToFile:[[needs bundlePath] stringByAppendingPathComponent:@"Contents/MacOS/base.dylib"] atomically:NO];
    for (int round = 0; round < 2; ++round) {
        error = nil;
        printf("a damaged library: load %d", [needs loadAndReturnError:&error]);
        printf(" error %s %d loaded %d\n", [[error domain] UTF8String], (int)[error code], [needs isLoaded]);
    }
    [[NSFileManager defaultManager] removeItemAtPath:root error:NULL];
    [pool drain];
    return 0;
}
