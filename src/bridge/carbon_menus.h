#ifndef S32_CARBON_MENUS_H
#define S32_CARBON_MENUS_H

#import "carbon_ui.h"

struct menu;

struct help_content {
    int set;
    uint8_t rec[534];
    CFStringRef strings[2];
};

struct mitem {
    CFStringRef text;
    int pstring;
    CFAttributedStringRef attributed;
    uint32_t encoding;
    uint32_t attributes;
    uint16_t key;
    uint16_t vkey;
    int16_t glyph;
    uint8_t modifiers;
    uint8_t special;
    uint8_t key_vkey;
    uint8_t dash;
    uint8_t mark;
    uint8_t style;
    int16_t icon;
    uint8_t icon_type;
    uint32_t icon_handle;
    uint32_t command;
    struct menu *sub;
    uint32_t sub_seq;
    int16_t sub_id;
    int has_sub_id;
    int16_t font_id;
    CTFontRef font;
    uint32_t indent;
    uint32_t refcon;
    struct property *props;
    int nprops;
    int invalid;
    struct help_content help;
    CFStringRef view_class;
    uint32_t view_init;
    uint32_t views[3];
    int32_t family;
    int16_t face_style;
    int font_menu;
    int temporary;
};

struct menu {
    struct hiobject *obj;
    uint32_t ref;
    int16_t id;
    CFStringRef title;
    uint32_t title_icon_type;
    uint32_t title_icon;
    uint32_t attributes;
    int enabled;
    int16_t width, height;
    int size_invalid;
    int pop_up_sized;
    int16_t font_id;
    uint16_t font_size;
    CTFontRef font;
    uint32_t refcon;
    struct property *props;
    int nprops;
    struct mitem *items;
    int nitems, capacity;
    struct menu **hier;
    int nhier;
    int bar_invalid;
    int needs_enabling;
    int commands_known;
    int from_nib;
    uint32_t def_type;
    uint32_t def_proc;
    CFStringRef def_class;
    uint32_t def_init;
    uint32_t content_views[3];
    struct help_content title_help;
    uint32_t title_help_proc;
    uint32_t item_help_proc;
    uint32_t font_generation;
    int16_t font_first_id;
    int font_options;
    int font_submenus;
    int open;
    int window_menu;
    int16_t pending_selection;
    void *image;
    void *host;
    void *cocoa;
    struct menu *next;
};

enum { SESSION_BAR = 1, SESSION_POPUP = 2, SESSION_CONTEXT = 3 };

struct frame {
    struct menu *m;
    double top, left;
    int level;
    int has_bounds;
    double bounds[4];
    int has_virtual;
    int32_t virtual_top, virtual_bottom;
    int custom_find;
    int hilited;
    int found_under, found_selected;
    double found_rect[4];
};

struct session {
    int kind;
    int host;
    struct menu *root;
    struct frame open[16];
    int nopen;
    struct menu *populated[64];
    int npopulated;
    struct menu *opened[64];
    int nopened;
    struct menu *under_menu;
    int under_item;
    struct menu *under_title;
    int cancelled;
    uint32_t reason;
    struct menu *chosen_menu;
    int chosen_item;
    int popup_item;
    double popup_top, popup_left;
};

struct menu *menu_from_ref(uint32_t ref);
struct mitem *menu_item(struct menu *m, uint32_t index);
struct menu *menu_all(void);
struct menu *menu_root(void);
struct menu *menu_application(void);
struct menu *menu_new(int16_t id, uint32_t attributes);
struct menu *menu_handle(int16_t id);
struct menu *menu_submenu(struct mitem *it);
struct menu *menu_top(int index);
int menu_top_count(void);
int menu_is_top(struct menu *m);
int menu_top_index(struct menu *m);
void menu_retain(struct menu *m);
void menu_release(struct menu *m);
int menu_append(struct menu *m, CFStringRef text, uint32_t attributes, uint32_t command);
void menu_set_submenu(struct menu *m, struct mitem *it, struct menu *sub);
void menu_set_title(struct menu *m, CFStringRef title);
void menu_set_key(struct mitem *it, uint16_t key);
CFStringRef menu_copy_item_text(struct menu *m, struct mitem *it);
CFDictionaryRef menu_copy_item_look(struct menu *m, struct mitem *it);
CFStringRef menu_application_name(void);
int menu_item_separator(struct mitem *it);
uint32_t menu_item_attributes(struct mitem *it);
int menu_item_height(struct menu *m, int index);
void menu_set_sub_id(struct mitem *it, int16_t id);
uint16_t menu_shown_key(struct mitem *it);
int menu_item_shown(struct menu *m, int index, uint32_t modifiers);
int menu_item_choosable(struct menu *m, int index);
int menu_item_choosable_alternate(struct menu *m, int index);
uint32_t menu_matching_key(struct mitem *it, int *is_virtual);
void menu_calc_size(struct menu *m);
void menu_invalidate_bar(void);
void menu_top_changed(struct menu *m);
void menu_item_changed(struct menu *m, struct mitem *it);
void menu_insert(struct menu *m, int16_t before);
void menu_set_bar(uint32_t handle);
uint32_t menu_bar_handle(struct menu **menus, int n);
int menu_bar_height(void);
int menu_bar_edge(void);
uint32_t menu_event(uint32_t kind, struct menu *m, uint32_t context);
int32_t menu_send(uint32_t event, struct menu *m, uint32_t options);
int32_t menu_send_populate(struct menu *m, uint32_t context, uint32_t command, int has_command);
void menu_help_dispose(struct help_content *h);

uint32_t menu_display_modifiers(void);
int menu_find_command(struct menu *start, uint32_t command, struct menu **out);
int menu_guest_part(struct menu *m);
int menu_matching_key_present(struct mitem *it);
int menu_item_takes_key(struct menu *m, int index, NSEvent *native);
void menu_dispose_bar_handle(uint32_t h);
void menu_delete_item(struct menu *m, int index);
struct mitem *menu_insert_text(struct menu *m, int after, CFStringRef text);
void menu_set_item_text(struct menu *m, struct mitem *it, CFStringRef text);
void menu_raise_item(struct menu *m, int from, int to);
void menu_delete_id(int16_t id);
int menu_bar_visible(void);

struct session *menu_session(void);
struct session *menu_session_begin(int kind, struct menu *root, int host);
int menu_session_open(struct session *s, struct menu *m, double top, double left, int level);
void menu_session_close_from(struct session *s, int level);
void menu_session_leave_item(struct session *s);
void menu_session_target(struct session *s, struct menu *m, int index, int level);
int32_t menu_session_finish(struct session *s, int choose);
void menu_session_end_now(struct session *s, uint32_t reason);
uint32_t menu_session_context(struct menu *m);
void menu_frame_rect(struct frame *f, double out[4]);
void menu_item_rect(struct frame *f, int index, double out[4]);
void menu_prepare_for_display(struct menu *m);
void menu_post_choice(struct menu *m, int index);
int32_t menu_pop_up(struct menu *m, double top, double left, int item, int kind, int *help_chosen);
int32_t menu_cancel_tracking(struct menu *root, uint32_t reason);
void menu_session_note_change(struct menu *m, struct mitem *it);
void menu_track_dispose(struct menu *m);
void menu_track_register(void);
void carbon_menu_draw_bar(void);
int carbon_menu_bar_visible(void);

int menu_host_available(void);
int menu_host_installed(void);
void menu_host_refresh_bar(void);
void menu_host_idle(void);
void menu_host_refresh_menu(struct menu *m);
void menu_host_dispose(struct menu *m);
void menu_host_cancel(void);
int32_t menu_host_pop_up(struct menu *m, double frame_top, double left, double top, int item, int kind, int *help_chosen);
void menu_mirror_note_change(struct menu *m);
NSMenu *carbon_menu_dock_menu(void);
NSString *menu_help_tip(struct menu *m, int index);
NSString *menu_key_text(uint32_t key);
NSEventModifierFlags menu_key_mask(uint8_t modifiers);

double menu_item_text_width(struct menu *m, struct mitem *it);
double menu_item_key_width(struct mitem *it);
double menu_item_width(struct menu *m, struct mitem *it);
int16_t menu_item_custom_size(struct menu *m, int index, int height);
int menu_drawn_builtin(struct menu *m, uint32_t event);
int menu_draws_items(struct menu *m);
void menu_drawn_titles(struct menu *m, NSArray *items);

void menu_cocoa_changed(struct menu *m);
void menu_cocoa_disposed(struct menu *m);
void menu_cocoa_register(void);

int32_t menu_builtin_event(struct menu *m, uint32_t event);
int menu_custom(struct menu *m);
int32_t menu_def_size(struct menu *m, uint32_t event);
void menu_def_dispose(struct menu *m);
void menu_def_opened(struct session *s, struct frame *f);
void menu_def_closed(struct menu *m);
int menu_def_find_item(struct frame *f, double h, double v);
void menu_def_hilite(struct session *s, struct frame *f);
void menu_def_flash(struct frame *f, int item, int times);
void menu_def_size_for_pop_up(struct menu *m);
void menu_def_draw_items(struct menu *m);
void menu_views_dispose(struct menu *m);
void menu_item_views_dispose(struct mitem *it);
int menu_registered_definition(int16_t proc, uint32_t spec[3]);
int32_t menu_apply_definition(struct menu *m, const uint32_t spec[3]);

enum { kMenuBarShownEvent = 2000, kMenuBarHiddenEvent = 2001 };
int carbon_menu_bar_height(void);
int carbon_menu_bar_hit(double h, double v);

#endif
