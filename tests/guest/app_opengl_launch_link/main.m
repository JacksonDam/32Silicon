// sdk: 10.6
#import <Cocoa/Cocoa.h>
#include <CoreVideo/CoreVideo.h>
#include <OpenGL/gl.h>
#include <stdio.h>
#include <stdlib.h>

/* The way Where's Waldo? The Fantastic Journey starts: the OpenGL view of the main nib's window makes a display link in
   prepareOpenGL, and the program starts it once it has launched. It makes its textures there too, without asking for the
   context. The nib shows its windows as it is loaded, and a Mac calls prepareOpenGL when a view is first drawn. */
static CVDisplayLinkRef link_;
static int launched, prepared, frames;

@interface MyOpenGLView : NSOpenGLView
@end

static CVReturn tick(CVDisplayLinkRef link, const CVTimeStamp *now, const CVTimeStamp *out, CVOptionFlags in, CVOptionFlags *flags, void *view)
{
    (void)link, (void)now, (void)out, (void)in, (void)flags;
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [(id)view performSelectorOnMainThread:@selector(frame) withObject:nil waitUntilDone:NO];
    [pool drain];
    return kCVReturnSuccess;
}

@implementation MyOpenGLView
- (void)awakeFromNib { [NSApp setDelegate:(id)self]; }
- (void)prepareOpenGL
{
    ++prepared;
    printf("prepareOpenGL %s, context %s\n", launched ? "after the launch" : "before the launch",
           [NSOpenGLContext currentContext] == [self openGLContext] ? "current" : "not current");
    CVDisplayLinkCreateWithActiveCGDisplays(&link_);
    CVDisplayLinkSetOutputCallback(link_, tick, self);
}
- (void)applicationDidFinishLaunching:(NSNotification *)note
{
    (void)note;
    GLuint texture = 0;
    launched = 1;
    printf("launched: prepared %d, link %s, start %d\n", prepared, link_ ? "made" : "missing", (int)CVDisplayLinkStart(link_));
    printf("context %s\n", [NSOpenGLContext currentContext] == [self openGLContext] ? "current" : "not current");
    glGenTextures(1, &texture);
    printf("texture %s, list %s\n", texture ? "named" : "0", glGenLists(1) ? "named" : "0");
    [self performSelector:@selector(late) withObject:nil afterDelay:20];
}
- (void)late
{
    printf("no frames\n");
    exit(1);
}
- (void)frame
{
    if (++frames != 3) return;
    printf("frames arrive, prepared %d\n", prepared);
    CVDisplayLinkStop(link_);
    exit(0);
}
- (void)drawRect:(NSRect)rect { (void)rect; }
@end

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    return NSApplicationMain(argc, (const char **)argv);
}
