#ifndef S32_MLTE_H
#define S32_MLTE_H

#import "carbon_controls.h"

#include <CoreText/CoreText.h>

enum {
    X_TEXT = 'TEXT',
    X_UTXT = 'utxt',
    X_RTF = 'RTF ',
    X_TXTN = 'txtn',
    X_PICT = 'PICT',
    X_MOOV = 'moov',
    X_SND = 'snd ',
};

enum {
    TE_CROSS_BOUNDARIES = -22003,
    TE_BAD_DEFAULT_FILE = -22005,
    TE_CANNOT_AUTOINDENT = -22006,
    TE_NO_MATCH = -22008,
    TE_TAG_INVALID = -22009,
    TE_SOME_TAGS_INVALID = -22010,
    TE_INVALID_RUN = -22011,
    TE_ECHO_COPY = -22014,
    TE_OUTSIDE_LINE = -22017,
    TE_OUTSIDE_FRAME = -22018,
    TE_DISABLED = -22019,
};

enum {
    O_GROW = 1 << 0,
    O_SHOW_WINDOW = 1 << 1,
    O_HSCROLL = 1 << 2,
    O_VSCROLL = 1 << 3,
    O_READONLY = 1 << 5,
    O_NO_SELECTION = 1 << 7,
    O_STYL = 1 << 8,
    O_NO_DRAG_PROCS = 1 << 10,
    O_WRAP_AT_VIEW = 1 << 11,
    O_DONT_DRAW_SEL_INACTIVE = 1 << 13,
    O_SINGLE_LINE = 1 << 14,
    O_DISABLE_DRAG = 1 << 15,
    O_MONOSTYLED = 1 << 17,
    O_FONT_SUBST = 1 << 22,
    O_NO_KEYBOARD_SYNC = 1 << 6,
    O_UNICODE_OUTPUT = 1 << 30,
};

enum { SB_WIDTH = 15 };

struct tattr {
    uint32_t tag, size;
    uint8_t *bytes;
};

struct tstyle {
    int16_t family;
    uint8_t face;
    int32_t size;
    uint16_t color[3];
    uint32_t encoding;
    CFTypeRef url;
    int nextras;
    struct tattr *extras;
};

struct tobj {
    uint32_t type;
    uint8_t *data;
    uint32_t size;
    int16_t width, height;
};

struct tspan {
    uint32_t len;
    UniChar *text;
    uint32_t *sid;
    struct tobj **obj;
};

struct tfontdef {
    int16_t script;
    int16_t family;
    int32_t size;
    uint8_t face;
    uint32_t encoding;
};

struct tline {
    uint32_t para, start, end, text_end;
    double top, height, ascent, descent, width, pen;
    int para_last;
    CTLineRef ct;
};

struct taction {
    CFStringRef name;
    uint32_t guest_name;
    int key, kind;
    uint32_t start, old_len, new_len;
    struct tspan old_span, new_span;
    uint32_t sel_before[2], sel_after[2];
    int undone, redone;
    struct taction **children;
    int nchildren;
};

enum { ACT_TEXT, ACT_STYLE, ACT_GROUP };

struct txn {
    uint32_t ref;
    UniChar *text;
    uint32_t *sid;
    struct tobj **obj;
    uint32_t len, cap;
    uint32_t sel[2], anchor;
    int has_ins, ins_style;
    uint32_t options, encoding_option, file_type;
    uint32_t line_dir, just, readonly, nuio, sel_on, inline_state, nowrap, kbsync, autoindent, refcon, flatten, subst,
        caret_inactive, sel_inactive, drag_off, single_undo, visb, sbev;
    int16_t tab_value;
    int8_t tab_type;
    int16_t margins[4];
    int has_line_dir_atsu, has_just_atsu, has_flush_atsu;
    uint32_t atsu_line_dir, atsu_just, atsu_flush, atsu_layout_options;
    CGContextRef cg;
    CGRect view, dest;
    double dest_height;
    int whole_window, framed, wrap_view;
    double scroll_v, scroll_h;
    uint32_t window, gworld;
    struct hiobject *owner;
    int field; /* the owner is an edit field, which draws and edits this text itself */
    int focused, sb_always;
    uint32_t vbar, hbar;
    uint32_t scroll_proc, scroll_refcon;
    int32_t reported[2][2];
    int has_reported[2];
    uint16_t bg[3];
    int echo;
    UniChar echo_char;
    struct taction **undo;
    int nundo;
    struct taction *typing;
    struct taction *group;
    CFStringRef group_name;
    uint32_t changes, text_count, style_count, all_count;
    CFMutableDictionaryRef group_counts;
    uint32_t name_mapper, name_mapper_data, key_mapper, menu_setup, menu_setup_data;
    uint32_t command_support;
    int spell;
    char *revert_path;
    int revert_kind;
    uint32_t target;
    uint32_t handlers[8];
    int nhandlers;
    uint32_t command_handler, target_handlers[4];
    int ntarget_handlers;
    struct hiobject *ax;
    struct tline *lines;
    int nlines;
    int layout_valid;
    double text_width, text_height;
    int nfonts;
    struct tfontdef fonts[8];
    int last_click_count;
    double last_click_time, last_click_h, last_click_v;
    struct txn *next;
};

extern struct txn *mlte_objects;
extern uint32_t mlte_init_flags;

struct txn *txn_of(uint32_t ref);
struct tstyle *style_at(int id);
int style_intern(const struct tstyle *s);
int default_style(struct txn *t);
int style_for_insert(struct txn *t, uint32_t at);
void span_free(struct tspan *s);
void span_copy(struct txn *t, uint32_t start, uint32_t end, struct tspan *out);
void span_from_text(struct tspan *out, const UniChar *text, uint32_t n, int sid);
void txn_replace(struct txn *t, uint32_t start, uint32_t end, const struct tspan *with);
uint32_t txn_clamp(struct txn *t, uint32_t offset);
int is_break(UniChar c);

void layout_invalidate(struct txn *t);
void layout_ensure(struct txn *t);
CGRect text_area(struct txn *t);
CGRect vbar_rect(struct txn *t);
CGRect hbar_rect(struct txn *t);
void txn_offset_point(struct txn *t, uint32_t offset, CGPoint *out);
uint32_t txn_point_offset(struct txn *t, CGPoint p);
int txn_line_of(struct txn *t, uint32_t offset);
void txn_scroll_by(struct txn *t, double dv, double dh, double *moved_v, double *moved_h);
void txn_show_offset(struct txn *t, uint32_t offset);
void txn_after_change(struct txn *t);
void txn_redraw(struct txn *t);
void txn_draw(struct txn *t, uint32_t port, int selection, int scrollbars, const CGRect *clip);
void txn_sync_scrollbars(struct txn *t);
void txn_make_scrollbars(struct txn *t);
void txn_drop_scrollbars(struct txn *t);
CTFontRef style_font(const struct tstyle *s, int *synthetic_bold);
uint32_t txn_word_start(struct txn *t, uint32_t at);
uint32_t txn_word_end(struct txn *t, uint32_t at);
void mlte_layout_register(void);
int mlte_style_from_atsu(uint32_t atsu, int base);
void mlte_view_draw(uint32_t ref, CGContextRef cg);
void mlte_follow_owner(struct txn *t);

int32_t tsm_text_bytes(CFStringRef s, uint8_t *out, uint32_t max, uint32_t *length, uint32_t *encoding);
CFStringRef txn_const(int index);
uint32_t txn_const_guest(int index);
enum { C_TYPING, C_CUT, C_PASTE, C_CLEAR, C_FONT, C_COLOR, C_SIZE, C_STYLE, C_ALIGN_LEFT, C_ALIGN_CENTER, C_ALIGN_RIGHT,
       C_DROP, C_MOVE, C_FEATURE, C_VARIATION, C_GLYPH, C_POSITION, C_UNDO_LAST, C_COUNT_TEXT, C_COUNT_STYLE, C_COUNT_ALL,
       C_DOC_TITLE, C_DOC_COMPANY, C_DOC_SUBJECT, C_DOC_AUTHOR, C_DOC_KEYWORDS, C_DOC_COMMENT, C_DOC_EDITOR,
       C_DOC_CREATION, C_DOC_MODIFICATION, C_DOC_COPYRIGHT, C_OPT_TYPE, C_OPT_ENCODING, C_TYPE_PLAIN, C_TYPE_MLTE,
       C_TYPE_RTF, C_TYPE_QT, C_COUNT };

CFDataRef mlte_rtf_write(struct txn *t, uint32_t start, uint32_t end, CFDictionaryRef attributes);
int mlte_rtf_read(struct txn *t, const uint8_t *bytes, size_t n, struct tspan *out, CFDictionaryRef *attributes);

#endif
