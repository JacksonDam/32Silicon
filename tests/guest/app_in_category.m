#import <Foundation/Foundation.h>
#if !__OBJC2__
@class NSExtensionContext;
@interface NSItemProvider : NSObject
@end
#endif
#import <AppKit/AppKit.h>
#include <stdio.h>
/* AppKit asks methods that a program replaced while it makes the application, and they send messages themselves. */

static int asked;

@implementation NSBundle (Replaced)
- (NSString *)bundleIdentifier
{
    ++asked;
    return [[self infoDictionary] objectForKey:@"CFBundleIdentifier"];
}
@end

@implementation NSUserDefaults (Replaced)
- (NSString *)stringForKey:(NSString *)key
{
    ++asked;
    id value = [self objectForKey:key];
    return [value isKindOfClass:[NSString class]] ? value : nil;
}
@end

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    id app = [NSApplication sharedApplication];
    printf("application %d, the same %d\n", app != nil, app == NSApp);
    NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 80, 60) styleMask:NSTitledWindowMask backing:NSBackingStoreBuffered defer:YES];
    printf("window %d, identifier %d\n", window != nil, [[NSBundle mainBundle] bundleIdentifier] == nil);
    printf("asked %d\n", asked > 0);
    [window release];
    [pool drain];
    return 0;
}
