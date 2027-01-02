#ifndef S32_ATSUI_INTERNAL_H
#define S32_ATSUI_INTERNAL_H

#include <ApplicationServices/ApplicationServices.h>
#include <CoreText/CoreText.h>
#include <stdint.h>

enum {
    STYLE_MAGIC = 0x41535459,
    LAYOUT_MAGIC = 0x414c4159,
};

#define TEXT_EDGE 0xFFFFFFFFu

struct attribute {
    uint32_t tag;
    uint32_t size;
    uint8_t *value;
};

struct attributes {
    struct attribute *items;
    int count;
};

struct feature {
    uint16_t type, selector;
};

struct variation {
    uint32_t axis;
    int32_t value;
};

struct style {
    uint32_t magic;
    struct attributes attributes;
    uint32_t refcon;
    struct feature *features;
    int feature_count;
    struct variation *variations;
    int variation_count;
};

struct run {
    uint32_t length;
    uint32_t style;
};

struct line_controls {
    uint32_t start;
    struct attributes controls;
};

struct tab {
    int32_t position;
    uint16_t type;
};

void atsu_forget_others(uint32_t style);

struct glyph_record {
    uint16_t glyph;
    uint32_t flags, offset, style;
    double x, y;
    uint32_t direct; /* as ATSLayoutRecord has them */
};

/* A line the program's layout callbacks have seen; it stays until the layout's cache is cleared */
struct laid_line {
    uint32_t start, end;
    struct glyph_record *glyphs;
    int count, changed;
    double width;
    struct laid_line *next;
};

struct layout {
    uint32_t magic;
    uint32_t text, offset, length, total;
    uint32_t text_handle;
    int placed;
    struct run *runs;
    int run_count;
    struct attributes controls;
    int transient;
    uint32_t refcon;
    struct line_controls *lines;
    int line_count;
    uint32_t *breaks;
    int break_count;
    struct tab *tabs;
    int tab_count;
    uint32_t highlight_method;
    uint8_t unhighlight[20];
    struct laid_line *laid;
};

enum { CONTAINER_MAGIC = 0x41545343 };

struct container {
    uint32_t magic;
    CFURLRef url;
    CGFontRef memory;
    int activated;
};

struct look {
    CTFontRef font;
    int synthetic;
    int underline;
    int colored;
    CGFloat rgba[4];
};

struct placement {
    double flush;
    double angle;
};

struct attribute *atsu_find_attribute(const struct attributes *a, uint32_t tag);
void atsu_set_attribute(struct attributes *a, uint32_t tag, const void *value, uint32_t size);
void atsu_clear_attributes(struct attributes *a);
void atsu_copy_attributes(struct attributes *to, const struct attributes *from);
int atsu_attribute_u32(const struct attributes *a, uint32_t tag, uint32_t *out);
int atsu_attribute_flag(const struct attributes *a, uint32_t tag);
struct style *atsu_style_of(uint32_t handle);
struct layout *atsu_layout_any(uint32_t handle);
struct layout *atsu_layout_of(uint32_t handle);
int32_t atsu_layout_error(uint32_t handle);
uint32_t atsu_new_style(void);
uint32_t atsu_new_layout(void);
int32_t atsu_check_values(uint32_t count, uint32_t tags, uint32_t sizes, uint32_t values, int controls);
int32_t atsu_set_values(struct attributes *a, uint32_t count, uint32_t tags, uint32_t sizes, uint32_t values, int controls);
int32_t atsu_get_value(const struct attributes *a, uint32_t tag, uint32_t expected, uint32_t out, uint32_t actual,
                       const void *fallback, uint32_t fallback_size);
void atsu_set_text(struct layout *l, uint32_t text, uint32_t offset, uint32_t length, uint32_t total);
uint32_t atsu_style_at(const struct layout *l, uint32_t index);
void atsu_style_look(uint32_t handle, struct look *out);
CFDictionaryRef atsu_run_attributes(uint32_t handle, const CGFloat *fallback, CTFontRef *font_out);
uint32_t atsu_layout_text(const struct layout *l);
int32_t atsu_line_range(const struct layout *l, uint32_t offset, uint32_t length, uint32_t *start, uint32_t *count);
double atsu_fixed_value(uint32_t v);
uint32_t atsu_to_fixed(double v);
CTLineRef atsu_make_line_with(const struct layout *l, uint32_t start, uint32_t count, const CGFloat *fallback,
                              int controls);
CTLineRef atsu_make_line(const struct layout *l, uint32_t start, uint32_t count, const CGFloat *fallback);
void atsu_line_around(const struct layout *l, uint32_t offset, uint32_t *start, uint32_t *end);
CTLineRef atsu_make_piece(const struct layout *l, uint32_t start, uint32_t count, const CGFloat *fallback,
                          struct placement *p);
double atsu_line_metrics(const struct layout *l, uint32_t start, CTLineRef line, double *ascent, double *descent);
double atsu_offset_x(const struct layout *l, uint32_t line_start, CTLineRef line, uint32_t offset);
int32_t atsu_text_box(const struct layout *l, uint32_t x, uint32_t y, uint32_t offset, uint32_t length, int16_t r[4],
                      double *ox, double *oy);
void atsu_font_metrics(CTFontRef font, double *ascent, double *descent);
int32_t atsu_get_control(const struct layout *l, const struct attributes *line, uint32_t offset, uint32_t tag,
                         uint32_t expected, uint32_t out, uint32_t actual);
void atsu_caret(const struct layout *l, uint32_t offset, uint32_t out);
void atsu_place(const struct layout *l, uint32_t start, CTLineRef line, struct placement *p);
CGRect atsu_image_box(CTLineRef line, const struct placement *p, int typographic);
void atsu_pen_origin(uint32_t x, uint32_t y, double *ox, double *oy);
void atsu_draw_in_context(CGContextRef g, CTLineRef line, const struct placement *p, double x, double y);
void atsu_draw_in_port(uint32_t port, CTLineRef line, const struct placement *p, double x, double y);
int atsu_font_path(uint32_t font, char *out, size_t size);
int atsu_covered(CTFontRef font, const UniChar *text, uint32_t i, uint32_t n, uint32_t *step);
const struct attributes *atsu_line_controls(const struct layout *l, uint32_t start);
void atsu_free_style_extras(struct style *s);
void atsu_free_layout_extras(struct layout *l);
void atsu_forget_laid(struct layout *l);
uint32_t atsu_changed_glyphs(uint32_t handle, uint32_t start, uint32_t count, struct placement *p);
CTFontRef atsu_apply_font_settings(const struct style *s, CTFontRef font);
void atsu_fallback_cascade(uint32_t object, CFMutableDictionaryRef attributes);

#endif
