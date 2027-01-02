#ifndef S32_CGDISPLAY_H
#define S32_CGDISPLAY_H

#include <stdint.h>

void s32_display_mode(uint32_t *width, uint32_t *height, uint32_t *depth);
int s32_display_mode_switched(void);
int s32_display_pretended(void);
double s32_display_scale(void); /* pixels a point has in the program's mode */
void s32_display_pixels(uint32_t *width, uint32_t *height); /* the largest mode: those of the screen, of which the desktop can have more */
int s32_display_mapped(void);
double s32_display_strip(void); /* points at the top of the main screen, beside the camera, that no program is told of */
int s32_display_captured(void);
int s32_title_bar_height(void);
void s32_display_host_frame(double frame[4]);
int s32_display_stretched(void); /* the switched mode fills the display, whatever its shape */
int s32_display_sharp(void); /* pictures of the switched mode are enlarged without smoothing */
void s32_display_picture_in(double width, double height, double frame[4]);
void s32_display_set_picture_aspect(double aspect);
void s32_display_to_guest(double host_x, double host_y, double *guest_x, double *guest_y);
void s32_display_to_host(double guest_x, double guest_y, double *host_x, double *host_y);
void s32_display_hold_pointer(double *x, double *y); /* on the program's display, from the top left */
void s32_display_switch(uint32_t width, uint32_t height, uint32_t depth);
void s32_display_check_cover(void);
void s32_display_order_cover(void); /* below the program's window, once that has another level */
void s32_display_add_observer(void (*changed)(void *context), void *context);
int s32_display_sizes(uint32_t sizes[][2], int max);
int s32_display_saved_whole(uint32_t size[2]); /* the size with the strip, if the program has saved it */
const void *s32_display_mode_dictionary(uint32_t width, uint32_t height, uint32_t depth);
void s32_display_native(uint32_t *width, uint32_t *height);
/* Retina Mode */
int s32_display_retina(void);
void s32_display_desktop(uint32_t *width, uint32_t *height); /* what the program is told */
void s32_display_room(uint32_t *width, uint32_t *height);    /* what of that there is: the real desktop until something covers the whole display */
int s32_display_lift(void);                                  /* how much lower the real desktop ends, or 0 while there is no difference */
int s32_display_whole(void);                                 /* the program's display of the panel's size is on the whole screen */
void s32_display_review(void);
int s32_display_pull_in(double *x, double *y, double width, double height);
uint32_t s32_main_display_id(void);
/* Programs get large display numbers, as on the Macs they were made for: several games take number 1 for "no display". */
uint32_t s32_shown_display(uint32_t host);
uint32_t s32_host_display(uint32_t shown);
uint32_t s32_shown_main_display(void);
void s32_cursor_hide(int by_app);
void s32_cursor_show(int fully);
void s32_cursor_obscure(void);
void s32_cursor_image_start(void);
void s32_cursor_image_hide(int hide);
int s32_is_display(uint32_t id);
/* How a program follows the mouse once it has put the pointer back or detached it, for the log. */
enum { S32_MOUSE_PLACE, S32_MOUSE_DELTA, S32_MOUSE_LAST_DELTA, S32_MOUSE_DEVICE, S32_MOUSE_WAYS };
void s32_mouse_read(int way, double x, double y);
void s32_mouse_describe(char *out, size_t size);

#endif
