/* kMenuItemAttrCustomDraw: what a program draws in its menu items, as a picture in the title of the item that macOS shows */
#import "carbon_menus.h"
#import "carbon_controls.h"
#include "carbon_dialogs.h"

#import <objc/runtime.h>
#include <math.h>

enum { MARK_COLUMN = 21, END_MARGIN = 14, TEXT_LEFT = 17, TEXT_HEIGHT = 15, SCALE = 2 };

static struct mitem *drawing;
static int left_standard;

int menu_drawn_builtin(struct menu *m, uint32_t event)
{
    uint32_t kind = carbon_event_kind(event);
    int measures = kind == kEventMenuMeasureItemWidth || kind == kEventMenuMeasureItemHeight;
    if (!measures && kind != kEventMenuDrawItem && kind != kEventMenuDrawItemContent) return eventNotHandledErr;
    uint16_t index = 0;
    int16_t r[4];
    if (!carbon_event_get_param(event, kEventParamMenuItemIndex, typeMenuItemIndex, 2, &index)) return eventNotHandledErr;
    struct mitem *it = menu_item(m, index);
    if (!it) return eventNotHandledErr;
    if (measures) {
        int wide = kind == kEventMenuMeasureItemWidth;
        double size = wide ? menu_item_width(m, it) : menu_item_height(m, index - 1);
        if (m->cocoa) size -= wide ? menu_item_text_width(m, it) : TEXT_HEIGHT; /* TextMate adds its title's size */
        int16_t value = (int16_t)lround(size);
        carbon_event_set_param(event, wide ? kEventParamMenuItemWidth : kEventParamMenuItemHeight, typeSInt16, 2, &value);
        return noErr;
    }
    if (!carbon_event_get_param(event, kEventParamMenuItemBounds, typeQDRectangle, 8, r)) return eventNotHandledErr;
    if (kind == kEventMenuDrawItem) {
        uint32_t content = menu_event(kEventMenuDrawItemContent, m, 0);
        static const struct { uint32_t name, type, size; } passed[] = {
            {kEventParamMenuItemIndex, typeMenuItemIndex, 2}, {kEventParamMenuItemBounds, typeQDRectangle, 8},
            {kEventParamMenuDrawState, typeThemeMenuState, 2}, {kEventParamMenuItemType, typeThemeMenuItemType, 2},
            {kEventParamCGContextRef, typeCGContextRef, 4}, {kEventParamMenuContextHeight, typeIEEE32BitFloatingPoint, 4}};
        for (size_t k = 0; k < sizeof(passed) / sizeof(passed[0]); ++k) {
            uint8_t value[8];
            if (carbon_event_get_param(event, passed[k].name, passed[k].type, passed[k].size, value))
                carbon_event_set_param(content, passed[k].name, passed[k].type, passed[k].size, value);
        }
        int16_t depth = 32;
        uint8_t color = 1;
        carbon_event_set_param(content, kEventParamDeviceDepth, typeSInt16, 2, &depth);
        carbon_event_set_param(content, kEventParamDeviceColor, typeBoolean, 1, &color);
        int32_t status = menu_send(content, m, kEventTargetDontPropagate);
        carbon_event_release(content);
        return status;
    }
    if (it == drawing) left_standard = 1;
    @autoreleasepool {
        NSFont *font = [NSFont menuFontOfSize:0];
        int16_t base = (int16_t)lround(r[0] + (r[2] - r[0] + [font ascender] + [font descender]) / 2);
        int16_t text[4] = {(int16_t)(base - ceil([font ascender])), (int16_t)(r[1] + MARK_COLUMN),
                           (int16_t)(base + ceil(-[font descender])), 0};
        text[3] = (int16_t)(text[1] + ceil(menu_item_text_width(m, it)));
        carbon_event_set_param(event, kEventParamMenuTextBounds, typeQDRectangle, 8, text);
        carbon_event_set_param(event, kEventParamMenuTextBaseline, typeSInt16, 2, &base);
        if (it->mark) {
            int16_t mark[4] = {text[0], (int16_t)(r[1] + 6), text[2], (int16_t)(r[1] + MARK_COLUMN - 3)};
            carbon_event_set_param(event, kEventParamMenuMarkBounds, typeQDRectangle, 8, mark);
        }
        double key = menu_item_key_width(it);
        if (key > 0 && !menu_submenu(it)) {
            int16_t keys[4] = {text[0], (int16_t)(r[3] - ceil(key) + 5), text[2], (int16_t)(r[3] - END_MARGIN)};
            carbon_event_set_param(event, kEventParamMenuCommandKeyBounds, typeQDRectangle, 8, keys);
        }
    }
    return noErr;
}

int16_t menu_item_custom_size(struct menu *m, int index0, int height)
{
    uint32_t param = height ? kEventParamMenuItemHeight : kEventParamMenuItemWidth;
    int16_t standard = (int16_t)(height ? menu_item_height(m, index0) : lround(menu_item_width(m, &m->items[index0])));
    double text = height ? TEXT_HEIGHT : menu_item_text_width(m, &m->items[index0]);
    uint32_t event = menu_event(height ? kEventMenuMeasureItemHeight : kEventMenuMeasureItemWidth, m, 0);
    uint16_t index = (uint16_t)(index0 + 1);
    carbon_event_set_param(event, kEventParamMenuItemIndex, typeMenuItemIndex, 2, &index);
    int16_t value = standard;
    if (menu_send(event, m, kEventTargetDontPropagate) == noErr) carbon_event_get_param(event, param, typeSInt16, 2, &value);
    carbon_event_release(event);
    return m->cocoa && value < standard ? (int16_t)lround(value + text) : value;
}

static CGContextRef bitmap(uint32_t pixels, int width, int height)
{
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGContextRef cg = CGBitmapContextCreate(g2h(pixels), (size_t)width, (size_t)height, 8, (size_t)width * 4, space,
                                            (CGBitmapInfo)kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Host);
    CGColorSpaceRelease(space);
    return cg;
}

static int first_column(const uint32_t *p, int width, int height, uint32_t mask)
{
    for (int x = 0; x < width; ++x)
        for (int y = 0; y < height; ++y)
            if (p[y * width + x] & mask) return x;
    return -1;
}

/* the program's drawing of one item, on nothing; *left is where it begins, in points */
static CGImageRef draw_item(struct menu *m, int k, int width, int height, int selected, double *left, int *standard)
{
    int w = width * SCALE, h = height * SCALE;
    uint32_t pixels = gcalloc((size_t)h, (size_t)w * 4), plain = gcalloc((size_t)height, (size_t)width * 4);
    CGContextRef cg = pixels ? bitmap(pixels, w, h) : NULL, flat = plain ? bitmap(plain, width, height) : NULL;
    uint32_t port = flat ? ctl_pixels_port(flat) : 0, old = ctl_current_port();
    CGImageRef image = NULL;
    if (cg && port) {
        CGContextScaleCTM(cg, SCALE, SCALE);
        ctl_set_current_port(port);
        struct mitem *it = &m->items[k];
        uint32_t event = menu_event(kEventMenuDrawItem, m, 0);
        uint16_t index = (uint16_t)(k + 1);
        int16_t whole[4] = {0, 0, (int16_t)height, (int16_t)width};
        int32_t top = 0, bottom = height;
        uint16_t state = it->attributes & kMenuItemAttrDisabled ? kThemeMenuDisabled : selected ? kThemeMenuSelected : kThemeMenuActive;
        uint16_t type = menu_submenu(it) ? kThemeMenuItemHierarchical : kThemeMenuItemPlain;
        uint32_t context = s32_cf_to_guest(cg);
        float tall = height;
        carbon_event_set_param(event, kEventParamCurrentBounds, typeQDRectangle, 8, whole);
        carbon_event_set_param(event, kEventParamMenuItemIndex, typeMenuItemIndex, 2, &index);
        carbon_event_set_param(event, kEventParamMenuItemBounds, typeQDRectangle, 8, whole);
        carbon_event_set_param(event, kEventParamMenuVirtualTop, typeSInt32, 4, &top);
        carbon_event_set_param(event, kEventParamMenuVirtualBottom, typeSInt32, 4, &bottom);
        carbon_event_set_param(event, kEventParamMenuDrawState, typeThemeMenuState, 2, &state);
        carbon_event_set_param(event, kEventParamMenuItemType, typeThemeMenuItemType, 2, &type);
        carbon_event_set_param(event, kEventParamCGContextRef, typeCGContextRef, 4, &context);
        carbon_event_set_param(event, kEventParamMenuContextHeight, typeIEEE32BitFloatingPoint, 4, &tall);
        struct mitem *outer = drawing;
        drawing = it;
        left_standard = 0;
        [NSGraphicsContext saveGraphicsState];
        menu_send(event, m, kEventTargetDontPropagate);
        [NSGraphicsContext restoreGraphicsState];
        *standard = left_standard;
        drawing = outer;
        carbon_event_release(event);
        ctl_set_current_port(old);
        int x = first_column(g2h(pixels), w, h, 0xff000000);
        if (x >= 0) {
            image = CGBitmapContextCreateImage(cg);
            *left = (double)x / SCALE;
        } else if ((x = first_column(g2h(plain), width, height, 0xffffffff)) >= 0) { /* QuickDraw leaves the alpha empty */
            uint32_t *p = g2h(plain);
            for (int j = 0; j < width * height; ++j)
                if (p[j]) p[j] |= 0xff000000;
            image = CGBitmapContextCreateImage(flat);
            *left = x;
        }
    }
    if (port) DG("_DisposeGWorld", port);
    if (cg) CGContextRelease(cg);
    if (flat) CGContextRelease(flat);
    gfree(plain);
    gfree(pixels);
    return image;
}

@interface S32DrawnItem : NSObject {
@public
    id item;
    uint32_t menu;
    int width, height;
}
@end

@implementation S32DrawnItem
- (void)dealloc
{
    objc_storeWeak(&item, nil);
    [super dealloc];
}
- (double)base
{
    NSFont *font = [NSFont menuFontOfSize:0];
    return round((height + [font ascender] + [font descender]) / 2);
}
- (NSSize)size { return NSMakeSize(width - TEXT_LEFT - 4, height); }
- (void)drawTitle:(NSString *)title of:(NSMenuItem *)host in:(NSRect)to
{
    NSColor *color = ![host isEnabled] ? [NSColor disabledControlTextColor]
                     : [host isHighlighted] ? [NSColor selectedMenuItemTextColor] : [NSColor controlTextColor];
    NSFont *font = [NSFont menuFontOfSize:0];
    [title drawAtPoint:NSMakePoint(NSMinX(to), NSMaxY(to) - [self base] + [font descender])
        withAttributes:@{NSFontAttributeName : font, NSForegroundColorAttributeName : color}];
}
/* asked by macOS for each look of the item, so the program draws no menu that stays closed */
- (void)drawIn:(NSRect)to
{
    NSMenuItem *host = [[objc_loadWeak(&item) retain] autorelease];
    if (!host) return;
    struct menu *m = [NSThread isMainThread] ? menu_from_ref(menu) : NULL;
    int k = m ? (int)[[host menu] indexOfItem:host] : -1;
    if (k < 0 || k >= m->nitems || ![(NSString *)m->items[k].text isEqualToString:[host title]]) {
        [self drawTitle:[host title] of:host in:to];
        return;
    }
    menu_retain(m);
    struct mitem *it = &m->items[k];
    if (m->cocoa) it->attributes = (it->attributes & ~(uint32_t)kMenuItemAttrDisabled) | ([host isEnabled] ? 0 : kMenuItemAttrDisabled);
    double text = MARK_COLUMN + menu_item_text_width(m, it), left = 0;
    int dark = 0, standard = 1;
    if (@available(macOS 10.14, *)) dark = [[[NSAppearance currentAppearance] name] rangeOfString:@"Dark"].length > 0;
    CGImageRef image = draw_item(m, k, width, height, [host isHighlighted] || dark, &left, &standard);
    if (standard && (!image || left >= text)) [self drawTitle:[host title] of:host in:to];
    if (image) {
        CGContextRef cg = [[NSGraphicsContext currentContext] CGContext];
        CGContextSaveGState(cg);
        CGContextClipToRect(cg, NSRectToCGRect(to));
        CGContextDrawImage(cg, CGRectMake(NSMinX(to) - (standard && left >= text ? MARK_COLUMN : TEXT_LEFT), NSMinY(to), width, height), image);
        CGContextRestoreGState(cg);
        CGImageRelease(image);
    }
    menu_release(m);
}
@end

int menu_draws_items(struct menu *m)
{
    for (int k = 0; k < m->nitems; ++k)
        if (m->items[k].attributes & kMenuItemAttrCustomDraw) return 1;
    return 0;
}

/* the attributed title takes the place of the plain one, which the program may still ask for */
static void set_drawn(struct menu *m, int k, NSMenuItem *item, NSAttributedString *title)
{
    static char ours;
    if (!title && !objc_getAssociatedObject(item, &ours)) return;
    [item setAttributedTitle:title];
    CFStringRef text = menu_copy_item_text(m, &m->items[k]);
    [item setTitle:(NSString *)text];
    CFRelease(text);
    objc_setAssociatedObject(item, &ours, title ? @YES : nil, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
}

static int drawn(struct mitem *it) { return (it->attributes & kMenuItemAttrCustomDraw) && !menu_item_separator(it); }

void menu_drawn_titles(struct menu *m, NSArray *items)
{
    int n = m->nitems < (int)[items count] ? m->nitems : (int)[items count];
    double widest = 0;
    for (int k = 0; k < n && k < m->nitems; ++k) {
        double w = drawn(&m->items[k]) ? menu_item_custom_size(m, k, 0) : 0;
        if (w > widest) widest = w;
    }
    int width = (int)ceil(widest) + MARK_COLUMN + END_MARGIN;
    for (int k = 0; k < n && k < m->nitems; ++k) {
        NSMenuItem *item = [items objectAtIndex:(NSUInteger)k];
        int height = drawn(&m->items[k]) ? menu_item_custom_size(m, k, 1) : 0;
        if (height <= 0 || height > 1000 || widest <= 0 || width > 2000 || k >= m->nitems) {
            if (k < m->nitems) set_drawn(m, k, item, nil);
            continue;
        }
        S32DrawnItem *look = [[[S32DrawnItem alloc] init] autorelease];
        objc_storeWeak(&look->item, item);
        look->menu = m->ref;
        look->width = width;
        look->height = height;
        NSImage *image = [NSImage imageWithSize:[look size] flipped:NO drawingHandler:^BOOL(NSRect to) {
            [look drawIn:to];
            return YES;
        }];
        [image setCacheMode:NSImageCacheNever];
        NSTextAttachment *attachment = [[[NSTextAttachment alloc] init] autorelease];
        [attachment setImage:image];
        [attachment setBounds:NSMakeRect(0, [look base] - height, [look size].width, height)];
        NSMutableAttributedString *title =
            [[[NSAttributedString attributedStringWithAttachment:attachment] mutableCopy] autorelease];
        [title addAttribute:NSFontAttributeName value:[NSFont menuFontOfSize:0] range:NSMakeRange(0, [title length])];
        set_drawn(m, k, item, title);
    }
}
