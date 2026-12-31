/* The variables of Cocoa's classes, which 32-bit programs read straight from their objects: a subclass of NSTableView finds its
   data source at _dataSource. Each stands at its place in the i386 instance and follows the host object. */
#include "objc_internal.h"
#include "handles.h"

#import <AppKit/AppKit.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

enum {
    KEPT = 1,     /* the getter may answer an object nobody else holds */
    SUBCLASS = 2, /* only programs that build on the class use it */
};

struct variable {
    const char *cls;
    uint16_t offset;
    char kind; /* @ object, : selector, i integer, f CGFloat, d double, z size, r rectangle */
    uint8_t flags;
    const char *get, *set;
    SEL sel, set_sel;
    IMP imp;
    Class native;
};

static struct variable variables[] = {
    {"NSCountedSet", 4, '@', SUBCLASS, "s32_table", "s32_setTable:", NULL, NULL, NULL, Nil},
    {"NSResponder", 4, '@', 0, "nextResponder", NULL, NULL, NULL, NULL, Nil},
    {"NSView", 8, 'r', 0, "frame", NULL, NULL, NULL, NULL, Nil},
    {"NSView", 24, 'r', 0, "bounds", NULL, NULL, NULL, NULL, Nil},
    {"NSView", 40, '@', 0, "superview", NULL, NULL, NULL, NULL, Nil},
    {"NSView", 48, '@', 0, "window", NULL, NULL, NULL, NULL, Nil},
    {"NSControl", 80, 'i', 0, "tag", NULL, NULL, NULL, NULL, Nil},
    {"NSControl", 84, '@', 0, "cell", NULL, NULL, NULL, NULL, Nil},
    {"NSTableView", 92, '@', 0, "headerView", NULL, NULL, NULL, NULL, Nil},
    {"NSTableView", 96, '@', 0, "cornerView", NULL, NULL, NULL, NULL, Nil},
    {"NSTableView", 108, '@', 0, "delegate", "setDelegate:", NULL, NULL, NULL, Nil},
    {"NSTableView", 112, '@', 0, "dataSource", "setDataSource:", NULL, NULL, NULL, Nil},
    {"NSTableView", 116, 'z', 0, "intercellSpacing", NULL, NULL, NULL, NULL, Nil},
    {"NSTableView", 124, 'f', 0, "rowHeight", NULL, NULL, NULL, NULL, Nil},
    {"NSTableView", 156, '@', KEPT, "backgroundColor", NULL, NULL, NULL, NULL, Nil},
    {"NSTableView", 160, '@', KEPT, "gridColor", NULL, NULL, NULL, NULL, Nil},
    {"NSTableView", 168, '@', 0, "target", "setTarget:", NULL, NULL, NULL, Nil},
    {"NSTableView", 172, ':', 0, "action", NULL, NULL, NULL, NULL, Nil},
    {"NSTableView", 176, ':', 0, "doubleAction", NULL, NULL, NULL, NULL, Nil},
    {"NSTableHeaderView", 80, '@', 0, "tableView", NULL, NULL, NULL, NULL, Nil},
    {"NSTableColumn", 4, '@', KEPT, "identifier", NULL, NULL, NULL, NULL, Nil},
    {"NSTableColumn", 8, 'f', 0, "width", NULL, NULL, NULL, NULL, Nil},
    {"NSTableColumn", 12, 'f', 0, "minWidth", NULL, NULL, NULL, NULL, Nil},
    {"NSTableColumn", 16, 'f', 0, "maxWidth", NULL, NULL, NULL, NULL, Nil},
    {"NSTableColumn", 20, '@', 0, "tableView", NULL, NULL, NULL, NULL, Nil},
    {"NSTableColumn", 24, '@', 0, "headerCell", NULL, NULL, NULL, NULL, Nil},
    {"NSTableColumn", 28, '@', 0, "dataCell", NULL, NULL, NULL, NULL, Nil},
    {"NSMatrix", 92, '@', 0, "target", "setTarget:", NULL, NULL, NULL, Nil},
    {"NSMatrix", 96, ':', 0, "action", NULL, NULL, NULL, NULL, Nil},
    {"NSMatrix", 100, ':', 0, "doubleAction", NULL, NULL, NULL, NULL, Nil},
    {"NSMatrix", 108, '@', 0, "delegate", "setDelegate:", NULL, NULL, NULL, Nil},
    {"NSMatrix", 112, '@', 0, "selectedCell", NULL, NULL, NULL, NULL, Nil},
    {"NSMatrix", 116, 'i', 0, "selectedRow", NULL, NULL, NULL, NULL, Nil},
    {"NSMatrix", 120, 'i', 0, "selectedColumn", NULL, NULL, NULL, NULL, Nil},
    {"NSMatrix", 124, 'i', 0, "numberOfRows", NULL, NULL, NULL, NULL, Nil},
    {"NSMatrix", 128, 'i', 0, "numberOfColumns", NULL, NULL, NULL, NULL, Nil},
    {"NSMatrix", 132, 'z', 0, "cellSize", NULL, NULL, NULL, NULL, Nil},
    {"NSMatrix", 140, 'z', 0, "intercellSpacing", NULL, NULL, NULL, NULL, Nil},
    {"NSBrowser", 92, '@', 0, "target", "setTarget:", NULL, NULL, NULL, Nil},
    {"NSBrowser", 96, ':', 0, "action", NULL, NULL, NULL, NULL, Nil},
    {"NSBrowser", 100, '@', 0, "delegate", "setDelegate:", NULL, NULL, NULL, Nil},
    {"NSTextField", 92, '@', 0, "delegate", "setDelegate:", NULL, NULL, NULL, Nil},
    {"NSComboBox", 100, '@', 0, "dataSource", "setDataSource:", NULL, NULL, NULL, Nil},
    {"NSScrollView", 80, '@', 0, "verticalScroller", NULL, NULL, NULL, NULL, Nil},
    {"NSScrollView", 84, '@', 0, "horizontalScroller", NULL, NULL, NULL, NULL, Nil},
    {"NSScrollView", 88, '@', 0, "contentView", NULL, NULL, NULL, NULL, Nil},
    {"NSScrollView", 104, 'i', SUBCLASS, "s32_flags", NULL, NULL, NULL, NULL, Nil},
    {"NSScrollView", 112, '@', SUBCLASS, "s32_horizontalRuler", NULL, NULL, NULL, NULL, Nil},
    {"NSScrollView", 116, '@', SUBCLASS, "s32_verticalRuler", NULL, NULL, NULL, NULL, Nil},
    {"NSClipView", 80, '@', KEPT, "backgroundColor", NULL, NULL, NULL, NULL, Nil},
    {"NSClipView", 84, '@', 0, "documentView", NULL, NULL, NULL, NULL, Nil},
    {"NSClipView", 88, 'r', SUBCLASS, "s32_documentRect", "s32_setDocumentRect:", NULL, NULL, NULL, Nil},
    {"NSBox", 84, '@', 0, "contentView", NULL, NULL, NULL, NULL, Nil},
    {"NSColorWell", 92, '@', KEPT, "color", NULL, NULL, NULL, NULL, Nil},
    {"NSColorWell", 96, '@', 0, "target", "setTarget:", NULL, NULL, NULL, Nil},
    {"NSColorWell", 100, ':', 0, "action", NULL, NULL, NULL, NULL, Nil},
    {"NSActionCell", 20, 'i', 0, "tag", NULL, NULL, NULL, NULL, Nil},
    {"NSActionCell", 24, '@', 0, "target", "setTarget:", NULL, NULL, NULL, Nil},
    {"NSActionCell", 28, ':', 0, "action", NULL, NULL, NULL, NULL, Nil},
    {"NSActionCell", 32, '@', 0, "controlView", NULL, NULL, NULL, NULL, Nil},
    {"NSTextFieldCell", 36, '@', KEPT, "backgroundColor", NULL, NULL, NULL, NULL, Nil},
    {"NSTextFieldCell", 40, '@', KEPT, "textColor", NULL, NULL, NULL, NULL, Nil},
    {"NSSliderCell", 60, 'd', 0, "doubleValue", NULL, NULL, NULL, NULL, Nil},
    {"NSSliderCell", 68, 'd', 0, "maxValue", NULL, NULL, NULL, NULL, Nil},
    {"NSSliderCell", 76, 'd', 0, "minValue", NULL, NULL, NULL, NULL, Nil},
    {"NSWindow", 28, '@', 0, "delegate", "setDelegate:", NULL, NULL, NULL, Nil},
    {"NSWindow", 32, '@', 0, "firstResponder", NULL, NULL, NULL, NULL, Nil},
    {"NSImage", 8, 'z', 0, "size", NULL, NULL, NULL, NULL, Nil},
    {"NSApplication", 8, '@', 0, "currentEvent", NULL, NULL, NULL, NULL, Nil},
    {"NSApplication", 16, '@', 0, "keyWindow", NULL, NULL, NULL, NULL, Nil},
    {"NSApplication", 20, '@', 0, "mainWindow", NULL, NULL, NULL, NULL, Nil},
    {"NSApplication", 24, '@', 0, "delegate", "setDelegate:", NULL, NULL, NULL, Nil},
};

enum { COUNT = sizeof(variables) / sizeof(variables[0]) };

struct variable_list {
    unsigned count, settable;
    const struct variable *items[];
};

struct seen {
    uint64_t words[4];
    uint32_t guest;
};

/* a program's counted set may bring a CFBag with callbacks of its choice, and has then released the old one itself */
@implementation NSCountedSet (S32Table)
- (id)s32_table { return object_getIvar(self, class_getInstanceVariable([NSCountedSet class], "_table")); }
- (void)s32_setTable:(id)table
{
    Ivar place = class_getInstanceVariable([NSCountedSet class], "_table");
    if (place && (!table || CFGetTypeID(table) == CFBagGetTypeID() || CFGetTypeID(table) == CFDictionaryGetTypeID())) object_setIvar(self, place, table);
}
@end

/* the bits of _sFlags; Pages '09 lays its scrollers out after them */
@implementation NSScrollView (S32Variables)
- (NSInteger)s32_flags
{
    const uint32_t flags = (uint32_t)[self hasVerticalScroller] << 31 | (uint32_t)[self hasHorizontalScroller] << 30 |
                           (uint32_t)[[self verticalScroller] isEnabled] << 29 | (uint32_t)[[self horizontalScroller] isEnabled] << 28 |
                           ((uint32_t)[self borderType] & 3) << 25 | (uint32_t)[self rulersVisible] << 23 |
                           (uint32_t)[self hasHorizontalRuler] << 22 | (uint32_t)[self hasVerticalRuler] << 21 |
                           (uint32_t)[self autohidesScrollers] << 15;
    return (int32_t)flags;
}
- (id)s32_horizontalRuler { return [self hasHorizontalRuler] && [self rulersVisible] ? [self horizontalRulerView] : nil; }
- (id)s32_verticalRuler { return [self hasVerticalRuler] && [self rulersVisible] ? [self verticalRulerView] : nil; }
@end

/* The clip view of Pages '09 has a _pinDocRect of the program's, which leaves the area to scroll in here. */
@implementation NSClipView (S32Variables)
static NSRect *document_rect(NSClipView *self)
{
    static ptrdiff_t offset;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        Ivar place = class_getInstanceVariable([NSClipView class], "_docRect");
        if (place && !strncmp(ivar_getTypeEncoding(place), "{CGRect=", 8)) offset = ivar_getOffset(place);
    });
    return offset ? (NSRect *)((uint8_t *)self + offset) : NULL;
}
- (NSRect)s32_documentRect { return document_rect(self) ? *document_rect(self) : NSZeroRect; }
- (void)s32_setDocumentRect:(NSRect)rect { if (document_rect(self)) *document_rect(self) = rect; }
@end

static struct variable_list none;
static struct umap plain_lists; /* Cocoa's class: its list, for objects that are not the program's */
static struct umap seen_at;     /* instance: what the host's variables were when they were last written there */
static struct umap plain_seen;  /* the same for a handle, with the object it stood for */
static __thread int filling;

static int descends(Class cls, Class from)
{
    while (cls && cls != from) cls = class_getSuperclass(cls);
    return cls != Nil;
}

int objc_has_variables(Class cls)
{
    for (; cls; cls = class_getSuperclass(cls))
        for (unsigned k = 0; k < COUNT; ++k)
            if (!strcmp(class_getName(cls), variables[k].cls)) return 1;
    return 0;
}

/* connected by a nib, say: the program may read the variable before the host calls it again */
static void watch_setter(const struct variable *v)
{
    Method method = class_getInstanceMethod(v->native, v->set_sel);
    if (!method || v->native == [NSWindow class] || v->native == [NSApplication class]) return;
    void (*original)(id, SEL, id) = (void (*)(id, SEL, id))method_getImplementation(method);
    SEL sel = v->set_sel;
    IMP imp = imp_implementationWithBlock(^(id self, id value) {
        original(self, sel, value);
        if (filling) return;
        struct gclass *g = gclass_for_host_class(object_getClass(self));
        uint32_t handle;
        if (g && !g->meta) twin_refresh(twin_guest(self));
        else if ((handle = handle_existing(self))) objc_fill_plain(self, handle);
    });
    class_replaceMethod(v->native, sel, imp, method_getTypeEncoding(method));
}

/* the variables of cls that lie below limit; asks nothing of classes the program does not use, whose start may have effects */
static struct variable_list *new_list(Class cls, uint32_t limit, int plain)
{
    struct variable_list *list = calloc(1, sizeof(*list) + COUNT * sizeof(list->items[0]));
    for (unsigned k = 0; k < COUNT; ++k) {
        struct variable *v = &variables[k];
        const uint32_t size = v->kind == 'r' ? 16 : v->kind == 'z' || v->kind == 'd' ? 8 : 4;
        Class native = objc_getClass(v->cls);
        if (!native || v->offset + size > limit || !descends(cls, native) || (plain && v->flags)) continue;
        if (!v->native) {
            SEL sel = sel_registerName(v->get);
            if (!class_getInstanceMethod(native, sel)) continue;
            v->native = native;
            v->sel = sel;
            v->imp = class_getMethodImplementation(native, sel);
            if (v->set) {
                v->set_sel = sel_registerName(v->set);
                if (v->kind == '@') watch_setter(v);
            }
        }
        list->settable += v->set_sel != NULL;
        list->items[list->count++] = v;
    }
    if (list->count) return list;
    free(list);
    return &none;
}

/* where the variables of the program's classes begin */
static uint32_t cocoa_size(const struct gclass *g)
{
    uint32_t limit = 0;
    for (; g && g->shadow; g = g->super) {
        limit = g->instance_size;
        for (uint32_t k = 0, count = g->ivars ? gr32(g->ivars) : 0; k < count; ++k)
            if (gr32(g->ivars + 12 + 12 * k) < limit) limit = gr32(g->ivars + 12 + 12 * k);
        if (!g->super || !g->super->addr) break;
    }
    return limit;
}

static struct variable_list *list_for(struct gclass *g)
{
    struct variable_list *list = __atomic_load_n(&g->variables, __ATOMIC_ACQUIRE);
    if (list || !g->shadow) return list ? list : &none;
    s32_rlock_lock(&objc_lock);
    if (!g->variables) __atomic_store_n(&g->variables, new_list(g->shadow, cocoa_size(g), 0), __ATOMIC_RELEASE);
    s32_rlock_unlock(&objc_lock);
    return g->variables;
}

static void read_host(const struct variable *v, id object, uint64_t words[4])
{
    memset(words, 0, 4 * sizeof(words[0]));
    switch (v->kind) {
    case 'f': case 'd': {
        double value = ((double (*)(id, SEL))v->imp)(object, v->sel);
        memcpy(words, &value, 8);
        break;
    }
    case 'z': {
        NSSize size = ((NSSize(*)(id, SEL))v->imp)(object, v->sel);
        memcpy(words, &size, sizeof(size));
        break;
    }
    case 'r': {
        NSRect (*get)(id, SEL) = (NSRect(*)(id, SEL))v->imp;
        NSRect rect = get(object, v->sel);
        memcpy(words, &rect, sizeof(rect));
        break;
    }
    default: words[0] = ((uintptr_t(*)(id, SEL))v->imp)(object, v->sel);
    }
}

static void write_guest(const struct variable *v, uint32_t at, const uint64_t words[4])
{
    const int count = v->kind == 'r' ? 4 : v->kind == 'z' ? 2 : 1;
    if (v->kind == '@') gw32(at, objc_to_guest((id)(uintptr_t)words[0]));
    else if (v->kind == ':') gw32(at, words[0] ? sel_guest((SEL)(uintptr_t)words[0]) : 0);
    else if (v->kind == 'i') gw32(at, (uint32_t)words[0]);
    else if (v->kind == 'd') memcpy(g2h(at), words, 8);
    else for (int k = 0; k < count; ++k) {
        double wide;
        memcpy(&wide, &words[k], 8);
        float narrow = (float)wide;
        memcpy(g2h(at + 4 * (uint32_t)k), &narrow, 4);
    }
}

static int written(const struct variable *v, uint32_t place, const struct seen *seen)
{
    if (v->kind != 'r') return gr32(place) != seen->guest;
    for (int k = 0; k < 4; ++k) {
        double wide;
        float narrow;
        memcpy(&wide, &seen->words[k], 8);
        memcpy(&narrow, g2h(place + 4 * (uint32_t)k), 4);
        if (narrow != (float)wide) return 1;
    }
    return 0;
}

/* the program wrote it itself */
static void take(const struct variable *v, id object, uint32_t place, struct seen *seen)
{
    IMP set = class_getMethodImplementation(v->native, v->set_sel);
    seen->guest = gr32(place);
    if (v->kind == 'r') {
        float f[4];
        memcpy(f, g2h(place), sizeof(f));
        const NSRect rect = NSMakeRect(f[0], f[1], f[2], f[3]);
        ((void (*)(id, SEL, NSRect))set)(object, v->set_sel, rect);
        memcpy(seen->words, &rect, sizeof(rect));
        return;
    }
    id value = objc_from_guest(seen->guest);
    ((void (*)(id, SEL, id))set)(object, v->set_sel, value);
    seen->words[0] = (uintptr_t)value;
}

static void fill(id object, uint32_t at, const struct variable_list *list, struct seen *seen)
{
    filling = 1;
    @autoreleasepool {
        for (unsigned k = 0; k < list->count; ++k) {
            const struct variable *v = list->items[k];
            const uint32_t place = at + v->offset;
            uint64_t words[4];
            read_host(v, object, words);
            const int first = v->set_sel && v->kind != 'r' && !seen[k].guest && gr32(place);
            if (!first && memcmp(words, seen[k].words, sizeof(words))) {
                if (v->flags & KEPT) {
                    [(id)(uintptr_t)words[0] retain];
                    [(id)(uintptr_t)seen[k].words[0] autorelease];
                }
                memcpy(seen[k].words, words, sizeof(words));
                write_guest(v, place, words);
                seen[k].guest = gr32(place);
            } else if (v->set_sel && written(v, place, &seen[k])) {
                take(v, object, place, &seen[k]);
            }
        }
    }
    filling = 0;
}

static int begins_or_ends(SEL called)
{
    const char *name = sel_getName(called);
    return !strncmp(name, "init", 4) || !strcmp(name, "dealloc") || !strcmp(name, "retain") || !strcmp(name, "release") || !strcmp(name, "autorelease");
}

/* called: what the host sends the object, NULL after a message of the program */
void objc_fill_variables(id object, uint32_t block, struct gclass *g, SEL called)
{
    if (filling || g->meta) return;
    struct variable_list *list = list_for(g);
    if (!list->count || (called && begins_or_ends(called))) return;
    s32_rlock_lock(&objc_lock);
    uint64_t found = 0;
    struct seen *seen = umap_get(&seen_at, block, &found) ? (struct seen *)(uintptr_t)found : NULL;
    if (!seen) umap_put(&seen_at, block, (uintptr_t)(seen = calloc(list->count, sizeof(*seen))));
    s32_rlock_unlock(&objc_lock);
    fill(object, block, list, seen);
}

/* a method of the program that the host called has returned */
void objc_take_variables(uint32_t block)
{
    if (filling) return;
    struct gclass *g = gclass_at(gr32(block));
    const struct variable_list *list = g && !g->meta ? __atomic_load_n(&g->variables, __ATOMIC_ACQUIRE) : NULL;
    if (!list || !list->settable) return;
    s32_rlock_lock(&objc_lock);
    uint64_t found = 0;
    struct seen *seen = umap_get(&seen_at, block, &found) ? (struct seen *)(uintptr_t)found : NULL;
    s32_rlock_unlock(&objc_lock);
    id object = seen ? twin_host(block) : nil;
    if (!object) return;
    filling = 1;
    for (unsigned k = 0; k < list->count; ++k) {
        const struct variable *v = list->items[k];
        if (v->set_sel && written(v, block + v->offset, &seen[k])) take(v, object, block + v->offset, &seen[k]);
    }
    filling = 0;
}

/* an object of Cocoa's class, whose variables only the program's categories read */
void objc_fill_plain(id object, uint32_t handle)
{
    struct plain { id object; const struct variable_list *list; struct seen seen[]; };
    if (filling || !objc_host_categories_exist() || !handle_is(handle)) return;
    Class cls = object_getClass(object);
    s32_rlock_lock(&objc_lock);
    uint64_t found = 0;
    if (!umap_get(&plain_lists, (uintptr_t)cls, &found)) {
        uint32_t size = 0;
        objc_isa_and_size(object, &size);
        umap_put(&plain_lists, (uintptr_t)cls, found = (uintptr_t)new_list(cls, size, 1));
    }
    const struct variable_list *list = (const struct variable_list *)(uintptr_t)found;
    struct plain *plain = list->count && umap_get(&plain_seen, handle, &found) ? (struct plain *)(uintptr_t)found : NULL;
    if (list->count && (!plain || plain->object != object || plain->list != list)) {
        free(plain);
        plain = calloc(1, sizeof(*plain) + list->count * sizeof(plain->seen[0]));
        plain->object = object;
        plain->list = list;
        for (unsigned k = 0; k < list->count; ++k) plain->seen[k].guest = gr32(handle + list->items[k]->offset);
        umap_put(&plain_seen, handle, (uintptr_t)plain);
    }
    s32_rlock_unlock(&objc_lock);
    if (list->count) fill(object, handle, list, plain->seen);
}

void objc_forget_variables(struct gclass *g, uint32_t block)
{
    struct variable_list *list = g ? g->variables : NULL;
    if (!list || !list->count) return;
    s32_rlock_lock(&objc_lock);
    uint64_t found = 0;
    struct seen *seen = umap_get(&seen_at, block, &found) ? (struct seen *)(uintptr_t)found : NULL;
    umap_del(&seen_at, block);
    s32_rlock_unlock(&objc_lock);
    for (unsigned k = 0; seen && k < list->count; ++k)
        if (list->items[k]->flags & KEPT) [(id)(uintptr_t)seen[k].words[0] release];
    free(seen);
}
