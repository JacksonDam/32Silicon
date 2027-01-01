#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#pragma clang diagnostic ignored "-Wobjc-designated-initializers"

#import <AppKit/AppKit.h>

#include "game_center.h"
#include "longtail.h"
#include "objc_internal.h"
#include "window.h"

#include <mach-o/dyld.h>
#include <objc/message.h>
#include <objc/runtime.h>

enum { S32_BORDER = 4, S32_SEPARATOR_HEIGHT = 12, S32_TITLE_GAP = 6, S32_KEY_GAP = 20, S32_RIGHT_EDGE = 11, S32_BAR_EDGE = 8 };

@interface NSMenuView : NSView {
    NSMenu *_s32menu;
    NSMutableArray *_s32cells;
    NSFont *_s32font;
    NSMenuView *_s32attached;
    NSInteger _s32highlighted;
    CGFloat _s32padding;
    BOOL _s32horizontal, _s32needsSizing, _s32isAttached, _s32sizing;
    CGFloat _s32stateOffset, _s32stateWidth, _s32titleOffset, _s32titleWidth, _s32keyOffset, _s32keyWidth;
    NSRect *_s32rects;
    NSInteger _s32count;
}
+ (CGFloat)menuBarHeight;
- (void)setMenu:(NSMenu *)menu;
- (NSMenu *)menu;
- (void)setNeedsSizing:(BOOL)flag;
- (NSMenuItemCell *)menuItemCellForItemAtIndex:(NSInteger)index;
- (CGFloat)horizontalEdgePadding;
- (void)setHorizontalEdgePadding:(CGFloat)pad;
- (void)setHighlightedItemIndex:(NSInteger)index;
- (NSRect)rectOfItemAtIndex:(NSInteger)index;
- (void)detachSubmenu;
- (void)s32setAttached:(BOOL)flag;
@end

@interface S32MenuItemCell : NSMenuItemCell {
    NSMenuView *_s32view;
}
@end

@implementation S32MenuItemCell
- (void)setMenuView:(NSMenuView *)view { _s32view = view; }
- (NSMenuView *)menuView { return _s32view; }

- (CGFloat)keyEquivalentWidth
{
    CGFloat width = [super keyEquivalentWidth];
    NSString *key = [[self menuItem] keyEquivalent];
    if (width > 0 || ![key length]) return width;
    NSUInteger mask = [[self menuItem] keyEquivalentModifierMask];
    NSMutableString *text = [NSMutableString string];
    if (mask & NSEventModifierFlagControl) [text appendString:@"⌃"];
    if (mask & NSEventModifierFlagOption) [text appendString:@"⌥"];
    if (mask & NSEventModifierFlagShift) [text appendString:@"⇧"];
    if (mask & NSEventModifierFlagCommand) [text appendString:@"⌘"];
    [text appendString:[key uppercaseString]];
    NSFont *font = [self font] ? [self font] : [NSFont menuFontOfSize:0];
    return ceil([text sizeWithAttributes:[NSDictionary dictionaryWithObject:font forKey:NSFontAttributeName]].width);
}
@end

@implementation NSMenuView

+ (CGFloat)menuBarHeight
{
    if (s32_headless()) return 22.0;
    NSMenu *main = [NSApp mainMenu];
    return main ? [main menuBarHeight] : 22.0;
}

- (id)initWithFrame:(NSRect)frame
{
    self = [super initWithFrame:frame];
    if (!self) return nil;
    _s32cells = [[NSMutableArray alloc] init];
    _s32font = [[NSFont menuFontOfSize:0] retain];
    _s32highlighted = -1;
    _s32padding = 6.0;
    _s32needsSizing = YES;
    return self;
}

- (id)initAsTearOff { return [self initWithFrame:NSZeroRect]; }

- (void)dealloc
{
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    [_s32menu release];
    [_s32cells release];
    [_s32font release];
    [_s32attached release];
    free(_s32rects);
    [super dealloc];
}

- (BOOL)isFlipped { return YES; }

- (void)setMenu:(NSMenu *)menu
{
    NSNotificationCenter *center = [NSNotificationCenter defaultCenter];
    if (_s32menu) {
        [center removeObserver:self name:NSMenuDidAddItemNotification object:_s32menu];
        [center removeObserver:self name:NSMenuDidRemoveItemNotification object:_s32menu];
        [center removeObserver:self name:NSMenuDidChangeItemNotification object:_s32menu];
    }
    [menu retain];
    [_s32menu release];
    _s32menu = menu;
    if (menu) {
        [center addObserver:self selector:@selector(itemAdded:) name:NSMenuDidAddItemNotification object:menu];
        [center addObserver:self selector:@selector(itemRemoved:) name:NSMenuDidRemoveItemNotification object:menu];
        [center addObserver:self selector:@selector(itemChanged:) name:NSMenuDidChangeItemNotification object:menu];
    }
    [_s32cells removeAllObjects];
    [self setNeedsSizing:YES];
}

- (NSMenu *)menu { return _s32menu; }

static NSInteger note_index(NSNotification *note)
{
    id value = [[note userInfo] objectForKey:@"NSMenuItemIndex"];
    return [value respondsToSelector:@selector(integerValue)] ? [value integerValue] : -1;
}

- (void)itemChanged:(NSNotification *)notification { [self setNeedsSizing:YES]; }

- (void)itemAdded:(NSNotification *)notification
{
    NSInteger index = note_index(notification);
    if (index >= 0 && index <= (NSInteger)[_s32cells count]) [_s32cells insertObject:[NSNull null] atIndex:(NSUInteger)index];
    [self setNeedsSizing:YES];
}

- (void)itemRemoved:(NSNotification *)notification
{
    NSInteger index = note_index(notification);
    if (index >= 0 && index < (NSInteger)[_s32cells count]) [_s32cells removeObjectAtIndex:(NSUInteger)index];
    [self setNeedsSizing:YES];
}

- (void)update
{
    [_s32menu update];
    if (_s32needsSizing) [self sizeToFit];
}

- (void)setHorizontal:(BOOL)flag
{
    _s32horizontal = flag != NO;
    [self setNeedsSizing:YES];
}

- (BOOL)isHorizontal { return _s32horizontal; }

- (void)setFont:(NSFont *)font
{
    [font retain];
    [_s32font release];
    _s32font = font;
    for (id cell in _s32cells)
        if (cell != [NSNull null]) [cell setFont:font];
    [self setNeedsSizing:YES];
}

- (NSFont *)font { return _s32font; }

- (void)s32size
{
    if (_s32menu && _s32needsSizing && !_s32sizing) [self sizeToFit];
}

- (NSRect)innerRect
{
    [self s32size];
    return [self bounds];
}

- (NSRect)rectOfItemAtIndex:(NSInteger)index
{
    [self s32size];
    if (index < 0 || index >= _s32count || !_s32rects) return NSZeroRect;
    return _s32rects[index];
}

- (NSInteger)indexOfItemAtPoint:(NSPoint)point
{
    [self s32size];
    NSRect b = [self bounds];
    if (!NSPointInRect(point, b)) return -1;
    for (NSInteger k = 0; k < _s32count; ++k) {
        NSRect r = _s32rects[k];
        if (_s32horizontal) {
            if (point.x >= NSMinX(r) && point.x < NSMaxX(r)) return k;
        } else {
            CGFloat top = k == 0 ? NSMinY(b) : NSMinY(r), bottom = k == _s32count - 1 ? NSMaxY(b) : NSMaxY(r);
            if (point.y >= top && point.y < bottom) return k;
        }
    }
    return -1;
}

- (void)setNeedsDisplayForItemAtIndex:(NSInteger)index
{
    if (index < 0) return;
    NSRect r = [self rectOfItemAtIndex:index];
    if (NSIsEmptyRect(r)) return;
    if (!_s32horizontal) {
        NSRect b = [self bounds];
        if (index == 0) r = NSMakeRect(r.origin.x, NSMinY(b), r.size.width, NSMaxY(r) - NSMinY(b));
        if (index == _s32count - 1) r.size.height = NSMaxY(b) - r.origin.y;
    }
    [self setNeedsDisplayInRect:r];
}

- (void)setHighlightedItemIndex:(NSInteger)index
{
    NSInteger old = _s32highlighted;
    _s32highlighted = index < 0 ? -1 : index;
    if (old != _s32highlighted) {
        [self setNeedsDisplayForItemAtIndex:old];
        [self setNeedsDisplayForItemAtIndex:_s32highlighted];
    }
}

- (NSInteger)highlightedItemIndex { return _s32highlighted; }

- (CGFloat)stateImageOffset
{
    [self s32size];
    return _s32stateOffset;
}

- (CGFloat)stateImageWidth
{
    [self s32size];
    return _s32stateWidth;
}

- (CGFloat)imageAndTitleOffset
{
    [self s32size];
    return _s32titleOffset;
}

- (CGFloat)imageAndTitleWidth
{
    [self s32size];
    return _s32titleWidth;
}

- (CGFloat)keyEquivalentOffset
{
    [self s32size];
    return _s32keyOffset;
}

- (CGFloat)keyEquivalentWidth
{
    [self s32size];
    return _s32keyWidth;
}

- (void)setMenuItemCell:(NSMenuItemCell *)cell forItemAtIndex:(NSInteger)index
{
    NSInteger count = [_s32menu numberOfItems];
    if (!cell || index < 0 || index >= count) return;
    while ((NSInteger)[_s32cells count] < count) [_s32cells addObject:[NSNull null]];
    [cell setMenuItem:[_s32menu itemAtIndex:index]];
    if ([cell respondsToSelector:@selector(setMenuView:)]) ((void (*)(id, SEL, id))objc_msgSend)(cell, @selector(setMenuView:), self);
    [cell setNeedsSizing:YES];
    [_s32cells replaceObjectAtIndex:(NSUInteger)index withObject:cell];
    [self setNeedsSizing:YES];
}

- (NSMenuItemCell *)menuItemCellForItemAtIndex:(NSInteger)index
{
    NSInteger count = [_s32menu numberOfItems];
    if (index < 0 || index >= count) return nil;
    while ((NSInteger)[_s32cells count] < count) [_s32cells addObject:[NSNull null]];
    id cell = [_s32cells objectAtIndex:(NSUInteger)index];
    if (cell == [NSNull null]) {
        S32MenuItemCell *made = [[S32MenuItemCell alloc] initTextCell:@""];
        [made setMenuItem:[_s32menu itemAtIndex:index]];
        [made setMenuView:self];
        [made setFont:_s32font];
        [_s32cells replaceObjectAtIndex:(NSUInteger)index withObject:made];
        [made release];
        cell = made;
    }
    return cell;
}

- (NSMenuView *)attachedMenuView { return _s32attached; }

- (void)setNeedsSizing:(BOOL)flag { _s32needsSizing = flag != NO; }

- (BOOL)needsSizing { return _s32needsSizing; }

- (void)sizeToFit
{
    if (_s32sizing) return;
    _s32sizing = YES;
    NSInteger count = [_s32menu numberOfItems];
    CGFloat p = _s32padding, stateWidth = 0, titleWidth = 0, keyWidth = 0, tallest = 0;
    CGFloat *heights = calloc((size_t)(count ? count : 1), sizeof(CGFloat));
    CGFloat *widths = calloc((size_t)(count ? count : 1), sizeof(CGFloat));
    for (NSInteger k = 0; k < count; ++k) {
        NSMenuItemCell *cell = [self menuItemCellForItemAtIndex:k];
        [cell calcSize];
        CGFloat image = [cell imageWidth], title = [cell titleWidth];
        CGFloat both = image + title + (image > 0 && title > 0 ? p : 0);
        stateWidth = MAX(stateWidth, [cell stateImageWidth]);
        titleWidth = MAX(titleWidth, both);
        keyWidth = MAX(keyWidth, [cell keyEquivalentWidth]);
        heights[k] = [[_s32menu itemAtIndex:k] isSeparatorItem] ? S32_SEPARATOR_HEIGHT : [cell cellSize].height;
        widths[k] = both > 0 ? both + 2 * S32_BAR_EDGE : S32_SEPARATOR_HEIGHT;
        tallest = MAX(tallest, heights[k]);
    }
    free(_s32rects);
    _s32rects = calloc((size_t)(count ? count : 1), sizeof(NSRect));
    _s32count = count;
    _s32stateWidth = stateWidth;
    _s32titleWidth = titleWidth;
    _s32keyWidth = keyWidth;
    if (_s32horizontal) {
        _s32stateOffset = p;
        _s32titleOffset = p;
        _s32keyOffset = p;
        CGFloat x = S32_BAR_EDGE;
        for (NSInteger k = 0; k < count; ++k) {
            _s32rects[k] = NSMakeRect(x, 0, widths[k], tallest);
            x += widths[k];
        }
        [self setFrameSize:NSMakeSize(x + S32_BAR_EDGE, tallest)];
    } else {
        _s32stateOffset = p;
        _s32titleOffset = _s32stateOffset + stateWidth + S32_TITLE_GAP;
        _s32keyOffset = _s32titleOffset + titleWidth + (keyWidth > 0 ? S32_KEY_GAP : 0);
        CGFloat width = _s32keyOffset + keyWidth + S32_RIGHT_EDGE, y = S32_BORDER;
        for (NSInteger k = 0; k < count; ++k) {
            _s32rects[k] = NSMakeRect(0, y, width, heights[k]);
            y += heights[k];
        }
        [self setFrameSize:NSMakeSize(width, y + S32_BORDER)];
    }
    NSRect b = [self bounds];
    for (NSInteger k = 0; k < count; ++k) {
        _s32rects[k].origin.x += b.origin.x;
        _s32rects[k].origin.y += b.origin.y;
    }
    free(heights);
    free(widths);
    _s32needsSizing = NO;
    _s32sizing = NO;
}

- (NSMenu *)attachedMenu { return [_s32attached menu]; }

- (BOOL)isAttached { return _s32isAttached; }

- (void)s32setAttached:(BOOL)flag { _s32isAttached = flag; }

- (BOOL)isTornOff { return NO; }

static NSInteger submenu_item(NSMenu *menu, NSMenu *submenu)
{
    for (NSInteger k = 0; submenu && k < [menu numberOfItems]; ++k)
        if ([[menu itemAtIndex:k] submenu] == submenu) return k;
    return -1;
}

- (NSPoint)s32screenPoint:(NSPoint)point
{
    NSPoint p = [self convertPoint:point toView:nil];
    NSWindow *window = [self window];
    if (window) p = [window convertBaseToScreen:p];
    return p;
}

- (NSPoint)locationForSubmenu:(NSMenu *)submenu
{
    NSInteger index = submenu_item(_s32menu, submenu);
    if (index < 0) return NSZeroPoint;
    NSRect r = [self rectOfItemAtIndex:index];
    CGFloat height = 0;
    if (_s32attached && [_s32attached menu] == submenu) height = [_s32attached frame].size.height;
    else {
        NSMenuView *probe = [[[self class] alloc] initWithFrame:NSZeroRect];
        [probe setFont:_s32font];
        [probe setHorizontalEdgePadding:_s32padding];
        [probe setMenu:submenu];
        [probe sizeToFit];
        height = [probe frame].size.height;
        [probe release];
    }
    NSPoint corner = _s32horizontal ? [self s32screenPoint:NSMakePoint(NSMinX(r), NSMaxY(r))]
                                    : [self s32screenPoint:NSMakePoint(NSMaxX(r), NSMinY(r))];
    return NSMakePoint(corner.x, corner.y - height);
}

- (void)setWindowFrameForAttachingToRect:(NSRect)screenRect
                                onScreen:(NSScreen *)screen
                           preferredEdge:(NSRectEdge)edge
                       popUpSelectedItem:(NSInteger)selectedItemIndex
{
    if (_s32needsSizing) [self sizeToFit];
    NSSize size = [self frame].size;
    NSRect visible = screen ? [screen visibleFrame] : NSMakeRect(-1e6, -1e6, 2e6, 2e6);
    NSRect frame = {{0, 0}, size};
    if (selectedItemIndex >= 0 && selectedItemIndex < _s32count) {
        NSRect item = _s32rects[selectedItemIndex];
        frame.origin.x = NSMinX(screenRect) - NSMinX(item);
        frame.origin.y = NSMaxY(screenRect) - (size.height - NSMinY(item));
    } else {
        CGFloat below = NSMinY(screenRect) - NSMinY(visible), above = NSMaxY(visible) - NSMaxY(screenRect);
        CGFloat left = NSMinX(screenRect) - NSMinX(visible), right = NSMaxX(visible) - NSMaxX(screenRect);
        NSRectEdge use = edge;
        if (edge == NSMinYEdge || edge == NSMaxYEdge) {
            CGFloat room = edge == NSMinYEdge ? below : above, other = edge == NSMinYEdge ? above : below;
            if (room < size.height) use = other >= size.height || other > room ? (edge == NSMinYEdge ? NSMaxYEdge : NSMinYEdge) : edge;
        } else {
            CGFloat room = edge == NSMinXEdge ? left : right, other = edge == NSMinXEdge ? right : left;
            if (room < size.width) use = other >= size.width || other > room ? (edge == NSMinXEdge ? NSMaxXEdge : NSMinXEdge) : edge;
        }
        switch (use) {
        case NSMinYEdge: frame.origin = NSMakePoint(NSMinX(screenRect), NSMinY(screenRect) - size.height); break;
        case NSMaxYEdge: frame.origin = NSMakePoint(NSMinX(screenRect), NSMaxY(screenRect)); break;
        case NSMinXEdge: frame.origin = NSMakePoint(NSMinX(screenRect) - size.width, NSMaxY(screenRect) - size.height); break;
        default: frame.origin = NSMakePoint(NSMaxX(screenRect), NSMaxY(screenRect) - size.height); break;
        }
    }
    NSWindow *window = [self window];
    if (window) [window setFrame:[window frameRectForContentRect:frame] display:NO];
    else [self setFrame:frame];
}

- (void)detachSubmenu
{
    if (_s32attached) {
        [_s32attached detachSubmenu];
        [_s32attached s32setAttached:NO];
        [_s32attached release];
        _s32attached = nil;
    }
    [self setHighlightedItemIndex:-1];
}

- (void)attachSubmenuForItemAtIndex:(NSInteger)index
{
    if (index < 0 || index >= [_s32menu numberOfItems]) return;
    NSMenu *submenu = [[_s32menu itemAtIndex:index] submenu];
    if (!submenu) return;
    if (!_s32attached || [_s32attached menu] != submenu) {
        if (_s32attached) {
            [_s32attached detachSubmenu];
            [_s32attached s32setAttached:NO];
            [_s32attached release];
        }
        _s32attached = [[[self class] alloc] initWithFrame:NSZeroRect];
        [_s32attached setFont:_s32font];
        [_s32attached setHorizontalEdgePadding:_s32padding];
        [_s32attached setMenu:submenu];
    }
    [_s32attached sizeToFit];
    [_s32attached s32setAttached:YES];
    [self setHighlightedItemIndex:index];
}

- (void)performActionWithHighlightingForItemAtIndex:(NSInteger)index
{
    [self setHighlightedItemIndex:index];
    [_s32menu performActionForItemAtIndex:index];
    [self setHighlightedItemIndex:-1];
}

- (BOOL)trackWithEvent:(NSEvent *)event { return NO; }

- (CGFloat)horizontalEdgePadding { return _s32padding; }

- (void)setHorizontalEdgePadding:(CGFloat)pad
{
    _s32padding = pad;
    [self setNeedsSizing:YES];
}

- (void)drawRect:(NSRect)dirty
{
    [[NSColor windowBackgroundColor] set];
    NSRectFill([self bounds]);
    [self s32size];
    for (NSInteger k = 0; k < _s32count; ++k) {
        NSRect r = _s32rects[k];
        if (!NSIntersectsRect(r, dirty)) continue;
        NSMenuItemCell *cell = [self menuItemCellForItemAtIndex:k];
        [cell setHighlighted:k == _s32highlighted];
        [cell drawWithFrame:r inView:self];
    }
}

@end

static int has_method(Class cls, SEL sel)
{
    for (Class c = cls; c; c = class_getSuperclass(c)) {
        unsigned n = 0;
        Method *list = class_copyMethodList(c, &n);
        int found = 0;
        for (unsigned k = 0; k < n && !found; ++k) found = method_getName(list[k]) == sel;
        free(list);
        if (found) return 1;
    }
    return 0;
}

static void add_method(Class cls, SEL sel, IMP imp, const char *types)
{
    if (cls && !has_method(cls, sel)) class_addMethod(cls, sel, imp, types);
}

static void add_class_method(Class cls, SEL sel, IMP imp, const char *types)
{
    if (cls && !has_method(object_getClass(cls), sel)) class_addMethod(object_getClass(cls), sel, imp, types);
}

static NSPoint font_position(NSFont *self, SEL _cmd, NSGlyph glyph, NSUInteger relation, NSGlyph base, NSSize *advance, BOOL *exist)
{
    NSRect b = [self boundingRectForGlyph:base], g = [self boundingRectForGlyph:glyph];
    if (advance) {
        NSSize ab = [self advancementForGlyph:base], ag = [self advancementForGlyph:glyph];
        *advance = NSMakeSize(MAX(ab.width, ag.width), MAX(ab.height, ag.height));
    }
    if (exist) *exist = NO;
    CGFloat x = NSMidX(b) - NSMidX(g);
    if (relation == 2) return NSMakePoint(x, NSMaxY(b) - NSMinY(g));
    if (relation == 1) return NSMakePoint(x, NSMinY(b) - NSMaxY(g));
    return NSZeroPoint;
}

static void app_print_files(NSApplication *self, SEL _cmd, NSApplication *sender, NSArray *names)
{
    id delegate = [self delegate];
    SEL newer = @selector(application:printFiles:withSettings:showPrintPanels:);
    if ([delegate respondsToSelector:newer]) {
        ((NSUInteger (*)(id, SEL, id, id, id, BOOL))objc_msgSend)(delegate, newer, self, names, [NSDictionary dictionary], YES);
        return;
    }
    SEL single = @selector(application:printFile:);
    if (![delegate respondsToSelector:single]) return;
    BOOL ok = YES;
    for (NSString *name in names)
        if (!((BOOL (*)(id, SEL, id, id))objc_msgSend)(delegate, single, self, name)) ok = NO;
    @try {
        [self replyToOpenOrPrint:ok ? NSApplicationDelegateReplySuccess : NSApplicationDelegateReplyFailure];
    } @catch (NSException *e) {
    }
}

static void does_nothing(id self, SEL _cmd, id sender) {}
static BOOL returns_no(id self, SEL _cmd) { return NO; }

static NSString *net_service_information(NSNetService *self, SEL _cmd)
{
    NSData *data = [self TXTRecordData];
    if (![data length]) return nil;
    const uint8_t *p = [data bytes];
    NSUInteger n = [data length], at = 0;
    NSMutableString *out = [NSMutableString string];
    while (at < n) {
        NSUInteger length = p[at++];
        if (length > n - at) length = n - at;
        NSString *part = [[NSString alloc] initWithBytes:p + at length:length encoding:NSUTF8StringEncoding];
        if (!part) part = [[NSString alloc] initWithBytes:p + at length:length encoding:NSISOLatin1StringEncoding];
        if ([out length]) [out appendString:@"\001"];
        if (part) [out appendString:part];
        [part release];
        at += length;
    }
    return out;
}

static void net_service_set_information(NSNetService *self, SEL _cmd, NSString *text)
{
    if (!text) {
        [self setTXTRecordData:nil];
        return;
    }
    NSMutableData *data = [NSMutableData data];
    for (NSString *part in [text componentsSeparatedByString:@"\001"]) {
        NSData *bytes = [part dataUsingEncoding:NSUTF8StringEncoding];
        uint8_t length = (uint8_t)MIN([bytes length], (NSUInteger)255);
        [data appendBytes:&length length:1];
        [data appendBytes:[bytes bytes] length:length];
    }
    [self setTXTRecordData:data];
}

@interface S32FileCookieStorage : NSHTTPCookieStorage {
    NSURL *_s32file;
    NSMutableArray *_s32cookies;
    NSHTTPCookieAcceptPolicy _s32policy;
}
- (id)s32initWithFile:(NSURL *)file;
@end

@implementation S32FileCookieStorage

- (id)s32initWithFile:(NSURL *)file
{
    self = [super init];
    if (!self) return nil;
    _s32file = [file copy];
    _s32cookies = [[NSMutableArray alloc] init];
    _s32policy = NSHTTPCookieAcceptPolicyAlways;
    NSArray *saved = [NSArray arrayWithContentsOfURL:file];
    for (id properties in saved) {
        if (![properties isKindOfClass:[NSDictionary class]]) continue;
        NSHTTPCookie *cookie = [NSHTTPCookie cookieWithProperties:properties];
        if (cookie && !([cookie expiresDate] && [[cookie expiresDate] timeIntervalSinceNow] < 0)) [_s32cookies addObject:cookie];
    }
    return self;
}

- (void)dealloc
{
    [_s32file release];
    [_s32cookies release];
    [super dealloc];
}

- (void)s32save
{
    NSMutableArray *list = [NSMutableArray array];
    for (NSHTTPCookie *cookie in _s32cookies) {
        if ([cookie isSessionOnly] || ([cookie expiresDate] && [[cookie expiresDate] timeIntervalSinceNow] < 0)) continue;
        [list addObject:[cookie properties]];
    }
    [list writeToURL:_s32file atomically:YES];
}

static BOOL same_cookie(NSHTTPCookie *a, NSHTTPCookie *b)
{
    return [[a name] isEqualToString:[b name]] && [[a domain] caseInsensitiveCompare:[b domain]] == NSOrderedSame &&
           [[a path] isEqualToString:[b path]];
}

- (NSArray *)cookies { return [[_s32cookies copy] autorelease]; }

- (void)setCookie:(NSHTTPCookie *)cookie
{
    if (!cookie || _s32policy == NSHTTPCookieAcceptPolicyNever) return;
    for (NSUInteger k = 0; k < [_s32cookies count]; ++k) {
        if (same_cookie([_s32cookies objectAtIndex:k], cookie)) {
            [_s32cookies removeObjectAtIndex:k];
            break;
        }
    }
    if (!([cookie expiresDate] && [[cookie expiresDate] timeIntervalSinceNow] < 0)) [_s32cookies addObject:cookie];
    [self s32save];
}

- (void)deleteCookie:(NSHTTPCookie *)cookie
{
    for (NSUInteger k = 0; k < [_s32cookies count]; ++k) {
        if (same_cookie([_s32cookies objectAtIndex:k], cookie)) {
            [_s32cookies removeObjectAtIndex:k];
            [self s32save];
            return;
        }
    }
}

static BOOL domain_matches(NSString *host, NSString *domain)
{
    host = [host lowercaseString];
    domain = [domain lowercaseString];
    if ([domain hasPrefix:@"."]) {
        NSString *bare = [domain substringFromIndex:1];
        return [host isEqualToString:bare] || [host hasSuffix:domain];
    }
    return [host isEqualToString:domain];
}

- (NSArray *)cookiesForURL:(NSURL *)url
{
    NSMutableArray *out = [NSMutableArray array];
    NSString *host = [url host], *path = [url path];
    if (![path length]) path = @"/";
    for (NSHTTPCookie *cookie in _s32cookies) {
        if (!host || !domain_matches(host, [cookie domain])) continue;
        if (![path hasPrefix:[cookie path]]) continue;
        if ([cookie isSecure] && ![[[url scheme] lowercaseString] isEqualToString:@"https"]) continue;
        if ([cookie expiresDate] && [[cookie expiresDate] timeIntervalSinceNow] < 0) continue;
        [out addObject:cookie];
    }
    return out;
}

- (void)setCookies:(NSArray *)cookies forURL:(NSURL *)url mainDocumentURL:(NSURL *)main
{
    if (_s32policy == NSHTTPCookieAcceptPolicyNever) return;
    for (NSHTTPCookie *cookie in cookies) {
        if (_s32policy == NSHTTPCookieAcceptPolicyOnlyFromMainDocumentDomain && main && [main host] &&
            !domain_matches([main host], [cookie domain]))
            continue;
        [self setCookie:cookie];
    }
}

- (NSHTTPCookieAcceptPolicy)cookieAcceptPolicy { return _s32policy; }

- (void)setCookieAcceptPolicy:(NSHTTPCookieAcceptPolicy)policy { _s32policy = policy; }

@end

static id cookie_init_with_location(NSHTTPCookieStorage *self, SEL _cmd, NSURL *url)
{
    [self release];
    if (![url isKindOfClass:[NSURL class]] || ![url isFileURL]) return nil;
    return [[S32FileCookieStorage alloc] s32initWithFile:url];
}

static NSString *dom_file_name(id self, SEL _cmd) { return ((id (*)(id, SEL))objc_msgSend)(self, sel_registerName("name")); }
static unsigned long long dom_file_size(id self, SEL _cmd)
{
    return ((unsigned long long (*)(id, SEL))objc_msgSend)(self, sel_registerName("size"));
}
static id returns_nil(id self, SEL _cmd) { return nil; }

static void filter_finish(NSPanel *self, SEL _cmd, id sender)
{
    if ([NSApp modalWindow] == self) [NSApp stopModalWithCode:[sender respondsToSelector:@selector(tag)] && [sender tag] == NSOKButton ? NSOKButton : NSCancelButton];
    [self orderOut:sender];
}

static void make_class(const char *name, const char *super_name, void (^fill)(Class))
{
    if (objc_lookUpClass(name)) return;
    Class parent = objc_lookUpClass(super_name);
    if (!parent) return;
    Class made = objc_allocateClassPair(parent, name, 0);
    if (!made) return;
    fill(made);
    objc_registerClassPair(made);
}

static void late_classes(void)
{
    static int webkit, capture, imagekit;
    s32_game_center_install();
    if (!webkit && objc_lookUpClass("DOMNode")) {
        webkit = 1;
        Class file = objc_lookUpClass("DOMFile");
        add_method(file, @selector(fileName), (IMP)dom_file_name, "@@:");
        add_method(file, sel_registerName("fileSize"), (IMP)dom_file_size, "Q@:");
        make_class("DOMHTMLIsIndexElement", "DOMHTMLInputElement", ^(Class cls) {
          class_addMethod(cls, sel_registerName("form"), (IMP)returns_nil, "@@:");
          class_addMethod(cls, sel_registerName("prompt"), (IMP)returns_nil, "@@:");
          class_addMethod(cls, sel_registerName("setPrompt:"), (IMP)does_nothing, "v@:@");
        });
        make_class("DOMNotation", "DOMNode", ^(Class cls) {
          class_addMethod(cls, sel_registerName("publicId"), (IMP)returns_nil, "@@:");
          class_addMethod(cls, sel_registerName("systemId"), (IMP)returns_nil, "@@:");
        });
    }
    Class device = objc_lookUpClass("ICDevice");
    if (!capture && device) {
        capture = 1;
        add_method(device, sel_registerName("isShared"), (IMP)returns_no, "c@:");
        add_method(device, sel_registerName("hasConfigurableWiFiInterface"), (IMP)returns_no, "c@:");
        add_method(device, sel_registerName("buttonPressed"), (IMP)returns_nil, "@@:");
    }
    Class browser = objc_lookUpClass("IKFilterBrowserPanel");
    if (!imagekit && browser) {
        imagekit = 1;
        add_method(browser, sel_registerName("finish:"), (IMP)filter_finish, "v@:@");
    }
}

static void image_added(const struct mach_header *header, intptr_t slide) { late_classes(); }

void objc_longtail_image_loaded(void) { late_classes(); }

/* These classes copy an object with NSCopyObject, and so the fields of a subclass too. Those of the program's classes are in
   its half of the object. */
static void copy_fields_too(const char *name)
{
    Class cls = objc_lookUpClass(name);
    Method method = cls ? class_getInstanceMethod(cls, @selector(copyWithZone:)) : NULL;
    if (!method) return;
    id (*original)(id, SEL, NSZone *) = (id(*)(id, SEL, NSZone *))method_getImplementation(method);
    IMP imp = imp_implementationWithBlock(^id(id self, NSZone *zone) {
        id copy = original(self, @selector(copyWithZone:), zone);
        objc_copy_fields(self, copy);
        return copy;
    });
    class_replaceMethod(cls, @selector(copyWithZone:), imp, method_getTypeEncoding(method));
}

void objc_longtail_init(void)
{
    static const char *const bitwise[] = {"NSCell", "NSImage", "NSImageRep", "NSAnimation"};
    for (unsigned k = 0; k < sizeof(bitwise) / sizeof(bitwise[0]); ++k) copy_fields_too(bitwise[k]);
    add_method(objc_lookUpClass("NSFont"), @selector(positionOfGlyph:withRelation:toBaseGlyph:totalAdvancement:metricsExist:),
               (IMP)font_position, "{CGPoint=dd}@:IQI^{CGSize=dd}^c");
    add_method(objc_lookUpClass("NSApplication"), sel_registerName("application:printFiles:"), (IMP)app_print_files, "v@:@@");
    add_class_method(objc_lookUpClass("NSWindow"), sel_registerName("menuChanged:"), (IMP)does_nothing, "v@:@");
    add_method(objc_lookUpClass("NSSavePanel"), @selector(selectText:), (IMP)does_nothing, "v@:@");
    /* iWork '09 draws the tiles of a page in bitmap contexts; the current context decides where drawing goes */
    add_method(objc_lookUpClass("NSWindow"), sel_registerName("_setWindowContextForCurrentThread:"), (IMP)does_nothing, "v@:@");
    add_class_method(objc_lookUpClass("NSScreen"), sel_registerName("_resetScreens"), (IMP)does_nothing, "v@:");
    add_method(objc_lookUpClass("NSMenu"), sel_registerName("submenuAction:"), (IMP)does_nothing, "v@:@");
    /* the cell of a window button asks this of the button that holds it, which is a plain one in programs that copy the cell */
    add_method(objc_lookUpClass("NSControl"), sel_registerName("supportsAnimatingSizeChanges"), (IMP)returns_no, "B@:");
    Class service = objc_lookUpClass("NSNetService"), cookies = objc_lookUpClass("NSHTTPCookieStorage");
    add_method(service, sel_registerName("protocolSpecificInformation"), (IMP)net_service_information, "@@:");
    add_method(service, sel_registerName("setProtocolSpecificInformation:"), (IMP)net_service_set_information, "v@:@");
    add_method(cookies, sel_registerName("initWithStorageLocation:"), (IMP)cookie_init_with_location, "@@:@");
    _dyld_register_func_for_add_image(image_added);
}
