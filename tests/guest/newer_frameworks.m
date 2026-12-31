// sdk: 10.6
// framework: Cocoa
// Single functions that AppKit, Core Text, Security, IOKit and others gained from Mac OS X 10.7 to 10.13.
#import <ApplicationServices/ApplicationServices.h>
#import <Cocoa/Cocoa.h>
#import <IOKit/ps/IOPowerSources.h>
#import <IOSurface/IOSurface.h>
#import <Security/Security.h>
#include "security_cert.h"

#if __LP64__
#import <AVFoundation/AVFoundation.h>
#import <CoreLocation/CoreLocation.h>
#import <MediaAccessibility/MediaAccessibility.h>
#include <xpc/xpc.h>
#else
#define NSDictionaryOfVariableBindings(...) _NSDictionaryOfVariableBindings(@"" #__VA_ARGS__, __VA_ARGS__, nil)
NSDictionary *_NSDictionaryOfVariableBindings(NSString *names, id first, ...);
typedef struct { CGFloat top, left, bottom, right; } NSEdgeInsets;
static NSEdgeInsets NSEdgeInsetsMake(CGFloat top, CGFloat left, CGFloat bottom, CGFloat right) { return (NSEdgeInsets){top, left, bottom, right}; }
BOOL NSEdgeInsetsEqual(NSEdgeInsets a, NSEdgeInsets b);
enum { NSAlignAllEdgesInward = 15ull, NSAlignAllEdgesNearest = 15ull << 16 };
NSRect NSIntegralRectWithOptions(NSRect r, unsigned long long options);
NSRect NSAccessibilityFrameInView(NSView *view, NSRect frame);
NSPoint NSAccessibilityPointInView(NSView *view, NSPoint point);
void NSAccessibilityPostNotificationWithUserInfo(id element, NSString *notification, NSDictionary *info);
extern NSString *const NSAccessibilityLayoutChangedNotification, *const NSAccessibilityUIElementsKey;
@interface NSLayoutConstraint : NSObject
+ (NSArray *)constraintsWithVisualFormat:(NSString *)format options:(NSUInteger)options metrics:(NSDictionary *)metrics views:(NSDictionary *)views;
- (CGFloat)constant;
@end
@interface NSDictionary (Newer)
- (id)objectForKeyedSubscript:(id)key;
@end
@interface NSArray (Newer)
- (id)objectAtIndexedSubscript:(NSUInteger)index;
@end
CGRect AVMakeRectWithAspectRatioInsideRect(CGSize ratio, CGRect inside);
void CTRunGetBaseAdvancesAndOrigins(CTRunRef run, CFRange range, CGSize *advances, CGPoint *origins);
typedef CFTypeRef CTRubyAnnotationRef;
enum { kCTRubyAlignmentCenter = 2, kCTRubyOverhangNone = 3, kCTRubyPositionBefore = 0, kCTRubyPositionAfter, kCTRubyPositionInterCharacter, kCTRubyPositionInline, kCTRubyPositionCount };
CTRubyAnnotationRef CTRubyAnnotationCreate(uint8_t alignment, uint8_t overhang, CGFloat factor, CFStringRef *texts);
uint8_t CTRubyAnnotationGetAlignment(CTRubyAnnotationRef annotation);
uint8_t CTRubyAnnotationGetOverhang(CTRubyAnnotationRef annotation);
CGFloat CTRubyAnnotationGetSizeFactor(CTRubyAnnotationRef annotation);
CFStringRef CTRubyAnnotationGetTextForPosition(CTRubyAnnotationRef annotation, uint8_t position);
OSStatus AECompareDesc(const AEDesc *one, const AEDesc *two, Boolean *same);
typedef struct {
    uint32_t version, flags;
    CFTypeRef passphrase;
    CFStringRef alertTitle, alertPrompt;
    SecAccessRef accessRef;
    CFArrayRef keyUsage, keyAttributes;
} SecItemImportExportKeyParameters;
OSStatus SecItemImport(CFDataRef data, CFStringRef name, SecExternalFormat *format, SecExternalItemType *type, SecItemImportExportFlags flags,
                       const SecItemImportExportKeyParameters *parameters, SecKeychainRef keychain, CFArrayRef *items);
OSStatus SecItemExport(CFTypeRef item, SecExternalFormat format, SecItemImportExportFlags flags, const SecItemImportExportKeyParameters *parameters, CFDataRef *data);
enum { kCMSAttrNone = 0 };
OSStatus CMSEncodeContent(CFTypeRef signers, CFTypeRef recipients, CFTypeRef type, Boolean detached, uint32_t attributes, const void *content, size_t size, CFDataRef *out);
CFRunLoopSourceRef IOPSCreateLimitedPowerNotification(IOPowerSourceCallbackType callback, void *context);
typedef void *xpc_object_t;
xpc_object_t IOSurfaceCreateXPCObject(IOSurfaceRef surface);
IOSurfaceRef IOSurfaceLookupFromXPCObject(xpc_object_t object);
void xpc_release(xpc_object_t object);
typedef struct { double latitude, longitude; } CLLocationCoordinate2D;
CLLocationCoordinate2D CLLocationCoordinate2DMake(double latitude, double longitude);
BOOL CLLocationCoordinate2DIsValid(CLLocationCoordinate2D place);
typedef CFIndex MACaptionAppearanceDomain, MACaptionAppearanceBehavior;
enum { kMACaptionAppearanceDomainDefault = 0, kMACaptionAppearanceBehaviorUseValue = 0, kMACaptionAppearanceBehaviorUseContentIfAvailable = 1,
       kMACaptionAppearanceFontStyleDefault = 0, kMACaptionAppearanceDisplayTypeAlwaysOn = 2, kMACaptionAppearanceTextEdgeStyleDropShadow = 5 };
CGFloat MACaptionAppearanceGetForegroundOpacity(CFIndex domain, CFIndex *behavior), MACaptionAppearanceGetBackgroundOpacity(CFIndex domain, CFIndex *behavior),
    MACaptionAppearanceGetWindowOpacity(CFIndex domain, CFIndex *behavior), MACaptionAppearanceGetRelativeCharacterSize(CFIndex domain, CFIndex *behavior),
    MACaptionAppearanceGetWindowRoundedCornerRadius(CFIndex domain, CFIndex *behavior);
CGColorRef MACaptionAppearanceCopyForegroundColor(CFIndex domain, CFIndex *behavior), MACaptionAppearanceCopyBackgroundColor(CFIndex domain, CFIndex *behavior),
    MACaptionAppearanceCopyWindowColor(CFIndex domain, CFIndex *behavior);
CTFontDescriptorRef MACaptionAppearanceCopyFontDescriptorForStyle(CFIndex domain, CFIndex *behavior, CFIndex style);
CFArrayRef MACaptionAppearanceCopySelectedLanguages(CFIndex domain), MACaptionAppearanceCopyPreferredCaptioningMediaCharacteristics(CFIndex domain),
    MAAudibleMediaCopyPreferredCharacteristics(void);
CFIndex MACaptionAppearanceGetDisplayType(CFIndex domain), MACaptionAppearanceGetTextEdgeStyle(CFIndex domain, CFIndex *behavior);
extern CFStringRef const kMACaptionAppearanceSettingsChangedNotification;
#endif

static void appkit(void)
{
    NSView *view = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 30, 20)];
    NSString *label = @"a label";
    NSNumber *number = @7;
    NSDictionary *bound = NSDictionaryOfVariableBindings(view, label, number);
    printf("bindings %d %d %s %d\n", (int)[bound count], bound[@"view"] == view, [bound[@"label"] UTF8String], [bound[@"number"] intValue]);
    printf("one %d\n", NSDictionaryOfVariableBindings(label)[@"label"] == label);
    NSString *none = nil;
    @try {
        printf("%d\n", (int)[NSDictionaryOfVariableBindings(label, none) count]);
    } @catch (NSException *e) {
        printf("nil raises %s\n", [[e name] UTF8String]);
    }

    NSView *inner = [[NSView alloc] initWithFrame:NSMakeRect(1, 1, 5, 5)];
    [view addSubview:inner];
    NSArray *rules = [NSLayoutConstraint constraintsWithVisualFormat:@"H:|-3-[inner(12)]" options:0 metrics:nil views:NSDictionaryOfVariableBindings(inner)];
    printf("rules %d %g\n", (int)[rules count], [(NSLayoutConstraint *)rules[0] constant] + [(NSLayoutConstraint *)rules[1] constant]);

    printf("insets %d %d\n", NSEdgeInsetsEqual(NSEdgeInsetsMake(1, 2, 3, 4), NSEdgeInsetsMake(1, 2, 3, 4)), NSEdgeInsetsEqual(NSEdgeInsetsMake(1, 2, 3, 4), NSEdgeInsetsMake(1, 2, 3, 5)));
    NSRect r = NSIntegralRectWithOptions(NSMakeRect(1.2, 2.7, 10.5, 3.1), NSAlignAllEdgesInward);
    printf("inward %g %g %g %g", r.origin.x, r.origin.y, r.size.width, r.size.height);
    r = NSIntegralRectWithOptions(NSMakeRect(1.2, 2.7, 10.5, 3.1), NSAlignAllEdgesNearest);
    printf(", nearest %g %g %g %g\n", r.origin.x, r.origin.y, r.size.width, r.size.height);
    r = NSAccessibilityFrameInView(view, NSMakeRect(1, 2, 3, 4));
    NSPoint p = NSAccessibilityPointInView(view, NSMakePoint(5, 6));
    printf("accessibility %g %g, %g %g\n", r.size.width, r.size.height, p.x, p.y);
    NSAccessibilityPostNotificationWithUserInfo(view, NSAccessibilityLayoutChangedNotification, @{NSAccessibilityUIElementsKey: @[inner]});
    [inner release];
    [view release];

    CGRect fitted = AVMakeRectWithAspectRatioInsideRect(CGSizeMake(16, 9), CGRectMake(10, 20, 160, 200));
    printf("fitted %g %g %g %g\n", fitted.origin.x, fitted.origin.y, fitted.size.width, fitted.size.height);
}

static void text(void)
{
    NSFont *font = [NSFont fontWithName:@"Helvetica" size:20];
    NSAttributedString *words = [[[NSAttributedString alloc] initWithString:@"Hi there" attributes:@{NSFontAttributeName: font}] autorelease];
    CTLineRef line = CTLineCreateWithAttributedString((CFAttributedStringRef)words);
    CTRunRef run = CFArrayGetValueAtIndex(CTLineGetGlyphRuns(line), 0);
    const CFIndex n = CTRunGetGlyphCount(run);
    CGSize advances[16], plain[16];
    CGPoint origins[16];
    CTRunGetBaseAdvancesAndOrigins(run, CFRangeMake(0, 0), advances, origins);
    CTRunGetAdvances(run, CFRangeMake(0, 0), plain);
    int same = 0, zero = 0;
    for (CFIndex k = 0; k < n; ++k) {
        same += fabs(advances[k].width - plain[k].width) < 0.001;
        zero += origins[k].x == 0 && origins[k].y == 0;
    }
    printf("run %d %d %d %.2f\n", (int)n, same, zero, advances[0].width);
    CTRunGetBaseAdvancesAndOrigins(run, CFRangeMake(1, 1), advances, NULL);
    printf("second %d\n", fabs(advances[0].width - plain[1].width) < 0.001);
    CFRelease(line);

    CFStringRef ruby[kCTRubyPositionCount] = {CFSTR("over"), NULL, CFSTR("inside"), NULL};
    CTRubyAnnotationRef notes = CTRubyAnnotationCreate(kCTRubyAlignmentCenter, kCTRubyOverhangNone, 0.4, ruby);
    printf("ruby %d %d %.2f %s %d\n", CTRubyAnnotationGetAlignment(notes), CTRubyAnnotationGetOverhang(notes), CTRubyAnnotationGetSizeFactor(notes),
           [(NSString *)CTRubyAnnotationGetTextForPosition(notes, kCTRubyPositionBefore) UTF8String], CTRubyAnnotationGetTextForPosition(notes, kCTRubyPositionAfter) == NULL);
    CFRelease(notes);
}

static void events(void)
{
    AEDesc one = {typeNull, NULL}, two = {typeNull, NULL}, list = {typeNull, NULL}, other = {typeNull, NULL};
    Boolean same = 9;
    AECreateDesc(typeChar, "abc", 3, &one);
    AECreateDesc(typeChar, "abc", 3, &two);
    printf("events %d", (int)AECompareDesc(&one, &two, &same));
    printf(" %d", same);
    AEDisposeDesc(&two);
    AECreateDesc(typeChar, "abd", 3, &two);
    AECompareDesc(&one, &two, &same);
    printf(" %d", same);
    AECreateList(NULL, 0, false, &list);
    AECreateList(NULL, 0, false, &other);
    AEPutDesc(&list, 0, &one);
    AEPutDesc(&other, 0, &one);
    AECompareDesc(&list, &other, &same);
    printf(", lists %d", same);
    AEPutDesc(&other, 0, &two);
    AECompareDesc(&list, &other, &same);
    printf(" %d\n", same);
    AEDisposeDesc(&one);
    AEDisposeDesc(&two);
    AEDisposeDesc(&list);
    AEDisposeDesc(&other);
}

static void security(void)
{
    NSData *der = [NSData dataWithBytes:test_cert length:sizeof(test_cert)], *out = nil;
    SecExternalFormat format = kSecFormatUnknown;
    SecExternalItemType type = kSecItemTypeUnknown;
    CFArrayRef items = NULL;
    OSStatus s = SecItemImport((CFDataRef)der, NULL, &format, &type, 0, NULL, NULL, &items);
    printf("import %d %d certificate %d, items %d\n", (int)s, (int)format, type == kSecItemTypeCertificate, items ? (int)CFArrayGetCount(items) : -1);
    if (!items) return;
    SecCertificateRef found = (SecCertificateRef)CFArrayGetValueAtIndex(items, 0);
    CFStringRef name = SecCertificateCopySubjectSummary(found);
    printf("%s\n", [(NSString *)name UTF8String]);
    SecItemImportExportKeyParameters parameters = {SEC_KEY_IMPORT_EXPORT_PARAMS_VERSION, 0};
    s = SecItemExport(found, kSecFormatPEMSequence, kSecItemPemArmour, &parameters, (CFDataRef *)&out);
    printf("export %d %d\n", (int)s, [[[[NSString alloc] initWithData:out encoding:NSASCIIStringEncoding] autorelease] hasPrefix:@"-----BEGIN CERTIFICATE-----"]);
    CFDataRef sealed = NULL;
    s = CMSEncodeContent(NULL, found, NULL, FALSE, kCMSAttrNone, "secret", 6, &sealed);
    printf("sealed %d %d\n", (int)s, sealed && CFDataGetLength(sealed) > 100);
    if (sealed) CFRelease(sealed);
    CFRelease(name);
    CFRelease(items);
}

static void power_changed(void *context) { (void)context; }

static void devices(void)
{
    CFRunLoopSourceRef source = IOPSCreateLimitedPowerNotification(power_changed, NULL);
    printf("power %d\n", !source || CFGetTypeID(source) == CFRunLoopSourceGetTypeID());
    if (source) CFRelease(source);
    IOSurfaceRef surface = IOSurfaceCreate((CFDictionaryRef)@{(id)kIOSurfaceWidth: @8, (id)kIOSurfaceHeight: @4, (id)kIOSurfaceBytesPerElement: @4});
    xpc_object_t sent = IOSurfaceCreateXPCObject(surface);
    IOSurfaceRef got = IOSurfaceLookupFromXPCObject(sent);
    printf("surface %d %d\n", got != NULL, got && IOSurfaceGetID(got) == IOSurfaceGetID(surface));
    if (got) CFRelease(got);
    xpc_release(sent);
    CFRelease(surface);
    CLLocationCoordinate2D place = CLLocationCoordinate2DMake(48.5, 11.25);
    printf("place %g %g %d %d\n", place.latitude, place.longitude, CLLocationCoordinate2DIsValid(place), CLLocationCoordinate2DIsValid(CLLocationCoordinate2DMake(91, 0)));
}

static void captions(void)
{
    const MACaptionAppearanceDomain domain = kMACaptionAppearanceDomainDefault;
    MACaptionAppearanceBehavior behavior = 77;
    const CGFloat opacity = MACaptionAppearanceGetForegroundOpacity(domain, &behavior);
    printf("captions %d %d", opacity >= 0 && opacity <= 1, behavior == kMACaptionAppearanceBehaviorUseValue || behavior == kMACaptionAppearanceBehaviorUseContentIfAvailable);
    const CGFloat others[] = {MACaptionAppearanceGetBackgroundOpacity(domain, NULL), MACaptionAppearanceGetWindowOpacity(domain, NULL)};
    printf(" %d %d", others[0] >= 0 && others[0] <= 1, others[1] >= 0 && others[1] <= 1);
    printf(" %d %d\n", MACaptionAppearanceGetRelativeCharacterSize(domain, NULL) > 0, MACaptionAppearanceGetWindowRoundedCornerRadius(domain, NULL) >= 0);
    const CGColorRef colors[] = {MACaptionAppearanceCopyForegroundColor(domain, &behavior), MACaptionAppearanceCopyBackgroundColor(domain, NULL), MACaptionAppearanceCopyWindowColor(domain, NULL)};
    for (int k = 0; k < 3; ++k) {
        printf("%d ", CFGetTypeID(colors[k]) == CGColorGetTypeID());
        CFRelease(colors[k]);
    }
    CTFontDescriptorRef font = MACaptionAppearanceCopyFontDescriptorForStyle(domain, &behavior, kMACaptionAppearanceFontStyleDefault);
    CFArrayRef languages = MACaptionAppearanceCopySelectedLanguages(domain), features = MACaptionAppearanceCopyPreferredCaptioningMediaCharacteristics(domain);
    CFArrayRef audible = MAAudibleMediaCopyPreferredCharacteristics();
    printf("%d %d %d %d\n", CFGetTypeID(font) == CTFontDescriptorGetTypeID(), CFGetTypeID(languages) == CFArrayGetTypeID(), CFGetTypeID(features) == CFArrayGetTypeID(),
           !audible || CFGetTypeID(audible) == CFArrayGetTypeID());
    printf("%d %d %d\n", MACaptionAppearanceGetDisplayType(domain) <= kMACaptionAppearanceDisplayTypeAlwaysOn, MACaptionAppearanceGetTextEdgeStyle(domain, NULL) <= kMACaptionAppearanceTextEdgeStyleDropShadow,
           [(NSString *)kMACaptionAppearanceSettingsChangedNotification length] > 0);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    @autoreleasepool {
        appkit();
        text();
        events();
        security();
        devices();
        captions();
    }
    return 0;
}
