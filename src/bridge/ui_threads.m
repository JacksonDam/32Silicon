/* Mac OS X let any thread change menus, windows and views, more or less. Today's AppKit raises, traps or hangs for many of
   these calls, so the main thread makes them. An object that is not in use yet can be prepared anywhere, as it still can:
   the rules here are what AppKit does when a native program makes these calls. */
#import <AppKit/AppKit.h>
#import <objc/runtime.h>
#include <pthread.h>
#include <string.h>

#include "bridge.h"
#include "objc_internal.h"
#include "ui_threads.h"
#include "window_surface.h"

enum { NO_UI, WINDOW, MAIN_MENU, MENU_ITEM, VIEW, TEXT, CELL, STORAGE, TAB, COLUMN, CONSTRAINT, DRAWING, CONTROLLER, LOADING, DOCUMENT, TOOLBAR,
       TOOLBAR_ITEM, PANEL, IMAGE, ANY };

static int launched, text_ready;

void s32_ui_launched(void) { __atomic_store_n(&launched, 1, __ATOMIC_RELEASE); }

static int any(const char *name, const char *const *beginnings)
{
    for (; *beginnings; ++beginnings)
        if (!strncmp(name, *beginnings, strlen(*beginnings))) return 1;
    return 0;
}
#define ANY_OF(name, ...) any(name, (const char *const[]){__VA_ARGS__, NULL})

static int changes_window(const char *name)
{
    return ANY_OF(name, "init", "set", "makeKey", "makeMain", "close", "center", "zoom:", "performClose:", "performMiniaturize:",
                  "performZoom:", "miniaturize:", "deminiaturize:", "toggleFullScreen:", "addChildWindow:", "removeChildWindow:",
                  "cascadeTopLeftFromPoint:") ||
           (ANY_OF(name, "order") && !ANY_OF(name, "ordered"));
}

static int changes_window_too(const char *name)
{
    return ANY_OF(name, "makeFirstResponder:", "endEditingFor:", "selectNextKeyView:", "selectPreviousKeyView:", "selectKeyView",
                  "recalculateKeyViewLoop", "toggleToolbarShown:", "runToolbarCustomizationPalette:", "useOptimizedDrawing:",
                  "open", "toggle:", "layout", "updateConstraints", "visualizeConstraints:");
}

static int changes_view(const char *name)
{
    if (ANY_OF(name, "setNeedsDisplay", "setNeedsToDraw", "setOpenGLContext:", "setPixelFormat:", "selected", "selection", "insertion",
               "replacementObject", "layoutManager", "layoutOrientation", "layoutGuide"))
        return 0;
    return ANY_OF(name, "set", "add", "insert", "remove", "replace", "select", "deselect", "reload", "scrollP", "scrollR", "scrollC",
                  "scrollTo", "sizeToFit", "sizeLastColumnToFit", "sizeToCells", "tile", "expandItem:", "collapseItem:", "moveColumn:",
                  "startAnimation:", "stopAnimation:", "animate:", "incrementBy:", "performClick:", "highlight:", "take", "adjustSubviews",
                  "editColumn:", "abortEditing", "validateEditing", "noteNumber", "noteHeight", "resizeSubviews", "sortSubviews",
                  "registerFor", "unregisterDragged", "enterFullScreenMode:", "exitFullScreenMode", "layout", "updateConstraints",
                  "invalidateIntrinsic", "fittingSize", "delete", "cut:", "paste", "clear", "drawCell", "putCell:", "renewRows:", "synchronizeTitle", "reflectScrolled", "toggle", "append",
                  "undo", "redo", "readRTF", "breakUndo", "clickedOn", "performFindPanelAction:", "underline:", "changeFont:");
}

static int changes_storage(const char *name)
{
    return ANY_OF(name, "set", "append", "insert", "delete", "replace", "add", "remove", "edited:", "fix", "applyFontTraits:");
}

static int class_rule(Class cls, const char *name)
{
    static const struct {
        const char *class, *name;
    } all[] = {
        {"NSOpenPanel", "openPanel"},        {"NSSavePanel", "savePanel"},      {"NSColorPanel", "sharedColorPanel"},
        {"NSFontPanel", "sharedFontPanel"},  {"NSPrintPanel", "printPanel"},    {"NSPageLayout", "pageLayout"},
        {"NSMenu", "popUpContextMenu:"},     {"NSMenu", "setMenuBarVisible:"},
        {"NSLayoutConstraint", "activateConstraints:"}, {"NSLayoutConstraint", "deactivateConstraints:"},
    };
    const char *class = class_getName(cls);
    for (size_t k = 0; k < sizeof(all) / sizeof(all[0]); ++k)
        if (!strcmp(class, all[k].class) && any(name, (const char *const[]){all[k].name, NULL}))
            return (strstr(name, "shared") ? PANEL : ANY) | UI_CHANGES | UI_ONLY_THERE | (strstr(name, "popUp") ? UI_STAYS : 0);
    return NO_UI;
}

static int is(Class cls, Class wanted)
{
    while (cls && cls != wanted) cls = class_getSuperclass(cls);
    return cls != Nil;
}

/* AppKit itself waits for the main thread in these, also for a view without a window, once the program has launched */
static int waits_for_main(Class cls, const char *name)
{
    if (is(cls, [NSPopUpButton class]) || is(cls, [NSPopUpButtonCell class])) return ANY_OF(name, "addItem", "insertItem", "sizeToFit");
    if (is(cls, [NSTabView class])) return ANY_OF(name, "add", "insert", "remove", "select");
    return is(cls, [NSControl class]) && ANY_OF(name, "sizeToFit", "sizeToCells");
}

int s32_ui_rule(Class cls, SEL sel)
{
    const char *name = sel_getName(sel);
    if (class_isMetaClass(cls)) return class_rule(cls, name);
    const int init = ANY_OF(name, "init"), only = UI_CHANGES | UI_ONLY_THERE;
    if ((!strcmp(name, "display") || ANY_OF(name, "displayIfNeeded", "displayRect")) && (is(cls, [NSWindow class]) || is(cls, [NSView class])))
        return is(cls, objc_getClass("NSOpenGLView")) ? NO_UI : DRAWING | UI_CHANGES;
    if (is(cls, [NSWindow class])) {
        if (is(cls, [NSSavePanel class]) && ANY_OF(name, "runModal", "beginSheet", "beginWith"))
            return ANY | only | (*name == 'r' ? UI_STAYS : 0);
        return changes_window(name) ? WINDOW | only : changes_window_too(name) ? WINDOW | UI_CHANGES : NO_UI;
    }
    if (is(cls, objc_getClass("NSDrawer")) && (init || changes_window(name) || changes_window_too(name))) return ANY | only;
    if ((is(cls, [NSComboBox class]) || is(cls, [NSComboBoxCell class])) && init) return ANY | only;
    if (!init && class_getInstanceMethod([NSObject class], sel)) return NO_UI;
    if (is(cls, [NSMenu class]))
        return MAIN_MENU | (ANY_OF(name, "add", "insert") ? UI_CHANGES | UI_WAITS :
                            ANY_OF(name, "set", "remove", "update", "itemChanged:", "itemArray", "size", "performKey") ? UI_CHANGES : 0);
    if (is(cls, [NSMenuItem class])) return MENU_ITEM | (ANY_OF(name, "set") ? UI_CHANGES : 0);
    if (is(cls, [NSText class])) return TEXT | (changes_view(name) || ANY_OF(name, "copy:") ? UI_CHANGES : 0);
    if (is(cls, [NSImageView class]) && ANY_OF(name, "setImage:", "setObjectValue:")) return IMAGE | UI_CHANGES;
    if (is(cls, [NSView class])) return VIEW | (changes_view(name) ? UI_CHANGES : 0) | (waits_for_main(cls, name) ? UI_WAITS : 0);
    if (is(cls, [NSCell class])) return CELL | (changes_view(name) ? UI_CHANGES : 0) | (waits_for_main(cls, name) ? UI_WAITS : 0);
    if (is(cls, [NSTextStorage class])) return STORAGE | (changes_storage(name) ? UI_CHANGES : 0);
    if (is(cls, [NSTabViewItem class])) return TAB | (ANY_OF(name, "set") ? UI_CHANGES : 0);
    if (is(cls, [NSTableColumn class])) return COLUMN | (ANY_OF(name, "set", "sizeToFit") ? UI_CHANGES : 0);
    if (is(cls, [NSLayoutConstraint class])) return CONSTRAINT | (ANY_OF(name, "set") ? UI_CHANGES : 0);
    if (is(cls, [NSApplication class])) {
        if (ANY_OF(name, "runModal", "runPageLayout")) return ANY | only | UI_STAYS;
        if (ANY_OF(name, "mainMenu", "windowsMenu", "servicesMenu", "helpMenu")) return ANY;
        return ANY_OF(name, "setMainMenu:", "setWindowsMenu:", "setServicesMenu:", "setHelpMenu:", "setAppleMenu:", "addWindowsItem:",
                      "changeWindowsItem:", "removeWindowsItem:", "updateWindowsItem:", "updateWindows", "beginSheet:", "endSheet:",
                      "orderFront", "hide", "unhide", "miniaturizeAll:", "arrangeInFront:")
                   ? ANY | UI_CHANGES : NO_UI;
    }
    if (is(cls, [NSStatusBar class]) || is(cls, [NSStatusItem class])) {
        if (ANY_OF(name, "popUp")) return ANY | only | UI_STAYS;
        if (ANY_OF(name, "statusItemWithLength:")) return ANY | only;
        return ANY_OF(name, "removeStatusItem:", "set", "sendActionOn:") ? ANY | UI_CHANGES : NO_UI;
    }
    if (is(cls, [NSToolbar class])) return TOOLBAR | (ANY_OF(name, "set", "insert", "remove", "validate", "runCustomization") ? UI_CHANGES : 0);
    if (is(cls, [NSToolbarItem class])) {
        if (ANY_OF(name, "setImage:")) return IMAGE | UI_CHANGES;
        return TOOLBAR_ITEM | (ANY_OF(name, "set", "validate") ? UI_CHANGES : 0);
    }
    if (is(cls, [NSWindowController class])) {
        if (!strcmp(name, "window")) return LOADING | only;
        if (ANY_OF(name, "showWindow:")) return CONTROLLER | UI_CHANGES | UI_LOADS;
        return ANY_OF(name, "close", "set", "synchronizeWindow") ? CONTROLLER | UI_CHANGES : NO_UI;
    }
    if (is(cls, [NSDocument class])) {
        if (ANY_OF(name, "showWindows")) return DOCUMENT | UI_CHANGES | UI_LOADS;
        return ANY_OF(name, "close", "updateChangeCount:") ? DOCUMENT | UI_CHANGES : NO_UI;
    }
    if (is(cls, [NSDocumentController class]))
        return ANY_OF(name, "noteNewRecentDocument", "clearRecentDocuments:") ? ANY | UI_CHANGES : NO_UI;
    return NO_UI;
}

static int in_main_menu(NSMenu *menu)
{
    NSMenu *bar = [NSApp mainMenu];
    for (int depth = 0; bar && menu && depth < 32; ++depth, menu = [menu supermenu])
        if (menu == bar) return 1;
    return 0;
}

static int with_constraints(NSView *content)
{
    for (NSLayoutConstraint *c in [content constraints]) {
        id item = [c firstItem];
        if (item != content && [item isKindOfClass:[NSView class]] && ![(NSView *)item translatesAutoresizingMaskIntoConstraints]) return 1;
    }
    return 0;
}

/* AppKit lays a window out before it draws anything. On another thread that raises, with a lock of the window held, when there
   is something to lay out, and always with constraints of the program. */
static int lays_out(id target)
{
    NSView *content = [[target isKindOfClass:[NSWindow class]] ? target : [(NSView *)target window] contentView];
    if (!content || s32_window_has_surface([content window])) return 0;
    return [[content superview] needsLayout] || with_constraints(content);
}

static int has_window(id item)
{
    if ([item isKindOfClass:[NSLayoutGuide class]]) item = [(NSLayoutGuide *)item owningView];
    return [item isKindOfClass:[NSView class]] && [(NSView *)item window] != nil;
}

/* A window that nobody sees yet can be filled anywhere, but for constraints. */
static int is_shown(NSView *view)
{
    NSWindow *window = [view window];
    return window && ([window isVisible] || [window isMiniaturized] || ![view translatesAutoresizingMaskIntoConstraints] ||
                      with_constraints([window contentView]));
}

/* The first change of a text view makes a window for the insertion point, with every text view after it to use it. */
static void prepare_text(void)
{
    if (text_ready) return;
    NSTextView *view = [[NSTextView alloc] initWithFrame:NSMakeRect(0, 0, 10, 10)];
    [view setString:@"text"];
    [view release];
    text_ready = 1;
}

static int is_text_in_use(NSText *view)
{
    if ([view window]) return 1;
    if (!__atomic_load_n(&text_ready, __ATOMIC_ACQUIRE)) {
        s32_main_try(^{ @autoreleasepool { prepare_text(); } }, NSEC_PER_SEC);
        __atomic_store_n(&text_ready, 1, __ATOMIC_RELEASE);
    }
    return 0;
}

static int is_storage_in_use(NSTextStorage *storage)
{
    for (NSLayoutManager *layout in [storage layoutManagers])
        if ([layout firstTextView] && is_text_in_use([layout firstTextView])) return 1;
    if (@available(macOS 12, *)) {
        id content = [storage textStorageObserver];
        if ([content isKindOfClass:[NSTextContentManager class]])
            for (NSTextLayoutManager *layout in [(NSTextContentManager *)content textLayoutManagers]) {
                NSTextView *view = [[layout textContainer] textView];
                if (view && is_text_in_use(view)) return 1;
            }
    }
    return 0;
}

static int has_loaded_window(NSWindowController *controller) { return [controller isWindowLoaded] && [controller window] != nil; }

/* Whether the controller changes its window once that is loaded: its title for a document, its place for a frame it has saved */
static int changes_new_window(NSWindowController *controller)
{
    if ([controller isWindowLoaded]) return 0;
    NSString *name = [controller windowFrameAutosaveName];
    return [controller document] || ([name length] && [[NSUserDefaults standardUserDefaults]
                                                         objectForKey:[@"NSWindow Frame " stringByAppendingString:name]]);
}

static const char in_window;

static int is_toolbar_in_use(NSToolbar *toolbar) { return toolbar && objc_getAssociatedObject(toolbar, &in_window); }

int s32_ui_in_use(int rule, id target)
{
    if ((rule & UI_WAITS) && __atomic_load_n(&launched, __ATOMIC_ACQUIRE)) return 1;
    switch (rule & UI_KIND) {
    case MAIN_MENU: return in_main_menu(target);
    case MENU_ITEM: return in_main_menu([(NSMenuItem *)target menu]);
    case VIEW: return is_shown(target);
    case TEXT: return is_text_in_use(target);
    case CELL: return is_shown([(NSCell *)target controlView]);
    case TAB: return is_shown([(NSTabViewItem *)target tabView]);
    case COLUMN: return is_shown([(NSTableColumn *)target tableView]);
    case CONSTRAINT: return has_window([(NSLayoutConstraint *)target firstItem]) || has_window([(NSLayoutConstraint *)target secondItem]);
    case DRAWING: return lays_out(target);
    case CONTROLLER:
        return has_loaded_window(target) || [(NSWindowController *)target document] || ((rule & UI_LOADS) && changes_new_window(target));
    case LOADING: return changes_new_window(target);
    case DOCUMENT:
        for (NSWindowController *controller in [(NSDocument *)target windowControllers])
            if (has_loaded_window(controller) || (rule & UI_LOADS)) return 1;
        return 0;
    case TOOLBAR: return is_toolbar_in_use(target);
    case TOOLBAR_ITEM: return is_toolbar_in_use([(NSToolbarItem *)target toolbar]);
    case IMAGE: return [target allowsWeakReference]; /* one of the system's images ends the program; in its dealloc it has none */
    case PANEL: return !(target == (id)[NSColorPanel class] ? [NSColorPanel sharedColorPanelExists] : [NSFontPanel sharedFontPanelExists]);
    case STORAGE: return is_storage_in_use(target);
    default: return 1;
    }
}

/* A controller loads its window on the thread that asks for it, where it can: the program's methods run there, with its locks. */
void s32_ui_load_window(id target)
{
    if ([target isKindOfClass:[NSWindowController class]] && !changes_new_window(target)) [(NSWindowController *)target window];
}

/* A nib with a window or another part that only the main thread can make has to be loaded there, any other wherever the
   program does it. */
static int is_for_main(NSData *nib)
{
    static const char *const names[] = {"NSWindowTemplate", "NSComboBox", "NSDrawer"};
    for (size_t k = 0; k < sizeof(names) / sizeof(names[0]); ++k)
        if ([nib rangeOfData:[NSData dataWithBytesNoCopy:(void *)names[k] length:strlen(names[k]) freeWhenDone:NO] options:0
                       range:NSMakeRange(0, [nib length])].length) return 1;
    return 0;
}

static int nib_is_for_main(id nib)
{
    if ([nib isKindOfClass:[NSData class]]) return is_for_main(nib);
    if (![nib isKindOfClass:[NSString class]]) return 0;
    BOOL folder = NO;
    if (![[NSFileManager defaultManager] fileExistsAtPath:nib isDirectory:&folder] &&
        ![[NSFileManager defaultManager] fileExistsAtPath:nib = [nib stringByAppendingPathExtension:@"nib"] isDirectory:&folder]) return 0;
    if (!folder) return is_for_main([NSData dataWithContentsOfFile:nib]);
    for (NSString *name in [[NSFileManager defaultManager] contentsOfDirectoryAtPath:nib error:NULL])
        if ([[name pathExtension] isEqualToString:@"nib"] && is_for_main([NSData dataWithContentsOfFile:[nib stringByAppendingPathComponent:name]]))
            return 1;
    return 0;
}

static BOOL load(id nib, NSArray **objects, BOOL (^work)(void))
{
    if (pthread_main_np()) return work();
    @autoreleasepool {
        if (!nib_is_for_main(nib)) nib = nil;
    }
    if (!nib) return work();
    __block BOOL loaded = NO;
    __block id raised = nil;
    s32_main_now(^{
        @try {
            loaded = work();
            if (loaded && objects) [*objects retain];
        } @catch (id exception) {
            raised = [exception retain];
        }
    });
    if (raised) @throw [raised autorelease];
    if (loaded && objects) [*objects autorelease];
    return loaded;
}

static NSString *nib_named(NSString *name, NSBundle *bundle)
{
    if (![name isKindOfClass:[NSString class]]) return nil;
    if ([name isAbsolutePath]) return name;
    return [bundle pathForResource:[[name pathExtension] isEqualToString:@"nib"] ? [name stringByDeletingPathExtension] : name ofType:@"nib"];
}

static IMP bundle_named, bundle_file, bundle_of_file, bundle_objects, nib_owner, nib_table, nib_owner_later, nib_named_init, nib_url_init,
    nib_data_init, controller_load, window_toolbar;

static BOOL load_named(id self, SEL _cmd, NSString *name, id owner)
{
    NSString *path = nil;
    if (!pthread_main_np()) path = nib_named(name, owner ? [NSBundle bundleForClass:[owner class]] : nil) ?: nib_named(name, [NSBundle mainBundle]);
    return load(path, NULL, ^{ return ((BOOL (*)(id, SEL, id, id))bundle_named)(self, _cmd, name, owner); });
}

static BOOL load_file(id self, SEL _cmd, NSString *path, NSDictionary *names, NSZone *zone)
{
    return load(path, NULL, ^{ return ((BOOL (*)(id, SEL, id, id, NSZone *))bundle_file)(self, _cmd, path, names, zone); });
}

static BOOL load_file_of(NSBundle *self, SEL _cmd, NSString *name, NSDictionary *names, NSZone *zone)
{
    return load(pthread_main_np() ? nil : nib_named(name, self), NULL,
                ^{ return ((BOOL (*)(id, SEL, id, id, NSZone *))bundle_of_file)(self, _cmd, name, names, zone); });
}

static BOOL load_objects(NSBundle *self, SEL _cmd, NSString *name, id owner, NSArray **objects)
{
    return load(pthread_main_np() ? nil : nib_named(name, self), objects,
                ^{ return ((BOOL (*)(id, SEL, id, id, NSArray **))bundle_objects)(self, _cmd, name, owner, objects); });
}

static const char source;
static id nib_of(NSNib *nib) { return pthread_main_np() ? nil : objc_getAssociatedObject(nib, &source); }

static id from(id nib, id data)
{
    if (nib) objc_setAssociatedObject(nib, &source, data, OBJC_ASSOCIATION_RETAIN);
    return nib;
}

static id init_named(id self, SEL _cmd, NSString *name, NSBundle *bundle)
{
    id nib = ((id (*)(id, SEL, id, id))nib_named_init)(self, _cmd, name, bundle);
    return from(nib, nib ? nib_named(name, bundle ?: [NSBundle mainBundle]) : nil);
}

static id init_url(id self, SEL _cmd, NSURL *url)
{
    return from(((id (*)(id, SEL, id))nib_url_init)(self, _cmd, url), [url isKindOfClass:[NSURL class]] ? [url path] : nil);
}

static id init_data(id self, SEL _cmd, NSData *data, NSBundle *bundle)
{
    return from(((id (*)(id, SEL, id, id))nib_data_init)(self, _cmd, data, bundle), data);
}

static BOOL instantiate_owner(NSNib *self, SEL _cmd, id owner, NSArray **objects)
{
    return load(nib_of(self), objects, ^{ return ((BOOL (*)(id, SEL, id, NSArray **))nib_owner)(self, _cmd, owner, objects); });
}

static BOOL instantiate_later(NSNib *self, SEL _cmd, id owner, NSArray **objects)
{
    return load(nib_of(self), objects, ^{ return ((BOOL (*)(id, SEL, id, NSArray **))nib_owner_later)(self, _cmd, owner, objects); });
}

static BOOL instantiate_table(NSNib *self, SEL _cmd, NSDictionary *names)
{
    return load(nib_of(self), NULL, ^{ return ((BOOL (*)(id, SEL, id))nib_table)(self, _cmd, names); });
}

static void load_window(NSWindowController *self, SEL _cmd)
{
    load(pthread_main_np() ? nil : [self windowNibPath], NULL, ^{
        ((void (*)(id, SEL))controller_load)(self, _cmd);
        return YES;
    });
}

static void set_toolbar(NSWindow *self, SEL _cmd, NSToolbar *toolbar)
{
    NSToolbar *before = [self toolbar];
    if (before && before != toolbar) objc_setAssociatedObject(before, &in_window, nil, OBJC_ASSOCIATION_RETAIN);
    if (toolbar) objc_setAssociatedObject(toolbar, &in_window, @YES, OBJC_ASSOCIATION_RETAIN);
    ((void (*)(id, SEL, id))window_toolbar)(self, _cmd, toolbar);
}

static IMP put(Class cls, SEL sel, void *with)
{
    Method m = objc_find_method_quietly(cls, sel);
    if (!m) return NULL;
    IMP before = method_getImplementation(m);
    class_replaceMethod(cls, sel, (IMP)with, method_getTypeEncoding(m));
    return before;
}

void s32_ui_threads_install(void)
{
    Class bundle = objc_getClass("NSBundle"), nib = objc_getClass("NSNib"), window = objc_getClass("NSWindow");
    bundle_named = put(object_getClass(bundle), @selector(loadNibNamed:owner:), load_named);
    bundle_file = put(object_getClass(bundle), @selector(loadNibFile:externalNameTable:withZone:), load_file);
    bundle_of_file = put(bundle, @selector(loadNibFile:externalNameTable:withZone:), load_file_of);
    bundle_objects = put(bundle, @selector(loadNibNamed:owner:topLevelObjects:), load_objects);
    nib_named_init = put(nib, @selector(initWithNibNamed:bundle:), init_named);
    nib_url_init = put(nib, @selector(initWithContentsOfURL:), init_url);
    nib_data_init = put(nib, @selector(initWithNibData:bundle:), init_data);
    nib_owner = put(nib, @selector(instantiateNibWithOwner:topLevelObjects:), instantiate_owner);
    nib_owner_later = put(nib, @selector(instantiateWithOwner:topLevelObjects:), instantiate_later);
    nib_table = put(nib, @selector(instantiateNibWithExternalNameTable:), instantiate_table);
    controller_load = put(objc_getClass("NSWindowController"), @selector(loadWindow), load_window);
    window_toolbar = put(window, @selector(setToolbar:), set_toolbar);
}
