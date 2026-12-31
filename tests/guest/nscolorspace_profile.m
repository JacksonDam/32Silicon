// sdk: 10.6
// framework: ApplicationServices
#import <AppKit/AppKit.h>
#include <stdio.h>

/* up to 10.6 a colour space is made of, and gives, a profile of the Color Manager */
int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    NSData *data = [[NSColorSpace genericRGBColorSpace] ICCProfileData];
    CMProfileLocation where;
    memset(&where, 0, sizeof(where));
    where.locType = cmBufferBasedProfile;
    where.u.bufferLoc.buffer = (void *)[data bytes];
    where.u.bufferLoc.size = (UInt32)[data length];
    CMProfileRef profile = NULL;
    printf("open %d %s\n", (int)CMOpenProfile(&profile, &where), profile ? "yes" : "no");
    NSColorSpace *space = [[NSColorSpace alloc] initWithColorSyncProfile:profile];
    printf("space %s, %d components, model %d, %s\n", space ? "yes" : "no", (int)[space numberOfColorComponents], (int)[space colorSpaceModel],
           [[space localizedName] UTF8String]);
    float parts[4] = {0.25f, 0.5f, 0.75f, 1};
    CGFloat out[4] = {0};
    NSColor *colour = [[NSColor colorWithColorSpace:space components:(CGFloat *)parts count:4] colorUsingColorSpaceName:NSCalibratedRGBColorSpace];
    [colour getComponents:out];
    printf("colour %.2f %.2f %.2f %.2f\n", out[0], out[1], out[2], out[3]);
    CMAppleProfileHeader header;
    CMProfileRef given = [[NSColorSpace genericGrayColorSpace] colorSyncProfile];
    int error = (int)CMGetProfileHeader(given, &header);
    printf("given %s, header %d, space %.4s\n", given ? "yes" : "no", error, (char *)&(UInt32){CFSwapInt32HostToBig(header.cm2.dataColorSpace)});
    [space release];
    [pool release];
    return 0;
}
