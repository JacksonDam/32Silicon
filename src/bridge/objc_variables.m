/* The variables of Cocoa's classes, which 32-bit programs read straight from their objects: a subclass of NSTableView finds its
   data source at _dataSource. Each stands at its place in the i386 instance and follows the host object. */
#include "objc_internal.h"

#import <AppKit/AppKit.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

enum { KEPT = 1 }; /* the getter may answer an object nobody else holds */

struct variable {
    const char *cls;
    uint16_t offset;
    char kind; /* @ object, : selector, i integer, f CGFloat, d double, z size, r rectangle */
    uint8_t flags;
    const char *get, *set;
    SEL sel, set_sel;
    IMP imp;
    Class native;
    int watched;
};

static struct variable variables[] = {
    {"NSResponder", 4, '@', 0, "nextResponder", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSView", 8, 'r', 0, "frame", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSView", 24, 'r', 0, "bounds", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSView", 40, '@', 0, "superview", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSView", 48, '@', 0, "window", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSControl", 80, 'i', 0, "tag", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSControl", 84, '@', 0, "cell", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSTableView", 92, '@', 0, "headerView", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSTableView", 96, '@', 0, "cornerView", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSTableView", 108, '@', 0, "delegate", "setDelegate:", NULL, NULL, NULL, Nil, 0},
    {"NSTableView", 112, '@', 0, "dataSource", "setDataSource:", NULL, NULL, NULL, Nil, 0},
    {"NSTableView", 116, 'z', 0, "intercellSpacing", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSTableView", 124, 'f', 0, "rowHeight", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSTableView", 156, '@', KEPT, "backgroundColor", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSTableView", 160, '@', KEPT, "gridColor", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSTableView", 168, '@', 0, "target", "setTarget:", NULL, NULL, NULL, Nil, 0},
    {"NSTableView", 172, ':', 0, "action", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSTableView", 176, ':', 0, "doubleAction", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSTableHeaderView", 80, '@', 0, "tableView", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSTableColumn", 4, '@', KEPT, "identifier", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSTableColumn", 8, 'f', 0, "width", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSTableColumn", 12, 'f', 0, "minWidth", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSTableColumn", 16, 'f', 0, "maxWidth", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSTableColumn", 20, '@', 0, "tableView", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSTableColumn", 24, '@', 0, "headerCell", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSTableColumn", 28, '@', 0, "dataCell", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSMatrix", 92, '@', 0, "target", "setTarget:", NULL, NULL, NULL, Nil, 0},
    {"NSMatrix", 96, ':', 0, "action", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSMatrix", 100, ':', 0, "doubleAction", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSMatrix", 108, '@', 0, "delegate", "setDelegate:", NULL, NULL, NULL, Nil, 0},
    {"NSMatrix", 112, '@', 0, "selectedCell", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSMatrix", 116, 'i', 0, "selectedRow", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSMatrix", 120, 'i', 0, "selectedColumn", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSMatrix", 124, 'i', 0, "numberOfRows", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSMatrix", 128, 'i', 0, "numberOfColumns", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSMatrix", 132, 'z', 0, "cellSize", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSMatrix", 140, 'z', 0, "intercellSpacing", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSBrowser", 92, '@', 0, "target", "setTarget:", NULL, NULL, NULL, Nil, 0},
    {"NSBrowser", 96, ':', 0, "action", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSBrowser", 100, '@', 0, "delegate", "setDelegate:", NULL, NULL, NULL, Nil, 0},
    {"NSTextField", 92, '@', 0, "delegate", "setDelegate:", NULL, NULL, NULL, Nil, 0},
    {"NSComboBox", 100, '@', 0, "dataSource", "setDataSource:", NULL, NULL, NULL, Nil, 0},
    {"NSScrollView", 80, '@', 0, "verticalScroller", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSScrollView", 84, '@', 0, "horizontalScroller", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSScrollView", 88, '@', 0, "contentView", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSClipView", 80, '@', KEPT, "backgroundColor", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSClipView", 84, '@', 0, "documentView", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSBox", 84, '@', 0, "contentView", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSColorWell", 92, '@', KEPT, "color", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSColorWell", 96, '@', 0, "target", "setTarget:", NULL, NULL, NULL, Nil, 0},
    {"NSColorWell", 100, ':', 0, "action", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSActionCell", 20, 'i', 0, "tag", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSActionCell", 24, '@', 0, "target", "setTarget:", NULL, NULL, NULL, Nil, 0},
    {"NSActionCell", 28, ':', 0, "action", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSActionCell", 32, '@', 0, "controlView", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSTextFieldCell", 36, '@', KEPT, "backgroundColor", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSTextFieldCell", 40, '@', KEPT, "textColor", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSSliderCell", 60, 'd', 0, "doubleValue", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSSliderCell", 68, 'd', 0, "maxValue", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSSliderCell", 76, 'd', 0, "minValue", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSWindow", 28, '@', 0, "delegate", "setDelegate:", NULL, NULL, NULL, Nil, 0},
    {"NSWindow", 32, '@', 0, "firstResponder", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSImage", 8, 'z', 0, "size", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSApplication", 8, '@', 0, "currentEvent", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSApplication", 16, '@', 0, "keyWindow", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSApplication", 20, '@', 0, "mainWindow", NULL, NULL, NULL, NULL, Nil, 0},
    {"NSApplication", 24, '@', 0, "delegate", "setDelegate:", NULL, NULL, NULL, Nil, 0},
};

enum { COUNT = sizeof(variables) / sizeof(variables[0]) };

struct variable_list {
    unsigned count;
    const struct variable *items[];
};

struct seen {
    uint64_t words[4];
    uint32_t guest;
};

static struct variable_list none;
static struct umap seen_at; /* block: what the host's variables were when they were last written there */
static __thread int filling;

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
        struct gclass *g = filling ? NULL : gclass_for_host_class(object_getClass(self));
        if (g && !g->meta) twin_refresh(twin_guest(self));
    });
    class_replaceMethod(v->native, sel, imp, method_getTypeEncoding(method));
}

static struct variable_list *list_for(struct gclass *g)
{
    struct variable_list *list = __atomic_load_n(&g->variables, __ATOMIC_ACQUIRE);
    if (list) return list;
    if (!g->shadow) return &none;
    list = calloc(1, sizeof(*list) + COUNT * sizeof(list->items[0]));
    s32_rlock_lock(&objc_lock);
    for (unsigned k = 0; k < COUNT; ++k) {
        struct variable *v = &variables[k];
        if (!v->native) {
            v->native = objc_getClass(v->cls);
            v->sel = sel_registerName(v->get);
            if (v->set) v->set_sel = sel_registerName(v->set);
            v->imp = class_getMethodImplementation(v->native, v->sel);
        }
        if (v->offset >= g->instance_size || ![g->shadow isSubclassOfClass:v->native] || !class_getInstanceMethod(v->native, v->sel)) continue;
        list->items[list->count++] = v;
        if (v->set && !v->watched) {
            v->watched = 1;
            watch_setter(v);
        }
    }
    if (g->variables) free(list);
    else __atomic_store_n(&g->variables, list->count ? list : &none, __ATOMIC_RELEASE);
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

/* called: what the host sends the object, NULL after a message of the program */
void objc_fill_variables(id object, uint32_t block, struct gclass *g, SEL called)
{
    if (filling || g->meta) return;
    struct variable_list *list = list_for(g);
    if (!list->count) return;
    const char *name = called ? sel_getName(called) : "";
    if (!strncmp(name, "init", 4) || !strcmp(name, "dealloc") || !strcmp(name, "retain") || !strcmp(name, "release") || !strcmp(name, "autorelease")) return;
    s32_rlock_lock(&objc_lock);
    uint64_t found = 0;
    struct seen *seen = umap_get(&seen_at, block, &found) ? (struct seen *)(uintptr_t)found : NULL;
    if (!seen) umap_put(&seen_at, block, (uintptr_t)(seen = calloc(list->count, sizeof(*seen))));
    s32_rlock_unlock(&objc_lock);
    filling = 1;
    @autoreleasepool {
        for (unsigned k = 0; k < list->count; ++k) {
            const struct variable *v = list->items[k];
            const uint32_t at = block + v->offset;
            uint64_t words[4];
            read_host(v, object, words);
            if (memcmp(words, seen[k].words, sizeof(words))) {
                if (v->flags & KEPT) {
                    [(id)(uintptr_t)words[0] retain];
                    [(id)(uintptr_t)seen[k].words[0] autorelease];
                }
                memcpy(seen[k].words, words, sizeof(words));
                write_guest(v, at, words);
                seen[k].guest = gr32(at);
            } else if (v->set_sel && gr32(at) != seen[k].guest) {
                /* the program wrote it itself */
                seen[k].guest = gr32(at);
                id value = objc_from_guest(seen[k].guest);
                ((void (*)(id, SEL, id))class_getMethodImplementation(v->native, v->set_sel))(object, v->set_sel, value);
                seen[k].words[0] = (uintptr_t)value;
            }
        }
    }
    filling = 0;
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
