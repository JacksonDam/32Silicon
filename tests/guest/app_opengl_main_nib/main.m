// sdk: 10.6
#import <Cocoa/Cocoa.h>
#include <Carbon/Carbon.h>
#include <OpenGL/gl.h>
#include <stdio.h>
#include <stdlib.h>

/* The way Telltale's games start: the main nib's window is visible at launch, and its OpenGL view starts the engine in
   prepareOpenGL. The engine first shows a Carbon window with settings in a separate event loop. A Mac is there before
   NSApplicationMain runs the program: the nib's windows are ordered in as it is loaded.
   With an argument the settings wait for a click, and the picture for the player. */
static int stays, engine, settings_drawn, frames, closed, early;
static float turn;

static OSStatus content_event(EventHandlerCallRef next, EventRef event, void *data)
{
    (void)next;
    (void)data;
    if (GetEventClass(event) != kEventClassControl) {
        closed = 1;
        return noErr;
    }
    CGContextRef context = NULL;
    GetEventParameter(event, kEventParamCGContextRef, typeCGContextRef, NULL, sizeof(context), NULL, &context);
    CGContextSetRGBFillColor(context, 0.9, 0.5, 0.1, 1);
    CGContextFillRect(context, CGRectMake(0, 0, 400, 300));
    CGContextSetRGBFillColor(context, 1, 1, 1, 1);
    CGContextFillRect(context, CGRectMake(100, 100, 200, 60));
    ++settings_drawn;
    return noErr;
}

static WindowRef settings_window(void)
{
    WindowRef window = NULL;
    HIViewRef content = NULL;
    Rect bounds = {260, 300, 560, 700};
    static const EventTypeSpec draws[] = {{kEventClassControl, kEventControlDraw}};
    static const EventTypeSpec closes[] = {{kEventClassWindow, kEventWindowClose}, {kEventClassMouse, kEventMouseDown}};
    CreateNewWindow(kDocumentWindowClass, kWindowStandardDocumentAttributes | kWindowStandardHandlerAttribute | kWindowCompositingAttribute, &bounds, &window);
    SetWindowTitleWithCFString(window, CFSTR("Settings"));
    HIViewFindByID(HIViewGetRoot(window), kHIViewWindowContentID, &content);
    InstallControlEventHandler(content, content_event, 1, draws, NULL, NULL);
    InstallWindowEventHandler(window, content_event, 2, closes, NULL, NULL);
    ShowWindow(window);
    SelectWindow(window);
    return window;
}

static void handle_waiting_events(void)
{
    do {
        EventRef event;
        if (ReceiveNextEvent(0, NULL, kEventDurationNoWait, true, &event) != noErr) break;
        SendEventToEventTarget(event, GetEventDispatcherTarget());
        ReleaseEvent(event);
    } while (GetNumEventsInQueue(GetMainEventQueue()) > 0);
}

@interface MyOpenGLView : NSOpenGLView
@end
@implementation MyOpenGLView
- (void)tick:(NSTimer *)timer { [self setNeedsDisplay:YES]; }
- (void)prepareOpenGL
{
    printf("prepareOpenGL %s\n", [NSApp isRunning] ? "once the program runs" : "as the nib is loaded");
    [NSTimer scheduledTimerWithTimeInterval:1 / 60.0 target:self selector:@selector(tick:) userInfo:nil repeats:YES];
    WindowRef settings = settings_window();
    CFAbsoluteTime end = CFAbsoluteTimeGetCurrent() + 10;
    while (!closed && (stays || (!settings_drawn && CFAbsoluteTimeGetCurrent() < end))) {
        handle_waiting_events();
        if (!closed) CFRunLoopRunInMode(kCFRunLoopDefaultMode, 1.0, true);
    }
    printf("settings %s\n", settings_drawn ? "drawn" : "never drawn");
    DisposeWindow(settings);
    [[self openGLContext] makeCurrentContext];
    engine = 1;
}
- (BOOL)acceptsFirstResponder { return YES; }
- (void)keyDown:(NSEvent *)event { turn += 15; }
- (void)drawRect:(NSRect)rect
{
    if (!engine) {
        ++early;
        return;
    }
    glClearColor(0.1f, 0.3f, 0.6f, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glLoadIdentity();
    glRotatef(turn, 0, 0, 1);
    glBegin(GL_TRIANGLES);
    glColor3f(1, 0, 0);
    glVertex2f(-0.6f, -0.6f);
    glColor3f(0, 1, 0);
    glVertex2f(0.6f, -0.6f);
    glColor3f(1, 1, 0);
    glVertex2f(0, 0.7f);
    glEnd();
    [[self openGLContext] flushBuffer];
    if (++frames < 5 || stays || (![[self window] isKeyWindow] && frames < 120)) return;
    printf("window %s, %s the keys, frames drawn, %s\n", [[self window] isVisible] ? "visible" : "not visible",
           [NSApp keyWindow] == [self window] ? "gets" : "does not get",
           early ? "some before the engine was ready" : "none before the engine was ready");
    exit(0);
}
@end

int main(int argc, char **argv)
{
    stays = argc > 1 && argv[1][0] == 's';
    return NSApplicationMain(argc, (const char **)argv);
}
