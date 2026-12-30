/* kMenuItemAttrCustomDraw: what a program draws in its menu items, shown at the end of the host's own items */
#import "carbon_menus.h"
#import "carbon_controls.h"
#include "carbon_dialogs.h"

#import <objc/runtime.h>
#include <math.h>

enum { MARK_COLUMN = 21, END_MARGIN = 14, SCALE = 2 };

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
        int16_t value = (int16_t)(wide ? lround(menu_item_width(m, it)) : menu_item_height(m, index - 1));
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

/* the program's drawing of one item, on nothing; *cut is the part it used, in points from the top left */
static CGImageRef draw_item(struct menu *m, int k, int width, int height, int selected, CGRect *cut, int *standard)
{
    size_t row = (size_t)(width * SCALE) * 4, rows = (size_t)(height * SCALE);
    uint32_t pixels = gcalloc(rows, row);
    if (!pixels) return NULL;
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGBitmapInfo info = (CGBitmapInfo)kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Host;
    CGContextRef cg = CGBitmapContextCreate(g2h(pixels), (size_t)(width * SCALE), rows, 8, row, space, info);
    uint32_t plain = gcalloc((size_t)height, (size_t)width * 4);
    CGContextRef flat = plain ? CGBitmapContextCreate(g2h(plain), (size_t)width, (size_t)height, 8, (size_t)width * 4, space, info) : NULL;
    CGColorSpaceRelease(space);
    CGImageRef image = NULL;
    uint32_t port = flat ? ctl_pixels_port(flat) : 0, old = ctl_current_port();
    if (cg) {
        CGContextScaleCTM(cg, SCALE, SCALE);
        if (port) ctl_set_current_port(port);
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
        drawing = it;
        left_standard = 0;
        menu_send(event, m, kEventTargetDontPropagate);
        *standard = left_standard;
        drawing = NULL;
        carbon_event_release(event);
        ctl_set_current_port(old);
        const uint8_t *data = g2h(pixels);
        const uint32_t *quick = plain ? g2h(plain) : NULL;
        int scale = SCALE, w = width * SCALE, h = height * SCALE, l = w, t = h, r = 0, b = 0;
        for (int pass = 0; pass < 2 && r <= l; ++pass) {
            if (pass) {
                if (!flat) break;
                data = (const uint8_t *)quick, scale = 1, w = width, h = height, l = w, t = h;
            }
            const uint32_t *p = (const uint32_t *)data;
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x)
                    if (pass ? p[y * w + x] != 0 : p[y * w + x] >> 24) {
                        l = x < l ? x : l, r = x + 1 > r ? x + 1 : r;
                        t = y < t ? y : t, b = y + 1 > b ? y + 1 : b;
                    }
        }
        if (r > l) {
            if (scale == 1) { /* QuickDraw leaves the alpha empty */
                uint32_t *p = g2h(plain);
                for (int j = 0; j < w * h; ++j)
                    if (p[j]) p[j] |= 0xff000000;
            }
            CGImageRef all = CGBitmapContextCreateImage(scale == 1 ? flat : cg);
            image = CGImageCreateWithImageInRect(all, CGRectMake(l, t, r - l, b - t));
            CGImageRelease(all);
            *cut = CGRectMake((double)l / scale, (double)t / scale, (double)(r - l) / scale, (double)(b - t) / scale);
        }
    }
    if (port) DG("_DisposeGWorld", port);
    if (cg) CGContextRelease(cg);
    if (flat) CGContextRelease(flat);
    gfree(plain);
    gfree(pixels);
    return image;
}

static NSImage *drawn_image(NSMenuItem *item, CGImageRef normal, CGImageRef selected, NSSize size)
{
    NSImage *one = [[[NSImage alloc] initWithCGImage:normal size:size] autorelease];
    NSImage *other = selected ? [[[NSImage alloc] initWithCGImage:selected size:size] autorelease] : one;
    NSImage *image = [NSImage imageWithSize:size flipped:NO drawingHandler:^BOOL(NSRect to) {
        int dark = 0;
        if (@available(macOS 10.14, *))
            dark = [[[NSAppearance currentAppearance] name] rangeOfString:@"Dark"].length > 0;
        [([item isHighlighted] || dark ? other : one) drawInRect:to];
        return YES;
    }];
    [image setCacheMode:NSImageCacheNever];
    return image;
}

/* the attributed title takes the place of the plain one, which the program may still ask for */
static void set_title(struct menu *m, struct mitem *it, NSMenuItem *item)
{
    CFStringRef text = menu_copy_item_text(m, it);
    [item setTitle:(NSString *)text];
    CFRelease(text);
}

int menu_draws_items(struct menu *m)
{
    for (int k = 0; k < m->nitems; ++k)
        if (m->items[k].attributes & kMenuItemAttrCustomDraw) return 1;
    return 0;
}

void menu_drawn_titles(struct menu *m, NSArray *items)
{
    static char ours;
    int n = m->nitems < (int)[items count] ? m->nitems : (int)[items count];
    double widest = 0;
    for (int k = 0; k < n; ++k) {
        struct mitem *it = &m->items[k];
        NSMenuItem *item = [items objectAtIndex:(NSUInteger)k];
        if (it->attributes & kMenuItemAttrCustomDraw) {
            double w = menu_item_custom_size(m, k, 0);
            if (w > widest) widest = w;
        } else if (objc_getAssociatedObject(item, &ours)) {
            [item setAttributedTitle:nil];
            set_title(m, it, item);
            objc_setAssociatedObject(item, &ours, nil, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
        }
    }
    int width = (int)ceil(widest) + MARK_COLUMN + END_MARGIN;
    if (widest <= 0 || width > 2000) return;
    for (int k = 0; k < n; ++k) {
        struct mitem *it = &m->items[k];
        if (!(it->attributes & kMenuItemAttrCustomDraw) || menu_item_separator(it)) continue;
        NSMenuItem *item = [items objectAtIndex:(NSUInteger)k];
        CGRect cut = CGRectZero, again = CGRectZero;
        int standard = 1, height = menu_item_custom_size(m, k, 1);
        uint32_t ref = m->ref;
        CGImageRef normal = height > 0 && height < 1000 ? draw_item(m, k, width, height, 0, &cut, &standard) : NULL;
        if (!normal) continue;
        if (menu_from_ref(ref) != m || k >= m->nitems) {
            CGImageRelease(normal);
            return;
        }
        it = &m->items[k];
        CGImageRef selected = draw_item(m, k, width, height, 1, &again, &standard);
        if (selected && !CGRectEqualToRect(cut, again)) {
            CGImageRelease(selected);
            selected = NULL;
        }
        NSFont *font = [NSFont menuFontOfSize:0];
        double base = round((height + [font ascender] + [font descender]) / 2);
        NSTextAttachment *attachment = [[[NSTextAttachment alloc] init] autorelease];
        [attachment setImage:drawn_image(item, normal, selected, NSSizeFromCGSize(cut.size))];
        [attachment setBounds:NSMakeRect(0, base - CGRectGetMaxY(cut), cut.size.width, cut.size.height)];
        CGImageRelease(normal);
        if (selected) CGImageRelease(selected);
        NSMutableAttributedString *title = [[[NSMutableAttributedString alloc] init] autorelease];
        if (standard) {
            CFStringRef text = menu_copy_item_text(m, it);
            NSMutableParagraphStyle *style = [[[NSMutableParagraphStyle alloc] init] autorelease];
            NSTextTab *tab = [[[NSTextTab alloc] initWithTextAlignment:NSTextAlignmentRight location:width - MARK_COLUMN - END_MARGIN
                                                               options:@{}] autorelease];
            [style setTabStops:@[tab]];
            [title appendAttributedString:[[[NSAttributedString alloc] initWithString:[(NSString *)text stringByAppendingString:@"\t"]
                                                                           attributes:nil] autorelease]];
            CFRelease(text);
            [title appendAttributedString:[NSAttributedString attributedStringWithAttachment:attachment]];
            [title addAttributes:@{NSFontAttributeName : font, NSParagraphStyleAttributeName : style} range:NSMakeRange(0, [title length])];
        } else {
            [title appendAttributedString:[NSAttributedString attributedStringWithAttachment:attachment]];
            [title addAttribute:NSFontAttributeName value:font range:NSMakeRange(0, [title length])];
        }
        [item setAttributedTitle:title];
        set_title(m, it, item);
        objc_setAssociatedObject(item, &ours, @YES, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    }
}
