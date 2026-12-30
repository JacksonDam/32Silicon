// framework: AppKit
// target: 10.13
// constants of 10.7 and later, bound at the start or looked up; CFNetwork's are strings in a section with another name
#import <Foundation/Foundation.h>
#include <CoreMedia/CoreMedia.h>
#include <dlfcn.h>
#include <stdio.h>

extern const CGFloat NSFontWeightUltraLight, NSFontWeightRegular, NSFontWeightBold, NSFontWeightBlack;

static void *find(const char *framework, const char *name)
{
    char path[256];
    snprintf(path, sizeof(path), "/System/Library/Frameworks/%s.framework/%s", framework, framework);
    void *library = dlopen(path, RTLD_LAZY);
    void *symbol = library ? dlsym(library, name) : NULL;
    if (!symbol) printf("no %s\n", name);
    return symbol;
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    printf("%s %s\n", [(NSString *)kCFStreamNetworkServiceTypeVideo UTF8String], [(NSString *)kCFHTTPVersion2_0 UTF8String]);
    static const char *const strings[] = {"kCFStreamNetworkServiceTypeVoIP", "kCFStreamPropertyConnectionIsCellular", "kCFHTTPAuthenticationSchemeKerberos"};
    for (int k = 0; k < 3; ++k) {
        NSString *const *text = find("CoreServices", strings[k]);
        if (text) printf("%s\n", [*text UTF8String]);
    }
    printf("weights %.2f %.2f %.2f %.2f\n", NSFontWeightUltraLight, NSFontWeightRegular, NSFontWeightBold, NSFontWeightBlack);
    const CGFloat *weight = find("AppKit", "NSFontWeightLight");
    if (weight) printf("light %.2f, again the same %d\n", *weight, weight == find("AppKit", "NSFontWeightLight"));
    printf("insets %g %g %g %g\n", NSEdgeInsetsZero.top, NSEdgeInsetsZero.left, NSEdgeInsetsZero.bottom, NSEdgeInsetsZero.right);
    printf("priority %.2f %.2f %.2f, size %lld\n", NSURLSessionTaskPriorityLow, NSURLSessionTaskPriorityDefault, NSURLSessionTaskPriorityHigh, NSURLSessionTransferSizeUnknown);
    const double *nowhere = find("CoreLocation", "kCLLocationCoordinate2DInvalid"), *start = find("AVFoundation", "AVCoreAnimationBeginTimeAtZero");
    if (nowhere && start) printf("coordinate %g %g, begin %g\n", nowhere[0], nowhere[1], *start);
    const CMSampleTimingInfo *timing = find("CoreMedia", "kCMTimingInfoInvalid");
    const CMTimeMapping *mapping = find("CoreMedia", "kCMTimeMappingInvalid");
    if (timing) printf("timing %d %d %d, %d bytes\n", timing->duration.flags, timing->presentationTimeStamp.timescale, timing->decodeTimeStamp.flags, (int)sizeof(*timing));
    if (mapping) printf("mapping %d %d, %d bytes\n", mapping->source.start.flags, mapping->target.duration.flags, (int)sizeof(*mapping));
    const float *matrix = find("GLKit", "GLKMatrix4Identity"), *turn = find("GLKit", "GLKQuaternionIdentity");
    if (matrix && turn) printf("matrix %g %g %g %g, quaternion %g %g\n", matrix[0], matrix[1], matrix[5], matrix[15], turn[0], turn[3]);
    const CGFloat *scene = find("SceneKit", "SCNMatrix4Identity");
    const double *timeout = find("GameKit", "GKTurnTimeoutDefault");
    if (scene && timeout) printf("scene %g %g %g, timeout %g\n", scene[0], scene[1], scene[15], *timeout);
    [pool release];
    return 0;
}
