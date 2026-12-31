/* What a window shows while screen updates are off. MacWindows.h, DisableScreenUpdates: the window server turns them on again
   by itself when a program leaves them off for about a second. A window from an archive keeps its picture in a headless run
   with S32_NIB_APPKIT, so its view can be asked for it. */
#import <Foundation/Foundation.h>
#if !__OBJC2__
@class NSExtensionContext;
@interface NSItemProvider : NSObject
@end
#endif
#import <AppKit/AppKit.h>
#include <stdio.h>
#include <string.h>

typedef void *Ref;
extern int CreateNibReferenceWithCFBundle(CFBundleRef bundle, CFStringRef name, Ref *nib);
extern int CreateWindowFromNib(Ref nib, CFStringRef name, Ref *window);
extern void ShowWindow(Ref window);
extern Ref GetWindowPort(Ref window);
extern void SetPort(Ref port);
extern void RGBForeColor(const unsigned short color[3]);
extern void PaintRect(const short rect[4]);
extern void QDFlushPortBuffer(Ref port, Ref region);
extern int DisableScreenUpdates(void);
extern int EnableScreenUpdates(void);
extern int RunCurrentEventLoop(double seconds);
@interface NSWindow (Carbon)
- (id)initWithWindowRef:(void *)window;
@end

static const char *xml =
    "<?xml version=\"1.0\" standalone=\"yes\"?>\n<object class=\"NSIBObjectData\">"
    "<object name=\"rootObject\" class=\"NSCustomObject\" id=\"1\"/><array count=\"2\" name=\"allObjects\">"
    "<object class=\"IBCarbonRootControl\" id=\"20\"><string name=\"bounds\">0 0 200 200</string></object>"
    "<object class=\"IBCarbonWindow\" id=\"30\"><string name=\"windowRect\">100 100 300 300</string>"
    "<reference name=\"rootControl\" idRef=\"20\"/></object></array>"
    "<dictionary count=\"1\" name=\"nameTable\"><string>Main</string><reference idRef=\"30\"/></dictionary></object>\n";

static Ref port;
static NSView *view;

static CFBundleRef make_bundle(void)
{
    NSString *dir = [NSTemporaryDirectory() stringByAppendingPathComponent:@"s32-updates.bundle"];
    NSString *nib = [dir stringByAppendingPathComponent:@"Contents/Resources/Test.nib"];
    [[NSFileManager defaultManager] createDirectoryAtPath:nib withIntermediateDirectories:YES attributes:nil error:NULL];
    [[NSData dataWithBytes:xml length:strlen(xml)] writeToFile:[nib stringByAppendingPathComponent:@"objects.xib"] atomically:YES];
    return CFBundleCreate(NULL, (CFURLRef)[NSURL fileURLWithPath:dir]);
}

static void paint(const char *what, unsigned short red, unsigned short green, unsigned short blue)
{
    const unsigned short color[3] = {red, green, blue};
    const short all[4] = {0, 0, 200, 200};
    SetPort(port);
    RGBForeColor(color);
    PaintRect(all);
    QDFlushPortBuffer(port, NULL);
    printf("painted %s\n", what);
}

static void shown(const char *when)
{
    NSBitmapImageRep *rep = [view bitmapImageRepForCachingDisplayInRect:[view bounds]];
    [view cacheDisplayInRect:[view bounds] toBitmapImageRep:rep];
    NSColor *c = [[rep colorAtX:[rep pixelsWide] / 2 y:[rep pixelsHigh] / 2] colorUsingColorSpaceName:NSDeviceRGBColorSpace];
    double r = [c redComponent], g = [c greenComponent], b = [c blueComponent];
    printf("%s: %s\n", when, r > g && r > b ? "red" : g > b ? "green" : b > g ? "blue" : "none");
}

int main(void)
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    [NSApplication sharedApplication];
    Ref nib = NULL, window = NULL;
    CreateNibReferenceWithCFBundle(make_bundle(), CFSTR("Test"), &nib);
    printf("window %d\n", CreateWindowFromNib(nib, CFSTR("Main"), &window));
    ShowWindow(window);
    port = GetWindowPort(window);
    view = [[[NSWindow alloc] initWithWindowRef:window] contentView];

    paint("red", 0xffff, 0, 0);
    shown("updates on");
    for (int k = 0; k < 4; ++k) {
        DisableScreenUpdates();
        if (!k) paint("green", 0, 0xffff, 0);
        RunCurrentEventLoop(0.3);
        if (!k) shown("off for a moment");
        EnableScreenUpdates();
    }
    shown("on again");
    DisableScreenUpdates();
    DisableScreenUpdates();
    paint("blue", 0, 0, 0xffff);
    shown("off");
    RunCurrentEventLoop(1.6);
    shown("left off for longer than a second");
    paint("red", 0xffff, 0, 0);
    shown("still not turned on");
    EnableScreenUpdates();
    EnableScreenUpdates();
    DisableScreenUpdates();
    paint("green", 0, 0xffff, 0);
    shown("off once more");
    EnableScreenUpdates();
    shown("and on");
    [pool release];
    return 0;
}
