// sdk: 10.6
#import <Cocoa/Cocoa.h>
#include <Carbon/Carbon.h>
#include <OpenGL/gl.h>
#include <stdio.h>

/* A Cocoa view that follows the sides of a Carbon window fills it in every mode, and OpenGL draws for all of it. */
static void tell(const char *when, NSView *view)
{
    NSRect f = [view frame], v = [view visibleRect];
    NSOpenGLPixelFormatAttribute wanted[] = {NSOpenGLPFADoubleBuffer, NSOpenGLPFAColorSize, 24, 0};
    NSOpenGLPixelFormat *format = [[NSOpenGLPixelFormat alloc] initWithAttributes:wanted];
    NSOpenGLContext *context = [[NSOpenGLContext alloc] initWithFormat:format shareContext:nil];
    GLint box[4] = {0, 0, 0, 0};
    [context setView:view];
    [context makeCurrentContext];
    glGetIntegerv(GL_VIEWPORT, box);
    printf("%s: %.0f,%.0f %.0fx%.0f, visible %.0fx%.0f, viewport %dx%d\n", when, f.origin.x, f.origin.y, f.size.width, f.size.height, v.size.width, v.size.height, box[2], box[3]);
    [NSOpenGLContext clearCurrentContext];
    [context clearDrawable];
    [context release];
    [format release];
}

static void resize(WindowRef window, int width, int height)
{
    Rect r = {0, 0, height, width};
    SetWindowBounds(window, kWindowContentRgn, &r);
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    CGDirectDisplayID display = CGMainDisplayID();
    CFDictionaryRef desktop = CGDisplayCurrentMode(display);
    Rect r = {0, 0, 800, 1280};
    WindowRef window;
    HIViewRef content, hiview;
    HILayoutInfo layout = {kHILayoutInfoVersionZero};
    CreateNewWindow(kPlainWindowClass, kWindowStandardHandlerAttribute | kWindowCompositingAttribute, &r, &window);
    HIViewFindByID(HIViewGetRoot(window), kHIViewWindowContentID, &content);
    NSView *view = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 1280, 800)];
    HICocoaViewCreate(view, 0, &hiview);
    HIRect bounds;
    HIViewGetBounds(content, &bounds);
    HIViewSetFrame(hiview, &bounds);
    HIViewAddSubview(content, hiview);
    HIViewGetLayoutInfo(hiview, &layout);
    layout.binding.left.kind = kHILayoutBindLeft, layout.binding.top.kind = kHILayoutBindTop;
    layout.binding.right.kind = kHILayoutBindRight, layout.binding.bottom.kind = kHILayoutBindBottom;
    HIViewSetLayoutInfo(hiview, &layout);
    HIViewSetVisible(hiview, true);
    ShowWindow(window);
    tell("at first", view);
    CGDisplayCapture(display);
    CGDisplaySwitchToMode(display, CGDisplayBestModeForParameters(display, 32, 1280, 800, NULL));
    tell("in the mode", view);
    resize(window, 640, 400);
    tell("smaller", view);
    resize(window, 1280, 800);
    tell("as before", view);
    CGDisplaySwitchToMode(display, desktop);
    CGDisplayRelease(display);
    tell("on the desktop", view);
    resize(window, 2560, 1600);
    tell("as large as the desktop", view);
    DisposeWindow(window);
    [view release];
    [pool release];
    return 0;
}
