// framework: Foundation
// A bundle is told by its folders, Contents/MacOS, whatever its extension is (TextMate's plug-ins are named .tmplugin).
#import <Foundation/Foundation.h>
#include <stdio.h>
#include <string.h>

@interface Thing : NSObject
@end
@implementation Thing
@end

int main(int argc, char **argv)
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    if (argc > 1) {
        NSBundle *bundle = [NSBundle bundleForClass:[Thing class]];
        printf("class bundle %s, identifier %s, the main one %d\n", [[[bundle bundlePath] lastPathComponent] UTF8String],
               [[bundle bundleIdentifier] UTF8String], bundle == [NSBundle mainBundle]);
        return 0;
    }
    NSString *folder = [NSTemporaryDirectory() stringByAppendingPathComponent:
        [NSString stringWithFormat:@"s32-bundle-%d", [[NSProcessInfo processInfo] processIdentifier]]];
    NSString *contents = [folder stringByAppendingPathComponent:@"Odd.thing/Contents"];
    NSString *program = [contents stringByAppendingPathComponent:@"MacOS/Odd"];
    NSFileManager *files = [NSFileManager defaultManager];
    [files createDirectoryAtPath:[program stringByDeletingLastPathComponent] withIntermediateDirectories:YES attributes:nil error:NULL];
    [files copyItemAtPath:[NSString stringWithUTF8String:argv[0]] toPath:program error:NULL];
    [[NSDictionary dictionaryWithObjectsAndKeys:@"com.example.s32.odd", @"CFBundleIdentifier", @"Odd", @"CFBundleExecutable", nil]
        writeToFile:[contents stringByAppendingPathComponent:@"Info.plist"] atomically:YES];
    NSTask *task = [[[NSTask alloc] init] autorelease];
    [task setLaunchPath:program];
    [task setArguments:[NSArray arrayWithObject:@"inside"]];
    [task launch];
    [task waitUntilExit];
    printf("status %d\n", [task terminationStatus]);
    [files removeItemAtPath:folder error:NULL];
    [pool release];
    return 0;
}
