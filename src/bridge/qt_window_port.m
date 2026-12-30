#import <AppKit/AppKit.h>
#include <pthread.h>

#include "qt_internal.h"
#include "window.h"

/* A movie whose graphics world is the port of a Cocoa window (GetWindowPort of the window ref NSWindow's
   windowRef returns) draws into that window. Such windows are usually OpenGL games, whose surface covers
   the window's views, so frames go to a borderless child window over the movie's box, kept until the
   movie is disposed or moves to another port. */

static NSMutableDictionary *overlays;

static void on_main(dispatch_block_t block)
{
    if (pthread_main_np()) block();
    else s32_main_turn(block);
}

int qt_window_port_is_cocoa(uint32_t port)
{
    return s32_cocoa_port_window(port) != nil;
}

void qt_window_port_show(uint32_t port, uint32_t movie, const struct qt_image *img, const int16_t box[4])
{
    NSWindow *parent = s32_cocoa_port_window(port);
    CGImageRef image = parent ? (CGImageRef)qt_image_cgimage(img, 0) : NULL;
    if (!image) return;
    int16_t top = box[0], left = box[1], bottom = box[2], right = box[3];
    on_main(^{
        if (!overlays) overlays = [[NSMutableDictionary alloc] init];
        NSNumber *key = @(movie);
        NSWindow *child = overlays[key];
        NSRect content = [parent contentRectForFrameRect:[parent frame]];
        NSRect frame = NSMakeRect(NSMinX(content) + left, NSMaxY(content) - bottom, right - left, bottom - top);
        if (child && [child parentWindow] != parent) {
            [[child parentWindow] removeChildWindow:child];
            [child close];
            [overlays removeObjectForKey:key];
            child = nil;
        }
        if (!child) {
            child = [[NSWindow alloc] initWithContentRect:frame styleMask:NSWindowStyleMaskBorderless
                                                  backing:NSBackingStoreBuffered defer:NO];
            [child setReleasedWhenClosed:NO];
            [child setOpaque:YES];
            [child setHasShadow:NO];
            [child setIgnoresMouseEvents:YES];
            [[child contentView] setWantsLayer:YES];
            [[[child contentView] layer] setContentsGravity:@"resize"];
            [parent addChildWindow:child ordered:NSWindowAbove];
            overlays[key] = child;
            [child release];
        }
        if (!NSEqualRects([child frame], frame)) [child setFrame:frame display:NO];
        [[[child contentView] layer] setContents:(id)image];
        CGImageRelease(image);
    });
}

void qt_window_port_release(uint32_t movie)
{
    on_main(^{
        NSWindow *child = overlays[@(movie)];
        if (!child) return;
        [[child parentWindow] removeChildWindow:child];
        [child close];
        [overlays removeObjectForKey:@(movie)];
    });
}
