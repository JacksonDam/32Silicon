#import <Foundation/Foundation.h>

@interface S32Quiet : NSObject
@end

@implementation S32Quiet
@end

/* The first that runs: nothing has asked for a bundle yet */
__attribute__((constructor)) static void first(void)
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    int core = 0, frameworks = 0;
    for (id b in (NSArray *)CFBundleGetAllBundles())
        core += [(NSString *)CFBundleGetIdentifier((CFBundleRef)b) isEqualToString:@"com.example.s32.S32Quiet"];
    for (NSBundle *b in [NSBundle allFrameworks]) frameworks += [[b bundleIdentifier] isEqualToString:@"com.example.s32.S32Words"];
    printf("among CoreFoundation's bundles %d, among the frameworks %d\n", core, frameworks);
    [pool release];
}
