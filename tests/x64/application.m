// contents: application
// framework: shapekit.m
// plugin: plugged.m
// link: -fno-objc-arc -framework AppKit -Wl,-export_dynamic
// arguments: -AppleLanguages (de) one
// A program in a bundle: its nib file, resources, translations, a framework and a plug-in. Its window is never shown.
#import <Cocoa/Cocoa.h>
#import <objc/runtime.h>
#import "shapekit.h"

__attribute__((visibility("default"))) int asked_by_plugin(void) { return 1234; }

@interface Application : NSApplication @end
@implementation Application
- (instancetype)init
{
    printf("application %s\n", object_getClassName(self));
    return [super init];
}
@end

@interface Canvas : NSView @end
@implementation Canvas
- (instancetype)initWithCoder:(NSCoder *)c
{
    self = [super initWithCoder:c];
    printf("canvas from the nib %s\n", [NSStringFromRect([self frame]) UTF8String]);
    return self;
}
- (void)drawRect:(NSRect)r
{
    [[NSColor redColor] set];
    NSRectFill(r);
}
@end

@interface Controller : NSObject <NSApplicationDelegate> {
    IBOutlet NSWindow *window;
    IBOutlet NSTextField *field;
    IBOutlet Canvas *canvas;
}
@property(assign) IBOutlet NSButton *button;
@end

static const char *text(id object) { return [[object description] UTF8String]; }
static const char *leaf(NSString *path) { return path ? [[path lastPathComponent] UTF8String] : "none"; }
static void loaded(CFNotificationCenterRef center, void *observer, CFNotificationName name, const void *object, CFDictionaryRef info)
{
    printf("loaded %s %s\n", leaf([(NSBundle *)object bundlePath]), text([[(NSDictionary *)info objectForKey:NSLoadedClasses] componentsJoinedByString:@","]));
}

@implementation Controller
- (void)awakeFromNib { printf("awake %d %d %d %d\n", window != nil, field != nil, canvas != nil, _button != nil); }
- (IBAction)pressed:(id)sender { printf("pressed %s\n", text([sender title])); }

- (void)bundles
{
    NSBundle *b = [NSBundle mainBundle];
    printf("%s %s %s %s\n", leaf([b bundlePath]), leaf([b executablePath]), text([b bundleIdentifier]), text([b objectForInfoDictionaryKey:@"CFBundleShortVersionString"]));
    printf("%s", [[NSString stringWithContentsOfFile:[b pathForResource:@"note" ofType:@"txt"] encoding:NSUTF8StringEncoding error:NULL] UTF8String]);
    printf("%s %s\n", text([b localizedStringForKey:@"greeting" value:nil table:nil]), text([[b preferredLocalizations] firstObject]));
    CFStringRef copied = CFBundleCopyLocalizedString(CFBundleGetMainBundle(), CFSTR("greeting"), CFSTR("none"), NULL);
    printf("%s %d\n", text((id)copied), CFEqual(CFBundleGetIdentifier(CFBundleGetMainBundle()), CFSTR("org.example.x64.application")));
    printf("%d %d\n", [NSBundle bundleForClass:[self class]] == b, [NSBundle bundleForClass:[NSString class]] == [NSBundle bundleForClass:[NSArray class]]);
    printf("%s\n", text([[NSProcessInfo processInfo] processName]));
    printf("%s\n", text([[[NSProcessInfo processInfo] arguments] lastObject]));
    printf("%s\n", text([[NSUserDefaults standardUserDefaults] stringForKey:@"absent"]));

    NSBundle *kit = [NSBundle bundleForClass:[Shape class]];
    printf("%s %s %s\n", leaf([kit bundlePath]), text([kit bundleIdentifier]), text([[[Shape new] autorelease] note]));
    printf("%d %d %d\n", [NSBundle bundleWithIdentifier:@"org.example.shapekit"] == kit, CFBundleGetBundleWithIdentifier(CFSTR("org.example.shapekit")) != NULL, [kit isLoaded]);
    printf("%d\n", [[NSBundle allFrameworks] containsObject:kit]);
}

- (void)plugins
{
    CFNotificationCenterAddObserver(CFNotificationCenterGetLocalCenter(), NULL, loaded, (CFStringRef)NSBundleDidLoadNotification, NULL, 0);
    NSString *path = [[[NSBundle mainBundle] builtInPlugInsPath] stringByAppendingPathComponent:@"plugged.bundle"];
    NSBundle *b = [NSBundle bundleWithPath:path];
    NSError *error = nil;
    printf("%d %d %d\n", b != nil, [b isLoaded], NSClassFromString(@"Plugged") != Nil);
    printf("%d\n", [b preflightAndReturnError:&error]);
    printf("%d %d %d\n", [b loadAndReturnError:&error], [b load], [b isLoaded]);
    Class c = [b principalClass];
    printf("%s %s %d %d\n", class_getName(c), text([[[c new] autorelease] answer]), [b classNamed:@"Second"] != Nil, [b classNamed:@"NSString"] != Nil);
    printf("%d\n", [NSBundle bundleForClass:c] == b);

    CFURLRef url = CFURLCreateWithFileSystemPath(NULL, (CFStringRef)path, kCFURLPOSIXPathStyle, true);
    CFBundleRef cf = CFBundleCreate(NULL, url);
    int (*add)(int, int) = CFBundleGetFunctionPointerForName(cf, CFSTR("plugged_add"));
    int *value = CFBundleGetDataPointerForName(cf, CFSTR("plugged_value"));
    printf("%d %d %d %d\n", CFBundleIsExecutableLoaded(cf), add(2, 3), *value, CFBundleGetFunctionPointerForName(cf, CFSTR("absent")) == NULL);
    CFBundleRef system = CFBundleGetBundleWithIdentifier(CFSTR("com.apple.CoreFoundation"));
    CFIndex (*length)(CFStringRef) = CFBundleGetFunctionPointerForName(system, CFSTR("CFStringGetLength"));
    printf("%ld\n", length(CFSTR("12345")));
    NSBundle *none = [NSBundle bundleWithPath:[[NSBundle mainBundle] resourcePath]];
    error = nil;
    printf("%d %d\n", [none loadAndReturnError:&error], error != nil);
}

- (void)applicationDidFinishLaunching:(NSNotification *)n
{
    printf("launched, window %s, field %s\n", text([window title]), text([field stringValue]));
    [_button performClick:nil];
    NSBitmapImageRep *rep = [canvas bitmapImageRepForCachingDisplayInRect:[canvas bounds]];
    [canvas cacheDisplayInRect:[canvas bounds] toBitmapImageRep:rep];
    printf("red %d\n", [[[rep colorAtX:3 y:3] colorUsingColorSpaceName:NSCalibratedRGBColorSpace] redComponent] > 0.8);
    [self bundles];
    [self plugins];
    NSArray *objects = nil;
    NSNib *nib = [[NSNib alloc] initWithNibNamed:@"Main" bundle:nil];
    printf("%d %lu\n", [nib instantiateWithOwner:NSApp topLevelObjects:&objects], (unsigned long)[objects count]);
    [NSApp terminate:nil];
}
- (void)applicationWillTerminate:(NSNotification *)n { printf("ends\n"); }
@end

int main(int argc, char **argv) { return NSApplicationMain(argc, (const char **)argv); }
