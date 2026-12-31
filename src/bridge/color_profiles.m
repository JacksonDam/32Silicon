/* Colour spaces of AppKit and profiles of the Color Manager: up to 10.6 the two methods take and give a CMProfileRef */
#include "colorsync.h"
#include "objc_internal.h"
#import <AppKit/AppKit.h>
#include <objc/runtime.h>

@interface S32GivenProfile : NSObject {
@public
    uint32_t guest;
}
@end
@implementation S32GivenProfile
- (void)dealloc
{
    cs_profile_close(guest);
    [super dealloc];
}
@end

@implementation NSColorSpace (S32Profile)
- (id)s32_guestInitWithColorSyncProfile:(uint32_t)guest
{
    struct cs_profile *p = cs_profile_of(guest);
    CFTypeRef other = p || !guest ? NULL : s32_cf_from_guest(guest);
    if (other && CFGetTypeID(other) == ColorSyncProfileGetTypeID()) return [self initWithColorSyncProfile:(void *)other];
    CFDataRef data = p ? cs_profile_copy_data(p) : NULL;
    NSColorSpace *space = nil;
    if (data) {
        space = [self initWithICCProfileData:(NSData *)data];
        CFRelease(data);
    } else {
        [self release];
    }
    return space;
}

/* the colour space keeps it */
- (uint32_t)s32_guestColorSyncProfile
{
    static char key;
    @synchronized(self) {
        S32GivenProfile *given = objc_getAssociatedObject(self, &key);
        if (given) return given->guest;
        NSData *data = [self ICCProfileData];
        uint32_t guest = 0;
        if (![data length] || cs_open_bytes([data bytes], (uint32_t)[data length], &guest)) return 0;
        given = [[S32GivenProfile alloc] init];
        given->guest = guest;
        objc_setAssociatedObject(self, &key, given, OBJC_ASSOCIATION_RETAIN);
        [given release];
        return guest;
    }
}
@end
