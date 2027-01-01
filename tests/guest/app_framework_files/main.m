#import <Foundation/Foundation.h>

@interface S32Words : NSObject
+ (void)look;
@end

static int listed(NSArray *bundles, NSString *name)
{
    int n = 0;
    for (NSBundle *b in bundles) n += [[[b bundlePath] lastPathComponent] isEqualToString:name];
    return n;
}

int main(void)
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    printf("among the frameworks %d %d, among the bundles %d\n", listed([NSBundle allFrameworks], @"S32Quiet.framework"),
           listed([NSBundle allFrameworks], @"S32Words.framework"), listed([NSBundle allBundles], @"S32Words.framework"));
    printf("the main bundle among the bundles %d\n", [[NSBundle allBundles] containsObject:[NSBundle mainBundle]]);
    printf("Foundation by identifier %d\n", [[[NSBundle bundleWithIdentifier:@"com.apple.Foundation"] bundlePath] hasSuffix:@"Foundation.framework"]);
    printf("the main bundle by identifier %d\n", [NSBundle bundleWithIdentifier:@"com.example.s32.app_framework_files"] == [NSBundle mainBundle]);
    printf("nobody's %d\n", [NSBundle bundleWithIdentifier:@"com.example.s32.nobody"] == nil);
    [S32Words look];
    [pool release];
    return 0;
}
