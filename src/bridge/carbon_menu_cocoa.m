/* _NSGetCarbonMenu: a Carbon menu that stands for a program's NSMenu */
#import "carbon_menus.h"
#import "objc_internal.h"

#import <objc/runtime.h>

@interface S32MenuTwin : NSObject {
@public
    struct menu *menu;
    NSMutableArray *items;
    int reading, drawn, waiting;
}
- (void)drawSoon;
@end

@implementation S32MenuTwin
/* the program is asked once it has set up the whole menu, also while the menu is open */
- (void)drawSoon
{
    if (waiting) return;
    waiting = 1;
    [self retain];
    CFRunLoopPerformBlock(CFRunLoopGetMain(), kCFRunLoopCommonModes, ^{
        [self draw];
        [self release];
    });
    CFRunLoopWakeUp(CFRunLoopGetMain());
}
- (void)draw
{
    waiting = 0;
    if (!menu || (NSUInteger)menu->nitems != [items count]) return;
    NSArray *now = [[items copy] autorelease];
    menu_retain(menu);
    struct menu *m = menu;
    menu_drawn_titles(m, now);
    menu_release(m);
}
- (void)dealloc
{
    if (menu) {
        menu->cocoa = NULL;
        menu_release(menu);
    }
    [items release];
    [super dealloc];
}
@end

static uint16_t mac_key(unichar c)
{
    if (c < 0x80) return (uint16_t)toupper(c);
    uint8_t byte = 0;
    CFStringRef text = CFStringCreateWithCharacters(NULL, &c, 1);
    CFIndex n = CFStringGetBytes(text, CFRangeMake(0, 1), kCFStringEncodingMacRoman, 0, false, &byte, 1, NULL);
    CFRelease(text);
    return n == 1 && c < 0x100 ? byte : c;
}

static uint16_t read_key(NSMenuItem *item, uint8_t *modifiers)
{
    NSString *text = [item keyEquivalent];
    unichar c = [text length] ? [text characterAtIndex:0] : 0;
    NSEventModifierFlags mask = [item keyEquivalentModifierMask];
    *modifiers = 0;
    if (!c) return 0;
    if (!(mask & NSEventModifierFlagCommand)) *modifiers |= kMenuNoCommandModifier;
    if ((mask & NSEventModifierFlagShift) || (c < 0x80 && isupper(c))) *modifiers |= kMenuShiftModifier;
    if (mask & NSEventModifierFlagOption) *modifiers |= kMenuOptionModifier;
    if (mask & NSEventModifierFlagControl) *modifiers |= kMenuControlModifier;
    return mac_key(c);
}

static uint32_t read_attributes(NSMenuItem *item)
{
    return ([item isSeparatorItem] ? kMenuItemAttrSeparator : 0) | ([item isEnabled] ? 0 : kMenuItemAttrDisabled) |
           ([item isHidden] ? kMenuItemAttrHidden : 0);
}

static void read_item(struct mitem *it, NSMenuItem *item)
{
    static const uint32_t shared = kMenuItemAttrSeparator | kMenuItemAttrDisabled | kMenuItemAttrHidden;
    if (!it->text || ![(NSString *)it->text isEqualToString:[item title]]) {
        if (it->text) CFRelease(it->text);
        it->text = CFStringCreateCopy(NULL, (CFStringRef)[item title]);
    }
    uint8_t modifiers;
    uint16_t key = read_key(item, &modifiers);
    if (key != menu_shown_key(it) || modifiers != it->modifiers) {
        it->key = key;
        it->vkey = 0;
        it->key_vkey = 0;
        it->glyph = 0;
        it->modifiers = modifiers;
    }
    it->indent = (uint32_t)[item indentationLevel];
    it->attributes = (it->attributes & ~shared) | read_attributes(item);
    if (([item state] == NSControlStateValueOn) != (it->mark != 0)) it->mark = [item state] == NSControlStateValueOn ? 0x12 : 0;
}

static void read_menu(S32MenuTwin *twin, NSMenu *ns)
{
    struct menu *m = twin->menu;
    NSArray *now = [ns itemArray];
    NSUInteger n = [now count];
    twin->reading = 1;
    if (![(NSString *)m->title isEqualToString:[ns title]]) menu_set_title(m, (CFStringRef)[ns title]);
    for (NSUInteger k = 0; k < n; ++k) {
        NSMenuItem *item = [now objectAtIndex:k];
        NSUInteger at = [twin->items indexOfObjectIdenticalTo:item inRange:NSMakeRange(k, [twin->items count] - k)];
        if (at == NSNotFound) {
            menu_insert_text(m, (int)k, (CFStringRef)[item title]);
            [twin->items insertObject:item atIndex:k];
        } else {
            for (; at > k; --at) {
                menu_delete_item(m, (int)k + 1);
                [twin->items removeObjectAtIndex:k];
            }
        }
        read_item(&m->items[k], item);
    }
    while ([twin->items count] > n) {
        menu_delete_item(m, (int)n + 1);
        [twin->items removeObjectAtIndex:n];
    }
    twin->reading = 0;
}

static void write_item(struct menu *m, struct mitem *it, NSMenuItem *item)
{
    if ([item isSeparatorItem]) return;
    CFStringRef text = menu_copy_item_text(m, it);
    if (![(NSString *)text isEqualToString:[item title]]) [item setTitle:(NSString *)text];
    CFRelease(text);
    uint8_t modifiers;
    uint16_t key = menu_shown_key(it);
    if (key != read_key(item, &modifiers) || (key && modifiers != it->modifiers)) {
        [item setKeyEquivalent:key ? [menu_key_text(key) lowercaseString] : @""];
        [item setKeyEquivalentModifierMask:menu_key_mask(it->modifiers)];
    }
    if ((uint32_t)[item indentationLevel] != it->indent) [item setIndentationLevel:it->indent > 15 ? 15 : (NSInteger)it->indent];
    uint32_t changed = read_attributes(item) ^ it->attributes;
    if (changed & kMenuItemAttrDisabled) [item setEnabled:!(it->attributes & kMenuItemAttrDisabled)];
    if (changed & kMenuItemAttrHidden) [item setHidden:(it->attributes & kMenuItemAttrHidden) != 0];
    if (([item state] == NSControlStateValueOn) != (it->mark != 0)) [item setState:it->mark ? NSControlStateValueOn : NSControlStateValueOff];
}

void menu_cocoa_changed(struct menu *m)
{
    S32MenuTwin *twin = (S32MenuTwin *)m->cocoa;
    if (twin->reading || (NSUInteger)m->nitems != [twin->items count]) return;
    twin->reading = 1;
    for (int k = 0; k < m->nitems; ++k) write_item(m, &m->items[k], [twin->items objectAtIndex:(NSUInteger)k]);
    twin->reading = 0;
    if (twin->drawn || menu_draws_items(m)) [twin drawSoon];
    twin->drawn = menu_draws_items(m);
}

void menu_cocoa_disposed(struct menu *m)
{
    S32MenuTwin *twin = (S32MenuTwin *)m->cocoa;
    twin->menu = NULL;
    [twin->items removeAllObjects];
    m->cocoa = NULL;
}

BRIDGE(b__NSGetCarbonMenu)
{
    static char key;
    NSMenu *ns = A(c, 0) ? objc_from_guest(A(c, 0)) : nil;
    if (![ns isKindOfClass:[NSMenu class]]) {
        R32(c, 0);
        return;
    }
    S32MenuTwin *twin = objc_getAssociatedObject(ns, &key);
    if (!twin) {
        twin = [[S32MenuTwin alloc] init];
        twin->items = [[NSMutableArray alloc] init];
        objc_setAssociatedObject(ns, &key, twin, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
        [twin release];
    }
    if (!twin->menu) {
        menu_root();
        twin->menu = menu_new(0, 0);
        twin->menu->cocoa = twin;
    }
    read_menu(twin, ns);
    R32(c, twin->menu->ref);
}

static const struct bridge_def defs[] = {
    BFN("__NSGetCarbonMenu", b__NSGetCarbonMenu),
};

void menu_cocoa_register(void) { bridge_register(defs, sizeof(defs) / sizeof(defs[0])); }
