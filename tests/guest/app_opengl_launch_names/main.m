// sdk: 10.6
#import <Cocoa/Cocoa.h>
#include <OpenGL/gl.h>
#include <stdio.h>
#include <stdlib.h>

/* The way Equilibrio starts: an object of the main nib puts an OpenGL view into the nib's window as it awakes, and once the
   program has launched it makes its textures and display lists, without asking for the context. app_opengl_launch_shown
   shows the window before the view is in it. */
#ifndef SHOWN
#define SHOWN 0
#endif

static NSOpenGLView *game;
static GLuint list;

@interface MyOpenGLView : NSView
@end
@implementation MyOpenGLView
- (void)awakeFromNib
{
    NSOpenGLPixelFormatAttribute attributes[] = {NSOpenGLPFANoRecovery, NSOpenGLPFADoubleBuffer, NSOpenGLPFAAccelerated,
                                                 NSOpenGLPFAColorSize, 24, NSOpenGLPFADepthSize, 16, 0};
    NSOpenGLPixelFormat *format = [[[NSOpenGLPixelFormat alloc] initWithAttributes:attributes] autorelease];
    [NSApp setDelegate:(id)self];
    if (SHOWN) [[self window] makeKeyAndOrderFront:nil];
    printf("awake: window %s\n", [[self window] isVisible] ? "shown" : "not shown yet");
    game = [[NSOpenGLView alloc] initWithFrame:[[[self window] contentView] bounds] pixelFormat:format];
    [[[self window] contentView] addSubview:game];
}
- (void)applicationDidFinishLaunching:(NSNotification *)note
{
    (void)note;
    GLuint texture = 0;
    printf("launched: context %s\n", [NSOpenGLContext currentContext] == [game openGLContext] ? "current" : "not current");
    glGenTextures(1, &texture);
    list = glGenLists(1);
    printf("texture %s, list %s\n", texture ? "named" : "0", list ? "named" : "0");
    glNewList(list, GL_COMPILE);
    glColor3f(0, 1, 0);
    glRectf(-1, -1, 1, 1);
    glEndList();
    [NSTimer scheduledTimerWithTimeInterval:0.05 target:self selector:@selector(frame:) userInfo:nil repeats:NO];
}
- (void)frame:(NSTimer *)timer
{
    unsigned char p[4] = {0};
    (void)timer;
    [[game openGLContext] makeCurrentContext];
    glClearColor(1, 1, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glCallList(list);
    glReadPixels(320, 240, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
    printf("the list draws %d %d %d\n", p[0], p[1], p[2]);
    exit(0);
}
@end

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    return NSApplicationMain(argc, (const char **)argv);
}
