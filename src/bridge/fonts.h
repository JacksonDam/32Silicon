#ifndef S32_FONTS_H
#define S32_FONTS_H

#include <CoreText/CoreText.h>
#include <stdint.h>

enum { FONT_BOLD = 1, FONT_ITALIC = 2, FONT_UNDERLINE = 4, FONT_OUTLINE = 8, FONT_SHADOW = 16, FONT_CONDENSE = 32, FONT_EXTEND = 64 };

uint32_t s32_font_family_encoding(int16_t id);
int s32_font_valid(uint32_t font);
int s32_font_style(uint32_t font);
uint32_t s32_font_for_family(int16_t family, int style, int *intrinsic);
int s32_font_family_assigned(int16_t family);
uint32_t s32_font_restyled(uint32_t font, int style, int *intrinsic);
uint32_t s32_font_system(void);
uint32_t s32_font_from_ctfont(CTFontRef font);
void s32_font_retire(uint32_t font);
CTFontRef s32_font_create(uint32_t font, double size, int synthetic);
const UniChar *s32_mac_roman(void);
int s32_device_width(CFDataRef hdmx, int size, CGGlyph glyph);
int16_t s32_font_app_family(void);
int16_t s32_font_sys_family(void);
int s32_font_default_size(void);
int s32_font_installed(CFStringRef name);
CFArrayRef s32_fonts_with_unlisted(CFArrayRef names, int by_family);
CTFontRef s32_font_named(CFStringRef name, double size, const CGAffineTransform *matrix);
CTFontRef s32_font_described(CTFontDescriptorRef descriptor, double size);
void s32_font_guard_register(void);
int s32_font_files(const char *path, CFMutableArrayRef out);
CFStringRef s32_font_family_copy_name(int16_t id);
int16_t s32_font_family_named(CFStringRef name);
struct s32_glyph {
    int width, height, x, y, advance;
    uint8_t *bits;
};
int s32_glyph_bitmap(int16_t family, int face, int size, uint8_t ch, struct s32_glyph *out);
void s32_qd_text_register(void);
void s32_atsui_register(void);
void atsui_more_register(void);
void atsfont_register(void);
int s32_font_family_instance(uint32_t font, int16_t *family, int *style);
int s32_font_list(uint32_t **refs);
uint32_t s32_font_list_changes(void);
int s32_font_family_list(int16_t **ids);
uint32_t s32_font_generation(uint32_t font, int16_t family, int which);

#endif
