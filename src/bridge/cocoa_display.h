#ifndef S32_COCOA_DISPLAY_H
#define S32_COCOA_DISPLAY_H

#import <AppKit/AppKit.h>

extern int s32_mode_placed; /* not 0 while a window is shown at another size than the program gave it */
int s32_mode_answers(id target, SEL sel);
int s32_mode_hides(id self, SEL sel, id argument); /* a message of AppKit's that the program's method is not to get */
void s32_mode_hide(int on);                        /* on the main thread, around such changes */
void s32_mode_window_follow(NSWindow *window);
void s32_mode_window_leave(NSWindow *window);
void s32_mode_window_centered(NSWindow *window);
void s32_mode_window_fill(NSWindow *window, NSView *view);
int s32_mode_content_moves(NSView *view, SEL sel, const float *to, void (^call)(void)); /* 0: not the content of such a window */
NSRect s32_mode_guest_frame(NSWindow *window);     /* the frame the program gave it */
NSSize s32_mode_scale(NSWindow *window);           /* how much larger than that it is shown */
int s32_mode_scaled(NSWindow *window);
NSRect s32_shown_part(NSView *view);
NSSize s32_view_points(NSView *view, NSSize size); /* in the window as the program sees it */
NSRect s32_screen_area(NSScreen *screen);          /* the part of it that is a program's screen */
int s32_display_is_shield(NSWindow *window);
int s32_display_covered_by(NSWindow *window);
NSWindow *s32_display_game_window(void);           /* the one that covers the display, or nil */
NSPoint s32_guest_screen_point(NSPoint host); /* on the display of the program's mode */
NSPoint s32_host_screen_point(NSPoint guest);
int s32_mode_window_fills(NSWindow *window); /* the screen of the mode the program switched to */
int s32_mode_window_spills(NSWindow *window); /* over the edges of that screen */
void s32_make_room_when_left(void);          /* from now on, while another program is in front */
int s32_menu_bar_hidden_by_program(void);
/* Retina Mode */
int s32_mode_covered(void);                        /* something the program shows needs the whole of the larger display */
int s32_mode_pull_in(NSWindow *window, double *x, double *y, double width, double height);
void s32_mode_to_desktop(NSWindow *window, SEL sel, float *to);
void s32_mode_window_shows(NSWindow *window);      /* it is about to */
NSWindow *s32_mode_window_told(NSWindow *window);
void s32_mode_window_placed(NSWindow *window);
void s32_mode_view_fills(int by);                  /* 1: a view enters full screen, -1: it has left */

#endif
