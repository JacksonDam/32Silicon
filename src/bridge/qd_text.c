#include <ApplicationServices/ApplicationServices.h>
#include <CoreText/CoreText.h>

#include "fonts.h"
#include "qd_internal.h"
#include "qt_internal.h"

#include <math.h>
#include <pthread.h>
#include <stdlib.h>

enum {
    TEXT_NOT = 4,
    TEXT_PATTERN = 8,
    TEXT_COPY = 0,
    TEXT_OR = 1,
    TEXT_XOR = 2,
    TEXT_BIC = 3,
    TEXT_BLEND = 32,
    TEXT_GRAYISH = 49,
    TEXT_HILITE = 50,
};

struct glyph_bits {
    int ready, left, top, width, height;
    uint8_t *rows;
};

struct extras {
    const char *family;
    double outline, shadow, spread;
    int bold;
};

struct qd_font {
    uint32_t ref;
    int size, synthetic, mode;
    CTFontRef font;
    int ascent, descent, leading, widest;
    CGGlyph glyphs[256];
    CTFontRef draw[256];
    double advances[256];
    int widths[256];
    struct glyph_bits bits[256];
    int strike;
    const struct extras *extras;
    struct qd_font *next;
};

static const struct bitmap_size {
    const char *name;
    int size, ascent, descent, widest, leading;
    const char *widths;
} bitmap_sizes[] = {
    {"Geneva", 9, 10, 2, 12, 0, NULL},
    {"Geneva", 10, 10, 2, 11, 1, NULL},
    {"Geneva", 12, 12, 3, 15, 1, NULL},
    {"Geneva", 14, 14, 4, 15, 1, NULL},
    {"Geneva", 18, 18, 4, 18, 1, NULL},
    {"Geneva", 20, 20, 4, 25, 0, NULL},
    {"Geneva", 24, 22, 6, 25, 1, NULL},
    {"Monaco", 9, 9, 2, 6, 0, NULL},
    {"Monaco", 10, 10, 3, 6, 0, NULL},
    {"Monaco", 12, 12, 3, 7, 1, NULL},
    {"Monaco", 14, 14, 3, 8, 0, NULL},
    {"Helvetica", 9, 8, 2, 9, 1,
     "2335586233453333555555555533555596666657635657676766566866533345355555355225275555353556555323556666"
     "6765555555555522335555555555535553557783359765555546853337855365556559566798593322545625335553239666"
     "663333777766623334333335"},
    {"Helvetica", 10, 9, 2, 10, 1,
     "23466972334633336666666666336665:7777767725768787877677966633336356566366225286666353657555323667777"
     "787555555566663333666666666663666456889335:86666665786344896636566666:6778:96:442265572633556323:777"
     "773333888888833335333334"},
    {"Helvetica", 12, 10, 3, 12, 1, NULL},
    {"Helvetica", 14, 11, 3, 14, 1, NULL},
    {"Helvetica", 18, 14, 4, 18, 0, NULL},
    {"Helvetica", 24, 20, 5, 24, 0, NULL},
    {"Times-Roman", 9, 8, 2, 9, 1,
     "2345577233553333555555555533555486666556634658665665566866533345345444355335375554343456554424566665"
     "6664444444444433335555554444535553457783358665555556853237654365556559566686594433545635335553349767"
     "663333667677733333333335"},
    {"Times-Roman", 10, 9, 2, 10, 1,
     "3345588233563333555555555533656497677667734769776776677977633335345444355335385554343557554424577776"
     "777444444444443333555555555553555355889335976666565786333875436555655:5777975:443365572533665334:767"
     "663333778777733433333335"},
    {"Times-Roman", 12, 9, 3, 12, 0, NULL},
    {"Times-Roman", 14, 12, 3, 14, 0, NULL},
    {"Times-Roman", 18, 14, 4, 18, 1, NULL},
    {"Times-Roman", 24, 18, 6, 24, 0, NULL},
    {"Courier", 9, 8, 2, 8, 1,
     "5555555555555555555555555555555555555555555555555555555555555555555555555555555555555555555555555555"
     "5555555555555555555555555555555555557785555565555546853557555565556555555555555555545555555555555555"
     "555555557555555555555555"},
    {"Courier", 10, 9, 2, 9, 1,
     "6666666666666666666666666666666666666666666666666666666666666666666666666666666666666666666666666666"
     "6666666666666666666666666666666666668896656666666657863668666665656666666666666666656666666666666666"
     "666666668666666666666665"},
    {"Courier", 12, 10, 2, 11, 0, NULL},
    {"Courier", 14, 11, 3, 12, 1, NULL},
    {"Courier", 18, 13, 4, 16, 1, NULL},
    {"Courier", 24, 17, 5, 21, 1, NULL},
    {"Symbol", 9, 10, 3, 8, 0,
     "3375577433553533555555555533555457666676736768777755664767638365465554546365555555554566565424500000"
     "0000000000000000000000000000662526577779969645455654555596867679777776666666767788556669959544777644"
     "444444447426663333334440"},
    {"Symbol", 10, 9, 2, 10, 0,
     "337568754456262355555555553376656868768683777:878766685979637375575655666466666565565688575525600000"
     "000000000000000000000000000067363757777::6:646466755666696:787898888877777778788:963766;:6:673889744"
     "444455558337774444445550"},
    {"Symbol", 12, 13, 4, 12, 0, NULL},
    {"Symbol", 14, 12, 3, 15, 0, NULL},
    {"Symbol", 18, 18, 6, 18, 0, NULL},
    {"Symbol", 24, 23, 8, 24, 0, NULL},
};

static const struct extras extras[] = {
    {NULL, 1, 2, 1, 1},
    {"Helvetica", 0.0667, 0.08, 0.08, 1},
    {"Times", 0.0667, 0.08, 0.08, 1},
    {"Symbol", 0.0667, 0.08, 0.08, 0},
    {"Skia", 0.0667, 0.08, 0.08, 0},
    {"Cochin", 0.0667, 0.08, 0.08, 0},
    {"Lucida Grande", 0, 0, 0, 0},
    {"Futura", 0, 0, 0, 0},
    {"Optima", 0, 0, 0, 0},
    {"Zapf Dingbats", 0, 0, 0, 0},
    {"Gill Sans", 0, 0, 0, 0},
    {"Herculanum", 0, 0, 0, 0},
    {"Papyrus", 0, 0, 0, 0},
    {"Marker Felt", 0, 0, 0, 0},
    {"Didot", 0, 0, 0, 0},
    {"American Typewriter", 0, 0, 0, 0},
    {"Big Caslon", 0, 0, 0, 0},
};

enum { ELLIPSIS = 0xC9, TRUNC_MIDDLE = 0x4000, TRUNC_ERR = -1, BREAK_WORD = 0, BREAK_CHAR = 1, BREAK_OVERFLOW = 2 };
enum { SMOOTH, ALIASED, BITMAPS };
enum { ANTIALIAS_DEFAULT_MIN = 12, BITMAP_ALWAYS_SIZE = 10, NOT_REACHED = -0x10000, NO_OUTLINE = -32615 };
enum { NO_SCALE = 0x00010001, NATURAL_SCALE = 0x01000100, WIDTH_TABLE_BYTES = 2048 };

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct qd_font *fonts;
static int fract_enable;
static int outline_preferred;
static int antialias = 1, antialias_min = ANTIALIAS_DEFAULT_MIN;
static int preserve_glyph, fscale_disable;
static uint32_t last_fond, width_list, width_table, swap_record;
static int32_t last_sp_extra;

static uint32_t be16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static uint32_t be32(const uint8_t *p) { return be16(p) << 16 | be16(p + 2); }

int s32_device_width(CFDataRef hdmx, int size, CGGlyph glyph)
{
    if (!hdmx || CFDataGetLength(hdmx) < 8) return -1;
    const uint8_t *p = CFDataGetBytePtr(hdmx);
    size_t length = (size_t)CFDataGetLength(hdmx), count = be16(p + 2), record = be32(p + 4);
    for (size_t i = 0; i < count && 8 + (i + 1) * record <= length; ++i) {
        const uint8_t *r = p + 8 + i * record;
        if (r[0] == size) return (size_t)glyph + 2 < record ? r[2 + glyph] : -1;
    }
    return -1;
}

static int widest_advance(CTFontRef font, int size)
{
    CFDataRef hhea = CTFontCopyTable(font, kCTFontTableHhea, kCTFontTableOptionNoOptions);
    int widest = 0;
    if (hhea && CFDataGetLength(hhea) >= 12)
        widest = (int)ceil((double)be16(CFDataGetBytePtr(hhea) + 10) * size / CTFontGetUnitsPerEm(font) - 0.0001);
    if (hhea) CFRelease(hhea);
    return widest;
}

static const uint8_t *strike_of(CFDataRef bloc, int size)
{
    if (!bloc || CFDataGetLength(bloc) < 8) return NULL;
    const uint8_t *p = CFDataGetBytePtr(bloc);
    uint32_t n = be32(p + 4);
    for (uint32_t i = 0; i < n && 8 + 48 * (CFIndex)(i + 1) <= CFDataGetLength(bloc); ++i) {
        const uint8_t *s = p + 8 + 48 * i;
        if (s[44] == size && s[45] == size && s[46] == 1) return s;
    }
    return NULL;
}

static int strike_glyph(CFDataRef bloc, CFDataRef bdat, const uint8_t *strike, CGGlyph glyph, struct glyph_bits *out,
                        int *advance)
{
    const uint8_t *base = CFDataGetBytePtr(bloc), *data = CFDataGetBytePtr(bdat);
    size_t length = (size_t)CFDataGetLength(bloc), data_length = (size_t)CFDataGetLength(bdat);
    uint32_t array = be32(strike), tables = be32(strike + 8);
    for (uint32_t i = 0; i < tables && array + 8 * (size_t)(i + 1) <= length; ++i) {
        const uint8_t *e = base + array + 8 * i;
        uint32_t first = be16(e), last = be16(e + 2);
        if (glyph < first || glyph > last) continue;
        size_t sub = (size_t)array + be32(e + 4);
        if (sub + 8 > length) return 0;
        const uint8_t *t = base + sub;
        uint32_t index = be16(t), image = be16(t + 2), at = glyph - first;
        size_t start, end, step = index == 1 ? 4 : 2;
        if ((index != 1 && index != 3) || sub + 8 + step * (at + 2) > length) return 0;
        start = index == 1 ? be32(t + 8 + 4 * at) : be16(t + 8 + 2 * at);
        end = index == 1 ? be32(t + 12 + 4 * at) : be16(t + 10 + 2 * at);
        size_t header = image == 6 || image == 7 ? 8 : 5;
        start += be32(t + 4);
        end += be32(t + 4);
        if (end < start + header || end > data_length || !(image == 1 || image == 2 || image == 6 || image == 7))
            return 0;
        const uint8_t *g = data + start;
        int height = g[0], width = g[1], packed = image == 2 || image == 7;
        size_t stride = ((size_t)width + 7) / 8;
        if (start + header + (packed ? ((size_t)width * (size_t)height + 7) / 8 : stride * (size_t)height) > end) return 0;
        out->left = (int8_t)g[2];
        out->top = (int8_t)g[3];
        *advance = g[4];
        out->width = width;
        out->height = height;
        out->rows = calloc((size_t)width * (size_t)height + 1, 1);
        for (int y = 0; y < height; ++y) {
            for (int x = 0; x < width; ++x) {
                size_t bit = packed ? (size_t)y * (size_t)width + (size_t)x : (size_t)y * stride * 8 + (size_t)x;
                out->rows[y * width + x] = g[header + bit / 8] >> (7 - bit % 8) & 1 ? 255 : 0;
            }
        }
        out->ready = 1;
        return 1;
    }
    return 0;
}

static void trim(struct glyph_bits *g)
{
    int x0 = g->width, x1 = 0, y0 = g->height, y1 = 0;
    for (int y = 0; y < g->height; ++y) {
        for (int x = 0; x < g->width; ++x) {
            if (!g->rows[y * g->width + x]) continue;
            if (x < x0) x0 = x;
            if (x >= x1) x1 = x + 1;
            if (y < y0) y0 = y;
            y1 = y + 1;
        }
    }
    if (x1 <= x0) x0 = x1 = y0 = y1 = 0;
    uint8_t *rows = calloc((size_t)(x1 - x0) * (size_t)(y1 - y0) + 1, 1);
    for (int y = y0; y < y1; ++y)
        memcpy(rows + (y - y0) * (x1 - x0), g->rows + y * g->width + x0, (size_t)(x1 - x0));
    free(g->rows);
    g->rows = rows;
    g->left = x1 > x0 ? g->left + x0 : 0;
    g->top = x1 > x0 ? g->top - y0 : 0;
    g->width = x1 - x0;
    g->height = y1 - y0;
}

static int floor_div(int a, int b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }

static void slant(struct glyph_bits *g)
{
    int low = floor_div(g->top - g->height + 1, 2), high = floor_div(g->top, 2);
    int width = g->width + high - low;
    if (!g->width) return;
    uint8_t *rows = calloc((size_t)width * (size_t)g->height + 1, 1);
    for (int y = 0; y < g->height; ++y)
        memcpy(rows + y * width + floor_div(g->top - y, 2) - low, g->rows + y * g->width, (size_t)g->width);
    free(g->rows);
    g->rows = rows;
    g->left += low;
    g->width = width;
    trim(g);
}

static void raster_glyph(struct qd_font *f, int b)
{
    struct glyph_bits *g = &f->bits[b];
    CGRect r = CTFontGetBoundingRectsForGlyphs(f->draw[b], kCTFontOrientationHorizontal, &f->glyphs[b], NULL, 1);
    if (CGRectIsNull(r)) r = CGRectZero;
    g->left = (int)floor(CGRectGetMinX(r)) - 2;
    g->top = (int)ceil(CGRectGetMaxY(r)) + 2;
    g->width = (int)ceil(CGRectGetMaxX(r)) + 2 - g->left;
    g->height = g->top - ((int)floor(CGRectGetMinY(r)) - 2);
    g->rows = calloc((size_t)g->width * (size_t)g->height + 1, 1);
    CGContextRef c = CGBitmapContextCreate(g->rows, (size_t)g->width, (size_t)g->height, 8, (size_t)g->width, NULL,
                                           (CGBitmapInfo)kCGImageAlphaOnly);
    if (c) {
        CGContextSetShouldAntialias(c, false);
        CGContextSetTextMatrix(c, CGAffineTransformIdentity);
        CGPoint at = CGPointMake(-g->left, g->height - g->top);
        CTFontDrawGlyphs(f->draw[b], &f->glyphs[b], &at, 1, c);
        CGContextRelease(c);
    }
    trim(g);
    g->ready = 1;
}

static const struct glyph_bits *glyph_bits(struct qd_font *f, uint8_t b)
{
    pthread_mutex_lock(&lock);
    if (!f->bits[b].ready) raster_glyph(f, b);
    pthread_mutex_unlock(&lock);
    return &f->bits[b];
}

static const struct bitmap_size *bitmap_size(CTFontRef font, int size)
{
    CFStringRef ps = font ? CTFontCopyPostScriptName(font) : NULL;
    char name[64] = "";
    if (ps) {
        CFStringGetCString(ps, name, sizeof(name), kCFStringEncodingUTF8);
        CFRelease(ps);
    }
    for (size_t k = 0; k < sizeof(bitmap_sizes) / sizeof(bitmap_sizes[0]); ++k) {
        if (bitmap_sizes[k].size == size && !strcmp(bitmap_sizes[k].name, name)) return &bitmap_sizes[k];
    }
    return NULL;
}

static int half_up(double x) { return (int)floor(x + 0.5 + 1e-6); }
static int half_down(double x) { return (int)ceil(x - 0.5 - 1e-6); }

static const struct extras *extras_of(CTFontRef font)
{
    CFStringRef family = font ? CTFontCopyFamilyName(font) : NULL;
    char name[64] = "";
    if (family) {
        CFStringGetCString(family, name, sizeof(name), kCFStringEncodingUTF8);
        CFRelease(family);
    }
    for (size_t k = 1; k < sizeof(extras) / sizeof(extras[0]); ++k) {
        if (!strcmp(extras[k].family, name)) return &extras[k];
    }
    return &extras[0];
}

static int system_font(CTFontRef font)
{
    UInt8 path[1024] = "";
    CFURLRef url = font ? CTFontCopyAttribute(font, kCTFontURLAttribute) : NULL;
    if (url) {
        CFURLGetFileSystemRepresentation(url, true, path, sizeof(path));
        CFRelease(url);
    }
    return !strncmp((char *)path, "/System/", 8);
}

static int silent(int b) { return b == 0 || b == 8 || b == 13 || b == 29; }

static struct qd_font *font_entry(uint32_t ref, int size, int synthetic, int mode)
{
    pthread_mutex_lock(&lock);
    struct qd_font *f = fonts;
    while (f && (f->ref != ref || f->size != size || f->synthetic != synthetic || f->mode != mode)) f = f->next;
    if (f) {
        pthread_mutex_unlock(&lock);
        return f;
    }
    f = calloc(1, sizeof(*f));
    f->ref = ref;
    f->size = size;
    f->synthetic = synthetic;
    f->mode = mode;
    f->font = s32_font_create(ref, size, synthetic);
    const UniChar *roman = s32_mac_roman();
    int substitutes = system_font(f->font);
    CFDataRef hdmx = f->font ? CTFontCopyTable(f->font, kCTFontTableHdmx, kCTFontTableOptionNoOptions) : NULL;
    for (int b = 0; b < 256 && f->font; ++b) {
        UniChar ch = roman[b];
        CGGlyph g = 0;
        CTFontRef use = f->font;
        if ((!CTFontGetGlyphsForCharacters(f->font, &ch, &g, 1) || !g) && substitutes && b >= 0x20 && b != 0x7f) {
            g = 0;
            CFStringRef s = CFStringCreateWithCharacters(NULL, &ch, 1);
            CTFontRef fallback = s ? CTFontCreateForString(f->font, s, CFRangeMake(0, 1)) : NULL;
            if (s) CFRelease(s);
            if (fallback && CTFontGetGlyphsForCharacters(fallback, &ch, &g, 1) && g) use = fallback;
            else {
                g = 0;
                if (fallback) CFRelease(fallback);
            }
        }
        if (b == '\t') CTFontGetGlyphsForCharacters(f->font, &roman[' '], &g, 1);
        else if (b < 0x20 || b == 0x7f) g = 0;
        f->glyphs[b] = g;
        f->draw[b] = use;
        if (silent(b)) {
            f->bits[b].ready = 1;
            f->bits[b].rows = calloc(1, 1);
            continue;
        }
        CGSize advance;
        CTFontGetAdvancesForGlyphs(use, kCTFontOrientationHorizontal, &g, &advance, 1);
        f->advances[b] = advance.width;
        int device = use == f->font ? s32_device_width(hdmx, size, g) : -1;
        f->widths[b] = device >= 0 ? device : (int)lround(advance.width);
    }
    if (hdmx) CFRelease(hdmx);
    if (f->font) {
        f->ascent = half_up(CTFontGetAscent(f->font));
        f->descent = half_down(CTFontGetDescent(f->font));
        f->leading = half_up(CTFontGetLeading(f->font));
        f->widest = widest_advance(f->font, size);
    }
    f->extras = extras_of(f->font);
    const struct bitmap_size *known = mode == BITMAPS ? bitmap_size(f->font, size) : NULL;
    if (known) {
        f->ascent = known->ascent;
        f->descent = known->descent;
        f->leading = known->leading;
        f->widest = known->widest;
        for (int b = 32; known->widths && b < 256; ++b)
            f->advances[b] = f->widths[b] = known->widths[b - 32] - '0';
    }
    CFDataRef bloc = mode == BITMAPS && f->font ? CTFontCopyTable(f->font, 'bloc', kCTFontTableOptionNoOptions) : NULL;
    CFDataRef bdat = bloc ? CTFontCopyTable(f->font, 'bdat', kCTFontTableOptionNoOptions) : NULL;
    const uint8_t *strike = bdat ? strike_of(bloc, size) : NULL;
    for (int b = 0; strike && b < 256; ++b) {
        int advance = 0;
        if (silent(b) || f->draw[b] != f->font) continue;
        if (!strike_glyph(bloc, bdat, strike, f->glyphs[b], &f->bits[b], &advance)) continue;
        trim(&f->bits[b]);
        if (synthetic & FONT_ITALIC) slant(&f->bits[b]);
        f->advances[b] = f->widths[b] = advance;
        f->strike = 1;
    }
    if (bdat) CFRelease(bdat);
    if (bloc) CFRelease(bloc);
    f->next = fonts;
    fonts = f;
    pthread_mutex_unlock(&lock);
    return f;
}

static int text_size(const struct qt_text_style *st) { return st->size > 0 ? st->size : s32_font_default_size(); }

static struct qd_font *sized_font(const struct qt_text_style *st, int size)
{
    int want = st->face & (FONT_BOLD | FONT_ITALIC), intrinsic = 0;
    int aliased = !antialias || size < antialias_min;
    if (!outline_preferred && (size <= BITMAP_ALWAYS_SIZE || aliased)) {
        uint32_t plain = s32_font_for_family(st->font, 0, NULL);
        struct qd_font *f = font_entry(plain, size, want, BITMAPS);
        if (f->strike || bitmap_size(f->font, size)) return f;
    }
    uint32_t ref = s32_font_for_family(st->font, want, &intrinsic);
    return font_entry(ref, size, want & ~intrinsic, aliased ? ALIASED : SMOOTH);
}

static struct qd_font *style_font(const struct qt_text_style *st) { return sized_font(st, text_size(st)); }

static struct qd_font *current_font(struct qt_text_style *st)
{
    qt_port_text_style(qt_current_port(), st);
    return style_font(st);
}

static int style_extra(const struct qd_font *f, int face)
{
    const struct extras *e = f->extras;
    double sum = (face & FONT_OUTLINE ? e->outline : 0) + (face & FONT_SHADOW ? e->shadow : 0) +
                 (face & FONT_EXTEND ? e->spread : 0) - (face & FONT_CONDENSE ? e->spread : 0);
    return (f->synthetic & FONT_BOLD ? e->bold : 0) + (int)lround(e->family ? sum * f->size : sum);
}

static double glyph_advance(const struct qd_font *f, const struct qt_text_style *st, uint8_t b, double share)
{
    if (silent(b)) return 0;
    double a = (fract_enable ? f->advances[b] : f->widths[b]) + style_extra(f, st->face);
    return a + (b == ' ' ? st->space_extra / 65536.0 + share : st->char_extra / 65536.0);
}

static double layout(const struct qd_font *f, const struct qt_text_style *st, const uint8_t *text, int n, int32_t slop,
                     double *x)
{
    double pen = 0, share = 0;
    int spaces = 0;
    for (int i = 0; slop && i < n; ++i) spaces += text[i] == ' ';
    if (spaces) share = slop / 65536.0 / spaces;
    for (int i = 0; i < n; ++i) {
        if (x) x[i] = pen;
        pen += glyph_advance(f, st, text[i], share);
    }
    if (x) x[n > 0 ? n : 0] = pen;
    return pen;
}

static uint32_t fixed(double value) { return (uint32_t)(int32_t)lround(value * 65536.0); }

static int whole(double x) { return (int)floor(x + 1e-6); }

static double *positions(const uint8_t *text, int n, int32_t slop)
{
    struct qt_text_style st;
    struct qd_font *f = current_font(&st);
    if (!text || n < 0) n = 0;
    double *x = malloc(sizeof(double) * ((size_t)n + 1));
    layout(f, &st, text, n, slop, x);
    return x;
}

static int16_t text_width(const uint8_t *text, int n)
{
    if (!text || n <= 0) return 0;
    struct qt_text_style st;
    struct qd_font *f = current_font(&st);
    return (int16_t)whole(layout(f, &st, text, n, 0, NULL));
}

static void font_metrics(const struct qd_font *f, int face, int m[4])
{
    int outline = face & FONT_OUTLINE ? 1 : 0, shadow = face & FONT_SHADOW ? 2 : 0;
    m[0] = f->ascent + (outline || shadow);
    m[1] = f->descent + outline + shadow;
    m[2] = f->widest + style_extra(f, face);
    m[3] = f->leading;
}

static void write_font_info(uint32_t out, const struct qd_font *f, int face)
{
    int m[4];
    font_metrics(f, face, m);
    for (int k = 0; k < 4; ++k) gw16(out + 2 * (uint32_t)k, (uint16_t)(int16_t)m[k]);
}

static void font_info(uint32_t out)
{
    if (!out) return;
    struct qt_text_style st;
    struct qd_font *f = current_font(&st);
    write_font_info(out, f, st.face);
}

static uint8_t peak(const uint8_t *cov, int width, int height, int x0, int x1, int y0, int y1)
{
    uint8_t best = 0;
    for (int y = y0 < 0 ? 0 : y0; y <= y1 && y < height; ++y) {
        for (int x = x0 < 0 ? 0 : x0; x <= x1 && x < width; ++x) {
            uint8_t v = cov[(size_t)y * (size_t)width + (size_t)x];
            if (v > best) best = v;
        }
    }
    return best;
}

static uint8_t *style_coverage(uint8_t *cov, int width, int height, int bold, int underline, int from, int to, int spread)
{
    size_t size = (size_t)width * (size_t)height;
    uint8_t *was = malloc(size);
    for (int y = 0; bold && y < height; ++y) {
        uint8_t *row = cov + (size_t)y * (size_t)width;
        for (int x = width - 1; x > 0; --x) row[x] = row[x - 1] > row[x] ? row[x - 1] : row[x];
    }
    if (underline >= 0 && underline < height) {
        memcpy(was, cov, size);
        for (int x = from < 0 ? 0 : from; x < to && x < width; ++x) {
            uint8_t near = peak(was, width, height, x - 1, x + 1, underline - 1, underline + 1);
            uint8_t *p = &cov[(size_t)underline * (size_t)width + (size_t)x];
            if (255 - near > *p) *p = (uint8_t)(255 - near);
        }
    }
    if (spread) {
        memcpy(was, cov, size);
        for (int y = 0; y < height; ++y) {
            for (int x = 0; x < width; ++x) {
                size_t at = (size_t)y * (size_t)width + (size_t)x;
                cov[at] = (uint8_t)(peak(was, width, height, x - spread, x + 1, y - spread, y + 1) * (255 - was[at]) / 255);
            }
        }
    }
    free(was);
    return cov;
}

static void transfer_text(uint32_t port, const uint8_t *cov, int width, int height, int left, int top,
                          const int16_t box[4], int mode)
{
    uint8_t *image = malloc((size_t)width * (size_t)height * 4);
    for (size_t i = 0; i < (size_t)width * (size_t)height; ++i) {
        image[4 * i] = 255;
        memset(image + 4 * i + 1, mode == TEXT_HILITE ? 0 : 255 - cov[i], 3);
    }
    struct qt_pixels dst, src = {.base = image, .row_bytes = width * 4, .format = k32ARGBPixelFormat};
    int16_t area[4] = {(int16_t)top, (int16_t)left, (int16_t)(top + height), (int16_t)(left + width)};
    memcpy(src.bounds, area, sizeof(area));
    struct qrgn clip;
    qrgn_init(&clip);
    qd_port_clip(port, &clip);
    qrgn_sect_rect(&clip, box);
    struct qd_blit b = {&src, &dst, NULL, area, area, NULL, mode, &clip, 0, 1, port, 0};
    if (qt_port_pixels(port, &dst)) qd_run_blit(&b);
    qrgn_free(&clip);
    qt_port_drawn(port, box);
    free(image);
}

static void paint_text(uint32_t port, const uint8_t *cov, int width, int height, int left, int top,
                       const int16_t box[4], int mode)
{
    int inverted = 0, how = QT_COMPOSITE_OVER;
    uint16_t fg[3], bg[3], ink[3];
    if (mode >= 0 && mode < 2 * TEXT_PATTERN) {
        inverted = mode & TEXT_NOT;
        mode &= TEXT_NOT - 1;
    } else if (mode >= TEXT_BLEND && mode < TEXT_BLEND + 8 && mode != TEXT_BLEND + 4) {
        transfer_text(port, cov, width, height, left, top, box, mode);
        return;
    } else if (mode == TEXT_HILITE) {
        transfer_text(port, cov, width, height, left, top, box, mode);
        return;
    }
    qt_port_rgb(port, 0, fg);
    qt_port_rgb(port, 1, bg);
    memcpy(ink, mode == TEXT_BIC ? bg : fg, sizeof(ink));
    for (int k = 0; mode == TEXT_GRAYISH && k < 3; ++k) ink[k] = (uint16_t)(((uint32_t)fg[k] + bg[k]) / 2);
    if (mode == TEXT_COPY) qt_port_fill(port, box, inverted ? fg : bg);
    if (mode == TEXT_COPY && inverted) {
        memcpy(ink, bg, sizeof(ink));
        inverted = 0;
    }
    if (mode == TEXT_XOR) how = QT_COMPOSITE_XOR;
    uint8_t *buffer = calloc((size_t)width * (size_t)height, 4);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            size_t at = (size_t)y * (size_t)width + (size_t)x;
            int a = cov[at], h = left + x, v = top + y;
            if (inverted) a = h >= box[1] && h < box[3] && v >= box[0] && v < box[2] ? 255 - a : 0;
            uint8_t *p = buffer + 4 * at;
            for (int k = 0; k < 3; ++k) p[k] = (uint8_t)(((ink[k] >> 8) * a + 127) / 255);
            p[3] = (uint8_t)a;
        }
    }
    qt_port_composite(port, buffer, width, height, width * 4, left, top, how);
    free(buffer);
}

static void render(uint32_t port, struct qd_font *f, const struct qt_text_style *st, const uint8_t *text, int n,
                   const double *x, int h, int v, int advance, double stretch)
{
    struct qt_pixels pixels;
    if (!qt_port_pixels(port, &pixels)) return;
    int crisp = (f->mode || qd_format_bits(pixels.format) < 8) && stretch == 1;
    int m[4], spread = (st->face & FONT_OUTLINE ? 1 : 0) + (st->face & FONT_SHADOW ? 2 : 0);
    font_metrics(f, st->face, m);
    double min_x = 0, max_x = advance, max_y = m[0], min_y = -m[1];
    int first_left = 0;
    for (int i = 0; i < n; ++i) {
        if (silent(text[i])) continue;
        double l, r, t, b;
        if (crisp) {
            const struct glyph_bits *g = glyph_bits(f, text[i]);
            l = g->left;
            r = g->left + g->width;
            t = g->top;
            b = g->top - g->height;
        } else {
            CGRect box = CTFontGetBoundingRectsForGlyphs(f->draw[text[i]], kCTFontOrientationHorizontal,
                                                         &f->glyphs[text[i]], NULL, 1);
            if (CGRectIsEmpty(box)) continue;
            l = CGRectGetMinX(box) * stretch;
            r = CGRectGetMaxX(box) * stretch;
            t = CGRectGetMaxY(box);
            b = CGRectGetMinY(box);
        }
        if (i == 0) first_left = (int)floor(fmin(0, l));
        min_x = fmin(min_x, x[i] + l);
        max_x = fmax(max_x, x[i] + r);
        max_y = fmax(max_y, t);
        min_y = fmin(min_y, b);
    }
    int left = h + (int)floor(min_x) - 2, right = h + (int)ceil(max_x) + 3 + spread;
    int top = v - (int)ceil(max_y) - 2, bottom = v + (int)ceil(-min_y) + 3 + spread;
    if (left < pixels.bounds[1] - 4) left = pixels.bounds[1] - 4;
    if (top < pixels.bounds[0] - 4) top = pixels.bounds[0] - 4;
    if (right > pixels.bounds[3] + 2) right = pixels.bounds[3] + 2;
    if (bottom > pixels.bounds[2] + 2) bottom = pixels.bounds[2] + 2;
    if (right <= left || bottom <= top) return;
    int width = right - left, height = bottom - top;
    uint8_t *cov = calloc((size_t)width * (size_t)height, 1);
    CGContextRef g = crisp ? NULL
                           : CGBitmapContextCreate(cov, (size_t)width, (size_t)height, 8, (size_t)width, NULL,
                                                   (CGBitmapInfo)kCGImageAlphaOnly);
    if (g) {
        CGContextSetShouldSmoothFonts(g, false);
        CGContextSetShouldAntialias(g, !f->mode && qd_format_bits(pixels.format) >= 8);
        CGContextSetTextMatrix(g, CGAffineTransformIdentity);
        CGContextTranslateCTM(g, h - left, bottom - v);
        CGContextScaleCTM(g, stretch, 1);
    }
    for (int i = 0; i < n; ++i) {
        if (silent(text[i])) continue;
        if (g) {
            CGPoint at = CGPointMake(x[i] / stretch, 0);
            CTFontDrawGlyphs(f->draw[text[i]], &f->glyphs[text[i]], &at, 1, g);
        } else if (crisp) {
            const struct glyph_bits *bits = glyph_bits(f, text[i]);
            int gx = h + (int)lround(x[i]) + bits->left - left, gy = v - bits->top - top;
            for (int y = 0; y < bits->height; ++y) {
                if (gy + y < 0 || gy + y >= height) continue;
                for (int k = 0; k < bits->width; ++k) {
                    if (gx + k >= 0 && gx + k < width && bits->rows[y * bits->width + k])
                        cov[(size_t)(gy + y) * (size_t)width + (size_t)(gx + k)] = 255;
                }
            }
        }
    }
    if (g) CGContextRelease(g);
    style_coverage(cov, width, height, f->synthetic & FONT_BOLD, st->face & FONT_UNDERLINE ? v + 1 - top : -1, h - left,
                   h + advance - left, spread);
    int16_t box[4] = {(int16_t)(v - m[0]), (int16_t)(h + first_left), (int16_t)(v + m[1]), (int16_t)(h + advance)};
    paint_text(port, cov, width, height, left, top, box, st->mode);
    free(cov);
}

int s32_glyph_bitmap(int16_t family, int face, int size, uint8_t ch, struct s32_glyph *out)
{
    memset(out, 0, sizeof(*out));
    struct qt_text_style st = {.font = family, .face = face, .size = (int16_t)size};
    const struct qd_font *f = style_font(&st);
    if (!f->font) return 0;
    out->advance = (int)round(f->advances[ch]);
    if (!f->glyphs[ch]) return 1;
    double stroke = f->synthetic & FONT_BOLD ? f->size / 24.0 : 0;
    CGRect box = CTFontGetBoundingRectsForGlyphs(f->draw[ch], kCTFontOrientationHorizontal, &f->glyphs[ch], NULL, 1);
    CGRect b = CGRectInset(box, -stroke, -stroke);
    if (CGRectIsEmpty(box)) return 1;
    out->x = (int)floor(CGRectGetMinX(b)) - 1;
    out->y = (int)floor(CGRectGetMinY(b)) - 1;
    out->width = (int)ceil(CGRectGetMaxX(b)) + 1 - out->x;
    out->height = (int)ceil(CGRectGetMaxY(b)) + 1 - out->y;
    int stride = (out->width + 7) / 8;
    out->bits = calloc((size_t)stride, (size_t)out->height);
    uint8_t *cover = calloc((size_t)out->width, (size_t)out->height);
    CGContextRef g = CGBitmapContextCreate(cover, (size_t)out->width, (size_t)out->height, 8, (size_t)out->width, NULL, kCGImageAlphaOnly);
    if (stroke > 0) {
        CGContextSetTextDrawingMode(g, kCGTextFillStroke);
        CGContextSetLineWidth(g, stroke);
    }
    CGPoint at = CGPointMake(-out->x, -out->y);
    CTFontDrawGlyphs(f->draw[ch], &f->glyphs[ch], &at, 1, g);
    CGContextRelease(g);
    for (int y = 0; y < out->height; ++y)
        for (int x = 0; x < out->width; ++x)
            if (cover[(out->height - 1 - y) * out->width + x] >= 128) out->bits[y * stride + x / 8] |= (uint8_t)(0x80 >> x % 8);
    free(cover);
    return 1;
}

void qd_pic_text(uint32_t port, int h, int v, const uint8_t *text, int n, int advance);

struct text_scale {
    struct qd_font *across, *down;
    double stretch;
};

static int scaled_size(int size, int numer, int denom)
{
    if (numer <= 0 || denom <= 0) return size;
    int out = (int)lround((double)size * numer / denom);
    return out > 0 ? out : 1;
}

static struct text_scale scale_text(const struct qt_text_style *st, uint32_t numer, uint32_t denom)
{
    int size = text_size(st);
    int across = scaled_size(size, (int16_t)(numer >> 16), (int16_t)(denom >> 16));
    int down = scaled_size(size, (int16_t)numer, (int16_t)denom);
    return (struct text_scale){sized_font(st, across), sized_font(st, down), (double)across / down};
}

static void draw_text(const uint8_t *text, int n, int32_t slop, uint32_t numer, uint32_t denom)
{
    if (!text || n <= 0) return;
    uint32_t port = qt_current_port();
    struct qt_text_style st;
    qt_port_text_style(port, &st);
    struct text_scale scale = scale_text(&st, numer, denom);
    double *x = malloc(sizeof(double) * ((size_t)n + 1));
    int advance = whole(layout(scale.across, &st, text, n, slop, x));
    struct qt_pen pen;
    qt_port_pen(port, &pen);
    qd_pic_text(port, pen.h, pen.v, text, n, advance);
    if (scale.down->font && pen.visible >= 0) render(port, scale.down, &st, text, n, x, pen.h, pen.v, advance, scale.stretch);
    free(x);
    qt_port_pen(port, &pen);
    pen.h = (int16_t)(pen.h + advance);
    qt_set_port_pen(port, &pen);
}

void qt_draw_text(const uint8_t *text, int n) { draw_text(text, n, 0, NO_SCALE, NO_SCALE); }

uint32_t qd_port_proc(uint32_t rec, uint32_t offset, const char *standard);
uint32_t qd_current_rec(void);

static int16_t measure(uint32_t text, int n)
{
    if (!text || n <= 0) return 0;
    uint32_t proc = qd_port_proc(qd_current_rec(), 40, "_StdTxMeas");
    if (!proc) return text_width(g2h(text), n);
    uint32_t scratch = gcalloc(1, 16);
    gw32(scratch, 0x00010001);
    gw32(scratch + 4, 0x00010001);
    uint32_t args[5] = {(uint32_t)n, text, scratch, scratch + 4, scratch + 8};
    int16_t width = (int16_t)cpu_call(proc, args, 5);
    gfree(scratch);
    return width;
}

static void draw(uint32_t text, int n)
{
    if (!text || n <= 0) return;
    uint32_t proc = qd_port_proc(qd_current_rec(), 0, "_StdText");
    if (!proc) {
        draw_text(g2h(text), n, 0, NO_SCALE, NO_SCALE);
        return;
    }
    uint32_t args[4] = {(uint32_t)n, text, 0x00010001, 0x00010001};
    cpu_call(proc, args, 4);
}

BRIDGE(b_CharWidth)
{
    uint32_t ch = gcalloc(1, 1);
    gw8(ch, (uint8_t)A(c, 0));
    R32(c, (uint32_t)(int32_t)measure(ch, 1));
    gfree(ch);
}

BRIDGE(b_StringWidth) { R32(c, (uint32_t)(int32_t)(A(c, 0) ? measure(A(c, 0) + 1, gr8(A(c, 0))) : 0)); }

BRIDGE(b_TextWidth)
{
    R32(c, (uint32_t)(int32_t)(A(c, 0) ? measure(A(c, 0) + (uint32_t)(int16_t)A(c, 1), (int16_t)A(c, 2)) : 0));
}

BRIDGE(b_GetFontInfo) { font_info(A(c, 0)); }

static uint32_t width_handle(void)
{
    struct qt_text_style st;
    struct qd_font *f = current_font(&st);
    pthread_mutex_lock(&lock);
    if (!width_table) width_table = s32_handle_new(WIDTH_TABLE_BYTES, 1);
    uint32_t t = gr32(width_table);
    pthread_mutex_unlock(&lock);
    memset(g2h(t), 0, WIDTH_TABLE_BYTES);
    st.char_extra = 0;
    for (int b = 0; b < 256; ++b) gw32(t + 4 * (uint32_t)b, fixed(glyph_advance(f, &st, (uint8_t)b, 0)));
    int16_t family = st.font ? st.font : 1024, size = (int16_t)f->size;
    gw32(t + 1028, (uint32_t)st.space_extra);
    gw32(t + 1032, (uint32_t)style_extra(f, st.face) << 16);
    gw16(t + 1036, (uint16_t)family);
    gw16(t + 1038, (uint16_t)size);
    gw16(t + 1040, (uint16_t)st.face);
    gw32(t + 1044, NO_SCALE);
    gw32(t + 1048, NO_SCALE);
    gw16(t + 1052, (uint16_t)family);
    gw8(t + 1059, (uint8_t)(st.face & (FONT_BOLD | FONT_ITALIC) & ~f->synthetic));
    for (uint32_t k = 1060; k < 1068; k += 2) gw16(t + k, 256);
    gw16(t + 1068, (uint16_t)size);
    gw16(t + 1070, WIDTH_TABLE_BYTES);
    return width_table;
}

BRIDGE(b_FontMetrics)
{
    uint32_t out = A(c, 0);
    if (!out) return;
    struct qt_text_style st;
    struct qd_font *f = current_font(&st);
    int m[4];
    font_metrics(f, st.face, m);
    gw32(out, (uint32_t)m[0] << 16);
    gw32(out + 4, (uint32_t)m[1] << 16);
    gw32(out + 8, (uint32_t)m[3] << 16);
    gw32(out + 12, (uint32_t)m[2] << 16);
    gw32(out + 16, width_handle());
}

BRIDGE(b_StdTxMeas)
{
    struct qt_text_style st;
    qt_port_text_style(qt_current_port(), &st);
    struct text_scale scale = scale_text(&st, A(c, 2) ? gr32(A(c, 2)) : NO_SCALE, A(c, 3) ? gr32(A(c, 3)) : NO_SCALE);
    int n = A(c, 1) ? (int16_t)A(c, 0) : 0;
    double width = layout(scale.across, &st, AP(c, 1), n > 0 ? n : 0, 0, NULL);
    if (A(c, 4)) {
        write_font_info(A(c, 4), scale.down, st.face);
        gw16(A(c, 4) + 4, (uint16_t)(scale.across->widest + style_extra(scale.across, st.face)));
    }
    for (unsigned k = 2; k < 4; ++k) {
        if (A(c, k)) gw32(A(c, k), NATURAL_SCALE);
    }
    R32(c, (uint32_t)(int32_t)(int16_t)whole(width));
}

static int outlined(const struct qd_font *f) { return f->mode != BITMAPS; }

BRIDGE(b_IsOutline)
{
    struct qt_text_style st;
    qt_port_text_style(qt_current_port(), &st);
    R32(c, (uint32_t)outlined(scale_text(&st, A(c, 0), A(c, 1)).down));
}

BRIDGE(b_SetFractEnable) { fract_enable = (uint8_t)A(c, 0) != 0; }
BRIDGE(b_LMGetFractEnable) { R32(c, (uint32_t)fract_enable); }
BRIDGE(b_LMSetFractEnable) { fract_enable = (uint8_t)A(c, 0) != 0; }
BRIDGE(b_GetOutlinePreferred) { R32(c, (uint32_t)outline_preferred); }
BRIDGE(b_SetOutlinePreferred) { outline_preferred = (uint8_t)A(c, 0) != 0; }

struct extent {
    int left, top, right, bottom;
};

static struct extent glyph_extent(struct qd_font *f, int face, uint8_t b)
{
    int outline = face & FONT_OUTLINE ? 1 : 0, shadow = face & FONT_SHADOW ? 2 : 0;
    const struct glyph_bits *g = glyph_bits(f, b);
    struct extent e = {g->left, g->top, g->left + g->width, g->top - g->height};
    if (f->synthetic & FONT_BOLD) ++e.right;
    if (outline || shadow) {
        --e.left;
        ++e.top;
        e.right += outline + shadow;
        e.bottom -= outline + shadow;
    }
    return e;
}

BRIDGE(b_OutlineMetrics)
{
    int n = (int16_t)A(c, 0);
    const uint8_t *text = AP(c, 1);
    struct qt_text_style st;
    struct qd_font *f = current_font(&st);
    int top = 0, bottom = 0;
    if (!outlined(f)) {
        R32(c, (uint32_t)NO_OUTLINE);
        return;
    }
    for (int i = 0; text && i < n; ++i) {
        uint8_t b = text[i];
        struct extent e = glyph_extent(f, st.face, b);
        top = i && top > e.top ? top : e.top;
        bottom = i && bottom < e.bottom ? bottom : e.bottom;
        double advance = silent(b) ? 0 : (fract_enable ? f->advances[b] : f->widths[b]) + style_extra(f, st.face);
        if (A(c, 6)) gw32(A(c, 6) + 4 * (uint32_t)i, fixed(advance));
        if (A(c, 7)) gw32(A(c, 7) + 4 * (uint32_t)i, (uint32_t)e.left << 16);
        if (A(c, 8)) {
            int16_t v[4] = {(int16_t)e.bottom, 0, (int16_t)e.top, (int16_t)(e.right - e.left)};
            for (int k = 0; k < 4; ++k) gw16(A(c, 8) + 8 * (uint32_t)i + 2 * (uint32_t)k, (uint16_t)v[k]);
        }
    }
    if (A(c, 4)) gw16(A(c, 4), (uint16_t)top);
    if (A(c, 5)) gw16(A(c, 5), (uint16_t)bottom);
    R32(c, noErr);
}

BRIDGE(b_DrawChar)
{
    uint32_t ch = gcalloc(1, 1);
    gw8(ch, (uint8_t)A(c, 0));
    draw(ch, 1);
    gfree(ch);
}

BRIDGE(b_DrawString)
{
    if (A(c, 0)) draw(A(c, 0) + 1, gr8(A(c, 0)));
}

BRIDGE(b_DrawText)
{
    if (A(c, 0)) draw(A(c, 0) + (uint32_t)(int16_t)A(c, 1), (int16_t)A(c, 2));
}

BRIDGE(b_StdText) { draw_text(AP(c, 1), (int16_t)A(c, 0), 0, A(c, 2), A(c, 3)); }

BRIDGE(b_SpaceExtra) { qt_set_port_extra(qt_current_port(), 0, (int32_t)A(c, 0)); }
BRIDGE(b_CharExtra) { qt_set_port_extra(qt_current_port(), 1, (int32_t)A(c, 0)); }

static void write_locations(uint32_t out, const double *x, int n)
{
    for (int i = 0; i <= n; ++i) gw16(out + 2 * (uint32_t)i, (uint16_t)(int16_t)whole(x[i]));
}

BRIDGE(b_MeasureText)
{
    int n = (int16_t)A(c, 0);
    if (!A(c, 2)) return;
    if (n <= 0 || !A(c, 1)) {
        gw16(A(c, 2), 0);
        return;
    }
    double *x = positions(AP(c, 1), n, 0);
    write_locations(A(c, 2), x, n);
    free(x);
}

BRIDGE(b_MeasureJustified)
{
    int n = (int32_t)A(c, 1);
    if (!A(c, 3)) return;
    if (n <= 0 || !A(c, 0)) {
        gw16(A(c, 3), 0);
        return;
    }
    double *x = positions(AP(c, 0), n, (int32_t)A(c, 2));
    write_locations(A(c, 3), x, n);
    free(x);
}

BRIDGE(b_CharToPixel)
{
    int n = A(c, 0) ? (int32_t)A(c, 1) : 0, offset = (int32_t)A(c, 3);
    if (n < 0) n = 0;
    if (offset < 0) offset = 0;
    if (offset > n) offset = n;
    double *x = positions(AP(c, 0), n, (int32_t)A(c, 2));
    R32(c, (uint32_t)(int32_t)(int16_t)whole(x[offset]));
    free(x);
}

BRIDGE(b_PixelToChar)
{
    int n = A(c, 0) ? (int32_t)A(c, 1) : 0;
    if (n < 0) n = 0;
    int64_t p = (int32_t)A(c, 3);
    double *x = positions(AP(c, 0), n, (int32_t)A(c, 2));
    int64_t total = (int64_t)whole(x[n]) * 65536;
    int offset = 0, leading = 0;
    int32_t remaining = NOT_REACHED;
    if (p > total) {
        offset = n;
        leading = 1;
        remaining = (int32_t)(p - total);
    } else {
        for (int i = 0; p > 0 && i < n; ++i) {
            int64_t a = (int64_t)whole(x[i]) * 65536, b = (int64_t)whole(x[i + 1]) * 65536;
            if (p <= a || p > b) continue;
            leading = 2 * p <= a + b;
            offset = leading ? i : i + 1;
            break;
        }
    }
    free(x);
    if (A(c, 4)) gw8(A(c, 4), (uint8_t)leading);
    if (A(c, 5)) gw32(A(c, 5), (uint32_t)remaining);
    R32(c, (uint32_t)(int32_t)(int16_t)offset);
}

BRIDGE(b_PortionLine)
{
    int n = A(c, 0) ? (int32_t)A(c, 1) : 0, spaces = 0;
    const uint8_t *text = AP(c, 0);
    for (int i = 0; i < n; ++i) spaces += text[i] == ' ';
    struct qt_text_style st;
    struct qd_font *f = current_font(&st);
    R32(c, (uint32_t)spaces * fixed(f->advances[' ']));
}

BRIDGE(b_DrawJustified)
{
    if (A(c, 0)) draw_text(AP(c, 0), (int32_t)A(c, 1), (int32_t)A(c, 2), NO_SCALE, NO_SCALE);
}

static int white(uint8_t b) { return b == ' ' || b == '\t'; }

BRIDGE(b_VisibleLength)
{
    int32_t n = A(c, 0) ? (int32_t)A(c, 1) : 0;
    const uint8_t *text = AP(c, 0);
    while (n > 0 && white(text[n - 1])) --n;
    R32(c, (uint32_t)(n > 0 ? n : 0));
}

BRIDGE(b_HiliteText)
{
    int n = (int16_t)A(c, 1), a = (int16_t)A(c, 2), b = (int16_t)A(c, 3);
    uint32_t out = A(c, 4);
    if (!out) return;
    if (n < 0) n = 0;
    a = a < 0 ? 0 : a > n ? n : a;
    b = b < 0 ? 0 : b > n ? n : b;
    gw16(out, (uint16_t)a);
    gw16(out + 2, (uint16_t)b);
    memset(g2h(out + 4), 0, 8);
}

BRIDGE(b_GetFormatOrder)
{
    uint32_t out = A(c, 0), proc = A(c, 4), param = A(c, 5);
    int first = (int16_t)A(c, 1), last = (int16_t)A(c, 2), right = (uint8_t)A(c, 3) != 0;
    if (last < first) return;
    int count = last - first + 1, m = 0;
    uint8_t *rtl = calloc((size_t)count, 1);
    int *order = malloc(sizeof(int) * (size_t)count);
    for (int i = 0; i < count; ++i) {
        uint32_t args[2] = {(uint32_t)(first + i), param};
        rtl[i] = proc && (cpu_call(proc, args, 2) & 0xFF) != 0;
    }
    for (int g = right ? count - 1 : 0; g >= 0 && g < count;) {
        int lo = g, hi = g;
        while (lo > 0 && rtl[lo - 1] == rtl[g]) --lo;
        while (hi + 1 < count && rtl[hi + 1] == rtl[g]) ++hi;
        for (int k = 0; k <= hi - lo; ++k) order[m++] = rtl[g] ? hi - k : lo + k;
        g = right ? lo - 1 : hi + 1;
    }
    for (int i = 0; out && i < count; ++i) gw16(out + 2 * (uint32_t)i, (uint16_t)(first + order[i]));
    free(order);
    free(rtl);
}

BRIDGE(b_InvokeStyleRunDirectionUPP)
{
    uint32_t args[2] = {(uint32_t)(int32_t)(int16_t)A(c, 0), A(c, 1)};
    R32(c, A(c, 2) && (cpu_call(A(c, 2), args, 2) & 0xFF) != 0);
}

BRIDGE(b_QDTextBounds)
{
    int n = A(c, 1) ? (int16_t)A(c, 0) : 0;
    uint32_t out = A(c, 2);
    if (!out) return;
    int16_t r[4] = {0, 0, 0, 0};
    if (n > 0) {
        const uint8_t *text = AP(c, 1);
        struct qt_text_style st;
        struct qd_font *f = current_font(&st);
        double *x = malloc(sizeof(double) * ((size_t)n + 1));
        int advance = whole(layout(f, &st, text, n, 0, x)), any = 0;
        struct extent all = {0, 0, 0, 0};
        for (int i = 0; i < n; ++i) {
            struct extent e = glyph_extent(f, st.face, text[i]);
            if (e.right <= e.left) continue;
            int at = whole(x[i]);
            all.left = any && all.left < at + e.left ? all.left : at + e.left;
            all.right = any && all.right > at + e.right ? all.right : at + e.right;
            all.top = any && all.top > e.top ? all.top : e.top;
            all.bottom = any && all.bottom < e.bottom ? all.bottom : e.bottom;
            any = 1;
        }
        free(x);
        if (st.face & FONT_UNDERLINE) {
            if (all.left > 0) all.left = 0;
            if (all.right < advance) all.right = advance;
            if (all.bottom > -f->descent - 1) all.bottom = -f->descent - 1;
        }
        r[0] = (int16_t)-all.top;
        r[1] = (int16_t)all.left;
        r[2] = (int16_t)-all.bottom;
        r[3] = (int16_t)all.right;
    }
    for (int k = 0; k < 4; ++k) gw16(out + 2 * (uint32_t)k, (uint16_t)r[k]);
}

BRIDGE(b_stdtext) { draw_text(AP(c, 1), (int16_t)A(c, 0), 0, NO_SCALE, NO_SCALE); }

static int truncate_text(uint8_t *text, int *length, int width, int where)
{
    int n = *length > 0 ? *length : 0;
    struct qt_text_style st;
    struct qd_font *f = current_font(&st);
    double *x = malloc(sizeof(double) * ((size_t)n + 1));
    double total = layout(f, &st, text, n, 0, x), room = width - glyph_advance(f, &st, ELLIPSIS, 0);
    int result = whole(total) <= width ? 0 : room <= 0 ? TRUNC_ERR : 1;
    if (result == TRUNC_ERR) *length = 0;
    if (result == 1) {
        int front = 0, back = 0;
        if (where == TRUNC_MIDDLE) {
            while (back < n && total - x[n - back - 1] <= room / 2) ++back;
            room -= total - x[n - back];
        }
        while (front + back < n && x[front + 1] <= room) ++front;
        text[front] = ELLIPSIS;
        memmove(text + front + 1, text + n - back, (size_t)back);
        *length = front + 1 + back;
    }
    free(x);
    return result;
}

BRIDGE(b_TruncString)
{
    uint32_t s = A(c, 1);
    if (!s) {
        R32(c, (uint32_t)TRUNC_ERR);
        return;
    }
    int n = gr8(s);
    int result = truncate_text(g2h(s + 1), &n, (int16_t)A(c, 0), (int16_t)A(c, 2));
    gw8(s, (uint8_t)n);
    R32(c, (uint32_t)result);
}

BRIDGE(b_TruncText)
{
    uint32_t text = A(c, 1), length = A(c, 2);
    if (!text || !length) {
        R32(c, (uint32_t)TRUNC_ERR);
        return;
    }
    int n = (int16_t)gr16(length);
    int result = truncate_text(g2h(text), &n, (int16_t)A(c, 0), (int16_t)A(c, 3));
    if (result) gw16(length, (uint16_t)n);
    R32(c, (uint32_t)result);
}

BRIDGE(b_StyledLineBreak)
{
    uint32_t text = A(c, 0), width_at = A(c, 5), offset_at = A(c, 6);
    int32_t len = (int32_t)A(c, 1), start = (int32_t)A(c, 2), end = (int32_t)A(c, 3);
    if (!text || !width_at || !offset_at) {
        R32(c, BREAK_OVERFLOW);
        return;
    }
    if (start < 0) start = 0;
    if (end > len) end = len;
    if (end <= start) {
        gw32(offset_at, (uint32_t)end);
        R32(c, BREAK_OVERFLOW);
        return;
    }
    const uint8_t *t = g2h(text);
    int first = gr32(offset_at) != 0;
    int32_t width = (int32_t)gr32(width_at), room = width >> 16;
    double *x = positions(t + start, end - start, 0);
    int64_t all = whole(x[end - start]);
    if (all <= room) {
        gw32(offset_at, (uint32_t)end);
        gw32(width_at, (uint32_t)(int32_t)(width - all * 65536));
        free(x);
        R32(c, BREAK_OVERFLOW);
        return;
    }
    int32_t p = start;
    for (int32_t q = start; q <= end; ++q) {
        if (whole(x[q - start]) < room) p = q;
    }
    int32_t after = p;
    while (after < end && white(t[after])) ++after;
    int32_t lowest = first ? start + 1 : 1, offset = -1;
    for (int32_t b = after; b >= lowest && offset < 0; --b) {
        if (b > 0 && white(t[b - 1]) && (b == len || !white(t[b]))) offset = b;
    }
    int code = BREAK_WORD;
    if (offset < 0) {
        if (first) {
            code = BREAK_CHAR;
            offset = p > start + 1 ? p : start + 1;
        } else {
            offset = 0;
        }
    }
    gw32(width_at, (uint32_t)NOT_REACHED);
    gw32(offset_at, (uint32_t)offset);
    free(x);
    R32(c, (uint32_t)code);
}

BRIDGE(b_SetAntiAliasedTextEnabled)
{
    antialias = (uint8_t)A(c, 0) != 0;
    antialias_min = (int16_t)A(c, 1) > 0 ? (int16_t)A(c, 1) : 1;
    R32(c, noErr);
}

BRIDGE(b_IsAntiAliasedTextEnabled)
{
    if (A(c, 0)) gw16(A(c, 0), (uint16_t)(int16_t)antialias_min);
    R32(c, (uint32_t)antialias);
}

static uint8_t clamp_byte(int v, int low, int high) { return (uint8_t)(v < low ? low : v > high ? high : v); }

BRIDGE(b_FMSwapFont)
{
    uint32_t in = A(c, 0);
    if (!in) {
        R32(c, 0);
        return;
    }
    struct qt_text_style st = {(int16_t)gr16(in), (int16_t)gr8(in + 4), 1, (int16_t)gr16(in + 2), 0, 0};
    struct text_scale scale = scale_text(&st, gr32(in + 8), gr32(in + 12));
    struct qd_font *f = scale.down;
    pthread_mutex_lock(&lock);
    if (!swap_record) swap_record = gcalloc(1, 26);
    uint32_t out = swap_record;
    pthread_mutex_unlock(&lock);
    gw16(out, 0);
    gw32(out + 2, 0);
    int underline = st.face & FONT_UNDERLINE ? 1 : 0;
    gw8(out + 6, (uint8_t)(f->synthetic & FONT_BOLD ? f->extras->bold : 0));
    gw8(out + 7, 0);
    for (int k = 8; k < 11; ++k) gw8(out + (uint32_t)k, (uint8_t)underline);
    gw8(out + 11, (uint8_t)((st.face & FONT_OUTLINE ? 1 : 0) + (st.face & FONT_SHADOW ? 2 : 0)));
    gw8(out + 12, (uint8_t)(int8_t)style_extra(scale.across, st.face));
    gw8(out + 13, clamp_byte(f->ascent, 0, 255));
    gw8(out + 14, clamp_byte(f->descent, 0, 255));
    gw8(out + 15, clamp_byte(scale.across->widest, 0, 255));
    int leading = f->leading;
    gw8(out + 16, (uint8_t)(int8_t)(leading < -128 ? -128 : leading > 127 ? 127 : leading));
    gw8(out + 17, (uint8_t)((st.face & ~(FONT_BOLD | FONT_ITALIC)) | f->synthetic));
    gw32(out + 18, NATURAL_SCALE);
    gw32(out + 22, NATURAL_SCALE);
    R32(c, out);
}

BRIDGE(b_FetchFontInfo)
{
    int16_t id = (int16_t)A(c, 0);
    if (!A(c, 3)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    struct qt_text_style st = {id, (int16_t)(uint8_t)A(c, 2), 1, (int16_t)A(c, 1), 0, 0};
    write_font_info(A(c, 3), style_font(&st), st.face);
    R32(c, noErr);
}

BRIDGE(b_StandardGlyphs) { R32(c, (uint32_t)unimpErr); }
BRIDGE(b_SetFScaleDisable) { fscale_disable = (uint8_t)A(c, 0) != 0; }
BRIDGE(b_SetPreserveGlyph) { preserve_glyph = (uint8_t)A(c, 0) != 0; }
BRIDGE(b_GetPreserveGlyph) { R32(c, (uint32_t)preserve_glyph); }
BRIDGE(b_LMGetLastFOND) { R32(c, last_fond); }
BRIDGE(b_LMSetLastFOND) { last_fond = A(c, 0); }
BRIDGE(b_LMGetWidthListHand)
{
    if (!width_list) width_list = s32_handle_new(0, 0);
    R32(c, width_list);
}
BRIDGE(b_LMSetWidthListHand) { width_list = A(c, 0); }
BRIDGE(b_LMGetWidthPtr) { R32(c, gr32(width_handle())); }
BRIDGE(b_LMSetWidthPtr) { (void)c; }
BRIDGE(b_LMGetWidthTabHandle) { R32(c, width_handle()); }
BRIDGE(b_LMSetWidthTabHandle) { (void)c; }
BRIDGE(b_LMGetLastSPExtra) { R32(c, (uint32_t)last_sp_extra); }
BRIDGE(b_LMSetLastSPExtra) { last_sp_extra = (int32_t)A(c, 0); }

static const struct bridge_def defs[] = {
    BFN("_CharWidth", b_CharWidth),
    BFN("_StringWidth", b_StringWidth),
    BFN("_TextWidth", b_TextWidth),
    BFN("_GetFontInfo", b_GetFontInfo),
    BFN("_FontMetrics", b_FontMetrics),
    BFN("_StdTxMeas", b_StdTxMeas),
    BFN("_IsOutline", b_IsOutline),
    BFN("_SetFractEnable", b_SetFractEnable),
    BFN("_LMGetFractEnable", b_LMGetFractEnable),
    BFN("_LMSetFractEnable", b_LMSetFractEnable),
    BFN("_GetOutlinePreferred", b_GetOutlinePreferred),
    BFN("_SetOutlinePreferred", b_SetOutlinePreferred),
    BFN("_OutlineMetrics", b_OutlineMetrics),
    BFN("_DrawChar", b_DrawChar),
    BFN("_DrawString", b_DrawString),
    BFN("_DrawText", b_DrawText),
    BFN("_StdText", b_StdText),
    BFN("_SpaceExtra", b_SpaceExtra),
    BFN("_CharExtra", b_CharExtra),
    BFN("_MeasureText", b_MeasureText),
    BFN("_MeasureJustified", b_MeasureJustified),
    BFN("_CharToPixel", b_CharToPixel),
    BFN("_PixelToChar", b_PixelToChar),
    BFN("_PortionLine", b_PortionLine),
    BFN("_DrawJustified", b_DrawJustified),
    BFN("_VisibleLength", b_VisibleLength),
    BFN("_HiliteText", b_HiliteText),
    BFN("_GetFormatOrder", b_GetFormatOrder),
    BFN("_NewStyleRunDirectionUPP", bridge_upp_new),
    BFN("_DisposeStyleRunDirectionUPP", bridge_upp_dispose),
    BFN("_InvokeStyleRunDirectionUPP", b_InvokeStyleRunDirectionUPP),
    BFN("_QDTextBounds", b_QDTextBounds),
    BFN("_stdtext", b_stdtext),
    BFN("_TruncString", b_TruncString),
    BFN("_TruncText", b_TruncText),
    BFN("_StyledLineBreak", b_StyledLineBreak),
    BFN("_SetAntiAliasedTextEnabled", b_SetAntiAliasedTextEnabled),
    BFN("_IsAntiAliasedTextEnabled", b_IsAntiAliasedTextEnabled),
    BFN("_FMSwapFont", b_FMSwapFont),
    BFN("_FetchFontInfo", b_FetchFontInfo),
    BFN("_StandardGlyphs", b_StandardGlyphs),
    BFN("_SetFScaleDisable", b_SetFScaleDisable),
    BFN("_SetPreserveGlyph", b_SetPreserveGlyph),
    BFN("_GetPreserveGlyph", b_GetPreserveGlyph),
    BFN("_LMGetLastFOND", b_LMGetLastFOND),
    BFN("_LMSetLastFOND", b_LMSetLastFOND),
    BFN("_LMGetWidthListHand", b_LMGetWidthListHand),
    BFN("_LMSetWidthListHand", b_LMSetWidthListHand),
    BFN("_LMGetWidthPtr", b_LMGetWidthPtr),
    BFN("_LMSetWidthPtr", b_LMSetWidthPtr),
    BFN("_LMGetWidthTabHandle", b_LMGetWidthTabHandle),
    BFN("_LMSetWidthTabHandle", b_LMSetWidthTabHandle),
    BFN("_LMGetLastSPExtra", b_LMGetLastSPExtra),
    BFN("_LMSetLastSPExtra", b_LMSetLastSPExtra),
};

void s32_qd_text_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
