#ifndef S32_CARBON_UI_H
#define S32_CARBON_UI_H

#import <AppKit/AppKit.h>
#import <Carbon/Carbon.h>
#include <stdint.h>

#include "bridge.h"
#include "handles.h"
#include "window.h"

struct qrgn;
struct hiobject;
struct hiclass;
struct cgroup;

#if __LP64__
enum {
    kEventWindowUpdate = 1,
    kEventWindowDrawContent = 2,
    kEventWindowClickDragRgn = 32,
    kEventWindowClickResizeRgn = 33,
    kEventWindowClickCollapseRgn = 34,
    kEventWindowClickCloseRgn = 35,
    kEventWindowClickZoomRgn = 36,
    kEventWindowClickContentRgn = 37,
    kEventWindowClickProxyIconRgn = 38,
    kEventWindowClickToolbarButtonRgn = 41,
    kEventWindowClickStructureRgn = 42,
    kEventWindowHandleContentClick = 85,
};
#endif

enum hikind {
    HI_CUSTOM,
    HI_WINDOW,
    HI_VIEW,
    HI_MENU,
    HI_TOOLBAR,
    HI_TOOLBAR_ITEM,
    HI_APPLICATION,
};

enum { TYPE_ID_HIOBJECT = 0x53324930, TYPE_ID_HIARCHIVE = 0x53324931, TYPE_ID_AXELEMENT = 0x53324932 };

@interface S32HIObject : NSObject
@property(nonatomic, assign) struct hiobject *hi;
@end

struct hiclass {
    uint32_t ref;
    CFStringRef id;
    struct hiclass *base;
    uint32_t construct;
    uint32_t *events;
    uint32_t nevents;
    uint32_t data;
    int instances;
    int subclasses;
    int depth;
    int builtin;
    int registered;
    int abstract;
    int kind;
    int32_t (*host_construct)(struct hiobject *o);
    int32_t (*host_initialize)(struct hiobject *o, uint32_t event);
    void (*host_destruct)(struct hiobject *o);
    struct hiclass *next;
};

struct hiobject {
    S32HIObject *ns;
    uint32_t ref;
    uint32_t target;
    struct hiclass *cls;
    uint32_t *instance;
    int refs;
    int destroyed;
    int destroying;
    int kind;
    void *family;
    void (*teardown)(struct hiobject *o);
    struct hiobject **delegates[2];
    int ndelegates[2];
    struct hiobject *delegate_of;
    int archiving_ignored;
    int accessibility_ignored;
    CFDictionaryRef custom_archive;
    uint32_t toolbox_class;
};

struct hiclass *hiclass_find(CFStringRef id);
struct hiclass *hiclass_builtin(CFStringRef id, struct hiclass *base, int kind);
struct hiclass *hiclass_root(void);
struct hiclass *hiclass_for_ref(uint32_t ref);
int hiclass_is(struct hiclass *cls, CFStringRef id);
struct hiobject *hiobject_new(struct hiclass *cls, int kind, void *family, uint32_t parent_target);
int32_t hiobject_create(CFStringRef id, uint32_t init_event, struct hiobject **out);
struct hiobject *hiobject_any(uint32_t ref);
struct hiobject *hiobject_live(uint32_t ref);
struct hiobject *hiobject_for_target(uint32_t target);
void hiobject_retain(struct hiobject *o);
void hiobject_release(struct hiobject *o);
int hiobject_retain_count(struct hiobject *o);
uint32_t hiobject_application(void);
void *hiobject_instance(struct hiobject *o, CFStringRef id);

struct ctl_kind;
struct ctl_area;

struct cview {
    int was_shown;
    uint32_t ref;
    struct hiobject *obj;
    uint32_t window;
    uint32_t signature;
    int32_t id;
    NSRect frame;
    CGImageRef image;
    NSView *ns;
    struct hiobject *superview;
    struct hiobject **subviews;
    int nsubviews;
    int visible;
    struct qrgn *needs_display;
    CGPoint origin;
    int active;
    int enabled;
    int drawing;
    int dying;
    int role;
    const struct ctl_kind *kind;
    uint32_t kind_signature;
    uint32_t kind_code;
    int16_t variant;
    int16_t proc_id;
    int32_t value;
    int32_t minimum;
    int32_t maximum;
    int32_t view_size;
    CFStringRef title;
    uint32_t refcon;
    uint16_t hilite;
    uint32_t command;
    uint32_t action;
    uint32_t data_handle;
    uint32_t color_proc;
    struct hiobject *supervisor;
    uint8_t font_style[24];
    uint32_t features;
    uint64_t hi_features;
    uint32_t attributes;
    struct property *properties;
    int nproperties;
    uint32_t def_proc;
    uint32_t def_class;
    int new_messages;
    uint8_t layout[84];
    int layout_suspended;
    uint32_t layout_serial;
    struct hiobject *next_focus;
    struct hiobject *first_focus;
    int16_t focus_part;
    struct ctl_area *areas;
    int drag_tracking;
    int drag_entered;
    uint32_t text_font;
    int16_t text_hflush;
    int16_t text_vflush;
    int16_t text_truncation;
    int16_t last_part;
    uint32_t user_procs[10];
    void *kd;
    void *kx;
};

struct property {
    uint32_t creator;
    uint32_t tag;
    uint32_t size;
    uint32_t attributes;
    uint8_t *bytes;
};

struct observer {
    void (*fn)(uint32_t window, void *context);
    void *context;
};

struct cwindow {
    uint32_t ref;
    int rendering;
    CGContextRef view_context;
    CGAffineTransform view_origin;
    struct hiobject *obj;
    uint32_t port;
    uint32_t target;
    NSWindow *ns;
    NSView *container;
    NSView *content;
    int scalable;
    uint32_t window_class;
    uint32_t frame_class;
    uint64_t attributes;
    uint32_t features;
    uint32_t refcon;
    struct cgroup *group;
    int16_t guest[4];
    int16_t original[4];
    int views_placed;
    int16_t frame_widths[4];
    int frameless;
    int applying;
    int visible;
    int collapsed;
    int disposed;
    int dialog;
    int hilited;
    int promoted; /* above its level because its group is in front of a raised dialog */
    int16_t kind;
    int16_t proc_id;
    double alpha;
    struct qrgn *update;
    int update_armed;
    uint32_t update_serial;
    struct qrgn **saved_vis; /* of each BeginUpdate that has not ended */
    int in_update;
    int bg_kind;
    uint16_t content_color[3];
    uint32_t content_pattern;
    uint32_t paint_proc;
    uint32_t paint_options;
    uint32_t paint_refcon;
    int16_t theme_brush;
    uint32_t picture;
    int standard;
    struct hiobject *root_view;
    struct hiobject *content_view;
    int framed; /* the root view is one of the program and covers the whole window */
    int see_through; /* the program took away kWindowIsOpaque: what it does not draw stays transparent */
    int untold[2]; /* down and right, see move_others() */
    unsigned placed; /* counts what keeps it from following, see followers_of() */
    struct hiobject *root_control;
    struct hiobject *focus_view;
    int16_t focus_part;
    int auto_drag_tracking;
    int destroying_views;
    int showing;
    CFStringRef title;
    CFStringRef alternate_title;
    struct property *properties;
    int nproperties;
    int16_t user_state[4];
    int16_t standard_state[4];
    int16_t ideal_user_state[4];
    int has_ideal_user_state;
    int has_standard_state;
    float min_size[2];
    float max_size[2];
    uint32_t modality;
    uint32_t modal_parent;
    int app_modal;
    uint32_t activation_scope;
    uint32_t default_button;
    uint32_t cancel_button;
    uint32_t def_proc;
    uint32_t def_class;
    int custom_def;
    uint32_t structure_port;
    uint32_t tile_port;
    int16_t widget_hilite;
    uint32_t cg_id;
    uint32_t sheet_parent;
    uint32_t sheet;
    int sheet_shown;
    uint32_t drawer_parent;
    int drawer_state;
    int drawer_edge;
    int drawer_preferred_edge;
    float drawer_offsets[2];
    int latent_hidden;
    uint32_t availability;
    uint32_t sharing;
    uint32_t backing;
    uint32_t depth;
    float border[2];
    CGColorSpaceRef color_space;
    int dirty;
    int toolbar_height;
    int grow_box_state;
    uint32_t part_views[8];
    struct observer observers[8];
    int nobservers;
    void *extra;
    struct cwindow *next;
};

struct cgroup {
    uint32_t ref;
    int refs;
    int class_group;
    CFStringRef name;
    uint32_t attributes;
    struct cgroup *parent;
    struct cwindow *owner;
    int32_t level[3];
    int has_level, has_promoted;
    struct gitem {
        int is_group;
        void *p;
    } *items;
    int nitems;
    int capacity;
    int released;
};

void carbon_ui_ensure_app(void);
double carbon_screen_height(void);
NSPoint carbon_global_to_screen(double h, double v);
void carbon_screen_to_global(NSPoint p, double *h, double *v);
void carbon_pointer_to_global(NSPoint p, double *h, double *v); /* which stays on the display */

struct cwindow *carbon_window(uint32_t ref);
struct cwindow *carbon_window_for_ns(NSWindow *ns);
struct cwindow *carbon_window_for_target(uint32_t target);
NSView *carbon_guest_view_for_ns(NSWindow *ns);
struct cwindow *carbon_windows(void);
uint32_t carbon_window_target(uint32_t ref);
uint32_t carbon_application_target(void);
uint32_t carbon_focus_window(void);
uint32_t carbon_active_window(void);
uint32_t carbon_front_window(void);
uint32_t carbon_window_at(double h, double v, int *part);
int carbon_window_part(struct cwindow *w, double h, double v);
void carbon_window_notify(struct cwindow *w);
void carbon_window_select(struct cwindow *w);
int carbon_window_blocked_by_modal(struct cwindow *w);
int carbon_pending_update(void);
int carbon_update_waits(void);
void carbon_present_dirty(void);
void carbon_window_dump_all(void);
void carbon_log_views(struct cwindow *w);
void carbon_check_modal(struct cwindow *w);
void carbon_drag_toolbar_release_window(struct cwindow *w);
struct cgroup *carbon_group(uint32_t ref);
struct cgroup *carbon_root_group(void);
int carbon_window_set_bounds(struct cwindow *w, const int16_t r[4], uint32_t extra);
int carbon_window_region_rect(struct cwindow *w, uint32_t code, int16_t out[4]);
void carbon_window_structure(struct cwindow *w, int16_t out[4]);
void carbon_window_apply_geometry(struct cwindow *w);
void carbon_window_content_origin(struct cwindow *w, double *left, double *top);
uint32_t carbon_view_for_ref(uint32_t ref);

uint32_t carbon_event_create(uint32_t cls, uint32_t kind, NSEvent *native);
void carbon_event_set_param(uint32_t event, uint32_t name, uint32_t type, uint32_t size, const void *bytes);
int carbon_event_get_param(uint32_t event, uint32_t name, uint32_t type, uint32_t size, void *out);
int carbon_event_get_point(uint32_t event, uint32_t name, double *h, double *v);
uint32_t carbon_event_class(uint32_t event);
uint32_t carbon_event_kind(uint32_t event);
double carbon_event_time(uint32_t event);
void carbon_event_release(uint32_t event);
void carbon_event_post(uint32_t event);
void carbon_event_post_priority(uint32_t event, int priority);
int32_t carbon_send(uint32_t event, uint32_t target, uint32_t options);
int32_t carbon_send_window_event(uint32_t window, uint32_t kind);
void carbon_post_window_event(uint32_t window, uint32_t kind);
void carbon_post_command(uint32_t command, uint32_t menu, uint16_t index);
void carbon_post_focus_command(uint32_t command);
uint32_t carbon_get_resource(uint32_t type, int16_t id);
void carbon_post_control_command(uint32_t command, uint32_t control, uint32_t window);
uint32_t carbon_control_window(uint32_t control);
void s32_request_activation(void);
int s32_never_active(void);
void carbon_post_application_event(uint32_t kind);
void carbon_app_activated(void);
void carbon_show_application(int show);
void carbon_queue_forget_window(uint32_t window, int only_activation);
void carbon_script_key_change(int key);
void carbon_dump_windows(void);
int32_t carbon_dispatch(uint32_t event, uint32_t target);
uint32_t carbon_offscreen_port(int width, int height);
int carbon_target_handles(uint32_t target, uint32_t cls, uint32_t kind);
uint32_t carbon_modifiers(NSEventModifierFlags flags);
void carbon_request_quit(void);
uint32_t carbon_target_for_object(uint32_t object);
uint32_t carbon_target_new(uint32_t object, uint32_t parent);
void carbon_target_free(uint32_t target);
void carbon_target_set_parent(uint32_t target, uint32_t parent);
uint32_t carbon_target_parent(uint32_t target);
uint32_t carbon_target_object(uint32_t target);
void carbon_target_set_builtin(uint32_t target, int32_t (*fn)(uint32_t target, uint32_t event, void *data), void *data);
int carbon_target_valid(uint32_t target);
int32_t carbon_install_handler(uint32_t target, uint32_t proc, uint32_t count, const uint32_t *specs, uint32_t user,
                               int class_handler, uint32_t *out);
uint32_t carbon_handler_object(uint32_t call);
void carbon_dispose_window(uint32_t ref);
void carbon_invalidate_window(struct cwindow *w);
uint32_t carbon_main_device(void);

struct carbon_input {
    double h, v;
    uint32_t buttons;
    uint32_t modifiers;
    uint8_t keys[16];
    double click_time;
    double click_h, click_v;
    uint32_t click_count;
    double last_user_event;
};
struct carbon_input *carbon_input_state(void);
struct live_input {
    double h, v;
    uint32_t buttons, modifiers;
    uint8_t keys[16];
};
int s32_input_held(struct live_input *out);
int carbon_trace(void);
void carbon_settle_moves(void);
uint32_t carbon_live_buttons(void);
uint32_t carbon_live_modifiers(void);
void carbon_live_keys(uint8_t keys[16]);
int carbon_hot_key(uint32_t code, int down, uint32_t modifiers);
void carbon_input_note_event(uint32_t event);
int carbon_is_input_event(uint32_t event);

enum { TRACK_DOWN = 1, TRACK_UP = 2, TRACK_MOVED = 3, TRACK_DRAGGED = 4, TRACK_RELEASED = 5, TRACK_TIMEOUT = 6,
       TRACK_MODIFIERS = 7, TRACK_CANCEL = 8 };
struct track_event {
    int kind;
    double h, v;
    uint32_t modifiers;
    uint32_t event;
};
int carbon_track_next(int assume_pressed, double timeout, int keep_up, int watch_keys, struct track_event *out);
int carbon_queue_has_mouse_up(int remove);
void carbon_queue_remove_event(uint32_t event, int note);
int carbon_queue_cancel(int remove);
void carbon_pump(double wait);
int carbon_took_key(NSEvent *event);
void carbon_wake_main(void);
void carbon_post_quietly(id event, int at_start);
void carbon_watch_sleep(void);
void carbon_cocoa_event(id event, void (^send)(void));
int carbon_cocoa_waits(void);
void carbon_modal_window_gone(uint32_t window);
int carbon_windows_need_present(void);
int s32_cooperative_thread(void);
uint32_t carbon_current_event(void);

uint32_t carbon_mouse_event(uint32_t kind, double h, double v, uint32_t button, uint32_t modifiers, uint32_t clicks);
uint32_t carbon_key_event(uint32_t kind, uint8_t ch, uint32_t code, uint32_t modifiers, const uint16_t *unicode, int units);
void carbon_track_regions(double h, double v);

struct qrgn *wm_rgn_new(void);
void wm_rgn_free(struct qrgn *r);
void wm_rgn_rect(struct qrgn *r, const int16_t rect[4]);
void wm_rgn_clear(struct qrgn *r);
void wm_rgn_copy(struct qrgn *dst, const struct qrgn *src);
int wm_rgn_empty(const struct qrgn *r);
void wm_rgn_bounds(const struct qrgn *r, int16_t out[4]);
void wm_rgn_union(struct qrgn *dst, const struct qrgn *src);
void wm_rgn_diff(struct qrgn *dst, const struct qrgn *src);
void wm_rgn_sect(struct qrgn *dst, const struct qrgn *src);
void wm_rgn_sect_rect(struct qrgn *r, const int16_t rect[4]);
void wm_rgn_offset(struct qrgn *r, int dh, int dv);
int wm_rgn_contains(const struct qrgn *r, int v, int h);
int wm_rgn_read(uint32_t handle, struct qrgn *out);
void wm_rgn_write(uint32_t handle, const struct qrgn *r);
uint32_t wm_rgn_handle(const struct qrgn *r);
int wm_rgn_rects(const struct qrgn *r, int16_t (**out)[4]);
uint32_t wm_port_rec(uint32_t port);
void wm_port_rect(uint32_t port, int16_t out[4]);
void wm_vis_get(uint32_t port, struct qrgn *out);
void wm_vis_set(uint32_t port, const struct qrgn *r);
void wm_fill_rgb(uint32_t port, const struct qrgn *local, const uint16_t rgb[3]);
void wm_fill_pattern(uint32_t port, const struct qrgn *local, uint32_t pixpat);
void wm_fill_cg(uint32_t port, const struct qrgn *local, CGColorRef color);
void wm_clear(uint32_t port, const struct qrgn *local);
void wm_scroll(uint32_t port, const int16_t r[4], int dh, int dv, struct qrgn *exposed);
void wm_draw_picture(uint32_t port, uint32_t picture, const int16_t dst[4], const struct qrgn *clip);
void wm_port_fg_rgb(uint32_t port, const uint16_t rgb[3]);
uint32_t wm_copy_pixpat(uint32_t pixpat);
void wm_dispose_pixpat(uint32_t pixpat);
void wm_pixpat_to(uint32_t from, uint32_t to);

#endif
