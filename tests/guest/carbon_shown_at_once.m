/* Drawing that is flushed, and each frame of a movie, is on the screen at once: a program may stay in a loop of its own, on
   StillDown or MoviesTask, and not return to the event loop. A window from an archive keeps its picture in a headless run with
   S32_NIB_APPKIT, so its view can be asked for it, and whether it still waits to be drawn. */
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
extern int HIWindowFlush(Ref window);
extern int EnterMovies(void);
extern Ref NewMovie(int flags);
extern Ref NewMovieTrack(Ref movie, int width, int height, short volume);
extern Ref NewTrackMedia(Ref track, unsigned type, int scale, char **ref, unsigned ref_type);
extern int BeginMediaEdits(Ref media);
extern int EndMediaEdits(Ref media);
extern int AddMediaSample(Ref media, char **data, unsigned offset, unsigned size, int duration, char **desc, int count, short flags,
                          int *time);
extern int InsertMediaIntoTrack(Ref track, int at, int media_at, int duration, int rate);
extern void SetMovieGWorld(Ref movie, Ref port, Ref device);
extern void SetMovieBox(Ref movie, const short box[4]);
extern void SetMovieActive(Ref movie, unsigned char active);
extern void SetMovieTimeValue(Ref movie, int time);
extern void MoviesTask(Ref movie, int ms);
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
    NSString *dir = [NSTemporaryDirectory() stringByAppendingPathComponent:@"s32-at-once.bundle"];
    NSString *nib = [dir stringByAppendingPathComponent:@"Contents/Resources/Test.nib"];
    [[NSFileManager defaultManager] createDirectoryAtPath:nib withIntermediateDirectories:YES attributes:nil error:NULL];
    [[NSData dataWithBytes:xml length:strlen(xml)] writeToFile:[nib stringByAppendingPathComponent:@"objects.xib"] atomically:YES];
    return CFBundleCreate(NULL, (CFURLRef)[NSURL fileURLWithPath:dir]);
}

static void paint(unsigned short red, unsigned short green, unsigned short blue)
{
    const unsigned short color[3] = {red, green, blue};
    const short all[4] = {0, 0, 200, 200};
    SetPort(port);
    RGBForeColor(color);
    [view setNeedsDisplay:YES];
    PaintRect(all);
}

static void shown(const char *when)
{
    int waits = [[view window] viewsNeedDisplay];
    NSBitmapImageRep *rep = [view bitmapImageRepForCachingDisplayInRect:[view bounds]];
    [view cacheDisplayInRect:[view bounds] toBitmapImageRep:rep];
    NSColor *c = [[rep colorAtX:[rep pixelsWide] / 2 y:[rep pixelsHigh] / 2] colorUsingColorSpaceName:NSDeviceRGBColorSpace];
    double r = [c redComponent], g = [c greenComponent], b = [c blueComponent];
    printf("%s: %s, %s\n", when, r > g && r > b ? "red" : g > b ? "green" : b > g ? "blue" : "none", waits ? "waits" : "shown");
}

/* A frame of red and one of green, uncompressed */
static Ref two_frames(void)
{
    Ref movie = NewMovie(1), track = NewMovieTrack(movie, 32 << 16, 32 << 16, 0);
    Ref media = NewTrackMedia(track, 'vide', 600, NewHandleClear(4), 'hndl');
    char **desc = NewHandleClear(86), **data = NewHandleClear(32 * 32 * 4);
    *(int *)*desc = 86;
    *(unsigned *)(*desc + 4) = 'raw ';
    *(short *)(*desc + 32) = *(short *)(*desc + 34) = 32;
    *(int *)(*desc + 36) = *(int *)(*desc + 40) = 72 << 16;
    *(short *)(*desc + 48) = 1;
    *(short *)(*desc + 82) = 32;
    *(short *)(*desc + 84) = -1;
    BeginMediaEdits(media);
    for (int frame = 0; frame < 2; ++frame) {
        for (int k = 0; k < 32 * 32; ++k) {
            (*data)[4 * k + 1] = frame ? 0 : -1;
            (*data)[4 * k + 2] = frame ? -1 : 0;
        }
        AddMediaSample(media, data, 0, 32 * 32 * 4, 300, desc, 1, 0, NULL);
    }
    EndMediaEdits(media);
    printf("inserted %d\n", InsertMediaIntoTrack(track, 0, 0, 600, 1 << 16));
    return movie;
}

int main(void)
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    [NSApplication sharedApplication];
    Ref nib = NULL, window = NULL;
    UInt32 ticks;
    CreateNibReferenceWithCFBundle(make_bundle(), CFSTR("Test"), &nib);
    printf("window %d\n", CreateWindowFromNib(nib, CFSTR("Main"), &window));
    ShowWindow(window);
    port = GetWindowPort(window);
    view = [[[NSWindow alloc] initWithWindowRef:window] contentView];

    paint(0xffff, 0, 0);
    QDFlushPortBuffer(port, NULL);
    shown("QDFlushPortBuffer");
    Delay(6, &ticks);
    paint(0, 0xffff, 0);
    HIWindowFlush(window);
    shown("HIWindowFlush");
    DisableScreenUpdates();
    paint(0, 0, 0xffff);
    QDFlushPortBuffer(port, NULL);
    shown("screen updates off");
    EnableScreenUpdates();

    for (int k = 0; k <= 200; ++k) {
        paint(k % 2 ? 0 : 0xffff, k % 2 ? 0xffff : 0, 0);
        QDFlushPortBuffer(port, NULL);
    }
    Delay(6, &ticks);
    shown("flushed often, then a delay");
    for (int k = 0; k <= 200; ++k) {
        paint(0, k % 2 ? 0 : 0xffff, k % 2 ? 0xffff : 0);
        QDFlushPortBuffer(port, NULL);
    }
    for (UInt32 until = TickCount() + 6; TickCount() < until;) {}
    shown("flushed often, then a loop on the clock");

    EnterMovies();
    Ref movie = two_frames();
    const short box[4] = {0, 0, 200, 200};
    SetMovieGWorld(movie, port, NULL);
    SetMovieBox(movie, box);
    SetMovieActive(movie, 1);
    for (int frame = 0; frame < 2; ++frame) {
        Delay(6, &ticks);
        [view setNeedsDisplay:YES];
        SetMovieTimeValue(movie, 300 * frame);
        MoviesTask(movie, 0);
        shown(frame ? "second frame" : "first frame");
    }
    [pool release];
    return 0;
}
