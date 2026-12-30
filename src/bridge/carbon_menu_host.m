#import "carbon_menus.h"
#include "icon_internal.h"

#include "../log.h"

uint32_t carbon_application_dock_menu(void);
int menu_last_help_chosen(void);

@interface S32MirrorMenu : NSMenu
@property(nonatomic) uint32_t menuRef;
@property(nonatomic) int role;
@end

@implementation S32MirrorMenu
@end

@interface S32MirrorItem : NSMenuItem
@property(nonatomic) uint32_t menuRef;
@property(nonatomic) int index;
@end

@implementation S32MirrorItem
@end

@interface S32MenuDelegate : NSObject <NSMenuDelegate>
- (void)choose:(id)sender;
- (void)beginTracking:(NSNotification *)note;
- (void)endTracking:(NSNotification *)note;
@end

enum { ROLE_MENU, ROLE_MAIN, ROLE_APPLICATION, ROLE_DOCK };

static S32MenuDelegate *delegate;
static S32MirrorMenu *main_mirror;
static NSMenuItem *services_item;
static int installed, wanted;
static struct session *host_session;
static NSMenu *popup_ns;
static struct {
    int active;
    uint32_t menu;
    int index;
} popup_choice;

int menu_host_available(void) { return !s32_headless(); }
int menu_host_installed(void) { return installed; }

int carbon_menu_mirror_is_main(void) { return installed && main_mirror && [NSApp mainMenu] == main_mirror; }

static void ensure_delegate(void)
{
    if (delegate) return;
    delegate = [[S32MenuDelegate alloc] init];
    [[NSNotificationCenter defaultCenter] addObserver:delegate selector:@selector(beginTracking:)
                                                 name:NSMenuDidBeginTrackingNotification object:nil];
    [[NSNotificationCenter defaultCenter] addObserver:delegate selector:@selector(endTracking:)
                                                 name:NSMenuDidEndTrackingNotification object:nil];
}

static S32MirrorMenu *new_mirror(struct menu *m, int role)
{
    ensure_delegate();
    S32MirrorMenu *ns = [[[S32MirrorMenu alloc] initWithTitle:m ? (NSString *)m->title : @""] autorelease];
    ns.menuRef = m ? m->ref : 0;
    ns.role = role;
    [ns setAutoenablesItems:NO];
    [ns setDelegate:delegate];
    return ns;
}

NSString *menu_key_text(uint32_t key)
{
    if (key >= 0x100) {
        unichar u = (unichar)key;
        return [NSString stringWithCharacters:&u length:1];
    }
    uint8_t b = (uint8_t)key;
    NSString *s = [[[NSString alloc] initWithBytes:&b length:1 encoding:NSMacOSRomanStringEncoding] autorelease];
    return s ? s : @"";
}

NSEventModifierFlags menu_key_mask(uint8_t modifiers)
{
    NSEventModifierFlags mask = 0;
    if (!(modifiers & kMenuNoCommandModifier)) mask |= NSEventModifierFlagCommand;
    if (modifiers & kMenuShiftModifier) mask |= NSEventModifierFlagShift;
    if (modifiers & kMenuOptionModifier) mask |= NSEventModifierFlagOption;
    if (modifiers & kMenuControlModifier) mask |= NSEventModifierFlagControl;
    return mask;
}

static NSImage *mark_image(uint8_t mark)
{
    NSString *text = menu_key_text(mark);
    NSDictionary *attributes = @{NSFontAttributeName : [NSFont menuFontOfSize:0]};
    NSSize size = [text sizeWithAttributes:attributes];
    NSImage *image = [[[NSImage alloc] initWithSize:NSMakeSize(ceil(size.width), ceil(size.height))] autorelease];
    [image lockFocus];
    [text drawAtPoint:NSZeroPoint withAttributes:attributes];
    [image unlockFocus];
    return image;
}

static int dynamic_alternate(struct menu *m, int k)
{
    if (k == 0) return 0;
    struct mitem *a = &m->items[k - 1], *b = &m->items[k];
    return (a->attributes & kMenuItemAttrDynamic) && (b->attributes & kMenuItemAttrDynamic) &&
           !(b->attributes & kMenuItemAttrNotPreviousAlternate) && a->key == b->key && a->vkey == b->vkey;
}

static NSMenuItem *mirror_item(struct menu *m, int k, int depth)
{
    struct mitem *it = &m->items[k];
    if (menu_item_separator(it)) return [NSMenuItem separatorItem];
    CFStringRef text = menu_copy_item_text(m, it);
    S32MirrorItem *item = [[[S32MirrorItem alloc] initWithTitle:(NSString *)text action:@selector(choose:)
                                                  keyEquivalent:@""] autorelease];
    NSDictionary *look = (NSDictionary *)menu_copy_item_look(m, it);
    if (look) [item setAttributedTitle:[[[NSAttributedString alloc] initWithString:(NSString *)text attributes:look] autorelease]];
    [look release];
    CFRelease(text);
    item.menuRef = m->ref;
    item.index = k + 1;
    [item setTarget:delegate];
    if (it->attributed) [item setAttributedTitle:(NSAttributedString *)it->attributed];
    uint32_t key = menu_shown_key(it);
    if (key) {
        [item setKeyEquivalent:[menu_key_text(key) lowercaseString]];
        [item setKeyEquivalentModifierMask:menu_key_mask(it->modifiers)];
    }
    if (dynamic_alternate(m, k)) [item setAlternate:YES];
    [item setEnabled:menu_item_choosable(m, k) || (menu_submenu(it) && m->enabled && !(menu_item_attributes(it) & kMenuItemAttrDisabled))];
    if (it->attributes & kMenuItemAttrHidden) [item setHidden:YES];
    if (it->mark == 0x12) {
        [item setState:NSControlStateValueOn];
    } else if (it->mark && it->special != hMenuCmd) {
        [item setOnStateImage:mark_image(it->mark)];
        [item setState:NSControlStateValueOn];
    }
    [item setIndentationLevel:it->indent > 15 ? 15 : (NSInteger)it->indent];
    if (it->icon_type == kMenuCGImageRefType && it->icon_handle) {
        CGImageRef image = (CGImageRef)s32_cf_from_guest(it->icon_handle);
        if (image) [item setImage:[[[NSImage alloc] initWithCGImage:image size:NSZeroSize] autorelease]];
    } else {
        CGImageRef image = icon_menu_image(it->icon_type, it->icon_type ? it->icon_handle : 0, it->icon, it->special);
        if (image) [item setImage:[[[NSImage alloc] initWithCGImage:image size:NSZeroSize] autorelease]];
        if (image) CGImageRelease(image);
    }
    NSString *tip = menu_help_tip(m, k + 1);
    if (tip) [item setToolTip:tip];
    struct menu *sub = menu_submenu(it);
    if (sub && sub != m && depth < 16) [item setSubmenu:new_mirror(sub, ROLE_MENU)];
    return item;
}

static void fill(NSMenu *ns, struct menu *m, int depth)
{
    [ns removeAllItems];
    if (!m) return;
    [ns setTitle:(NSString *)m->title];
    for (int k = 0; k < m->nitems; ++k) [ns addItem:mirror_item(m, k, depth)];
    if (menu_draws_items(m)) menu_drawn_titles(m, [ns itemArray]);
}

static int has_command(struct menu *m, uint32_t command)
{
    for (int k = 0; m && command && k < m->nitems; ++k) {
        if (m->items[k].command == command) return 1;
    }
    return 0;
}

static void fill_application(NSMenu *ns)
{
    if (services_item) {
        [services_item setSubmenu:nil];
        [services_item release];
        services_item = nil;
    }
    [ns removeAllItems];
    struct menu *app = menu_application(), *guest = menu_top(0);
    if (guest && !menu_guest_part(guest)) guest = NULL;
    for (int k = 0; guest && k < guest->nitems; ++k) [ns addItem:mirror_item(guest, k, 0)];
    if (guest && guest->nitems && ![[[ns itemArray] lastObject] isSeparatorItem]) [ns addItem:[NSMenuItem separatorItem]];
    for (int k = 0; k < app->nitems; ++k) {
        struct mitem *it = &app->items[k];
        if (guest && has_command(guest, it->command)) continue;
        if (menu_item_separator(it) && [[[ns itemArray] lastObject] isSeparatorItem]) continue;
        if (it->command != 'serv') {
            [ns addItem:mirror_item(app, k, 0)];
        } else {
            NSMenu *services = [NSApp servicesMenu];
            if (!services) {
                services = [[[NSMenu alloc] initWithTitle:@"Services"] autorelease];
                [NSApp setServicesMenu:services];
            }
            services_item = [[NSMenuItem alloc] initWithTitle:@"Services" action:nil keyEquivalent:@""];
            if (![services supermenu]) [services_item setSubmenu:services];
            [ns addItem:services_item];
        }
    }
}

static void refresh_bar(void)
{
    if (!main_mirror) {
        main_mirror = [new_mirror(NULL, ROLE_MAIN) retain];
    }
    [main_mirror removeAllItems];
    NSString *name = (NSString *)menu_application_name();
    NSMenuItem *app_item = [[[NSMenuItem alloc] initWithTitle:name action:nil keyEquivalent:@""] autorelease];
    S32MirrorMenu *app = new_mirror(menu_application(), ROLE_APPLICATION);
    [app setTitle:name];
    fill_application(app);
    [app_item setSubmenu:app];
    [main_mirror addItem:app_item];
    for (int k = 0; k < menu_top_count(); ++k) {
        struct menu *t = menu_top(k);
        if (!t || (t->attributes & kMenuAttrHidden) || (k == 0 && menu_guest_part(t))) continue;
        NSMenuItem *item = [[[NSMenuItem alloc] initWithTitle:(NSString *)t->title action:nil keyEquivalent:@""] autorelease];
        S32MirrorMenu *sub = new_mirror(t, ROLE_MENU);
        fill(sub, t, 0);
        [item setSubmenu:sub];
        [item setEnabled:t->enabled != 0];
        CGImageRef title = NULL;
        CFTypeRef given = t->title_icon && t->title_icon_type == kMenuCGImageRefType ? s32_cf_from_guest(t->title_icon) : NULL;
        if (given && CFGetTypeID(given) == CGImageGetTypeID()) title = (CGImageRef)CFRetain(given);
        else if (t->title_icon && t->title_icon_type != kMenuCGImageRefType)
            title = icon_menu_image(t->title_icon_type, t->title_icon, 0, 0);
        if (title) [item setImage:[[[NSImage alloc] initWithCGImage:title size:NSZeroSize] autorelease]];
        if (title) CGImageRelease(title);
        [main_mirror addItem:item];
    }
}

static void install_if_wanted(int force)
{
    if (s32_headless()) return;
    carbon_ui_ensure_app();
    if (installed && [NSApp mainMenu] != main_mirror) {
        installed = 0;
        wanted = 0;
    }
    if (installed) return;
    if (!force && !wanted && [NSApp mainMenu]) return;
    refresh_bar();
    [NSApp setMainMenu:main_mirror];
    installed = 1;
}

void menu_host_refresh_bar(void)
{
    if (s32_headless()) return;
    if (!installed) {
        install_if_wanted(0);
        return;
    }
    if ([NSApp mainMenu] != main_mirror) {
        installed = 0;
        wanted = 0;
        return;
    }
    if (!host_session) refresh_bar();
}

void menu_host_idle(void)
{
    if (s32_headless() || installed) return;
    if (wanted || ![NSApp mainMenu]) install_if_wanted(wanted);
}

void menu_host_bar_changed(void) { wanted = 1; }

void menu_mirror_note_change(struct menu *m)
{
    if (!m) wanted = 1;
    else if (m->cocoa) menu_cocoa_changed(m);
}

void menu_host_refresh_menu(struct menu *m) { (void)m; }

void menu_host_dispose(struct menu *m) { (void)m; }

void menu_host_cancel(void)
{
    if (s32_headless()) return;
    if (popup_ns) [popup_ns cancelTracking];
    else if (host_session && main_mirror) [main_mirror cancelTracking];
}

static struct menu *menu_of(NSMenu *ns)
{
    if (![ns isKindOfClass:[S32MirrorMenu class]]) return NULL;
    return menu_from_ref(((S32MirrorMenu *)ns).menuRef);
}

static int parent_level(struct session *s, struct menu *m)
{
    for (int k = s->nopen - 1; k >= 0; --k) {
        struct menu *p = s->open[k].m;
        for (int j = 0; j < p->nitems; ++j) {
            if (menu_submenu(&p->items[j]) == m) return k + 1;
        }
    }
    return 0;
}

static int open_level(struct session *s, struct menu *m)
{
    for (int k = 0; k < s->nopen; ++k) {
        if (s->open[k].m == m) return k;
    }
    return -1;
}

static void host_open(S32MirrorMenu *ns)
{
    struct session *s = popup_ns ? menu_session() : host_session;
    if (!s) {
        if (ns.role == ROLE_APPLICATION) fill_application(ns);
        else if (menu_of(ns)) fill(ns, menu_of(ns), 0);
        return;
    }
    if (ns.role == ROLE_APPLICATION) {
        struct menu *guest = menu_top(0);
        int level = 0;
        if (guest && menu_guest_part(guest)) {
            if (open_level(s, guest) < 0) menu_session_open(s, guest, 0, 0, 0);
            level = 1;
        }
        if (open_level(s, menu_application()) < 0) menu_session_open(s, menu_application(), 0, 0, level);
        fill_application(ns);
        return;
    }
    struct menu *m = menu_of(ns);
    if (!m) return;
    if (open_level(s, m) < 0) {
        int level = menu_is_top(m) || m == s->root ? 0 : parent_level(s, m);
        if (popup_ns && m == s->root) level = 0;
        menu_session_open(s, m, 0, 0, level);
    }
    if (menu_from_ref(ns.menuRef)) fill(ns, m, 0);
}

@implementation S32MenuDelegate
- (void)menuNeedsUpdate:(NSMenu *)menu
{
    if (![menu isKindOfClass:[S32MirrorMenu class]]) return;
    S32MirrorMenu *ns = (S32MirrorMenu *)menu;
    if (ns.role == ROLE_MAIN || ns.role == ROLE_DOCK) return;
    host_open(ns);
}

- (void)menu:(NSMenu *)menu willHighlightItem:(NSMenuItem *)item
{
    struct session *s = popup_ns ? menu_session() : host_session;
    if (!s) return;
    if (![item isKindOfClass:[S32MirrorItem class]]) {
        menu_session_leave_item(s);
        return;
    }
    S32MirrorItem *mi = (S32MirrorItem *)item;
    struct menu *m = menu_from_ref(mi.menuRef);
    int level = m ? open_level(s, m) : -1;
    if (level < 0) return;
    s->under_menu = m;
    s->under_item = mi.index;
    s->under_title = NULL;
    menu_session_target(s, m, mi.index, level);
}

- (void)menuDidClose:(NSMenu *)menu
{
    struct session *s = popup_ns ? menu_session() : host_session;
    if (!s || ![menu isKindOfClass:[S32MirrorMenu class]]) return;
    S32MirrorMenu *ns = (S32MirrorMenu *)menu;
    struct menu *m = ns.role == ROLE_APPLICATION ? menu_top(0) : menu_of(ns);
    if (ns.role == ROLE_APPLICATION && !(m && menu_guest_part(m))) m = menu_application();
    int level = m ? open_level(s, m) : -1;
    if (level >= 0) menu_session_close_from(s, level);
}

- (BOOL)menuHasKeyEquivalent:(NSMenu *)menu forEvent:(NSEvent *)event target:(id *)target action:(SEL *)action
{
    return NO;
}

- (void)choose:(id)sender
{
    if (![sender isKindOfClass:[S32MirrorItem class]]) return;
    S32MirrorItem *item = (S32MirrorItem *)sender;
    struct menu *m = menu_from_ref(item.menuRef);
    if (!m) return;
    if (popup_choice.active) {
        popup_choice.menu = item.menuRef;
        popup_choice.index = item.index;
        return;
    }
    NSEvent *event = [NSApp currentEvent];
    if (carbon_took_key(event) && menu_item_takes_key(m, item.index, event)) return;
    menu_post_choice(m, item.index);
}

- (void)beginTracking:(NSNotification *)note
{
    if ([note object] != main_mirror || host_session || menu_session()) return;
    host_session = menu_session_begin(SESSION_BAR, menu_root(), 1);
}

- (void)endTracking:(NSNotification *)note
{
    if ([note object] != main_mirror || !host_session) return;
    struct session *s = host_session;
    host_session = NULL;
    uint32_t reason = s->cancelled ? s->reason
                    : s->under_menu && s->under_item && menu_item_choosable(s->under_menu, s->under_item - 1)
                        ? kHIMenuDismissedBySelection
                        : kHIMenuDismissedByMouseUp;
    menu_session_end_now(s, reason);
}
@end

static NSMenuItem *item_with_index(NSMenu *ns, uint32_t ref, int index)
{
    for (NSMenuItem *item in [ns itemArray]) {
        if ([item isKindOfClass:[S32MirrorItem class]] && ((S32MirrorItem *)item).menuRef == ref &&
            ((S32MirrorItem *)item).index == index)
            return item;
    }
    return nil;
}

int32_t menu_host_pop_up(struct menu *m, double frame_top, double left, double top, int item, int kind, int *handled)
{
    (void)frame_top;
    carbon_ui_ensure_app();
    struct session *s = menu_session_begin(kind, m, 1);
    if (!s) return 0;
    S32MirrorMenu *ns = new_mirror(m, ROLE_MENU);
    popup_ns = ns;
    popup_choice.active = 1;
    popup_choice.menu = 0;
    popup_choice.index = 0;
    if (menu_session_open(s, m, frame_top, left, 0)) {
        fill(ns, m, 0);
        NSPoint at = carbon_global_to_screen(left, top);
        [ns popUpMenuPositioningItem:item_with_index(ns, m->ref, item) atLocation:at inView:nil];
    }
    popup_ns = nil;
    popup_choice.active = 0;
    struct menu *chosen = menu_from_ref(popup_choice.menu);
    if (chosen) {
        s->chosen_menu = chosen;
        s->chosen_item = popup_choice.index;
    }
    int32_t result = menu_session_finish(s, chosen != NULL);
    if (handled) *handled = menu_last_help_chosen();
    return result;
}

NSMenu *carbon_menu_dock_menu(void)
{
    if (s32_headless()) return nil;
    struct menu *m = menu_from_ref(carbon_application_dock_menu());
    if (!m) return nil;
    menu_prepare_for_display(m);
    if (!menu_from_ref(m->ref)) return nil;
    S32MirrorMenu *ns = new_mirror(m, ROLE_DOCK);
    fill(ns, m, 0);
    return ns;
}
