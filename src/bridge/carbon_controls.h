#ifndef S32_CARBON_CONTROLS_H
#define S32_CARBON_CONTROLS_H

#import "carbon_ui.h"
#include "cf.h"
#include "ctl_qd.h"

#if __LP64__
enum {
    kEventControlApplyBackground = 5,
    kEventControlArbitraryMessage = 201,
    kControlSupportsNewMessages = 0x206f6b20,
    kControlDefProcPtr = 0,
    kControlDefObjectClass = 1,
};
#endif

void carbon_window_structure_origin(struct cwindow *w, double *left, double *top);

enum { ROLE_VIEW, ROLE_ROOT_VIEW, ROLE_CONTENT_VIEW, ROLE_ROOT_CONTROL, ROLE_WINDOW_PART, ROLE_FRAME_VIEW };

enum {
    MSG_DRAW = 0,
    MSG_TEST = 1,
    MSG_CALC_RGNS = 2,
    MSG_INIT = 3,
    MSG_DISPOSE = 4,
    MSG_POS = 5,
    MSG_THUMB = 6,
    MSG_DRAG = 7,
    MSG_AUTO_TRACK = 8,
    MSG_CALC_CNTL_RGN = 10,
    MSG_CALC_THUMB_RGN = 11,
    MSG_DRAW_THUMB_OUTLINE = 12,
    MSG_DRAW_GHOST = 13,
    MSG_CALC_BEST_RECT = 14,
    MSG_HANDLE_TRACKING = 15,
    MSG_FOCUS = 16,
    MSG_KEY_DOWN = 17,
    MSG_IDLE = 18,
    MSG_GET_FEATURES = 19,
    MSG_SET_DATA = 20,
    MSG_GET_DATA = 21,
    MSG_ACTIVATE = 22,
    MSG_SET_UP_BACKGROUND = 23,
    MSG_SUB_VALUE_CHANGED = 25,
    MSG_CALC_VALUE_FROM_POS = 26,
    MSG_TEST_NEW_MSG_SUPPORT = 27,
    MSG_SUB_CONTROL_ADDED = 28,
    MSG_SUB_CONTROL_REMOVED = 29,
    MSG_APPLY_TEXT_COLOR = 30,
    MSG_GET_REGION = 31,
    MSG_SET_CURSOR = 33,
    MSG_DRAG_ENTER = 38,
    MSG_DRAG_LEAVE = 39,
    MSG_DRAG_WITHIN = 40,
    MSG_DRAG_RECEIVE = 41,
    MSG_CONTEXTUAL_MENU_CLICK = 47,
    MSG_GET_CLICK_ACTIVATION = 48,
};

enum {
    F_GHOST = 1u << 0,
    F_EMBED = 1u << 1,
    F_FOCUS = 1u << 2,
    F_IDLE = 1u << 3,
    F_ACTIVATE = 1u << 4,
    F_TRACKING = 1u << 5,
    F_DATA = 1u << 6,
    F_SPECIAL_BG = 1u << 7,
    F_FOCUS_ON_CLICK = 1u << 8,
    F_CALC_BEST = 1u << 9,
    F_LIVE = 1u << 10,
    F_RADIO = 1u << 11,
    F_DRAG_DROP = 1u << 12,
    F_AUTO_TOGGLE = 1u << 14,
    F_GET_REGION = 1u << 17,
    F_FLATTEN = 1u << 19,
    F_SET_CURSOR = 1u << 20,
    F_CONTEXT_MENU = 1u << 21,
    F_CLICK_ACTIVATION = 1u << 22,
    F_IDLE_TIMER = 1u << 23,
    F_INVERTS_UPDOWN = 1u << 24,
    F_OPAQUE = 1u << 25,
    F_DOES_NOT_DRAW = 1u << 27,
    F_NO_SPECIAL_PARTS = 1u << 28,
    F_IGNORES_CLICKS = 1u << 29,
    F_HIVIEW_MASK = F_GHOST | F_EMBED | F_FOCUS_ON_CLICK | F_LIVE | F_RADIO | F_AUTO_TOGGLE | F_IDLE_TIMER |
                    F_INVERTS_UPDOWN | F_OPAQUE | F_DOES_NOT_DRAW | F_NO_SPECIAL_PARTS | F_IGNORES_CLICKS,
    F_HIVIEW_ONLY = F_OPAQUE | F_DOES_NOT_DRAW | F_NO_SPECIAL_PARTS | F_IGNORES_CLICKS,
};

enum { SIZE_NORMAL = 1 << 0, SIZE_SMALL = 1 << 1, SIZE_LARGE = 1 << 2, SIZE_MINI = 1 << 3, SIZE_AUTO = 1 << 4 };

struct ctl_data_req {
    int16_t part;
    uint32_t tag;
    uint32_t buffer;
    int32_t size;
    int32_t actual;
    int get;
};

struct ctl_kind {
    uint32_t code;
    const char *class_id;
    uint32_t features;
    int text_input;
    int sizes;
    int has_text;
    int16_t indicator;
    void (*init)(struct hiobject *v);
    void (*classic)(struct hiobject *v, int16_t variant);
    void (*dispose)(struct hiobject *v);
    void (*draw)(struct hiobject *v, CGContextRef cg, int16_t part);
    int16_t (*hit)(struct hiobject *v, CGPoint local);
    int (*part_rect)(struct hiobject *v, int16_t part, CGRect *local);
    int32_t (*data)(struct hiobject *v, struct ctl_data_req *r);
    int16_t (*focus)(struct hiobject *v, int16_t part, int everything);
    void (*changed)(struct hiobject *v, int what);
    int32_t (*handle)(struct hiobject *v, uint32_t event, uint32_t kind);
    CGRect (*text_box)(struct hiobject *v);
    int (*areas)(struct hiobject *v, CGRect out[2]);
};

enum { KIND_UNHANDLED_HIT = 0xFFFF0001u, KIND_HANDLE_KEY = 0xFFFF0002u };

enum { CHANGE_VALUE, CHANGE_RANGE, CHANGE_TITLE, CHANGE_FRAME, CHANGE_SUBVIEWS, CHANGE_STATE };

struct ctl_area {
    uint32_t ref;
    uint64_t id;
    struct qrgn *shape;
    int whole;
    int inside;
    struct hiobject *view;
    struct ctl_area *next;
};

extern const struct ctl_kind ctl_kind_view, ctl_kind_user_pane, ctl_kind_custom;

void bridge_carbon_controls_register(void);
void bridge_carbon_hiview_register(void);
void bridge_carbon_control_kinds_register(void);
void bridge_carbon_appearance_register(void);
void bridge_carbon_collections_register(void);
void ctl_kinds_init(void);

struct cview *ctl_view(struct hiobject *o);
struct hiobject *ctl_live(uint32_t ref);
struct cwindow *ctl_window(struct hiobject *v);
int ctl_compositing(struct hiobject *v);
void ctl_ensure(void);
struct hiclass *ctl_view_class(void);
const struct ctl_kind *ctl_kind_for_code(uint32_t code);
struct hiclass *ctl_class_for_kind(const struct ctl_kind *kind);
void ctl_register_kind(const struct ctl_kind *kind);
void ctl_set_kind(struct hiobject *v, const struct ctl_kind *kind);
int ctl_is_kind(struct hiobject *v, uint32_t code);
uint32_t ctl_features(struct hiobject *v);

struct hiobject *ctl_new(const struct ctl_kind *kind, const CGRect *frame, int visible);
int32_t ctl_place(struct hiobject *v, uint32_t window);
int32_t ctl_create(uint32_t window, uint32_t rect, const struct ctl_kind *kind, struct hiobject **out);
void ctl_show_new(struct hiobject *v);
struct hiobject *ctl_root_control(struct cwindow *w, int make);
int32_t ctl_embed(struct hiobject *c, struct hiobject *container);
void ctl_remove_from_superview(struct hiobject *v, int events);
int ctl_contains(struct hiobject *ancestor, struct hiobject *v);
int ctl_index_of(struct hiobject *v);
void carbon_views_create(struct cwindow *w);
int carbon_views_adopt(struct cwindow *w, struct hiobject *frame);
struct hiobject *ctl_canvas(struct cwindow *w); /* the view that the window's pixels belong to */
void carbon_views_destroy(struct cwindow *w);
void carbon_views_geometry(struct cwindow *w);
void carbon_cocoa_views_fit(NSView *content);

uint32_t ctl_event(uint32_t kind, struct hiobject *v);
int32_t ctl_send(uint32_t event, struct hiobject *v);
int32_t ctl_notify(uint32_t event, struct hiobject *v);
void ctl_notify_simple(uint32_t kind, struct hiobject *v);
int32_t ctl_cdef(struct hiobject *v, int16_t message, int32_t param);
int ctl_cdef_takes(struct hiobject *v, uint32_t feature);

int ctl_eff_visible(struct hiobject *v);
int ctl_eff_active(struct hiobject *v);
int ctl_eff_enabled(struct hiobject *v);
int ctl_drawable(struct hiobject *v);
uint16_t ctl_get_hilite(struct hiobject *v);

CGRect ctl_bounds(struct hiobject *v);
void ctl_set_frame(struct hiobject *v, CGRect frame);
void ctl_set_frame_hidden(struct hiobject *v, CGRect frame);
void ctl_window_shown(struct cwindow *w, int shown);
int ctl_on_screen(struct hiobject *v);
int32_t ctl_remove(struct hiobject *v);
struct hiobject *ctl_window_part(struct cwindow *w, int32_t id, CGRect frame, int enabled);
void carbon_window_part_shown(struct cwindow *w, int32_t id, int shown);
CGPoint ctl_local_to_window(struct hiobject *v, CGPoint p);
CGPoint ctl_window_to_local(struct hiobject *v, CGPoint p);
CGPoint ctl_event_to_window(struct hiobject *v, CGPoint p);
CGPoint ctl_window_to_event(struct hiobject *v, CGPoint p);
CGPoint ctl_event_to_local(struct hiobject *v, CGPoint p);
CGPoint ctl_local_to_event(struct hiobject *v, CGPoint p);
CGPoint ctl_global_to_window(struct cwindow *w, double h, double v);
CGPoint ctl_window_to_port(struct cwindow *w, CGPoint p);
CGPoint ctl_port_to_window(struct cwindow *w, CGPoint p);
uint32_t ctl_pixels_port(CGContextRef cg);
int ctl_optimal_known(struct hiobject *v, int16_t r[4], int16_t *baseline);
CGRect ctl_window_rect(struct hiobject *v);
CGRect ctl_visible_window_rect(struct hiobject *v);
void ctl_rect_to_qd(CGRect r, int16_t out[4]);
CGRect ctl_rect_from_qd(const int16_t r[4]);
int ctl_noncomp_space(struct hiobject *v);

void ctl_set_value(struct hiobject *v, int32_t value);
void ctl_set_minimum(struct hiobject *v, int32_t value);
void ctl_set_maximum(struct hiobject *v, int32_t value);
void ctl_set_view_size(struct hiobject *v, int32_t value);
void ctl_set_range(struct hiobject *v, int32_t value, int32_t minimum, int32_t maximum);
void ctl_set_title(struct hiobject *v, CFStringRef title);
int ctl_toggles_visibility(struct hiobject *v);
void ctl_radio_changed(struct hiobject *v);
void ctl_set_visible(struct hiobject *v, int visible, int draw);
void ctl_set_active(struct hiobject *v, int active);
void ctl_set_enabled(struct hiobject *v, int enabled);
void ctl_hilite(struct hiobject *v, int part);
void ctl_changed(struct hiobject *v, int16_t part);
void ctl_changed_later(struct hiobject *v, const CGRect *local);
void ctl_draw(struct hiobject *v, int16_t part);
void ctl_draw_window(struct cwindow *w);
void ctl_draw_in_port(struct hiobject *v, uint32_t port);
void ctl_update(struct cwindow *w, const struct qrgn *port_area);
void ctl_mark(struct hiobject *v, const CGRect *local, int add);
void ctl_mark_subtree(struct hiobject *v, const CGRect *local, int add);
void ctl_mark_region(struct hiobject *v, const struct qrgn *local, int add);
void ctl_mark_window_rect(struct cwindow *w, CGRect window);
void ctl_render(struct cwindow *w, struct hiobject *limit);
int ctl_needs_display(struct hiobject *v);
void ctl_erase_window_rect(struct cwindow *w, CGRect window);
uint32_t ctl_theme_state(struct hiobject *v);
int ctl_window_active(struct hiobject *v);

int16_t ctl_test(struct hiobject *v, CGPoint event_point, int check_state);
int32_t ctl_region(struct hiobject *v, int16_t part, struct qrgn *out_event);
int32_t ctl_shape(struct hiobject *v, int16_t part, struct qrgn *out_local);
int16_t ctl_handle_click(struct hiobject *v, CGPoint event_point, uint32_t modifiers, uint32_t action, uint32_t clicks);
int16_t ctl_track_indicator(struct hiobject *v, CGPoint event_point, uint32_t action);
int16_t ctl_standard_track(struct hiobject *v, CGPoint event_point, uint32_t modifiers, uint32_t action);
int32_t ctl_hit(struct hiobject *v, int16_t part, uint32_t modifiers, uint32_t clicks);
int32_t ctl_send_command(struct hiobject *v, uint32_t command, uint32_t modifiers);
int32_t ctl_send_menu_command(struct hiobject *v, uint32_t menu, uint16_t item, uint32_t modifiers);
int32_t ctl_simulate_click(struct hiobject *v, int16_t part, uint32_t modifiers, int16_t *out_part);
struct hiobject *ctl_find(struct cwindow *w, CGPoint window_point, int16_t *part, int need_active, int any_state);
struct hiobject *ctl_subview_hit(struct hiobject *v, CGPoint local, int deep);
struct hiobject *ctl_view_for_mouse(struct hiobject *start, CGPoint window_point);
int32_t ctl_click(struct hiobject *v, uint32_t mouse_event);
int32_t ctl_window_content_click(struct cwindow *w, uint32_t mouse_event, int *handled);
void ctl_call_action(struct hiobject *v, uint32_t action, int16_t part);
void ctl_auto_toggle(struct hiobject *v, int16_t part);

int32_t ctl_set_focus(struct cwindow *w, struct hiobject *v, int16_t part, int everything);
int32_t ctl_advance_focus(struct hiobject *root, int backward, int everything, int wrap);
struct hiobject *ctl_focus_of(struct cwindow *w);
int ctl_focus_everything_default(void);
uint32_t carbon_focus_view_target(uint32_t window);

int32_t ctl_get_data(struct hiobject *v, int16_t part, uint32_t tag, uint32_t buffer, int32_t size, int32_t *actual);
int32_t ctl_set_data(struct hiobject *v, int16_t part, uint32_t tag, uint32_t buffer, int32_t size);
int32_t ctl_data_fixed(struct ctl_data_req *r, void *value, int32_t length);
int32_t ctl_data_bytes(struct ctl_data_req *r, const void *bytes, int32_t length);
int32_t ctl_data_cfstring(struct ctl_data_req *r, CFStringRef *slot, int copy_mutable);
int32_t ctl_data_bool(struct ctl_data_req *r, int *flag);
int32_t ctl_data_u32(struct ctl_data_req *r, uint32_t *slot);
int32_t ctl_data_s16(struct ctl_data_req *r, int16_t *slot);
int32_t ctl_data_s32(struct ctl_data_req *r, int32_t *slot);
int32_t ctl_data_content(struct ctl_data_req *r, uint8_t content[10], int retain_on_get);
void ctl_content_retain(const uint8_t content[10]);
void ctl_content_release(uint8_t content[10]);
int16_t ctl_size_of(struct hiobject *v);
void ctl_set_size(struct hiobject *v, int16_t size);
const struct ctl_kind *ctl_unicode_text_kind(void);
void ctl_text_init_model(struct hiobject *v, CFStringRef text, int password, int classic);
int32_t ctl_send_to_all(uint32_t event, struct hiobject *v);

void ctl_layout_frame_changed(struct hiobject *v, CGRect old, CGRect now);
int ctl_layout_active(struct hiobject *v);

int ctl_theme_brush_rgb(int16_t brush, uint16_t rgb[3]);
void ctl_setup_background(struct hiobject *v, uint32_t port, int16_t depth, int color);
void ctl_setup_text_color(struct hiobject *v, uint32_t port, int16_t depth, int color);
CGColorRef ctl_text_color(struct hiobject *v);

void ctl_areas_motion(double h, double vv, uint32_t modifiers);
void ctl_areas_free(struct hiobject *v);

CFStringRef ctl_mac_roman(const uint8_t *p, size_t n);
void ctl_pstring(CFStringRef s, uint8_t out[256]);
int ctl_theme_brush_exists(int16_t brush);
uint32_t ctl_guest_call(const char *name, const uint32_t *args, int n, int *ok);
int ctl_menu_valid(uint32_t menu);
int ctl_menu_count(uint32_t menu);
CFStringRef ctl_menu_item_text(uint32_t menu, int item);
int16_t ctl_menu_id(uint32_t menu);
uint32_t ctl_menu_for_id(int16_t id);
uint32_t ctl_menu_item_command(uint32_t menu, int item);
void ctl_menu_check(uint32_t menu, int item, int on);
int ctl_menu_pop_up(uint32_t menu, CGPoint global_top_left, int item, int16_t *menu_id, int16_t *chosen);
void ctl_menu_retain(uint32_t menu);
void ctl_menu_release(uint32_t menu);

int ctl_is_text(struct hiobject *v);
CFStringRef ctl_text_get(struct hiobject *v);
void ctl_static_set_filter(uint32_t control, CFStringRef (*filter)(CFStringRef text));
void ctl_text_put(struct hiobject *v, CFStringRef text);
void ctl_text_draw_content(struct hiobject *v, CGContextRef cg);
int32_t ctl_text_index(struct hiobject *v, CGPoint local);
uint32_t ctl_text_object(struct hiobject *v);

struct ctl_txn_backend {
    uint32_t (*create)(struct hiobject *v, uint32_t frame_options);
    uint32_t (*create_field)(struct hiobject *v, CFStringRef text);
    void (*dispose)(struct hiobject *v, uint32_t txn);
    void (*draw)(struct hiobject *v, uint32_t txn, CGContextRef cg);
    int32_t (*handle)(struct hiobject *v, uint32_t txn, uint32_t event, uint32_t kind);
    void (*focus)(struct hiobject *v, uint32_t txn, int focused);
    CFStringRef (*copy_text)(uint32_t txn, int selected);
    int32_t (*put_text)(uint32_t txn, CFStringRef text, int selected);
    int (*selection)(uint32_t txn, int32_t sel[2], int set);
};

extern const struct ctl_txn_backend *ctl_txn_backend;
void ctl_set_txn_backend(const struct ctl_txn_backend *backend);

void ctl_image_set(struct hiobject *v, CGImageRef image);

uint32_t carbon_window_view_context(struct cwindow *w, CGPoint content, CGContextRef *out);
void carbon_window_erase_local(struct cwindow *w, const struct qrgn *local);
void ctl_show_default(uint32_t button, int on);
void carbon_window_back_color(struct cwindow *w, uint16_t rgb[3]);
void carbon_window_inval_local(struct cwindow *w, const struct qrgn *local);
int carbon_window_is_compositing(struct cwindow *w);
void carbon_window_mark_dirty(struct cwindow *w);
int carbon_toolbox_class_install(uint32_t class_ref, uint32_t target);
void carbon_toolbox_class_release(uint32_t class_ref);
uint32_t carbon_nib_find_control(uint32_t window, uint32_t signature, int32_t id);
int carbon_nib_set_text(uint32_t control, uint32_t tag, uint32_t size, uint32_t data);
int carbon_nib_set_image(uint32_t control, CGImageRef image);
void carbon_nib_draw_again(uint32_t control);
int carbon_nib_is_control(uint32_t control);
int32_t hiobject_default_handler(struct hiobject *o, uint32_t event);
int32_t ctl_view_builtin(uint32_t target, uint32_t event, void *data);
/* What an Interface Builder archive says about a control beyond its place, title and ID. The numbers are Controls.h's own. */
struct ctl_nib {
    int32_t value, minimum, maximum;
    uint32_t menu;
    int16_t thickness, text_align, text_offset, graphic_align, placement, content_type, content_id;
    int ticks, title_kind, primary, indeterminate, hidden, disabled;
    uint32_t features; /* of a user pane */
    uint32_t icon_creator, icon_type;
    int direction, ntabs;
    const struct ctl_nib_tab *tabs;
    const struct ctl_nib_column *columns;
    int ncolumns, hilite, selection, column_width, fixed_widths; /* of a data browser; hilite and selection are -1 if it doesn't say */
    CFStringRef class_id; /* of a view that a class of the program makes */
    uint32_t init_event;
};
struct ctl_nib_tab {
    CFStringRef name;
    int enabled;
    int16_t content_id;
};
struct ctl_nib_column {
    uint32_t property, type, flags;
    uint16_t minimum, maximum, order;
    CFStringRef title;
};
enum { CTL_NIB_TITLE_TEXT, CTL_NIB_TITLE_CHECK, CTL_NIB_TITLE_POPUP };
struct hiobject *ctl_nib_view(uint32_t window, struct hiobject *container, NSString *cls, const int16_t r[4],
                              CFStringRef title, uint32_t signature, int32_t id, uint32_t command, int size,
                              int justification, int default_button, int has_subviews, const struct ctl_nib *more);
void ctl_nib_configure(struct hiobject *v, const struct ctl_nib *n);
void db_nib_configure(struct hiobject *v, const struct ctl_nib *n);
void ctl_nib_appkit_click(uint32_t control, uint32_t command, uint32_t window);
struct hiobject *ctl_find_by_id(struct hiobject *start, uint32_t signature, int32_t id);
int32_t ctl_optimal(struct hiobject *v, int16_t r[4], int16_t *baseline);
int32_t ctl_create_and_place(uint32_t window, uint32_t rect, const struct ctl_kind *kind, CFStringRef title,
                             struct hiobject **out);
void ctl_create_finish(struct hiobject *v, uint32_t window);
int ctl_text_font_id(struct hiobject *v, int fallback);
void ctl_draw_text(struct hiobject *v, CGContextRef cg, CFStringRef text, CGRect box, int hflush, int vflush, int font,
                   int truncate);
int ctl_text_size(CFStringRef text, int font, double width, double *w, double *h, double *baseline);
OSStatus ctl_draw_popup_arrow(const HIRect *r, const HIThemePopupArrowDrawInfo *info, CGContextRef cg, HIThemeOrientation up);
void ctl_draw_button(struct hiobject *v, CGContextRef cg, CGRect r, ThemeButtonKind kind, int32_t value, uint32_t adornment,
                     CFStringRef title, int font, CGRect *label_out);
int32_t ctl_track_constraint(struct hiobject *v, uint32_t event, CGRect track, CGRect thumb, int vertical);

extern int ctl_tracing;

#endif
