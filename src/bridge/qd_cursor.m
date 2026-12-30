#import <AppKit/AppKit.h>

#include "qd_internal.h"
#include "window.h"

#include <pthread.h>

uint32_t carbon_get_resource(uint32_t type, int16_t id);
uint8_t *s32_resource_stored(uint32_t type, int16_t id, uint32_t *size);
int s32_named_cursor_known(const char *name);
void carbon_pointer_to_global(NSPoint p, double *h, double *v);

enum { CURSOR_SIZE = 68, CCRSR_SIZE = 96, invalidComponentIDErr = -3000 };

static const uint16_t arrow_data[16] = {0x0000, 0x4000, 0x6000, 0x7000, 0x7800, 0x7c00, 0x7e00, 0x7f00,
                                        0x7f80, 0x7c00, 0x6c00, 0x4600, 0x0600, 0x0300, 0x0300, 0x0000};
static const uint16_t arrow_mask[16] = {0xc000, 0xe000, 0xf000, 0xf800, 0xfc00, 0xfe00, 0xff00, 0xff80,
                                        0xffc0, 0xffe0, 0xfe00, 0xef00, 0xcf00, 0x8780, 0x0780, 0x0380};

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t arrow;
static uint8_t current[CURSOR_SIZE];
static int current_known;
static float cursor_scale = 1;
static int cursor_new = 255;

static uint32_t arrow_cursor(void)
{
    pthread_mutex_lock(&lock);
    if (!arrow) {
        arrow = gcalloc(1, CURSOR_SIZE);
        for (int k = 0; k < 16; ++k) {
            gw16(arrow + 2 * (uint32_t)k, arrow_data[k]);
            gw16(arrow + 32 + 2 * (uint32_t)k, arrow_mask[k]);
        }
        gw16(arrow + 64, 1);
        gw16(arrow + 66, 1);
    }
    pthread_mutex_unlock(&lock);
    return arrow;
}

uint32_t qd_arrow_cursor(void) { return arrow_cursor(); }

int qd_cursor_is_arrow(const uint8_t *cursor)
{
    uint16_t native[34];
    memcpy(native, arrow_data, 32);
    memcpy(native + 16, arrow_mask, 32);
    native[32] = native[33] = 1;
    return !memcmp(cursor, native, CURSOR_SIZE);
}

void qd_cursor_rows(const uint8_t *cursor, uint16_t data[16], uint16_t mask[16])
{
    if (qd_cursor_is_arrow(cursor)) {
        memcpy(data, arrow_data, 32);
        memcpy(mask, arrow_mask, 32);
        return;
    }
    for (int k = 0; k < 16; ++k) {
        data[k] = qt_be16(cursor + 2 * k);
        mask[k] = qt_be16(cursor + 32 + 2 * k);
    }
}

void qd_cursor_noted(uint32_t cursor)
{
    if (!cursor) return;
    memcpy(current, g2h(cursor), CURSOR_SIZE);
    current_known = 1;
}

BRIDGE(b_GetQDGlobalsArrow)
{
    if (A(c, 0)) memcpy(g2h(A(c, 0)), g2h(arrow_cursor()), CURSOR_SIZE);
    R32(c, A(c, 0));
}

BRIDGE(b_SetQDGlobalsArrow)
{
    if (!A(c, 0)) return;
    memcpy(g2h(arrow_cursor()), g2h(A(c, 0)), CURSOR_SIZE);
}

BRIDGE(b_QDIsNamedPixMapCursorRegistered) { R32(c, AS(c, 0) ? (uint32_t)s32_named_cursor_known(AS(c, 0)) : 0); }

BRIDGE(b_QDUnregisterNamedPixMapCursur)
{
    uint32_t fn = bridge_lookup("_QDUnregisterNamedPixMapCursor");
    uint32_t args[1] = {A(c, 0)};
    R32(c, fn ? (uint32_t)cpu_call(fn, args, 1) : (uint32_t)paramErr);
}

BRIDGE(b_QDGetCursorNameForSystemCursor)
{
    static const char *const names[] = {"com.apple.qd.arrow", "com.apple.qd.ibeam", "com.apple.qd.ibeamxor",
                                        "com.apple.qd.alias", "com.apple.qd.copy",  "com.apple.qd.move"};
    static uint32_t guest[6];
    uint32_t id = A(c, 0);
    if (id >= 6) {
        R32(c, 0);
        return;
    }
    pthread_mutex_lock(&lock);
    if (!guest[id]) guest[id] = gstrdup(names[id]);
    uint32_t name = guest[id];
    pthread_mutex_unlock(&lock);
    R32(c, name);
}

BRIDGE(b_QDSetCursorScale)
{
    float scale = AF(c, 0);
    if (!(scale >= 0.5f)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    cursor_scale = scale;
    R32(c, noErr);
}

BRIDGE(b_QDGetCursorScale)
{
    if (!A(c, 0)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    memcpy(g2h(A(c, 0)), &cursor_scale, 4);
    R32(c, noErr);
}

BRIDGE(b_QDGetCursorData)
{
    uint32_t pm_out = A(c, 1), hot_out = A(c, 2);
    if (!pm_out) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    uint8_t cursor[CURSOR_SIZE];
    if (current_known) memcpy(cursor, current, CURSOR_SIZE);
    else memcpy(cursor, g2h(arrow_cursor()), CURSOR_SIZE);
    uint32_t pixels = gcalloc(1, 16 * 64), pm = s32_handle_new(PIXMAP_RECORD_SIZE, 1);
    if (!pixels || !pm) {
        R32(c, (uint32_t)memFullErr);
        return;
    }
    uint16_t data[16], mask[16];
    qd_cursor_rows(cursor, data, mask);
    for (int y = 0; y < 16; ++y) {
        for (int x = 0; x < 16; ++x) {
            int on = (data[y] >> (15 - x)) & 1, opaque = ((mask[y] >> (15 - x)) & 1) || on;
            uint32_t p = pixels + (uint32_t)(y * 64 + x * 4);
            uint8_t value = on ? 0 : 0xff;
            gw8(p, opaque ? 0xff : 0);
            gw8(p + 1, opaque ? value : 0);
            gw8(p + 2, opaque ? value : 0);
            gw8(p + 3, opaque ? value : 0);
        }
    }
    uint32_t m = gr32(pm);
    gw32(m, pixels);
    gw16(m + 4, 0x8000 | 64);
    const int16_t bounds[4] = {0, 0, 16, 16};
    qd_write_rect(m + 6, bounds);
    gw32(m + 22, 72 << 16);
    gw32(m + 26, 72 << 16);
    gw16(m + 30, 16);
    gw16(m + 32, 32);
    gw16(m + 34, 3);
    gw16(m + 36, 8);
    gw32(m + 38, k32ARGBPixelFormat);
    gw32(pm_out, pm);
    if (hot_out) memcpy(g2h(hot_out), cursor + 64, 4);
    R32(c, noErr);
}

BRIDGE(b_ShieldCursor)
{
    if (!A(c, 0)) return;
    int16_t r[4];
    qd_read_rect(A(c, 0), r);
    int dv = (int16_t)(A(c, 1) & 0xffff), dh = (int16_t)(A(c, 1) >> 16);
    double h = 0, v = 0;
    carbon_pointer_to_global([NSEvent mouseLocation], &h, &v);
    if (v < r[0] - dv || v >= r[2] - dv || h < r[1] - dh || h >= r[3] - dh) return;
    uint32_t hide = bridge_lookup("_HideCursor");
    if (hide) cpu_call(hide, NULL, 0);
}

BRIDGE(b_LMGetCursorNew) { R32(c, (uint32_t)cursor_new); }
BRIDGE(b_LMSetCursorNew) { cursor_new = (uint8_t)A(c, 0); }
BRIDGE(b_Nothing) { (void)c; }

BRIDGE(b_OpenCursorComponent)
{
    if (A(c, 1)) gw32(A(c, 1), 0);
    R32(c, (uint32_t)invalidComponentIDErr);
}

BRIDGE(b_ParamErr) { R32(c, (uint32_t)paramErr); }

static uint32_t pixmap_from_be(const uint8_t *m)
{
    uint32_t pm = s32_handle_new(PIXMAP_RECORD_SIZE, 1);
    if (!pm) return 0;
    uint32_t d = gr32(pm);
    gw16(d + 4, qt_be16(m + 4));
    for (int k = 0; k < 4; ++k) gw16(d + 6 + 2 * (uint32_t)k, qt_be16(m + 6 + 2 * k));
    gw16(d + 14, qt_be16(m + 14));
    gw16(d + 16, qt_be16(m + 16));
    gw32(d + 18, qt_be32(m + 18));
    gw32(d + 22, qt_be32(m + 22));
    gw32(d + 26, qt_be32(m + 26));
    for (int k = 0; k < 4; ++k) gw16(d + 30 + 2 * (uint32_t)k, qt_be16(m + 30 + 2 * k));
    return pm;
}

static uint32_t table_from_be(const uint8_t *t, uint32_t avail)
{
    if (avail < 8) return 0;
    int n = (int16_t)qt_be16(t + 6) + 1;
    if (n < 0 || 8 + 8 * (uint32_t)n > avail) return 0;
    uint32_t table = s32_handle_new(8 + 8 * (uint32_t)n, 1);
    if (!table) return 0;
    uint32_t d = gr32(table);
    gw32(d, qt_be32(t));
    gw16(d + 4, qt_be16(t + 4));
    gw16(d + 6, qt_be16(t + 6));
    for (int k = 0; k < 4 * n; ++k) gw16(d + 8 + 2 * (uint32_t)k, qt_be16(t + 8 + 2 * k));
    return table;
}

static uint32_t color_cursor(const uint8_t *r, uint32_t size)
{
    if (size < CCRSR_SIZE) return 0;
    uint32_t map_at = qt_be32(r + 2), data_at = qt_be32(r + 6);
    if (map_at + PIXMAP_RECORD_SIZE > size) {
        return 0;
    }
    uint32_t h = s32_handle_new(CCRSR_SIZE, 1);
    uint32_t pm = pixmap_from_be(r + map_at);
    if (!h || !pm) {
        s32_handle_dispose(h);
        s32_handle_dispose(pm);
        return 0;
    }
    uint32_t m = gr32(pm);
    uint32_t table_at = qt_be32(r + map_at + 42);
    if (table_at && table_at < size) gw32(m + 42, table_from_be(r + table_at, size - table_at));
    int16_t bounds[4];
    qd_read_rect(m + 6, bounds);
    uint32_t bytes = (uint32_t)(gr16(m + 4) & 0x3fff) * (uint32_t)(bounds[2] > bounds[0] ? bounds[2] - bounds[0] : 0);
    if (data_at + bytes > size) bytes = data_at < size ? size - data_at : 0;
    uint32_t data = s32_handle_new(bytes, 1);
    if (data && bytes) memcpy(g2h(gr32(data)), r + data_at, bytes);
    uint32_t p = gr32(h);
    gw16(p, qt_be16(r));
    gw32(p + 2, pm);
    gw32(p + 6, data);
    memcpy(g2h(p + 20), r + 20, 64);
    gw16(p + 84, qt_be16(r + 84));
    gw16(p + 86, qt_be16(r + 86));
    gw32(p + 92, qd_new_seed());
    return h;
}

BRIDGE(b_GetCCursor)
{
    uint32_t size = 0;
    uint8_t *stored = s32_resource_stored('crsr', (int16_t)A(c, 0), &size);
    R32(c, stored ? color_cursor(stored, size) : 0);
    free(stored);
}

BRIDGE(b_SetCCursor)
{
    uint32_t h = A(c, 0);
    if (!h || !gr32(h) || s32_headless()) return;
    uint32_t p = gr32(h), map = gr32(p + 2), data = gr32(p + 6);
    if (!map || !gr32(map) || !data || !gr32(data)) return;
    struct qt_pixels px;
    qt_pixmap_pixels(map, &px);
    px.base = g2h(gr32(data));
    int width = px.bounds[3] - px.bounds[1], height = px.bounds[2] - px.bounds[0];
    if (width <= 0 || height <= 0 || width > 64 || height > 64) return;
    @autoreleasepool {
        NSBitmapImageRep *rep = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL pixelsWide:width pixelsHigh:height
            bitsPerSample:8 samplesPerPixel:4 hasAlpha:YES isPlanar:NO colorSpaceName:NSDeviceRGBColorSpace
            bytesPerRow:width * 4 bitsPerPixel:32];
        uint8_t *out = [rep bitmapData];
        for (int y = 0; y < height; ++y) {
            for (int x = 0; x < width; ++x) {
                uint16_t rgb[3];
                qd_px_rgb(&px, qd_px_get(&px, x, y), rgb);
                int mask = y < 16 && x < 16 ? (qt_be16(g2h(p + 52 + 2 * (uint32_t)y)) >> (15 - x)) & 1 : 1;
                int invert = y < 16 && x < 16 ? (qt_be16(g2h(p + 20 + 2 * (uint32_t)y)) >> (15 - x)) & 1 : 0;
                uint8_t *o = out + y * width * 4 + x * 4;
                if (mask) {
                    o[0] = (uint8_t)(rgb[0] >> 8);
                    o[1] = (uint8_t)(rgb[1] >> 8);
                    o[2] = (uint8_t)(rgb[2] >> 8);
                    o[3] = 255;
                } else {
                    o[0] = o[1] = o[2] = 0;
                    o[3] = invert ? 255 : 0;
                }
            }
        }
        NSImage *image = [[NSImage alloc] initWithSize:NSMakeSize(width, height)];
        [image addRepresentation:rep];
        [rep release];
        NSCursor *cursor = [[NSCursor alloc] initWithImage:image
                                                   hotSpot:NSMakePoint((int16_t)gr16(p + 86), (int16_t)gr16(p + 84))];
        [image release];
        [cursor set];
        [cursor release];
    }
}

BRIDGE(b_DisposeCCursor)
{
    uint32_t h = A(c, 0);
    if (!h) return;
    if (gr32(h)) {
        uint32_t p = gr32(h);
        qd_dispose_pixmap(gr32(p + 2));
        s32_handle_dispose(gr32(p + 6));
        s32_handle_dispose(gr32(p + 10));
    }
    s32_handle_dispose(h);
}

BRIDGE(b_GetPattern)
{
    uint32_t res = carbon_get_resource('PAT ', (int16_t)A(c, 0));
    if (!res || !gr32(res) || s32_handle_size(res) < 8) {
        R32(c, 0);
        return;
    }
    R32(c, qt_handle_from(g2h(gr32(res)), 8));
}

static const uint8_t system_patterns[38][8] = {
    {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff}, {0xdd, 0xff, 0x77, 0xff, 0xdd, 0xff, 0x77, 0xff},
    {0xdd, 0x77, 0xdd, 0x77, 0xdd, 0x77, 0xdd, 0x77}, {0xaa, 0x55, 0xaa, 0x55, 0xaa, 0x55, 0xaa, 0x55},
    {0x55, 0xff, 0x55, 0xff, 0x55, 0xff, 0x55, 0xff}, {0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa},
    {0xee, 0xdd, 0xbb, 0x77, 0xee, 0xdd, 0xbb, 0x77}, {0x88, 0x88, 0x88, 0x88, 0x88, 0x88, 0x88, 0x88},
    {0xb1, 0x30, 0x03, 0x1b, 0xd8, 0xc0, 0x0c, 0x8d}, {0x80, 0x10, 0x02, 0x20, 0x01, 0x08, 0x40, 0x04},
    {0xff, 0x88, 0x88, 0x88, 0xff, 0x88, 0x88, 0x88}, {0xff, 0x80, 0x80, 0x80, 0xff, 0x08, 0x08, 0x08},
    {0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, {0x80, 0x40, 0x20, 0x00, 0x02, 0x04, 0x08, 0x00},
    {0x82, 0x44, 0x39, 0x44, 0x82, 0x01, 0x01, 0x01}, {0xf8, 0x74, 0x22, 0x47, 0x8f, 0x17, 0x22, 0x71},
    {0x55, 0xa0, 0x40, 0x40, 0x55, 0x0a, 0x04, 0x04}, {0x20, 0x50, 0x88, 0x88, 0x88, 0x88, 0x05, 0x02},
    {0xbf, 0x00, 0xbf, 0xbf, 0xb0, 0xb0, 0xb0, 0xb0}, {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x80, 0x00, 0x08, 0x00, 0x80, 0x00, 0x08, 0x00}, {0x88, 0x00, 0x22, 0x00, 0x88, 0x00, 0x22, 0x00},
    {0x88, 0x22, 0x88, 0x22, 0x88, 0x22, 0x88, 0x22}, {0xaa, 0x00, 0xaa, 0x00, 0xaa, 0x00, 0xaa, 0x00},
    {0xff, 0x00, 0xff, 0x00, 0xff, 0x00, 0xff, 0x00}, {0x11, 0x22, 0x44, 0x88, 0x11, 0x22, 0x44, 0x88},
    {0xff, 0x00, 0x00, 0x00, 0xff, 0x00, 0x00, 0x00}, {0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80},
    {0xaa, 0x00, 0x80, 0x00, 0x88, 0x00, 0x80, 0x00}, {0xff, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80},
    {0x08, 0x1c, 0x22, 0xc1, 0x80, 0x01, 0x02, 0x04}, {0x88, 0x14, 0x22, 0x41, 0x88, 0x00, 0xaa, 0x00},
    {0x40, 0xa0, 0x00, 0x00, 0x04, 0x0a, 0x00, 0x00}, {0x03, 0x84, 0x48, 0x30, 0x0c, 0x02, 0x01, 0x01},
    {0x80, 0x80, 0x41, 0x3e, 0x08, 0x08, 0x14, 0xe3}, {0x10, 0x20, 0x54, 0xaa, 0xff, 0x02, 0x04, 0x08},
    {0x77, 0x89, 0x8f, 0x8f, 0x77, 0x98, 0xf8, 0xf8}, {0x00, 0x08, 0x14, 0x2a, 0x55, 0x2a, 0x14, 0x08},
};

BRIDGE(b_GetIndPattern)
{
    uint32_t out = A(c, 0);
    int index = (int16_t)A(c, 2), list = (int16_t)A(c, 1);
    uint32_t res = carbon_get_resource('PAT#', (int16_t)list);
    if (out && !res && list == 0 && index >= 1 && index <= 38) memcpy(g2h(out), system_patterns[index - 1], 8);
    uint32_t size = s32_handle_size(res);
    if (!out || !res || !gr32(res) || size < 2 || index < 1) return;
    const uint8_t *p = g2h(gr32(res));
    int count = qt_be16(p);
    if (index > count || 2 + 8 * (uint32_t)index > size) return;
    memcpy(g2h(out), p + 2 + 8 * (index - 1), 8);
}

BRIDGE(b_GetMaskTable)
{
    static uint32_t table;
    pthread_mutex_lock(&lock);
    if (!table) {
        table = gcalloc(3, 32);
        for (int k = 0; k < 16; ++k) {
            gw16(table + 2 * (uint32_t)k, (uint16_t)(0xffff0000u >> k));
            gw16(table + 32 + 2 * (uint32_t)k, (uint16_t)(0xffffu >> k));
            gw16(table + 64 + 2 * (uint32_t)k, (uint16_t)(0x8000u >> k));
        }
    }
    uint32_t t = table;
    pthread_mutex_unlock(&lock);
    R32(c, t);
}

static const struct bridge_def defs[] = {
    BFN("_GetQDGlobalsArrow", b_GetQDGlobalsArrow),
    BFN("_SetQDGlobalsArrow", b_SetQDGlobalsArrow),
    BFN("_QDIsNamedPixMapCursorRegistered", b_QDIsNamedPixMapCursorRegistered),
    BFN("_QDUnregisterNamedPixMapCursur", b_QDUnregisterNamedPixMapCursur),
    BFN("_QDGetCursorNameForSystemCursor", b_QDGetCursorNameForSystemCursor),
    BFN("_QDSetCursorScale", b_QDSetCursorScale),
    BFN("_QDGetCursorScale", b_QDGetCursorScale),
    BFN("_QDGetCursorData", b_QDGetCursorData),
    BFN("_ShieldCursor", b_ShieldCursor),
    BFN("_LMGetCursorNew", b_LMGetCursorNew),
    BFN("_LMSetCursorNew", b_LMSetCursorNew),
    BFN("_AllocCursor", b_Nothing),
    BFN("_QDDisplayWaitCursor", b_Nothing),
    BFN("_OpenCursorComponent", b_OpenCursorComponent),
    BFN("_CloseCursorComponent", b_ParamErr),
    BFN("_SetCursorComponent", b_ParamErr),
    BFN("_CursorComponentChanged", b_ParamErr),
    BFN("_CursorComponentSetData", b_ParamErr),
    BFN("_GetCCursor", b_GetCCursor),
    BFN("_SetCCursor", b_SetCCursor),
    BFN("_DisposeCCursor", b_DisposeCCursor),
    BFN("_GetPattern", b_GetPattern),
    BFN("_GetIndPattern", b_GetIndPattern),
    BFN("_GetMaskTable", b_GetMaskTable),
};

void qd_cursor_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
