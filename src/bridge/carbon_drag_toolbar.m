#import "carbon_ui.h"
#include "ae_desc.h"
#include "carbon_dialogs.h"
#include "carbon_files.h"
#include "cf.h"
#include "icon_internal.h"
#include "image_data.h"

#include "../log.h"
#include "../record.h"

#include <math.h>

void s32_host_hilite_rgb(uint16_t out[3]);
uint32_t qt_raw_port(void);
void qt_set_current_port(uint32_t port);
CFPropertyListRef s32_prefs_copy_app_value(CFStringRef key, CFStringRef application);
void s32_prefs_set_app_value(CFStringRef key, CFPropertyListRef value, CFStringRef application);

enum { TOOLBAR_HEIGHT = 39 };

struct ctoolbar {
    CFStringRef id;
    uint32_t attributes;
    struct hiobject *delegate;
    uint32_t mode;
    uint32_t size;
    struct hiobject **items;
    int nitems;
    int asked_defaults;
};

struct override {
    uint32_t window;
    uint32_t overridden;
    uint32_t values;
};

struct citem {
    CFStringRef id;
    uint32_t attributes;
    CFStringRef label;
    CFStringRef short_help;
    CFStringRef long_help;
    uint32_t command;
    uint32_t icon;
    CGImageRef image;
    uint32_t menu;
    struct hiobject *toolbar;
    struct override *overrides;
    int noverrides;
    CFTypeRef config;
};

static struct ctoolbar *toolbar_of(uint32_t ref)
{
    struct hiobject *o = hiobject_live(ref);
    return o && o->kind == HI_TOOLBAR ? o->family : NULL;
}

static struct citem *item_of(uint32_t ref)
{
    struct hiobject *o = hiobject_live(ref);
    return o && o->kind == HI_TOOLBAR_ITEM ? o->family : NULL;
}

static CFStringRef guest_string(uint32_t value)
{
    CFTypeRef s = s32_cf_from_guest(value);
    return s && CFGetTypeID(s) == CFStringGetTypeID() ? (CFStringRef)s : NULL;
}

static uint32_t copy_string(CFStringRef s) { return s ? cf_give(CFStringCreateCopy(NULL, s)) : 0; }

static void set_string(CFStringRef *slot, CFStringRef value)
{
    CFStringRef copy = value ? CFStringCreateCopy(NULL, value) : NULL;
    if (*slot) CFRelease(*slot);
    *slot = copy;
}

static void retain_ref(uint32_t ref)
{
    struct hiobject *o = hiobject_live(ref);
    if (o) hiobject_retain(o);
    else if (ref && handle_is(ref)) {
        CFTypeRef cf = s32_cf_from_guest(ref);
        if (cf && !cf_is_tagged(cf) && [(id)cf respondsToSelector:@selector(retain)]) CFRetain(cf);
    }
}

static void release_ref(uint32_t ref)
{
    struct hiobject *o = hiobject_live(ref);
    if (o) hiobject_release(o);
    else if (ref && handle_is(ref)) {
        CFTypeRef cf = s32_cf_from_guest(ref);
        if (cf && !cf_is_tagged(cf) && [(id)cf respondsToSelector:@selector(release)]) CFRelease(cf);
    }
}

static void toolbar_teardown(struct hiobject *o)
{
    struct ctoolbar *t = o->family;
    if (!t) return;
    for (int k = 0; k < t->nitems; ++k) {
        struct citem *item = item_of(t->items[k]->ref);
        if (item) item->toolbar = NULL;
        hiobject_release(t->items[k]);
    }
    free(t->items);
    t->items = NULL;
    t->nitems = 0;
    if (t->delegate && t->delegate != o) hiobject_release(t->delegate);
    t->delegate = NULL;
}

static void item_teardown(struct hiobject *o)
{
    struct citem *item = o->family;
    if (!item) return;
    if (item->image) CGImageRelease(item->image);
    item->image = NULL;
    release_ref(item->menu);
    item->menu = 0;
    icon_ref_release(item->icon);
    item->icon = 0;
    if (item->config) CFRelease(item->config);
    item->config = NULL;
}

static struct hiobject *new_item(CFStringRef id, uint32_t options)
{
    struct citem *item = calloc(1, sizeof(*item));
    item->id = CFStringCreateCopy(NULL, id);
    item->attributes = options & kHIToolbarItemValidAttrs;
    struct hiobject *o = hiobject_new(hiclass_find(kHIToolbarItemClassID), HI_TOOLBAR_ITEM, item, 0);
    o->teardown = item_teardown;
    return o;
}

BRIDGE(b_HIToolbarCreate)
{
    CFStringRef id = guest_string(A(c, 0));
    if (A(c, 2)) gw32(A(c, 2), 0);
    if (!id) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    struct ctoolbar *t = calloc(1, sizeof(*t));
    t->id = CFStringCreateCopy(NULL, id);
    t->attributes = A(c, 1) & kHIToolbarValidAttrs;
    t->mode = kHIToolbarDisplayModeIconAndLabel;
    t->size = kHIToolbarDisplaySizeNormal;
    struct hiobject *o = hiobject_new(hiclass_find(CFSTR("com.apple.hitoolbar")), HI_TOOLBAR, t, carbon_application_target());
    o->teardown = toolbar_teardown;
    t->delegate = o;
    if (A(c, 2)) gw32(A(c, 2), o->ref);
    R32(c, noErr);
}

#define TOOLBAR_ARG(name, index)                              \
    struct ctoolbar *name = toolbar_of(A(c, index));         \
    if (!name) {                                             \
        R32(c, (uint32_t)paramErr);                          \
        return;                                              \
    }

#define ITEM_ARG(name, index)                                 \
    struct citem *name = item_of(A(c, index));               \
    if (!name) {                                             \
        R32(c, (uint32_t)paramErr);                          \
        return;                                              \
    }

BRIDGE(b_HIToolbarCopyIdentifier)
{
    TOOLBAR_ARG(t, 0);
    if (A(c, 1)) gw32(A(c, 1), copy_string(t->id));
    R32(c, noErr);
}

BRIDGE(b_HIToolbarGetAttributes)
{
    TOOLBAR_ARG(t, 0);
    if (A(c, 1)) gw32(A(c, 1), t->attributes);
    R32(c, noErr);
}

BRIDGE(b_HIToolbarChangeAttributes)
{
    TOOLBAR_ARG(t, 0);
    if ((A(c, 1) | A(c, 2)) & ~(uint32_t)kHIToolbarValidAttrs) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    t->attributes = (t->attributes | A(c, 1)) & ~A(c, 2);
    R32(c, noErr);
}

BRIDGE(b_HIToolbarGetDelegate)
{
    struct ctoolbar *t = toolbar_of(A(c, 0));
    R32(c, t && t->delegate ? t->delegate->ref : 0);
}

BRIDGE(b_HIToolbarSetDelegate)
{
    struct hiobject *o = hiobject_live(A(c, 0));
    struct ctoolbar *t = toolbar_of(A(c, 0));
    struct hiobject *d = hiobject_live(A(c, 1));
    if (!t || (A(c, 1) && !d)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (!d) d = o;
    if (d != o) hiobject_retain(d);
    if (t->delegate && t->delegate != o) hiobject_release(t->delegate);
    t->delegate = d;
    R32(c, noErr);
}

static void toolbar_notify(struct hiobject *tb, uint32_t kind, struct hiobject *item, int index)
{
    struct ctoolbar *t = tb->family;
    if (!t->delegate || t->delegate->destroyed) return;
    uint32_t event = carbon_event_create(kEventClassToolbar, kind, nil);
    carbon_event_set_param(event, kEventParamToolbar, typeHIToolbarRef, 4, &tb->ref);
    if (item) carbon_event_set_param(event, kEventParamToolbarItem, typeHIToolbarItemRef, 4, &item->ref);
    if (index >= 0) {
        uint32_t i = (uint32_t)index;
        carbon_event_set_param(event, kEventParamIndex, typeCFIndex, 4, &i);
    }
    carbon_send(event, t->delegate->target, kEventTargetDontPropagate);
    carbon_event_release(event);
}

BRIDGE(b_HIToolbarGetDisplayMode)
{
    TOOLBAR_ARG(t, 0);
    if (A(c, 1)) gw32(A(c, 1), t->mode);
    R32(c, noErr);
}

BRIDGE(b_HIToolbarSetDisplayMode)
{
    TOOLBAR_ARG(t, 0);
    if (A(c, 1) > kHIToolbarDisplayModeLabelOnly) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    t->mode = A(c, 1) ? A(c, 1) : kHIToolbarDisplayModeIconAndLabel;
    toolbar_notify(hiobject_live(A(c, 0)), kEventToolbarDisplayModeChanged, NULL, -1);
    R32(c, noErr);
}

BRIDGE(b_HIToolbarGetDisplaySize)
{
    TOOLBAR_ARG(t, 0);
    if (A(c, 1)) gw32(A(c, 1), t->size);
    R32(c, noErr);
}

BRIDGE(b_HIToolbarSetDisplaySize)
{
    TOOLBAR_ARG(t, 0);
    if (A(c, 1) > kHIToolbarDisplaySizeSmall) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    t->size = A(c, 1) ? A(c, 1) : kHIToolbarDisplaySizeNormal;
    toolbar_notify(hiobject_live(A(c, 0)), kEventToolbarDisplaySizeChanged, NULL, -1);
    R32(c, noErr);
}

static void save_configuration(struct hiobject *tb)
{
    struct ctoolbar *t = tb->family;
    if (!(t->attributes & kHIToolbarAutoSavesConfig)) return;
    CFMutableArrayRef ids = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    for (int k = 0; k < t->nitems; ++k) {
        struct citem *item = t->items[k]->family;
        CFArrayAppendValue(ids, item->id);
    }
    CFStringRef key = CFStringCreateWithFormat(NULL, NULL, CFSTR("HIToolbar:%@"), t->id);
    s32_prefs_set_app_value(key, ids, kCFPreferencesCurrentApplication);
    CFRelease(key);
    CFRelease(ids);
}

static void sync_host_toolbars(struct hiobject *tb);

static int duplicate_refused(struct ctoolbar *t, struct hiobject *item)
{
    struct citem *it = item->family;
    if (it->attributes & kHIToolbarItemAllowDuplicates) return 0;
    for (int k = 0; k < t->nitems; ++k)
        if (CFEqual(((struct citem *)t->items[k]->family)->id, it->id)) return 1;
    return 0;
}

static int32_t insert_item(struct hiobject *tb, struct hiobject *item, int index)
{
    struct ctoolbar *t = tb->family;
    struct citem *it = item->family;
    if (it->toolbar) return it->toolbar == tb ? noErr : paramErr;
    if (duplicate_refused(t, item)) return noErr;
    if (index < 0 || index > t->nitems) index = t->nitems;
    hiobject_retain(item);
    t->items = realloc(t->items, (size_t)(t->nitems + 1) * sizeof(*t->items));
    memmove(t->items + index + 1, t->items + index, (size_t)(t->nitems - index) * sizeof(*t->items));
    t->items[index] = item;
    ++t->nitems;
    it->toolbar = tb;
    toolbar_notify(tb, kEventToolbarItemAdded, item, index);
    save_configuration(tb);
    sync_host_toolbars(tb);
    return noErr;
}

static int32_t remove_item(struct hiobject *tb, int index)
{
    struct ctoolbar *t = tb->family;
    if (index < 0 || index >= t->nitems) return paramErr;
    struct hiobject *item = t->items[index];
    memmove(t->items + index, t->items + index + 1, (size_t)(t->nitems - index - 1) * sizeof(*t->items));
    --t->nitems;
    ((struct citem *)item->family)->toolbar = NULL;
    toolbar_notify(tb, kEventToolbarItemRemoved, item, index);
    hiobject_release(item);
    save_configuration(tb);
    sync_host_toolbars(tb);
    return noErr;
}

BRIDGE(b_HIToolbarCopyItems)
{
    TOOLBAR_ARG(t, 0);
    CFMutableArrayRef list = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    for (int k = 0; k < t->nitems; ++k) CFArrayAppendValue(list, t->items[k]->ns);
    if (A(c, 1)) gw32(A(c, 1), s32_cf_to_guest(list));
    R32(c, noErr);
}

BRIDGE(b_HIToolbarAppendItem)
{
    struct hiobject *tb = hiobject_live(A(c, 0)), *item = hiobject_live(A(c, 1));
    if (!toolbar_of(A(c, 0)) || !item_of(A(c, 1))) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    R32(c, (uint32_t)insert_item(tb, item, -1));
}

BRIDGE(b_HIToolbarInsertItemAtIndex)
{
    struct hiobject *tb = hiobject_live(A(c, 0)), *item = hiobject_live(A(c, 1));
    if (!toolbar_of(A(c, 0)) || !item_of(A(c, 1)) || (int32_t)A(c, 2) < 0) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    R32(c, (uint32_t)insert_item(tb, item, (int)A(c, 2)));
}

BRIDGE(b_HIToolbarRemoveItemAtIndex)
{
    struct hiobject *tb = hiobject_live(A(c, 0));
    if (!toolbar_of(A(c, 0))) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    R32(c, (uint32_t)remove_item(tb, (int)(int32_t)A(c, 1)));
}

static int standard_identifier(CFStringRef id)
{
    CFStringRef standard[] = {kHIToolbarSeparatorIdentifier, kHIToolbarSpaceIdentifier, kHIToolbarFlexibleSpaceIdentifier,
                              kHIToolbarCustomizeIdentifier, kHIToolbarPrintItemIdentifier, kHIToolbarFontsItemIdentifier};
    for (size_t k = 0; k < sizeof(standard) / sizeof(standard[0]); ++k) {
        if (CFEqual(id, standard[k])) return (int)k + 1;
    }
    return 0;
}

static int32_t create_item(struct hiobject *tb, CFStringRef id, CFTypeRef config, struct hiobject **out)
{
    struct ctoolbar *t = tb->family;
    *out = NULL;
    if (t->delegate && !t->delegate->destroyed) {
        uint32_t event = carbon_event_create(kEventClassToolbar, kEventToolbarCreateItemWithIdentifier, nil);
        carbon_event_set_param(event, kEventParamToolbar, typeHIToolbarRef, 4, &tb->ref);
        uint32_t guest_id = s32_cf_to_guest(id);
        carbon_event_set_param(event, kEventParamToolbarItemIdentifier, typeCFStringRef, 4, &guest_id);
        if (config) {
            uint32_t guest_config = s32_cf_to_guest(config);
            carbon_event_set_param(event, kEventParamToolbarItemConfigData, typeCFTypeRef, 4, &guest_config);
        }
        uint32_t item = 0;
        int32_t status = carbon_send(event, t->delegate->target, kEventTargetDontPropagate);
        if (status == noErr) carbon_event_get_param(event, kEventParamToolbarItem, typeHIToolbarItemRef, 4, &item);
        carbon_event_release(event);
        if (status == noErr && item_of(item)) {
            *out = hiobject_live(item);
            return noErr;
        }
    }
    int standard = standard_identifier(id);
    if (!standard) return noErr;
    uint32_t options = kHIToolbarItemAllowDuplicates;
    if (standard == 1) options |= kHIToolbarItemIsSeparator;
    *out = new_item(id, options);
    struct citem *item = (*out)->family;
    if (standard == 5) item->command = kHICommandPrint;
    if (standard == 6) item->command = kHICommandShowHideFontPanel;
    if (standard == 4) item->command = kHICommandCustomizeToolbar;
    if (config) item->config = CFRetain(config);
    return noErr;
}

BRIDGE(b_HIToolbarCreateItemWithIdentifier)
{
    struct hiobject *tb = hiobject_live(A(c, 0));
    CFStringRef id = guest_string(A(c, 1));
    if (A(c, 3)) gw32(A(c, 3), 0);
    if (!toolbar_of(A(c, 0)) || !id) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    struct hiobject *item = NULL;
    int32_t status = create_item(tb, id, s32_cf_from_guest(A(c, 2)), &item);
    if (A(c, 3)) gw32(A(c, 3), item ? item->ref : 0);
    R32(c, (uint32_t)status);
}

BRIDGE(b_HIToolbarSetItemsWithIdentifiers)
{
    struct hiobject *tb = hiobject_live(A(c, 0));
    struct ctoolbar *t = toolbar_of(A(c, 0));
    CFTypeRef list = s32_cf_from_guest(A(c, 1));
    if (!t || !list || CFGetTypeID(list) != CFArrayGetTypeID()) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    while (t->nitems) remove_item(tb, t->nitems - 1);
    for (CFIndex k = 0; k < CFArrayGetCount(list); ++k) {
        CFTypeRef entry = CFArrayGetValueAtIndex(list, k);
        CFStringRef id = NULL;
        CFTypeRef config = NULL;
        if (CFGetTypeID(entry) == CFStringGetTypeID()) id = entry;
        else if (CFGetTypeID(entry) == CFDictionaryGetTypeID()) {
            id = CFDictionaryGetValue(entry, kHIToolbarIdentifierKey);
            config = CFDictionaryGetValue(entry, kHIToolbarDataKey);
        }
        if (!id || CFGetTypeID(id) != CFStringGetTypeID()) continue;
        struct hiobject *item = NULL;
        if (create_item(tb, id, config, &item) == noErr && item) {
            insert_item(tb, item, -1);
            hiobject_release(item);
        }
    }
    R32(c, noErr);
}

static uint32_t item_attributes_in(struct citem *item, uint32_t window)
{
    uint32_t a = item->attributes;
    for (int k = 0; k < item->noverrides; ++k) {
        if (item->overrides[k].window == window) a = (a & ~item->overrides[k].overridden) | item->overrides[k].values;
    }
    return a;
}

BRIDGE(b_HIToolbarGetSelectedItemInWindow)
{
    TOOLBAR_ARG(t, 0);
    uint32_t found = 0;
    if (!carbon_window(A(c, 1))) {
        if (A(c, 2)) gw32(A(c, 2), 0);
        R32(c, (uint32_t)paramErr);
        return;
    }
    for (int k = 0; k < t->nitems && !found; ++k) {
        struct citem *item = t->items[k]->family;
        for (int j = 0; j < item->noverrides; ++j) {
            struct override *o = &item->overrides[j];
            if (o->window == A(c, 1) && (o->overridden & o->values & kHIToolbarItemSelected)) found = t->items[k]->ref;
        }
    }
    for (int k = 0; k < t->nitems && !found; ++k) {
        struct citem *item = t->items[k]->family;
        if (item->attributes & kHIToolbarItemSelected) found = t->items[k]->ref;
    }
    if (A(c, 2)) gw32(A(c, 2), found);
    R32(c, noErr);
}

BRIDGE(b_HIToolbarItemCreate)
{
    CFStringRef id = guest_string(A(c, 0));
    if (A(c, 2)) gw32(A(c, 2), 0);
    if (!id) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    struct hiobject *o = new_item(id, A(c, 1));
    if (A(c, 2)) gw32(A(c, 2), o->ref);
    R32(c, noErr);
}

BRIDGE(b_HIToolbarItemCopyIdentifier)
{
    ITEM_ARG(item, 0);
    if (A(c, 1)) gw32(A(c, 1), copy_string(item->id));
    R32(c, noErr);
}

BRIDGE(b_HIToolbarItemGetToolbar)
{
    struct citem *item = item_of(A(c, 0));
    R32(c, item && item->toolbar && !item->toolbar->destroyed ? item->toolbar->ref : 0);
}

BRIDGE(b_HIToolbarItemGetAttributes)
{
    ITEM_ARG(item, 0);
    if (A(c, 1)) gw32(A(c, 1), item->attributes);
    R32(c, noErr);
}

static void item_changed(uint32_t ref, uint32_t kind)
{
    struct hiobject *o = hiobject_live(ref);
    if (!o) return;
    uint32_t event = carbon_event_create(kEventClassToolbarItem, kind, nil);
    carbon_send(event, o->target, kEventTargetDontPropagate);
    carbon_event_release(event);
    struct citem *item = o->family;
    if (item->toolbar) sync_host_toolbars(item->toolbar);
}

BRIDGE(b_HIToolbarItemChangeAttributes)
{
    ITEM_ARG(item, 0);
    if ((A(c, 1) | A(c, 2)) & ~(uint32_t)kHIToolbarItemMutableAttrs) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    uint32_t before = item->attributes;
    item->attributes = (item->attributes | A(c, 1)) & ~A(c, 2);
    if ((before ^ item->attributes) & kHIToolbarItemDisabled) item_changed(A(c, 0), kEventToolbarItemEnabledStateChanged);
    if ((before ^ item->attributes) & kHIToolbarItemSelected) item_changed(A(c, 0), kEventToolbarItemSelectedStateChanged);
    R32(c, noErr);
}

BRIDGE(b_HIToolbarItemGetAttributesInWindow)
{
    ITEM_ARG(item, 0);
    uint32_t overridden = 0;
    for (int k = 0; k < item->noverrides; ++k) {
        if (item->overrides[k].window == A(c, 1)) overridden = item->overrides[k].overridden;
    }
    if (A(c, 2)) gw32(A(c, 2), overridden);
    if (A(c, 3)) gw32(A(c, 3), item_attributes_in(item, A(c, 1)));
    R32(c, noErr);
}

BRIDGE(b_HIToolbarItemChangeAttributesInWindow)
{
    ITEM_ARG(item, 0);
    uint32_t window = A(c, 1), set = A(c, 2), clear = A(c, 3), drop = A(c, 4);
    if (((set | clear | drop) & ~(uint32_t)kHIToolbarItemMutableAttrs) || !(set | clear)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (!window) {
        item->attributes = (item->attributes | set) & ~clear;
        R32(c, noErr);
        return;
    }
    struct override *o = NULL;
    for (int k = 0; k < item->noverrides && !o; ++k) {
        if (item->overrides[k].window == window) o = &item->overrides[k];
    }
    if (!o) {
        item->overrides = realloc(item->overrides, (size_t)(item->noverrides + 1) * sizeof(*item->overrides));
        o = &item->overrides[item->noverrides++];
        memset(o, 0, sizeof(*o));
        o->window = window;
    }
    o->overridden = (o->overridden | set | clear) & ~drop;
    o->values = ((o->values | set) & ~clear) & o->overridden;
    R32(c, noErr);
}

BRIDGE(b_HIToolbarItemCopyLabel)
{
    ITEM_ARG(item, 0);
    if (A(c, 1)) gw32(A(c, 1), copy_string(item->label));
    R32(c, noErr);
}

BRIDGE(b_HIToolbarItemSetLabel)
{
    ITEM_ARG(item, 0);
    set_string(&item->label, guest_string(A(c, 1)));
    item_changed(A(c, 0), kEventToolbarItemLabelChanged);
    R32(c, noErr);
}

BRIDGE(b_HIToolbarItemCopyHelpText)
{
    ITEM_ARG(item, 0);
    if (A(c, 1)) gw32(A(c, 1), copy_string(item->short_help));
    if (A(c, 2)) gw32(A(c, 2), copy_string(item->long_help));
    R32(c, noErr);
}

BRIDGE(b_HIToolbarItemSetHelpText)
{
    ITEM_ARG(item, 0);
    set_string(&item->short_help, guest_string(A(c, 1)));
    set_string(&item->long_help, guest_string(A(c, 2)));
    item_changed(A(c, 0), kEventToolbarItemHelpTextChanged);
    R32(c, noErr);
}

BRIDGE(b_HIToolbarItemGetCommandID)
{
    ITEM_ARG(item, 0);
    if (A(c, 1)) gw32(A(c, 1), item->command);
    R32(c, noErr);
}

BRIDGE(b_HIToolbarItemSetCommandID)
{
    ITEM_ARG(item, 0);
    item->command = A(c, 1);
    item_changed(A(c, 0), kEventToolbarItemCommandIDChanged);
    R32(c, noErr);
}

BRIDGE(b_HIToolbarItemCopyIconRef)
{
    ITEM_ARG(item, 0);
    if (item->icon) icon_ref_retain(item->icon);
    if (A(c, 1)) gw32(A(c, 1), item->icon);
    R32(c, noErr);
}

BRIDGE(b_HIToolbarItemSetIconRef)
{
    ITEM_ARG(item, 0);
    if (!icon_ref_retain(A(c, 1))) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    icon_ref_release(item->icon);
    item->icon = A(c, 1);
    if (item->image) CGImageRelease(item->image);
    item->image = NULL;
    item_changed(A(c, 0), kEventToolbarItemImageChanged);
    R32(c, noErr);
}

BRIDGE(b_HIToolbarItemCopyImage)
{
    ITEM_ARG(item, 0);
    CGImageRef image = item->image ? CGImageRetain(item->image) : item->icon ? icon_ref_image(item->icon, 32) : NULL;
    if (A(c, 1)) gw32(A(c, 1), s32_cf_to_guest(image));
    R32(c, noErr);
}

BRIDGE(b_HIToolbarItemSetImage)
{
    ITEM_ARG(item, 0);
    CGImageRef image = (CGImageRef)s32_cf_from_guest(A(c, 1));
    if (!image || CFGetTypeID(image) != CGImageGetTypeID()) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    CGImageRetain(image);
    if (item->image) CGImageRelease(item->image);
    item->image = image;
    icon_ref_release(item->icon);
    item->icon = 0;
    item_changed(A(c, 0), kEventToolbarItemImageChanged);
    R32(c, noErr);
}

BRIDGE(b_HIToolbarItemCopyMenu)
{
    ITEM_ARG(item, 0);
    if (item->menu) retain_ref(item->menu);
    if (A(c, 1)) gw32(A(c, 1), item->menu);
    R32(c, noErr);
}

BRIDGE(b_HIToolbarItemSetMenu)
{
    ITEM_ARG(item, 0);
    retain_ref(A(c, 1));
    release_ref(item->menu);
    item->menu = A(c, 1);
    R32(c, noErr);
}

BRIDGE(b_HIToolbarItemIsEnabled)
{
    struct citem *item = item_of(A(c, 0));
    R32(c, item && !(item->attributes & kHIToolbarItemDisabled));
}

BRIDGE(b_HIToolbarItemSetEnabled)
{
    ITEM_ARG(item, 0);
    uint32_t before = item->attributes;
    if ((uint8_t)A(c, 1)) item->attributes &= ~(uint32_t)kHIToolbarItemDisabled;
    else item->attributes |= kHIToolbarItemDisabled;
    if (before != item->attributes) item_changed(A(c, 0), kEventToolbarItemEnabledStateChanged);
    R32(c, noErr);
}

BRIDGE(b_HIToolbarItemConfigDataChanged)
{
    ITEM_ARG(item, 0);
    if (item->toolbar) save_configuration(item->toolbar);
    R32(c, noErr);
}

struct window_extra {
    struct hiobject *toolbar;
    int toolbar_visible;
    uint32_t toolbar_view;
    char *proxy_path;
    int proxy_icon_only;
    uint32_t proxy_icon;
    uint32_t proxy_creator, proxy_type;
    int modified_set;
    int modified;
    uint32_t dock_menu;
    int drag_hilited;
};

static struct window_extra *extra_of(struct cwindow *w)
{
    if (!w->extra) {
        struct window_extra *x = calloc(1, sizeof(*x));
        x->modified = 1;
        w->extra = x;
    }
    return w->extra;
}

@interface S32ToolbarBridge : NSObject <NSToolbarDelegate>
@property(nonatomic) uint32_t toolbarRef;
@property(nonatomic) uint32_t windowRef;
@end

@implementation S32ToolbarBridge
- (NSArray *)identifiers
{
    struct ctoolbar *t = toolbar_of(self.toolbarRef);
    NSMutableArray *ids = [NSMutableArray array];
    for (int k = 0; t && k < t->nitems; ++k) {
        int standard = standard_identifier(((struct citem *)t->items[k]->family)->id);
        if (standard == 1 || standard == 2) [ids addObject:NSToolbarSpaceItemIdentifier];
        else if (standard == 3) [ids addObject:NSToolbarFlexibleSpaceItemIdentifier];
        else [ids addObject:[NSString stringWithFormat:@"%d", k]];
    }
    return ids;
}
- (NSArray *)toolbarDefaultItemIdentifiers:(NSToolbar *)toolbar { (void)toolbar; return [self identifiers]; }
- (NSArray *)toolbarAllowedItemIdentifiers:(NSToolbar *)toolbar { (void)toolbar; return [self identifiers]; }
- (NSToolbarItem *)toolbar:(NSToolbar *)toolbar itemForItemIdentifier:(NSString *)identifier willBeInsertedIntoToolbar:(BOOL)flag
{
    (void)toolbar;
    (void)flag;
    struct ctoolbar *t = toolbar_of(self.toolbarRef);
    int index = [identifier intValue];
    if (!t || index < 0 || index >= t->nitems) return nil;
    struct citem *item = t->items[index]->family;
    NSToolbarItem *ns = [[[NSToolbarItem alloc] initWithItemIdentifier:identifier] autorelease];
    [ns setLabel:item->label ? (NSString *)item->label : @""];
    if (item->short_help) [ns setToolTip:(NSString *)item->short_help];
    CGImageRef icon = !item->image && item->icon ? icon_ref_image(item->icon, t->size == kHIToolbarDisplaySizeSmall ? 24 : 32) : NULL;
    if (item->image) icon = s32_image_now(item->image, 0, SIZE_MAX);
    if (icon) [ns setImage:[[[NSImage alloc] initWithCGImage:icon size:NSZeroSize] autorelease]];
    CGImageRelease(icon);
    [ns setEnabled:!(item->attributes & kHIToolbarItemDisabled)];
    [ns setTag:index];
    [ns setTarget:self];
    [ns setAction:@selector(press:)];
    return ns;
}
- (void)press:(id)sender
{
    struct ctoolbar *t = toolbar_of(self.toolbarRef);
    int index = (int)[sender tag];
    if (!t || index < 0 || index >= t->nitems) return;
    struct hiobject *o = t->items[index];
    struct citem *item = o->family;
    if (!item->command || (item->attributes & kHIToolbarItemDisabled)) return;
    uint32_t event = carbon_event_create(kEventClassCommand, kEventCommandProcess, nil);
    uint8_t bytes[14] = {0};
    memcpy(bytes + 4, &item->command, 4);
    carbon_event_set_param(event, kEventParamDirectObject, typeHICommand, 14, bytes);
    uint32_t target = (item->attributes & kHIToolbarItemSendCmdToUserFocus) ? 0 : o->target;
    if (!target) {
        uint32_t focus = carbon_focus_window();
        target = focus ? carbon_window_target(focus) : carbon_application_target();
    }
    carbon_send(event, target, 0);
    carbon_event_release(event);
}
@end

/* AppKit gives the room a toolbar takes or leaves to the content; Carbon keeps the content's size and moves it down or up. */
static void change_host_toolbar(struct cwindow *w, NSToolbar *toolbar, int visible)
{
    NSRect sample = NSMakeRect(0, 0, 200, 200);
    double before = NSHeight([w->ns frameRectForContentRect:sample]);
    w->applying = 1;
    if (toolbar != [w->ns toolbar]) [w->ns setToolbar:toolbar];
    [toolbar setVisible:visible];
    w->applying = 0;
    int dy = (int)lround(NSHeight([w->ns frameRectForContentRect:sample]) - before);
    int16_t r[4];
    memcpy(r, w->guest, 8);
    r[0] = (int16_t)(r[0] + dy);
    r[2] = (int16_t)(r[2] + dy);
    if (!carbon_window_set_bounds(w, r, 0)) carbon_window_apply_geometry(w);
}

static void attach_host_toolbar(struct cwindow *w)
{
    struct window_extra *x = extra_of(w);
    if (s32_headless() || !w->ns || !x->toolbar) return;
    S32ToolbarBridge *bridge = [[S32ToolbarBridge alloc] init];
    bridge.toolbarRef = x->toolbar->ref;
    bridge.windowRef = w->ref;
    NSToolbar *toolbar = [[NSToolbar alloc] initWithIdentifier:(NSString *)((struct ctoolbar *)x->toolbar->family)->id];
    [toolbar setDelegate:bridge];
    change_host_toolbar(w, toolbar, x->toolbar_visible);
    [toolbar release];
}

static void sync_host_toolbars(struct hiobject *tb)
{
    if (s32_headless()) return;
    for (struct cwindow *w = carbon_windows(); w; w = w->next) {
        struct window_extra *x = w->extra;
        if (!w->disposed && x && x->toolbar == tb && w->ns) attach_host_toolbar(w);
    }
}

static void ask_default_items(struct hiobject *tb)
{
    struct ctoolbar *t = tb->family;
    if (t->nitems || t->asked_defaults || !t->delegate) return;
    t->asked_defaults = 1;
    CFMutableArrayRef ids = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    uint32_t guest = s32_cf_to_guest(ids);
    uint32_t event = carbon_event_create(kEventClassToolbar, kEventToolbarGetDefaultIdentifiers, nil);
    carbon_event_set_param(event, kEventParamToolbar, typeHIToolbarRef, 4, &tb->ref);
    carbon_event_set_param(event, kEventParamMutableArray, typeCFMutableArrayRef, 4, &guest);
    carbon_send(event, t->delegate->target, kEventTargetDontPropagate);
    carbon_event_release(event);
    for (CFIndex k = 0; k < CFArrayGetCount(ids); ++k) {
        CFTypeRef id = CFArrayGetValueAtIndex(ids, k);
        if (CFGetTypeID(id) != CFStringGetTypeID()) continue;
        struct hiobject *item = NULL;
        if (create_item(tb, id, NULL, &item) == noErr && item) {
            insert_item(tb, item, -1);
            hiobject_release(item);
        }
    }
}

BRIDGE(b_SetWindowToolbar)
{
    struct cwindow *w = carbon_window(A(c, 0));
    struct hiobject *tb = hiobject_live(A(c, 1));
    if (!w || (A(c, 1) && !toolbar_of(A(c, 1)))) {
        R32(c, (uint32_t)(w ? paramErr : errInvalidWindowRef));
        return;
    }
    struct window_extra *x = extra_of(w);
    if (tb) hiobject_retain(tb);
    if (x->toolbar) hiobject_release(x->toolbar);
    x->toolbar = tb;
    if (!tb && x->toolbar_visible) {
        x->toolbar_visible = 0;
        w->toolbar_height = 0;
    }
    attach_host_toolbar(w);
    R32(c, noErr);
}

BRIDGE(b_GetWindowToolbar)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    struct window_extra *x = extra_of(w);
    if (A(c, 1)) gw32(A(c, 1), x->toolbar ? x->toolbar->ref : 0);
    R32(c, noErr);
}

BRIDGE(b_ShowHideWindowToolbar)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    struct window_extra *x = extra_of(w);
    int show = (uint8_t)A(c, 1) != 0;
    if (!x->toolbar || show == x->toolbar_visible) {
        R32(c, noErr);
        return;
    }
    if (show) ask_default_items(x->toolbar);
    x->toolbar_visible = show;
    if (!s32_headless() && [w->ns toolbar]) {
        change_host_toolbar(w, [w->ns toolbar], show);
        R32(c, noErr);
        return;
    }
    int16_t r[4];
    memcpy(r, w->guest, 8);
    int dy = show ? TOOLBAR_HEIGHT : -TOOLBAR_HEIGHT;
    w->toolbar_height = show ? TOOLBAR_HEIGHT : 0;
    r[0] = (int16_t)(r[0] + dy);
    r[2] = (int16_t)(r[2] + dy);
    carbon_window_set_bounds(w, r, 0);
    R32(c, noErr);
}

BRIDGE(b_IsWindowToolbarVisible)
{
    struct cwindow *w = carbon_window(A(c, 0));
    struct window_extra *x = w ? w->extra : NULL;
    R32(c, x && x->toolbar && x->toolbar_visible);
}

BRIDGE(b_HIWindowSetToolbarView)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    struct window_extra *x = extra_of(w);
    if (x->toolbar) {
        hiobject_release(x->toolbar);
        x->toolbar = NULL;
        if (!s32_headless() && w->ns) [w->ns setToolbar:nil];
    }
    retain_ref(A(c, 1));
    release_ref(x->toolbar_view);
    x->toolbar_view = A(c, 1);
    R32(c, noErr);
}

struct dflavor {
    uint32_t type;
    uint32_t flags;
    CFMutableDataRef data;
    int promise;
    CFStringRef on_board;
};

struct ditem {
    uint32_t ref;
    int16_t bounds[4];
    struct dflavor *flavors;
    int nflavors;
};

struct cdrag {
    uint32_t magic;
    uint32_t ref;
    int disposed;
    PasteboardRef pasteboard;
    struct ditem *items;
    int nitems;
    uint32_t send_proc, send_refcon, input_proc, input_refcon, drawing_proc, drawing_refcon;
    CGImageRef image;
    uint32_t actions_local, actions_remote, drop_action;
    uint32_t attributes, behaviors;
    int16_t modifiers[3];
    int16_t origin[2], mouse[2], pinned[2];
    struct ae_record *drop;
    int borrowed;
    uint32_t standard_drop;
    struct qrgn *hilite;
    uint32_t hilite_port;
    uint8_t *saved;
    int16_t saved_box[4];
    int hilite_inside;
    char *file;
};

static struct cdrag *drag_for(uint32_t ref, int allow_disposed)
{
    if (!handle_is(ref)) return NULL;
    struct cdrag *d = handle_host(ref);
    if (!d || cf_is_tagged(d) || d->magic != 0x44524147) return NULL;
    return d->disposed && !allow_disposed ? NULL : d;
}

#define DRAG_ARG(name)                                    \
    struct cdrag *name = drag_for(A(c, 0), 0);            \
    if (!name) {                                          \
        R32(c, (uint32_t)badDragRefErr);                  \
        return;                                           \
    }

static uint32_t new_drag(PasteboardRef pasteboard)
{
    struct cdrag *d = calloc(1, sizeof(*d));
    d->magic = 0x44524147;
    d->actions_local = d->actions_remote = kDragActionAll;
    d->standard_drop = kDragStandardDropLocationUnknown;
    d->drop_action = kDragActionGeneric;
    d->attributes = kDragInsideSenderApplication;
    for (int k = 0; k < 2; ++k) d->origin[k] = d->mouse[k] = d->pinned[k] = -1;
    if (pasteboard) d->pasteboard = (PasteboardRef)CFRetain(pasteboard);
    d->ref = handle_for_opaque(d);
    return d->ref;
}

BRIDGE(b_NewDrag)
{
    if (A(c, 0)) gw32(A(c, 0), new_drag(NULL));
    R32(c, noErr);
}

BRIDGE(b_NewDragWithPasteboard)
{
    CFTypeRef pb = s32_cf_from_guest(A(c, 0));
    if (!A(c, 1) || !pb || CFGetTypeID(pb) != PasteboardGetTypeID()) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    uint32_t drag = new_drag((PasteboardRef)pb);
    drag_for(drag, 0)->borrowed = 1;
    gw32(A(c, 1), drag);
    R32(c, noErr);
}

static void drop_drag_data(struct cdrag *d)
{
    for (int k = 0; k < d->nitems; ++k) {
        for (int j = 0; j < d->items[k].nflavors; ++j) {
            if (d->items[k].flavors[j].data) CFRelease(d->items[k].flavors[j].data);
            if (d->items[k].flavors[j].on_board) CFRelease(d->items[k].flavors[j].on_board);
        }
        free(d->items[k].flavors);
    }
    free(d->items);
    d->items = NULL;
    d->nitems = 0;
    if (d->pasteboard) CFRelease(d->pasteboard);
    d->pasteboard = NULL;
    if (d->image) CGImageRelease(d->image);
    d->image = NULL;
    free(d->saved);
    d->saved = NULL;
    free(d->file);
    d->file = NULL;
    if (d->drop) s32_ae_record_free(d->drop);
    d->drop = NULL;
    wm_rgn_free(d->hilite);
    d->hilite = NULL;
}

BRIDGE(b_DisposeDrag)
{
    DRAG_ARG(d);
    drop_drag_data(d);
    d->disposed = 1;
    R32(c, noErr);
}

static struct ditem *find_item(struct cdrag *d, uint32_t ref)
{
    for (int k = 0; k < d->nitems; ++k) {
        if (d->items[k].ref == ref) return &d->items[k];
    }
    return NULL;
}

static struct dflavor *find_flavor(struct ditem *item, uint32_t type)
{
    for (int k = 0; item && k < item->nflavors; ++k) {
        if (item->flavors[k].type == type) return &item->flavors[k];
    }
    return NULL;
}

static struct ditem *item_for(struct cdrag *d, uint32_t ref)
{
    struct ditem *item = find_item(d, ref);
    if (item) return item;
    d->items = realloc(d->items, (size_t)(d->nitems + 1) * sizeof(*d->items));
    item = &d->items[d->nitems++];
    memset(item, 0, sizeof(*item));
    item->ref = ref;
    return item;
}

static struct dflavor *flavor_new(struct ditem *item, uint32_t type, uint32_t flags)
{
    item->flavors = realloc(item->flavors, (size_t)(item->nflavors + 1) * sizeof(*item->flavors));
    struct dflavor *f = &item->flavors[item->nflavors++];
    memset(f, 0, sizeof(*f));
    f->type = type;
    f->flags = flags;
    f->data = CFDataCreateMutable(NULL, 0);
    return f;
}

static CFStringRef type_name(uint32_t type)
{
    CFStringRef ostype = UTCreateStringForOSType(type);
    CFStringRef uti = ostype ? UTTypeCreatePreferredIdentifierForTag(kUTTagClassOSType, ostype, NULL) : NULL;
    if (ostype) CFRelease(ostype);
    return uti;
}

static void read_board(struct cdrag *d)
{
    ItemCount count = 0;
    if (!d->borrowed) return;
    PasteboardSynchronize(d->pasteboard);
    if (PasteboardGetItemCount(d->pasteboard, &count) != noErr) return;
    for (ItemCount k = 1; k <= count; ++k) {
        PasteboardItemID id = 0;
        CFArrayRef names = NULL;
        if (PasteboardGetItemIdentifier(d->pasteboard, (CFIndex)k, &id) != noErr) continue;
        if (PasteboardCopyItemFlavors(d->pasteboard, id, &names) != noErr || !names) continue;
        struct ditem *item = item_for(d, (uint32_t)(uintptr_t)id);
        for (CFIndex j = 0; j < CFArrayGetCount(names); ++j) {
            CFStringRef uti = CFArrayGetValueAtIndex(names, j);
            CFStringRef tag = UTTypeCopyPreferredTagWithClass(uti, kUTTagClassOSType);
            uint32_t type = tag ? UTGetOSTypeFromString(tag) : 0;
            PasteboardFlavorFlags flags = 0;
            if (tag) CFRelease(tag);
            if (!type || find_flavor(item, type)) continue;
            PasteboardGetItemFlavorFlags(d->pasteboard, id, uti, &flags);
            flavor_new(item, type, (uint32_t)flags)->on_board = CFRetain(uti);
        }
        CFRelease(names);
    }
}

static int fetch(struct cdrag *d, uint32_t ref, struct dflavor *f)
{
    CFDataRef data = NULL;
    if (!f->on_board) return 1;
    if (PasteboardCopyItemFlavorData(d->pasteboard, (PasteboardItemID)(uintptr_t)ref, f->on_board, &data) != noErr || !data) return 0;
    CFDataSetLength(f->data, 0);
    CFDataAppendBytes(f->data, CFDataGetBytePtr(data), CFDataGetLength(data));
    CFRelease(data);
    return 1;
}

static void sync_pasteboard(struct cdrag *d)
{
    if (!d->pasteboard || d->borrowed) return;
    PasteboardClear(d->pasteboard);
    for (int k = 0; k < d->nitems; ++k) {
        PasteboardItemID id = (PasteboardItemID)(uintptr_t)(d->items[k].ref ? d->items[k].ref : 0x80000000u);
        if (d->file && k == 0) {
            CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)d->file, (CFIndex)strlen(d->file), false);
            CFDataRef bytes = url ? CFURLCreateData(NULL, url, kCFStringEncodingUTF8, true) : NULL;
            if (bytes) PasteboardPutItemFlavor(d->pasteboard, id, kUTTypeFileURL, bytes, 0);
            if (bytes) CFRelease(bytes);
            if (url) CFRelease(url);
        }
        for (int j = 0; j < d->items[k].nflavors; ++j) {
            struct dflavor *f = &d->items[k].flavors[j];
            if (f->promise || !f->data) continue;
            CFStringRef uti = type_name(f->type);
            if (uti) PasteboardPutItemFlavor(d->pasteboard, id, uti, f->data, 0);
            if (uti) CFRelease(uti);
        }
    }
}

BRIDGE(b_GetDragPasteboard)
{
    DRAG_ARG(d);
    if (!d->pasteboard && PasteboardCreate(kPasteboardUniqueName, &d->pasteboard) != noErr) d->pasteboard = NULL;
    sync_pasteboard(d);
    if (A(c, 1)) gw32(A(c, 1), d->pasteboard ? s32_cf_to_guest(CFRetain(d->pasteboard)) : 0);
    R32(c, d->pasteboard ? noErr : (uint32_t)paramErr);
}

BRIDGE(b_AddDragItemFlavor)
{
    DRAG_ARG(d);
    uint32_t ref = A(c, 1), type = A(c, 2), data = A(c, 3), size = A(c, 4), flags = A(c, 5);
    struct ditem *item = find_item(d, ref);
    if (find_flavor(item, type)) {
        R32(c, (uint32_t)duplicatePasteboardFlavorErr);
        return;
    }
    struct dflavor *f = flavor_new(item_for(d, ref), type, data ? flags : flags | flavorDataPromised);
    f->promise = data == 0;
    if (data && size) CFDataAppendBytes(f->data, g2h(data), (CFIndex)size);
    CFStringRef uti = d->borrowed && data ? type_name(type) : NULL;
    if (uti) {
        PasteboardPutItemFlavor(d->pasteboard, (PasteboardItemID)(uintptr_t)ref, uti, f->data, flags);
        CFRelease(uti);
    }
    R32(c, noErr);
}

BRIDGE(b_SetDragItemFlavorData)
{
    DRAG_ARG(d);
    struct ditem *item = find_item(d, A(c, 1));
    if (!item) {
        R32(c, (uint32_t)badDragItemErr);
        return;
    }
    struct dflavor *f = find_flavor(item, A(c, 2));
    if (!f) {
        R32(c, (uint32_t)badDragFlavorErr);
        return;
    }
    uint32_t size = A(c, 4), offset = A(c, 5);
    if ((CFIndex)(offset + size) > CFDataGetLength(f->data)) CFDataSetLength(f->data, (CFIndex)(offset + size));
    if (size && A(c, 3)) memcpy(CFDataGetMutableBytePtr(f->data) + offset, g2h(A(c, 3)), size);
    f->promise = 0;
    f->flags &= ~(uint32_t)flavorDataPromised;
    R32(c, noErr);
}

BRIDGE(b_CountDragItems)
{
    DRAG_ARG(d);
    read_board(d);
    if (A(c, 1)) gw16(A(c, 1), (uint16_t)d->nitems);
    R32(c, noErr);
}

BRIDGE(b_GetDragItemReferenceNumber)
{
    DRAG_ARG(d);
    read_board(d);
    uint16_t index = (uint16_t)A(c, 1);
    if (index < 1 || index > d->nitems) {
        R32(c, (uint32_t)badDragItemErr);
        return;
    }
    if (A(c, 2)) gw32(A(c, 2), d->items[index - 1].ref);
    R32(c, noErr);
}

BRIDGE(b_CountDragItemFlavors)
{
    DRAG_ARG(d);
    read_board(d);
    struct ditem *item = find_item(d, A(c, 1));
    if (!item) {
        R32(c, (uint32_t)badDragItemErr);
        return;
    }
    if (A(c, 2)) gw16(A(c, 2), (uint16_t)item->nflavors);
    R32(c, noErr);
}

BRIDGE(b_GetFlavorType)
{
    DRAG_ARG(d);
    read_board(d);
    struct ditem *item = find_item(d, A(c, 1));
    uint16_t index = (uint16_t)A(c, 2);
    if (!item) {
        R32(c, (uint32_t)badDragItemErr);
        return;
    }
    if (index < 1 || index > item->nflavors) {
        R32(c, (uint32_t)badDragFlavorErr);
        return;
    }
    if (A(c, 3)) gw32(A(c, 3), item->flavors[index - 1].type);
    R32(c, noErr);
}

static int32_t flavor_lookup(struct cdrag *d, uint32_t ref, uint32_t type, struct dflavor **out)
{
    read_board(d);
    struct ditem *item = find_item(d, ref);
    if (!item) return badDragItemErr;
    *out = find_flavor(item, type);
    return *out ? noErr : badDragFlavorErr;
}

BRIDGE(b_GetFlavorFlags)
{
    DRAG_ARG(d);
    struct dflavor *f = NULL;
    int32_t status = flavor_lookup(d, A(c, 1), A(c, 2), &f);
    if (status == noErr && A(c, 3)) gw32(A(c, 3), f->flags);
    R32(c, (uint32_t)status);
}

static int32_t keep_promise(struct cdrag *d, uint32_t ref, uint32_t type)
{
    struct dflavor *f = NULL;
    int32_t status = flavor_lookup(d, ref, type, &f);
    if (status == noErr && !fetch(d, ref, f)) return cantGetFlavorErr;
    if (status != noErr || !f->promise) return status;
    if (!d->send_proc) return badDragFlavorErr;
    uint32_t args[4] = {type, d->send_refcon, ref, d->ref};
    cpu_call(d->send_proc, args, 4);
    status = flavor_lookup(d, ref, type, &f);
    return status != noErr ? status : f->promise ? cantGetFlavorErr : noErr;
}

BRIDGE(b_GetFlavorDataSize)
{
    DRAG_ARG(d);
    int32_t status = keep_promise(d, A(c, 1), A(c, 2));
    struct dflavor *f = NULL;
    if (status == noErr) status = flavor_lookup(d, A(c, 1), A(c, 2), &f);
    if (status == noErr && A(c, 3)) gw32(A(c, 3), (uint32_t)CFDataGetLength(f->data));
    R32(c, (uint32_t)status);
}

BRIDGE(b_GetFlavorData)
{
    DRAG_ARG(d);
    int32_t status = keep_promise(d, A(c, 1), A(c, 2));
    struct dflavor *f = NULL;
    if (status == noErr) status = flavor_lookup(d, A(c, 1), A(c, 2), &f);
    if (status != noErr) {
        R32(c, (uint32_t)status);
        return;
    }
    uint32_t want = A(c, 4) ? gr32(A(c, 4)) : 0, offset = A(c, 5);
    uint32_t length = (uint32_t)CFDataGetLength(f->data);
    uint32_t n = offset < length ? length - offset : 0;
    if (n > want) n = want;
    if (n && A(c, 3)) memcpy(g2h(A(c, 3)), CFDataGetBytePtr(f->data) + offset, n);
    if (A(c, 4)) gw32(A(c, 4), n);
    R32(c, noErr);
}

BRIDGE(b_SetDragItemBounds)
{
    DRAG_ARG(d);
    struct ditem *item = find_item(d, A(c, 1));
    if (!item) {
        R32(c, (uint32_t)badDragItemErr);
        return;
    }
    for (int k = 0; k < 4 && A(c, 2); ++k) item->bounds[k] = (int16_t)gr16(A(c, 2) + 2 * (uint32_t)k);
    R32(c, noErr);
}

BRIDGE(b_GetDragItemBounds)
{
    DRAG_ARG(d);
    struct ditem *item = find_item(d, A(c, 1));
    if (!item) {
        R32(c, (uint32_t)badDragItemErr);
        return;
    }
    for (int k = 0; k < 4 && A(c, 2); ++k) gw16(A(c, 2) + 2 * (uint32_t)k, (uint16_t)item->bounds[k]);
    R32(c, noErr);
}

#define DRAG_PROC_SETTER(name, proc, refcon) \
    BRIDGE(name)                             \
    {                                        \
        DRAG_ARG(d);                         \
        d->proc = A(c, 1);                   \
        d->refcon = A(c, 2);                 \
        R32(c, noErr);                       \
    }

DRAG_PROC_SETTER(b_SetDragSendProc, send_proc, send_refcon)
DRAG_PROC_SETTER(b_SetDragInputProc, input_proc, input_refcon)

BRIDGE(b_SetDragDrawingProc)
{
    DRAG_ARG(d);
    R32(c, (uint32_t)unimpErr);
}

BRIDGE(b_SetDragImage)
{
    DRAG_ARG(d);
    R32(c, A(c, 1) ? noErr : (uint32_t)memFullErr);
}

BRIDGE(b_SetDragImageWithCGImage)
{
    DRAG_ARG(d);
    CGImageRef image = (CGImageRef)s32_cf_from_guest(A(c, 1));
    if (!image || CFGetTypeID(image) != CGImageGetTypeID()) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    CGImageRetain(image);
    if (d->image) CGImageRelease(d->image);
    d->image = image;
    R32(c, noErr);
}

BRIDGE(b_GetDragAttributes)
{
    DRAG_ARG(d);
    if (A(c, 1)) gw32(A(c, 1), d->attributes);
    R32(c, noErr);
}

BRIDGE(b_ChangeDragBehaviors)
{
    DRAG_ARG(d);
    d->behaviors = (d->behaviors | A(c, 1)) & ~A(c, 2);
    R32(c, noErr);
}

BRIDGE(b_GetDragModifiers)
{
    DRAG_ARG(d);
    for (int k = 0; k < 3; ++k) {
        if (A(c, 1 + (unsigned)k)) gw16(A(c, 1 + (unsigned)k), (uint16_t)d->modifiers[k]);
    }
    R32(c, noErr);
}

static void put_point(uint32_t at, const int16_t p[2])
{
    if (!at) return;
    gw16(at, (uint16_t)p[0]);
    gw16(at + 2, (uint16_t)p[1]);
}

BRIDGE(b_GetDragMouse)
{
    DRAG_ARG(d);
    put_point(A(c, 1), d->mouse);
    put_point(A(c, 2), d->pinned);
    R32(c, noErr);
}

BRIDGE(b_SetDragMouse)
{
    DRAG_ARG(d);
    d->pinned[0] = (int16_t)(A(c, 1) & 0xFFFF);
    d->pinned[1] = (int16_t)(A(c, 1) >> 16);
    R32(c, noErr);
}

BRIDGE(b_GetDragOrigin)
{
    DRAG_ARG(d);
    put_point(A(c, 1), d->origin);
    R32(c, noErr);
}

BRIDGE(b_GetDragAllowableActions)
{
    DRAG_ARG(d);
    if (A(c, 1)) gw32(A(c, 1), (d->attributes & kDragInsideSenderApplication) || !d->attributes ? d->actions_local : d->actions_remote);
    R32(c, noErr);
}

BRIDGE(b_SetDragAllowableActions)
{
    DRAG_ARG(d);
    if ((uint8_t)A(c, 2)) d->actions_local = A(c, 1);
    else d->actions_remote = A(c, 1);
    R32(c, noErr);
}

BRIDGE(b_GetDragDropAction)
{
    DRAG_ARG(d);
    if (A(c, 1)) gw32(A(c, 1), d->drop_action);
    R32(c, noErr);
}

BRIDGE(b_SetDragDropAction)
{
    DRAG_ARG(d);
    d->drop_action = A(c, 1);
    R32(c, noErr);
}

BRIDGE(b_GetDropLocation)
{
    DRAG_ARG(d);
    if (A(c, 1) && d->drop) ae_store(A(c, 1), ae_copy(d->drop));
    else if (A(c, 1)) ae_store_null(A(c, 1));
    R32(c, noErr);
}

static void set_drop(struct cdrag *d, uint32_t desc)
{
    struct ae_record *r = desc ? s32_ae_desc_record(desc) : NULL;
    if (d->drop) s32_ae_record_free(d->drop);
    d->drop = r ? ae_copy(r) : NULL;
}

BRIDGE(b_SetDropLocation)
{
    DRAG_ARG(d);
    set_drop(d, A(c, 1));
    R32(c, noErr);
}

BRIDGE(b_GetStandardDropLocation)
{
    DRAG_ARG(d);
    if (A(c, 1)) gw32(A(c, 1), d->standard_drop);
    R32(c, noErr);
}

BRIDGE(b_SetStandardDropLocation)
{
    DRAG_ARG(d);
    d->standard_drop = A(c, 1);
    set_drop(d, 0);
    if (d->standard_drop == kDragStandardDropLocationTrash) {
        uint32_t room = gcalloc(1, 96), alias = 0;
        if (DG("_FSFindFolder", (uint32_t)-32768, 'trsh', 1, room) == noErr && DG("_FSNewAlias", 0, room, room + 80) == noErr)
            alias = gr32(room + 80);
        if (alias) {
            d->drop = ae_new_data(typeAlias, g2h(gr32(alias)), s32_handle_size(alias));
            s32_handle_dispose(alias);
        }
        gfree(room);
    }
    R32(c, noErr);
}

struct drag_handler {
    uint32_t proc;
    uint32_t window;
    uint32_t refcon;
    int inside;
};

static struct drag_handler *tracking, *receiving;
static int ntracking, nreceiving;

static int32_t add_handler(struct drag_handler **list, int *n, uint32_t proc, uint32_t window, uint32_t refcon)
{
    for (int k = 0; k < *n; ++k) {
        if ((*list)[k].proc == proc && (*list)[k].window == window) return duplicateHandlerErr;
    }
    *list = realloc(*list, (size_t)(*n + 1) * sizeof(**list));
    (*list)[(*n)++] = (struct drag_handler){proc, window, refcon, 0};
    return noErr;
}

static int32_t remove_handler(struct drag_handler **list, int *n, uint32_t proc, uint32_t window)
{
    for (int k = 0; k < *n; ++k) {
        if ((*list)[k].proc == proc && (*list)[k].window == window) {
            (*list)[k] = (*list)[--*n];
            return noErr;
        }
    }
    return handlerNotFoundErr;
}

BRIDGE(b_InstallTrackingHandler) { R32(c, (uint32_t)add_handler(&tracking, &ntracking, A(c, 0), A(c, 1), A(c, 2))); }
BRIDGE(b_RemoveTrackingHandler) { R32(c, (uint32_t)remove_handler(&tracking, &ntracking, A(c, 0), A(c, 1))); }
BRIDGE(b_InstallReceiveHandler) { R32(c, (uint32_t)add_handler(&receiving, &nreceiving, A(c, 0), A(c, 1), A(c, 2))); }
BRIDGE(b_RemoveReceiveHandler) { R32(c, (uint32_t)remove_handler(&receiving, &nreceiving, A(c, 0), A(c, 1))); }

static void call_tracker(struct drag_handler *h, uint32_t message, uint32_t window, struct cdrag *d)
{
    struct cwindow *w = carbon_window(window);
    uint32_t old = qt_raw_port();
    if (w) qt_set_current_port(w->port);
    uint32_t args[4] = {message, window, h->refcon, d->ref};
    cpu_call(h->proc, args, 4);
    qt_set_current_port(old);
}

static int serves(struct drag_handler *h, uint32_t window) { return window && (!h->window || h->window == window); }

static int proc_serves(uint32_t proc, uint32_t window)
{
    for (int k = 0; k < ntracking; ++k) {
        if (tracking[k].proc == proc && serves(&tracking[k], window)) return 1;
    }
    return 0;
}

static void set_inside(uint32_t proc, int inside)
{
    for (int k = 0; k < ntracking; ++k) {
        if (tracking[k].proc == proc) tracking[k].inside = inside;
    }
}

void ctl_drag_moved(uint32_t window, double h, double v, uint32_t drag);
int32_t ctl_drag_dropped(uint32_t drag);
void ctl_drag_cancelled(uint32_t drag);

static void drag_moved(struct cdrag *d, uint32_t *current, uint32_t window)
{
    ctl_drag_moved(window, d->mouse[1], d->mouse[0], d->ref);
    if (!window) memcpy(d->pinned, d->mouse, sizeof(d->pinned));
    if (window != *current) {
        if (*current) {
            for (int pass = 0; pass < 2; ++pass) {
                for (int k = 0; k < ntracking; ++k) {
                    struct drag_handler *h = &tracking[k];
                    if ((pass == 0) != (h->window != 0) || !serves(h, *current)) continue;
                    call_tracker(h, kDragTrackingLeaveWindow, *current, d);
                    if (!proc_serves(h->proc, window)) {
                        call_tracker(h, kDragTrackingLeaveHandler, *current, d);
                        set_inside(h->proc, 0);
                    }
                }
            }
        }
        *current = window;
        memcpy(d->pinned, d->mouse, sizeof(d->pinned));
        if (window) {
            for (int pass = 0; pass < 2; ++pass) {
                for (int k = 0; k < ntracking; ++k) {
                    struct drag_handler *h = &tracking[k];
                    if ((pass == 0) != (h->window != 0) || !serves(h, window)) continue;
                    if (!h->inside) {
                        set_inside(h->proc, 1);
                        call_tracker(h, kDragTrackingEnterHandler, window, d);
                    }
                    call_tracker(h, kDragTrackingEnterWindow, window, d);
                }
            }
        }
    }
    memcpy(d->pinned, d->mouse, sizeof(d->pinned));
    if (!window) return;
    for (int pass = 0; pass < 2; ++pass) {
        for (int k = 0; k < ntracking; ++k) {
            struct drag_handler *h = &tracking[k];
            if ((pass == 0) != (h->window != 0) || !serves(h, window)) continue;
            call_tracker(h, kDragTrackingInWindow, window, d);
        }
    }
}

static int32_t call_receivers(struct cdrag *d, uint32_t window)
{
    for (int pass = 0; pass < 2; ++pass) {
        for (int k = 0; k < nreceiving; ++k) {
            struct drag_handler *h = &receiving[k];
            if ((pass == 0) != (h->window != 0) || !serves(h, window)) continue;
            struct cwindow *w = carbon_window(window);
            uint32_t old = qt_raw_port();
            if (w) qt_set_current_port(w->port);
            uint32_t args[3] = {window, h->refcon, d->ref};
            int16_t status = (int16_t)cpu_call(h->proc, args, 3);
            qt_set_current_port(old);
            if (status == noErr) return noErr;
        }
    }
    return dragNotAcceptedErr;
}

static int32_t track_drag(struct cdrag *d, uint32_t record)
{
    int16_t where[2] = {0, 0};
    uint16_t modifiers = 0;
    if (record) {
        where[0] = (int16_t)gr16(record + 10);
        where[1] = (int16_t)gr16(record + 12);
        modifiers = gr16(record + 14);
    }
    memcpy(d->origin, where, 4);
    memcpy(d->mouse, where, 4);
    memcpy(d->pinned, where, 4);
    d->modifiers[1] = (int16_t)modifiers;
    d->modifiers[0] = (int16_t)modifiers;
    uint32_t start_window = 0;
    int part = 0;
    start_window = carbon_window_at(where[1], where[0], &part);
    d->attributes = kDragInsideSenderApplication | (start_window ? kDragInsideSenderWindow : 0);
    for (int k = 0; k < ntracking; ++k) tracking[k].inside = 0;
    uint32_t current = 0;
    drag_moved(d, &current, start_window);
    struct track_event t;
    for (;;) {
        int kind = carbon_track_next(1, -1, 0, 0, &t);
        d->mouse[0] = (int16_t)lround(t.v);
        d->mouse[1] = (int16_t)lround(t.h);
        d->modifiers[0] = (int16_t)t.modifiers;
        uint32_t window = carbon_window_at(t.h, t.v, &part);
        if (window != start_window) d->attributes |= kDragHasLeftSenderWindow;
        d->attributes = (d->attributes & ~(uint32_t)kDragInsideSenderWindow) | (window && window == start_window ? kDragInsideSenderWindow : 0);
        if (kind == TRACK_UP || kind == TRACK_RELEASED) {
            d->modifiers[2] = (int16_t)(t.modifiers | btnState);
            if (window != current) drag_moved(d, &current, window);
            memcpy(d->pinned, d->mouse, sizeof(d->pinned));
            break;
        }
        drag_moved(d, &current, window);
    }
    uint32_t window = current;
    int32_t taken = ctl_drag_dropped(d->ref);
    if (taken != eventNotHandledErr) return taken == noErr ? noErr : dragNotAcceptedErr;
    int32_t received = dragNotAcceptedErr;
    if (window) {
        received = call_receivers(d, window);
        for (int pass = 0; pass < 2; ++pass) {
            for (int k = 0; k < ntracking; ++k) {
                struct drag_handler *h = &tracking[k];
                if ((pass == 0) != (h->window != 0) || !serves(h, window)) continue;
                call_tracker(h, kDragTrackingLeaveWindow, window, d);
                call_tracker(h, kDragTrackingLeaveHandler, window, d);
                h->inside = 0;
            }
        }
    }
    return received;
}

BRIDGE(b_TrackDrag)
{
    DRAG_ARG(d);
    R32(c, (uint32_t)track_drag(d, A(c, 1)));
}

BRIDGE(b_WaitMouseMoved)
{
    double h0 = (int16_t)(A(c, 0) >> 16), v0 = (int16_t)(A(c, 0) & 0xFFFF);
    struct track_event t = {.h = carbon_input_state()->h, .v = carbon_input_state()->v};
    for (;;) {
        int kind = fabs(t.h - h0) > 3 || fabs(t.v - v0) > 3 ? TRACK_DRAGGED : carbon_track_next(1, -1, 0, 0, &t);
        if (fabs(t.h - h0) > 3 || fabs(t.v - v0) > 3) {
            R32(c, 1);
            return;
        }
        if (kind == TRACK_UP || kind == TRACK_RELEASED) break;
    }
    R32(c, 0);
}

BRIDGE(b_GetDragHiliteColor)
{
    uint16_t rgb[3] = {0x3333, 0x6666, 0xCCCC};
    if (!s32_headless()) s32_host_hilite_rgb(rgb);
    for (int k = 0; k < 3 && A(c, 1); ++k) gw16(A(c, 1) + 2 * (uint32_t)k, rgb[k]);
    R32(c, noErr);
}

static void hilite_shape(struct cdrag *d, struct qrgn *out)
{
    int16_t b[4];
    wm_rgn_bounds(d->hilite, b);
    struct qrgn *outer = wm_rgn_new(), *inner = wm_rgn_new();
    wm_rgn_copy(outer, d->hilite);
    wm_rgn_copy(inner, d->hilite);
    if (d->hilite_inside) {
        int16_t r[4] = {(int16_t)(b[0] + 3), (int16_t)(b[1] + 3), (int16_t)(b[2] - 3), (int16_t)(b[3] - 3)};
        wm_rgn_sect_rect(inner, r);
    } else {
        int16_t r[4] = {(int16_t)(b[0] - 3), (int16_t)(b[1] - 3), (int16_t)(b[2] + 3), (int16_t)(b[3] + 3)};
        wm_rgn_rect(outer, r);
    }
    wm_rgn_copy(out, outer);
    wm_rgn_diff(out, inner);
    wm_rgn_free(outer);
    wm_rgn_free(inner);
}

static void draw_hilite(struct cdrag *d)
{
    if (!d->hilite || !d->hilite_port) return;
    struct qrgn *shape = wm_rgn_new();
    hilite_shape(d, shape);
    uint16_t rgb[3] = {0x3333, 0x6666, 0xCCCC};
    if (!s32_headless()) s32_host_hilite_rgb(rgb);
    wm_fill_rgb(d->hilite_port, shape, rgb);
    wm_rgn_free(shape);
}

uint8_t *s32_window_port_pixels(uint32_t port_ref, int32_t *row_bytes, int *width, int *height);

static void save_under(struct cdrag *d)
{
    free(d->saved);
    d->saved = NULL;
    int32_t row = 0;
    int width = 0, height = 0;
    uint8_t *pixels = s32_window_port_pixels(d->hilite_port, &row, &width, &height);
    if (!pixels) return;
    d->saved = malloc((size_t)row * (size_t)height);
    memcpy(d->saved, pixels, (size_t)row * (size_t)height);
    d->saved_box[0] = (int16_t)row;
    d->saved_box[1] = (int16_t)height;
}

static void restore_under(struct cdrag *d)
{
    int32_t row = 0;
    int width = 0, height = 0;
    uint8_t *pixels = d->saved ? s32_window_port_pixels(d->hilite_port, &row, &width, &height) : NULL;
    if (pixels && row == d->saved_box[0] && height == d->saved_box[1]) memcpy(pixels, d->saved, (size_t)row * (size_t)height);
    free(d->saved);
    d->saved = NULL;
}

BRIDGE(b_ShowDragHilite)
{
    DRAG_ARG(d);
    if (!d->hilite) d->hilite = wm_rgn_new();
    wm_rgn_read(A(c, 1), d->hilite);
    d->hilite_inside = (uint8_t)A(c, 2) != 0;
    d->hilite_port = qt_raw_port();
    save_under(d);
    draw_hilite(d);
    R32(c, noErr);
}

BRIDGE(b_HideDragHilite)
{
    DRAG_ARG(d);
    if (d->hilite) restore_under(d);
    wm_rgn_free(d->hilite);
    d->hilite = NULL;
    R32(c, noErr);
}

BRIDGE(b_UpdateDragHilite)
{
    DRAG_ARG(d);
    draw_hilite(d);
    R32(c, noErr);
}

BRIDGE(b_DragPreScroll)
{
    DRAG_ARG(d);
    if (d->hilite) restore_under(d);
    R32(c, noErr);
}

BRIDGE(b_DragPostScroll)
{
    DRAG_ARG(d);
    if (d->hilite) {
        save_under(d);
        draw_hilite(d);
    }
    R32(c, noErr);
}

BRIDGE(b_HiliteWindowFrameForDrag)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    struct window_extra *x = extra_of(w);
    x->drag_hilited = (uint8_t)A(c, 1) != 0;
    uint32_t event = carbon_event_create(kEventClassWindow, kEventWindowDragHilite, nil);
    carbon_event_set_param(event, kEventParamDirectObject, typeWindowRef, 4, &w->ref);
    uint8_t on = (uint8_t)x->drag_hilited;
    carbon_event_set_param(event, kEventParamWindowDragHiliteFlag, typeBoolean, 1, &on);
    carbon_send(event, w->target, kEventTargetDontPropagate);
    carbon_event_release(event);
    R32(c, noErr);
}

static void set_proxy_path(struct cwindow *w, const char *path)
{
    struct window_extra *x = extra_of(w);
    free(x->proxy_path);
    x->proxy_path = path ? strdup(path) : NULL;
    x->proxy_icon_only = 0;
    if (!s32_headless() && w->ns) [w->ns setRepresentedURL:path ? [NSURL fileURLWithPath:@(path)] : nil];
}

static struct window_extra *window_proxy(struct gcall *c, struct cwindow **out)
{
    *out = carbon_window(A(c, 0));
    if (!*out) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return NULL;
    }
    return extra_of(*out);
}

BRIDGE(b_SetWindowProxyFSSpec)
{
    struct cwindow *w;
    if (!window_proxy(c, &w)) return;
    char path[PATH_MAX];
    if (!A(c, 1) || s32_spec_path(A(c, 1), path, sizeof(path)) != noErr) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    set_proxy_path(w, path);
    R32(c, noErr);
}

BRIDGE(b_GetWindowProxyFSSpec)
{
    struct cwindow *w;
    struct window_extra *x = window_proxy(c, &w);
    if (!x) return;
    if (!x->proxy_path || x->proxy_icon_only) {
        R32(c, (uint32_t)errWindowDoesNotHaveProxy);
        return;
    }
    if (A(c, 1)) s32_spec_store(A(c, 1), x->proxy_path);
    R32(c, noErr);
}

BRIDGE(b_HIWindowSetProxyFSRef)
{
    struct cwindow *w;
    if (!window_proxy(c, &w)) return;
    const char *path = A(c, 1) ? s32_fsref_path(A(c, 1)) : NULL;
    if (!path) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    set_proxy_path(w, path);
    R32(c, noErr);
}

BRIDGE(b_HIWindowGetProxyFSRef)
{
    struct cwindow *w;
    struct window_extra *x = window_proxy(c, &w);
    if (!x) return;
    if (!x->proxy_path || x->proxy_icon_only) {
        R32(c, (uint32_t)errWindowDoesNotHaveProxy);
        return;
    }
    if (A(c, 1)) s32_fsref_store(A(c, 1), x->proxy_path);
    R32(c, noErr);
}

BRIDGE(b_SetWindowProxyAlias)
{
    struct cwindow *w;
    if (!window_proxy(c, &w)) return;
    uint32_t alias = A(c, 1);
    char path[PATH_MAX];
    if (!alias || !gr32(alias) ||
        !s32_alias_record_target(g2h(gr32(alias)), s32_handle_size(alias), NULL, path, sizeof(path))) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    set_proxy_path(w, path);
    R32(c, noErr);
}

BRIDGE(b_GetWindowProxyAlias)
{
    struct cwindow *w;
    struct window_extra *x = window_proxy(c, &w);
    if (!x) return;
    if (!x->proxy_path || x->proxy_icon_only) {
        R32(c, (uint32_t)errWindowDoesNotHaveProxy);
        return;
    }
    uint32_t size = 0;
    uint8_t *record = s32_alias_record(x->proxy_path, NULL, &size);
    uint32_t h = record ? s32_handle_from_bytes(record, size) : 0;
    free(record);
    if (A(c, 1)) gw32(A(c, 1), h);
    R32(c, h ? noErr : (uint32_t)memFullErr);
}

BRIDGE(b_SetWindowProxyCreatorAndType)
{
    struct cwindow *w;
    struct window_extra *x = window_proxy(c, &w);
    if (!x) return;
    if (!x->proxy_path) x->proxy_icon_only = 1;
    x->proxy_creator = A(c, 1);
    x->proxy_type = A(c, 2);
    R32(c, noErr);
}

BRIDGE(b_SetWindowProxyIcon)
{
    struct cwindow *w;
    struct window_extra *x = window_proxy(c, &w);
    if (!x) return;
    uint32_t icon = icon_ref_retain(A(c, 1)) ? A(c, 1) : 0;
    icon_ref_release(x->proxy_icon);
    x->proxy_icon = icon;
    if (!x->proxy_path) x->proxy_icon_only = 1;
    R32(c, noErr);
}

BRIDGE(b_GetWindowProxyIcon)
{
    struct cwindow *w;
    struct window_extra *x = window_proxy(c, &w);
    if (!x) return;
    if (!x->proxy_icon && !x->proxy_path && !x->proxy_icon_only) {
        R32(c, (uint32_t)errWindowDoesNotHaveProxy);
        return;
    }
    uint32_t icon = x->proxy_icon;
    if (icon) icon_ref_retain(icon);
    else if (x->proxy_path && !x->proxy_icon_only) icon = icon_ref_for_path(x->proxy_path);
    else if (x->proxy_icon_only && (x->proxy_creator || x->proxy_type)) icon = icon_ref_for_type(x->proxy_creator, x->proxy_type);
    if (A(c, 1)) gw32(A(c, 1), icon);
    else icon_ref_release(icon);
    R32(c, noErr);
}

BRIDGE(b_RemoveWindowProxy)
{
    struct cwindow *w;
    struct window_extra *x = window_proxy(c, &w);
    if (!x) return;
    set_proxy_path(w, NULL);
    x->proxy_icon_only = 0;
    icon_ref_release(x->proxy_icon);
    x->proxy_icon = 0;
    R32(c, noErr);
}

BRIDGE(b_SetWindowModified)
{
    struct cwindow *w;
    struct window_extra *x = window_proxy(c, &w);
    if (!x) return;
    x->modified = (uint8_t)A(c, 1) != 0;
    if (!s32_headless() && w->ns) [w->ns setDocumentEdited:x->modified];
    uint32_t event = carbon_event_create(kEventClassWindow, kEventWindowModified, nil);
    carbon_event_set_param(event, kEventParamDirectObject, typeWindowRef, 4, &w->ref);
    uint8_t flag = (uint8_t)x->modified;
    carbon_event_set_param(event, kEventParamWindowModifiedFlag, typeBoolean, 1, &flag);
    carbon_send(event, w->target, kEventTargetDontPropagate);
    carbon_event_release(event);
    R32(c, noErr);
}

BRIDGE(b_IsWindowModified)
{
    struct cwindow *w = carbon_window(A(c, 0));
    R32(c, w && extra_of(w)->modified);
}

static int32_t proxy_drag(struct cwindow *w, uint32_t *out)
{
    struct window_extra *x = extra_of(w);
    if (!x->proxy_path || x->proxy_icon_only) return errWindowDoesNotHaveProxy;
    if (x->modified) return errUserWantsToDragWindow;
    uint32_t ref = new_drag(NULL);
    struct cdrag *d = drag_for(ref, 0);
    d->file = strdup(x->proxy_path);
    uint8_t hfs[80] = {0};
    uint32_t spec = gcalloc(1, 70);
    s32_spec_store(spec, x->proxy_path);
    memcpy(hfs + 10, g2h(spec), 70);
    gfree(spec);
    uint32_t data = gmemdup(hfs, sizeof(hfs));
    d->items = calloc(1, sizeof(*d->items));
    d->nitems = 1;
    d->items[0].ref = 1;
    d->items[0].flavors = calloc(1, sizeof(*d->items[0].flavors));
    d->items[0].nflavors = 1;
    d->items[0].flavors[0].type = flavorTypeHFS;
    d->items[0].flavors[0].data = CFDataCreateMutable(NULL, 0);
    CFDataAppendBytes(d->items[0].flavors[0].data, g2h(data), sizeof(hfs));
    gfree(data);
    *out = ref;
    return noErr;
}

BRIDGE(b_BeginWindowProxyDrag)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    uint32_t ref = 0;
    int32_t status = proxy_drag(w, &ref);
    if (A(c, 1)) gw32(A(c, 1), ref);
    if (A(c, 2)) {
        struct qrgn *empty = wm_rgn_new();
        wm_rgn_write(A(c, 2), empty);
        wm_rgn_free(empty);
    }
    R32(c, (uint32_t)status);
}

BRIDGE(b_EndWindowProxyDrag)
{
    struct cdrag *d = drag_for(A(c, 1), 0);
    if (!d) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    drop_drag_data(d);
    d->disposed = 1;
    R32(c, noErr);
}

static uint32_t point_record(uint32_t point)
{
    uint32_t record = gcalloc(1, 16);
    gw16(record, mouseDown);
    gw16(record + 10, (uint16_t)(point & 0xFFFF));
    gw16(record + 12, (uint16_t)(point >> 16));
    gw16(record + 14, (uint16_t)carbon_input_state()->modifiers);
    return record;
}

BRIDGE(b_TrackWindowProxyFromExistingDrag)
{
    struct cdrag *d = drag_for(A(c, 2), 0);
    if (!carbon_window(A(c, 0)) || !d) {
        R32(c, d ? (uint32_t)errInvalidWindowRef : (uint32_t)badDragRefErr);
        return;
    }
    uint32_t record = point_record(A(c, 1));
    int32_t status = track_drag(d, record);
    gfree(record);
    R32(c, (uint32_t)status);
}

static int32_t track_proxy(struct cwindow *w, uint32_t point)
{
    uint32_t ref = 0;
    int32_t status = proxy_drag(w, &ref);
    if (status != noErr) return status;
    struct cdrag *d = drag_for(ref, 0);
    uint32_t record = point_record(point);
    status = track_drag(d, record);
    gfree(record);
    drop_drag_data(d);
    d->disposed = 1;
    return status;
}

BRIDGE(b_TrackWindowProxyDrag)
{
    struct cwindow *w = carbon_window(A(c, 0));
    R32(c, w ? (uint32_t)track_proxy(w, A(c, 1)) : (uint32_t)errInvalidWindowRef);
}

BRIDGE(b_HIWindowTrackProxyDrag)
{
    struct cwindow *w = carbon_window(A(c, 0));
    double h = 0, v = 0;
    if (!carbon_event_get_point(A(c, 1), kEventParamMouseLocation, &h, &v)) {
        R32(c, (uint32_t)eventParameterNotFoundErr);
        return;
    }
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    uint32_t point = (uint32_t)(uint16_t)(int16_t)lround(h) << 16 | (uint16_t)(int16_t)lround(v);
    struct cdrag *d = drag_for(A(c, 2), 0);
    if (d) {
        uint32_t record = point_record(point);
        int32_t status = track_drag(d, record);
        gfree(record);
        R32(c, (uint32_t)status);
        return;
    }
    R32(c, (uint32_t)track_proxy(w, point));
}

static int path_select_click(struct cwindow *w, double h, double v, uint32_t modifiers, int down)
{
    struct window_extra *x = w->extra;
    if (!down || !(modifiers & cmdKey) || !x || !x->proxy_path || x->proxy_icon_only) return 0;
    int16_t r[4];
    if (carbon_window_region_rect(w, kWindowTitleTextRgn, r) != noErr) return 0;
    return v >= r[0] && v < r[2] && h >= r[1] && h < r[3];
}

BRIDGE(b_IsWindowPathSelectClick)
{
    struct cwindow *w = carbon_window(A(c, 0));
    uint32_t e = A(c, 1);
    if (!w || !e) {
        R32(c, 0);
        return;
    }
    R32(c, (uint32_t)path_select_click(w, (int16_t)gr16(e + 12), (int16_t)gr16(e + 10), gr16(e + 14), gr16(e) == mouseDown));
}

BRIDGE(b_IsWindowPathSelectEvent)
{
    struct cwindow *w = carbon_window(A(c, 0));
    double h = 0, v = 0;
    uint32_t modifiers = 0;
    if (!w || carbon_event_class(A(c, 1)) != kEventClassMouse || !carbon_event_get_point(A(c, 1), kEventParamMouseLocation, &h, &v)) {
        R32(c, 0);
        return;
    }
    carbon_event_get_param(A(c, 1), kEventParamKeyModifiers, typeUInt32, 4, &modifiers);
    R32(c, (uint32_t)path_select_click(w, h, v, modifiers, carbon_event_kind(A(c, 1)) == kEventMouseDown));
}

BRIDGE(b_WindowPathSelect)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    struct window_extra *x = w->extra;
    if (!x || !x->proxy_path) {
        R32(c, (uint32_t)errWindowRegionCodeInvalid);
        return;
    }
    if (A(c, 2)) gw32(A(c, 2), 0);
    if (s32_headless() || A(c, 1)) {
        R32(c, (uint32_t)userCanceledErr);
        return;
    }
    NSMenu *menu = [[[NSMenu alloc] initWithTitle:@""] autorelease];
    NSMutableArray *paths = [NSMutableArray array];
    for (NSString *p = @(x->proxy_path); [p length]; p = [p stringByDeletingLastPathComponent]) {
        [paths addObject:p];
        [menu addItemWithTitle:[[NSFileManager defaultManager] displayNameAtPath:p] action:NULL keyEquivalent:@""];
        if ([p isEqualToString:@"/"]) break;
    }
    BOOL chosen = [menu popUpMenuPositioningItem:nil atLocation:[NSEvent mouseLocation] inView:nil];
    NSMenuItem *item = [menu highlightedItem];
    NSInteger index = item ? [menu indexOfItem:item] : -1;
    if (!chosen || index < 0) {
        R32(c, (uint32_t)userCanceledErr);
        return;
    }
    [[NSWorkspace sharedWorkspace] activateFileViewerSelectingURLs:@[[NSURL fileURLWithPath:[paths objectAtIndex:(NSUInteger)index]]]];
    if (A(c, 2)) gw32(A(c, 2), (uint32_t)(index + 1));
    R32(c, noErr);
}

static CGImageRef dock_image;
static uint32_t app_dock_menu;
static CGContextRef dock_context;
static uint32_t dock_port;

static void show_dock_image(void)
{
    if (s32_headless()) return;
    if (!dock_image) {
        [NSApp setApplicationIconImage:nil];
        return;
    }
    NSImage *image = [[NSImage alloc] initWithCGImage:dock_image size:NSZeroSize];
    [NSApp setApplicationIconImage:image];
    [image release];
}

static CGContextRef dock_bitmap(size_t width, size_t height)
{
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGContextRef cg = CGBitmapContextCreate(NULL, width, height, 8, 0, space, kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Host);
    CGColorSpaceRelease(space);
    if (cg && dock_image) CGContextDrawImage(cg, CGRectMake(0, 0, width, height), dock_image);
    return cg;
}

BRIDGE(b_BeginCGContextForApplicationDockTile)
{
    if (!dock_context) dock_context = dock_bitmap(128, 128);
    R32(c, dock_context ? s32_cf_to_guest(CGContextRetain(dock_context)) : 0);
}

static void adopt_context(CGContextRef cg)
{
    CGImageRef image = CGBitmapContextCreateImage(cg);
    if (image) {
        if (dock_image) CGImageRelease(dock_image);
        dock_image = image;
        show_dock_image();
    }
}

BRIDGE(b_EndCGContextForApplicationDockTile)
{
    CGContextRef cg = (CGContextRef)s32_cf_from_guest(A(c, 0));
    if (cg && CFGetTypeID(cg) == CGContextGetTypeID()) {
        adopt_context(cg);
        CGContextRelease(cg);
        if (cg == dock_context) {
            CGContextRelease(dock_context);
            dock_context = NULL;
        }
    }
}

BRIDGE(b_HIApplicationCreateDockTileContext)
{
    size_t width = 128, height = 128;
    if (!s32_headless()) {
        NSSize size = [[NSApp dockTile] size];
        if (size.width > 0 && size.height > 0) {
            width = (size_t)size.width;
            height = (size_t)size.height;
        }
    }
    CGContextRef cg = dock_bitmap(width, height);
    if (A(c, 0)) {
        float s[2] = {(float)width, (float)height};
        memcpy(AP(c, 0), s, 8);
    }
    R32(c, cg ? s32_cf_to_guest(cg) : 0);
}

BRIDGE(b_BeginQDContextForApplicationDockTile)
{
    if (!dock_port) {
        uint32_t make = bridge_lookup("_NewGWorld");
        uint32_t rect = gcalloc(1, 8), out = gcalloc(1, 4);
        gw16(rect + 4, 128);
        gw16(rect + 6, 128);
        uint32_t args[6] = {out, 32, rect, 0, 0, 0};
        if (make && (int16_t)cpu_call(make, args, 6) == noErr) dock_port = gr32(out);
        gfree(rect);
        gfree(out);
    }
    R32(c, dock_port);
}

int qt_port_pixels(uint32_t port, void *out);

BRIDGE(b_EndQDContextForApplicationDockTile)
{
    if (!A(c, 0) || A(c, 0) != dock_port) return;
    uint32_t lock = bridge_lookup("_GetGWorldPixMap");
    uint32_t pm = lock ? (uint32_t)cpu_call(lock, &dock_port, 1) : 0;
    uint32_t image_ref = 0;
    uint32_t make = bridge_lookup("_CreateCGImageFromPixMaps");
    if (pm && make) {
        uint32_t out = gcalloc(1, 4);
        uint32_t args[3] = {pm, 0, out};
        if ((int32_t)cpu_call(make, args, 3) == noErr) image_ref = gr32(out);
        gfree(out);
    }
    CGImageRef image = image_ref ? (CGImageRef)s32_cf_from_guest(image_ref) : NULL;
    if (image) {
        if (dock_image) CGImageRelease(dock_image);
        dock_image = CGImageRetain(image);
        show_dock_image();
    }
    uint32_t release = image_ref ? bridge_lookup("_CFRelease") : 0;
    if (release) cpu_call(release, &image_ref, 1);
    uint32_t dispose = bridge_lookup("_DisposeGWorld");
    if (dispose) cpu_call(dispose, &dock_port, 1);
    dock_port = 0;
}

BRIDGE(b_SetApplicationDockTileImage)
{
    CGImageRef image = (CGImageRef)s32_cf_from_guest(A(c, 0));
    if (!image || CFGetTypeID(image) != CGImageGetTypeID()) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (dock_image) CGImageRelease(dock_image);
    dock_image = s32_image_now(image, 0, SIZE_MAX);
    show_dock_image();
    R32(c, noErr);
}

BRIDGE(b_OverlayApplicationDockTileImage)
{
    CGImageRef image = (CGImageRef)s32_cf_from_guest(A(c, 0));
    if (!image || CFGetTypeID(image) != CGImageGetTypeID()) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    CGContextRef cg = dock_bitmap(128, 128);
    if (cg) {
        s32_draw_image(cg, CGRectMake(0, 0, 128, 128), image);
        adopt_context(cg);
        CGContextRelease(cg);
    }
    R32(c, noErr);
}

BRIDGE(b_RestoreApplicationDockTileImage)
{
    if (dock_image) CGImageRelease(dock_image);
    dock_image = NULL;
    show_dock_image();
    R32(c, noErr);
}

BRIDGE(b_GetApplicationDockTileMenu) { R32(c, app_dock_menu); }

uint32_t carbon_application_dock_menu(void) { return app_dock_menu; }

BRIDGE(b_SetApplicationDockTileMenu)
{
    retain_ref(A(c, 0));
    release_ref(app_dock_menu);
    app_dock_menu = A(c, 0);
    R32(c, noErr);
}

BRIDGE(b_GetWindowDockTileMenu)
{
    struct cwindow *w = carbon_window(A(c, 0));
    R32(c, w && w->extra ? ((struct window_extra *)w->extra)->dock_menu : 0);
}

BRIDGE(b_SetWindowDockTileMenu)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    struct window_extra *x = extra_of(w);
    retain_ref(A(c, 1));
    release_ref(x->dock_menu);
    x->dock_menu = A(c, 1);
    R32(c, noErr);
}

BRIDGE(b_HIWindowCreateCollapsedDockTileContext)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    if (!w->collapsed) {
        R32(c, (uint32_t)windowWrongStateErr);
        return;
    }
    CGContextRef cg = dock_bitmap(128, 128);
    if (A(c, 1)) gw32(A(c, 1), cg ? s32_cf_to_guest(cg) : 0);
    if (A(c, 2)) {
        float s[2] = {128, 128};
        memcpy(AP(c, 2), s, 8);
    }
    R32(c, cg ? noErr : (uint32_t)memFullErr);
}

BRIDGE(b_HIWindowReleaseCollapsedDockTileContext)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    CGContextRef cg = (CGContextRef)s32_cf_from_guest(A(c, 1));
    if (!cg) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (!w->collapsed) {
        R32(c, (uint32_t)windowWrongStateErr);
        return;
    }
    if (cg && CFGetTypeID(cg) == CGContextGetTypeID()) {
        if (!s32_headless() && w->ns) {
            CGImageRef image = CGBitmapContextCreateImage(cg);
            if (image) {
                NSImage *picture = [[NSImage alloc] initWithCGImage:image size:NSZeroSize];
                NSImageView *view = [[NSImageView alloc] initWithFrame:NSMakeRect(0, 0, 128, 128)];
                [view setImage:picture];
                [[w->ns dockTile] setContentView:view];
                [[w->ns dockTile] display];
                [view release];
                [picture release];
                CGImageRelease(image);
            }
        }
        CGContextRelease(cg);
    }
    R32(c, noErr);
}

BRIDGE(b_UpdateCollapsedWindowDockTile)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    if (w->collapsed && !s32_headless() && w->ns) [[w->ns dockTile] display];
    R32(c, noErr);
}

enum { DOCK_TILE_SIZE = 128 };

static void show_dock_tile(struct cwindow *w)
{
    uint32_t out = gcalloc(1, 4);
    DG("_CreateCGImageFromPixMaps", DG("_GetGWorldPixMap", w->tile_port), 0, out);
    uint32_t ref = gr32(out);
    CGImageRef image = (CGImageRef)s32_cf_from_guest(ref);
    gfree(out);
    if (!image) return;
    NSSize size = NSMakeSize(DOCK_TILE_SIZE, DOCK_TILE_SIZE);
    NSImageView *view = [[NSImageView alloc] initWithFrame:NSMakeRect(0, 0, size.width, size.height)];
    NSImage *picture = [[NSImage alloc] initWithCGImage:image size:size];
    [view setImage:picture];
    [picture release];
    DG("_CGImageRelease", ref);
    [[w->ns dockTile] setContentView:view];
    [view release];
    [[w->ns dockTile] display];
}

BRIDGE(b_CreateQDContextForCollapsedWindowDockTile)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w || !w->collapsed) {
        R32(c, (uint32_t)(w ? windowWrongStateErr : errInvalidWindowRef));
        return;
    }
    if (!w->tile_port) w->tile_port = carbon_offscreen_port(DOCK_TILE_SIZE, DOCK_TILE_SIZE);
    if (A(c, 1)) gw32(A(c, 1), w->tile_port);
    R32(c, w->tile_port ? noErr : (uint32_t)memFullErr);
}

BRIDGE(b_ReleaseQDContextForCollapsedWindowDockTile)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w || !w->tile_port) {
        R32(c, (uint32_t)(w ? windowWrongStateErr : errInvalidWindowRef));
        return;
    }
    if (!s32_headless() && w->collapsed) show_dock_tile(w);
    DG("_DisposeGWorld", w->tile_port);
    w->tile_port = 0;
    R32(c, noErr);
}

static int read_pixmap(uint32_t handle, uint8_t **base, int32_t *row, int16_t bounds[4], int *depth, uint32_t *format)
{
    uint32_t pm = handle ? gr32(handle) : 0;
    if (!pm) return 0;
    uint32_t addr = gr32(pm);
    *row = gr16(pm + 4) & 0x3FFF;
    for (int k = 0; k < 4; ++k) bounds[k] = (int16_t)gr16(pm + 6 + 2 * (uint32_t)k);
    *depth = (int16_t)gr16(pm + 32);
    *format = gr32(pm + 38);
    *base = addr ? g2h(addr) : NULL;
    return *base != NULL;
}

BRIDGE(b_CreateCGImageFromPixMaps)
{
    if (A(c, 2)) gw32(A(c, 2), 0);
    uint8_t *base, *mask_base = NULL;
    int32_t row, mask_row = 0;
    int16_t b[4], mb[4];
    int depth, mask_depth = 0;
    uint32_t format, mask_format;
    if (!read_pixmap(A(c, 0), &base, &row, b, &depth, &format) || (depth != 32 && depth != 16)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (A(c, 1) && (!read_pixmap(A(c, 1), &mask_base, &mask_row, mb, &mask_depth, &mask_format) ||
                    (mask_depth != 1 && mask_depth != 8 && mask_depth != 32) || mb[2] - mb[0] != b[2] - b[0] || mb[3] - mb[1] != b[3] - b[1])) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    int width = b[3] - b[1], height = b[2] - b[0];
    uint8_t *out = calloc((size_t)width * (size_t)height, 4);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            uint8_t r, g, bl, a = 255;
            if (depth == 32) {
                const uint8_t *p = base + (size_t)y * (size_t)row + (size_t)x * 4;
                if (format == 'BGRA') {
                    bl = p[0];
                    g = p[1];
                    r = p[2];
                } else if (format == 'RGBA') {
                    r = p[0];
                    g = p[1];
                    bl = p[2];
                } else if (format == 'ABGR') {
                    bl = p[1];
                    g = p[2];
                    r = p[3];
                } else {
                    r = p[1];
                    g = p[2];
                    bl = p[3];
                }
            } else {
                const uint8_t *p = base + (size_t)y * (size_t)row + (size_t)x * 2;
                uint16_t v = format == 'L555' ? (uint16_t)(p[0] | p[1] << 8) : (uint16_t)(p[0] << 8 | p[1]);
                r = (uint8_t)(((v >> 10) & 31) * 255 / 31);
                g = (uint8_t)(((v >> 5) & 31) * 255 / 31);
                bl = (uint8_t)((v & 31) * 255 / 31);
            }
            if (mask_base) {
                if (mask_depth == 8) a = mask_base[(size_t)y * (size_t)mask_row + (size_t)x];
                else if (mask_depth == 32) a = mask_base[(size_t)y * (size_t)mask_row + (size_t)x * 4 + 1];
                else a = (mask_base[(size_t)y * (size_t)mask_row + (size_t)(x >> 3)] >> (7 - (x & 7)) & 1) ? 255 : 0;
            }
            uint8_t *q = out + ((size_t)y * (size_t)width + (size_t)x) * 4;
            q[0] = (uint8_t)(bl * a / 255);
            q[1] = (uint8_t)(g * a / 255);
            q[2] = (uint8_t)(r * a / 255);
            q[3] = a;
        }
    }
    CFDataRef data = CFDataCreateWithBytesNoCopy(NULL, out, (CFIndex)width * height * 4, kCFAllocatorMalloc);
    CGDataProviderRef provider = CGDataProviderCreateWithCFData(data);
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGImageRef image = CGImageCreate((size_t)width, (size_t)height, 8, 32, (size_t)width * 4, space,
                                     kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little, provider, NULL, false,
                                     kCGRenderingIntentDefault);
    CGColorSpaceRelease(space);
    CGDataProviderRelease(provider);
    CFRelease(data);
    if (A(c, 2)) gw32(A(c, 2), image ? s32_cf_to_guest(image) : 0);
    R32(c, image ? noErr : (uint32_t)memFullErr);
}

BRIDGE(b_HIAboutBox)
{
    CFTypeRef options = s32_cf_from_guest(A(c, 0));
    CFBundleRef bundle = CFBundleGetMainBundle();
    CFTypeRef name = NULL, version = NULL, copyright = NULL;
    if (options && CFGetTypeID(options) == CFDictionaryGetTypeID()) {
        name = CFDictionaryGetValue(options, kHIAboutBoxNameKey);
        version = CFDictionaryGetValue(options, kHIAboutBoxVersionKey);
        copyright = CFDictionaryGetValue(options, kHIAboutBoxCopyrightKey);
    }
    if (!name && bundle) name = CFBundleGetValueForInfoDictionaryKey(bundle, CFSTR("CFBundleName"));
    if (!version && bundle) version = CFBundleGetValueForInfoDictionaryKey(bundle, CFSTR("CFBundleVersion"));
    if (!copyright && bundle) copyright = CFBundleGetValueForInfoDictionaryKey(bundle, CFSTR("CFBundleGetInfoString"));
    if (s32_headless()) {
        char n[256] = "", v[256] = "", k[512] = "";
        if (name && CFGetTypeID(name) == CFStringGetTypeID()) CFStringGetCString(name, n, sizeof(n), kCFStringEncodingUTF8);
        if (version && CFGetTypeID(version) == CFStringGetTypeID()) CFStringGetCString(version, v, sizeof(v), kCFStringEncodingUTF8);
        if (copyright && CFGetTypeID(copyright) == CFStringGetTypeID())
            CFStringGetCString(copyright, k, sizeof(k), kCFStringEncodingUTF8);
        char detail[800];
        snprintf(detail, sizeof(detail), "%s %s", v, k);
        s32_record_alert(n, detail);
        R32(c, noErr);
        return;
    }
    NSMutableDictionary *panel = [NSMutableDictionary dictionary];
    if (name) [panel setObject:(id)name forKey:@"ApplicationName"];
    if (version) [panel setObject:(id)version forKey:@"Version"];
    if (copyright) [panel setObject:(id)copyright forKey:@"Copyright"];
    [NSApp orderFrontStandardAboutPanelWithOptions:panel];
    R32(c, noErr);
}

BRIDGE(b_ZoomRects) { R32(c, noErr); }

void carbon_drag_toolbar_release_window(struct cwindow *w)
{
    struct window_extra *x = w->extra;
    if (!x) return;
    if (x->toolbar) hiobject_release(x->toolbar);
    x->toolbar = NULL;
    release_ref(x->toolbar_view);
    icon_ref_release(x->proxy_icon);
    release_ref(x->dock_menu);
    x->toolbar_view = x->proxy_icon = x->dock_menu = 0;
    free(x->proxy_path);
    x->proxy_path = NULL;
}

ON_MAIN(b_SetWindowModified)

static const struct bridge_def defs[] = {
    BFN("_HIToolbarCreate", b_HIToolbarCreate),
    BFN("_HIToolbarCopyIdentifier", b_HIToolbarCopyIdentifier),
    BFN("_HIToolbarGetAttributes", b_HIToolbarGetAttributes),
    BFN("_HIToolbarChangeAttributes", b_HIToolbarChangeAttributes),
    BFN("_HIToolbarGetDelegate", b_HIToolbarGetDelegate),
    BFN("_HIToolbarSetDelegate", b_HIToolbarSetDelegate),
    BFN("_HIToolbarGetDisplayMode", b_HIToolbarGetDisplayMode),
    BFN("_HIToolbarSetDisplayMode", b_HIToolbarSetDisplayMode),
    BFN("_HIToolbarGetDisplaySize", b_HIToolbarGetDisplaySize),
    BFN("_HIToolbarSetDisplaySize", b_HIToolbarSetDisplaySize),
    BFN("_HIToolbarCopyItems", b_HIToolbarCopyItems),
    BFN("_HIToolbarAppendItem", b_HIToolbarAppendItem),
    BFN("_HIToolbarInsertItemAtIndex", b_HIToolbarInsertItemAtIndex),
    BFN("_HIToolbarRemoveItemAtIndex", b_HIToolbarRemoveItemAtIndex),
    BFN("_HIToolbarSetItemsWithIdentifiers", b_HIToolbarSetItemsWithIdentifiers),
    BFN("_HIToolbarCreateItemWithIdentifier", b_HIToolbarCreateItemWithIdentifier),
    BFN("_HIToolbarGetSelectedItemInWindow", b_HIToolbarGetSelectedItemInWindow),
    BFN("_HIToolbarItemCreate", b_HIToolbarItemCreate),
    BFN("_HIToolbarItemCopyIdentifier", b_HIToolbarItemCopyIdentifier),
    BFN("_HIToolbarItemGetToolbar", b_HIToolbarItemGetToolbar),
    BFN("_HIToolbarItemGetAttributes", b_HIToolbarItemGetAttributes),
    BFN("_HIToolbarItemChangeAttributes", b_HIToolbarItemChangeAttributes),
    BFN("_HIToolbarItemGetAttributesInWindow", b_HIToolbarItemGetAttributesInWindow),
    BFN("_HIToolbarItemChangeAttributesInWindow", b_HIToolbarItemChangeAttributesInWindow),
    BFN("_HIToolbarItemCopyLabel", b_HIToolbarItemCopyLabel),
    BFN("_HIToolbarItemSetLabel", b_HIToolbarItemSetLabel),
    BFN("_HIToolbarItemCopyHelpText", b_HIToolbarItemCopyHelpText),
    BFN("_HIToolbarItemSetHelpText", b_HIToolbarItemSetHelpText),
    BFN("_HIToolbarItemGetCommandID", b_HIToolbarItemGetCommandID),
    BFN("_HIToolbarItemSetCommandID", b_HIToolbarItemSetCommandID),
    BFN("_HIToolbarItemCopyIconRef", b_HIToolbarItemCopyIconRef),
    BFN("_HIToolbarItemSetIconRef", b_HIToolbarItemSetIconRef),
    BFN("_HIToolbarItemCopyImage", b_HIToolbarItemCopyImage),
    BFN("_HIToolbarItemSetImage", b_HIToolbarItemSetImage),
    BFN("_HIToolbarItemCopyMenu", b_HIToolbarItemCopyMenu),
    BFN("_HIToolbarItemSetMenu", b_HIToolbarItemSetMenu),
    BFN("_HIToolbarItemIsEnabled", b_HIToolbarItemIsEnabled),
    BFN("_HIToolbarItemSetEnabled", b_HIToolbarItemSetEnabled),
    BFN("_HIToolbarItemConfigDataChanged", b_HIToolbarItemConfigDataChanged),
    BFN("_SetWindowToolbar", b_SetWindowToolbar),
    BFN("_GetWindowToolbar", b_GetWindowToolbar),
    BFN("_ShowHideWindowToolbar", b_ShowHideWindowToolbar),
    BFN("_IsWindowToolbarVisible", b_IsWindowToolbarVisible),
    BFN("_HIWindowSetToolbarView", b_HIWindowSetToolbarView),
    BFN("_NewDrag", b_NewDrag),
    BFN("_NewDragWithPasteboard", b_NewDragWithPasteboard),
    BFN("_DisposeDrag", b_DisposeDrag),
    BFN("_GetDragPasteboard", b_GetDragPasteboard),
    BFN("_AddDragItemFlavor", b_AddDragItemFlavor),
    BFN("_SetDragItemFlavorData", b_SetDragItemFlavorData),
    BFN("_CountDragItems", b_CountDragItems),
    BFN("_GetDragItemReferenceNumber", b_GetDragItemReferenceNumber),
    BFN("_CountDragItemFlavors", b_CountDragItemFlavors),
    BFN("_GetFlavorType", b_GetFlavorType),
    BFN("_GetFlavorFlags", b_GetFlavorFlags),
    BFN("_GetFlavorDataSize", b_GetFlavorDataSize),
    BFN("_GetFlavorData", b_GetFlavorData),
    BFN("_SetDragItemBounds", b_SetDragItemBounds),
    BFN("_GetDragItemBounds", b_GetDragItemBounds),
    BFN("_SetDragSendProc", b_SetDragSendProc),
    BFN("_SetDragInputProc", b_SetDragInputProc),
    BFN("_SetDragDrawingProc", b_SetDragDrawingProc),
    BFN("_SetDragImage", b_SetDragImage),
    BFN("_SetDragImageWithCGImage", b_SetDragImageWithCGImage),
    BFN("_GetDragAttributes", b_GetDragAttributes),
    BFN("_ChangeDragBehaviors", b_ChangeDragBehaviors),
    BFN("_GetDragModifiers", b_GetDragModifiers),
    BFN("_GetDragMouse", b_GetDragMouse),
    BFN("_SetDragMouse", b_SetDragMouse),
    BFN("_GetDragOrigin", b_GetDragOrigin),
    BFN("_GetDragAllowableActions", b_GetDragAllowableActions),
    BFN("_SetDragAllowableActions", b_SetDragAllowableActions),
    BFN("_GetDragDropAction", b_GetDragDropAction),
    BFN("_SetDragDropAction", b_SetDragDropAction),
    BFN("_GetDropLocation", b_GetDropLocation),
    BFN("_SetDropLocation", b_SetDropLocation),
    BFN("_GetStandardDropLocation", b_GetStandardDropLocation),
    BFN("_SetStandardDropLocation", b_SetStandardDropLocation),
    BFN("_InstallTrackingHandler", b_InstallTrackingHandler),
    BFN("_RemoveTrackingHandler", b_RemoveTrackingHandler),
    BFN("_InstallReceiveHandler", b_InstallReceiveHandler),
    BFN("_RemoveReceiveHandler", b_RemoveReceiveHandler),
    BFN("_TrackDrag", b_TrackDrag),
    BFN("_WaitMouseMoved", b_WaitMouseMoved),
    BFN("_ShowDragHilite", b_ShowDragHilite),
    BFN("_HideDragHilite", b_HideDragHilite),
    BFN("_UpdateDragHilite", b_UpdateDragHilite),
    BFN("_DragPreScroll", b_DragPreScroll),
    BFN("_DragPostScroll", b_DragPostScroll),
    BFN("_GetDragHiliteColor", b_GetDragHiliteColor),
    BFN("_HiliteWindowFrameForDrag", b_HiliteWindowFrameForDrag),
    BFN("_SetWindowProxyFSSpec", b_SetWindowProxyFSSpec),
    BFN("_GetWindowProxyFSSpec", b_GetWindowProxyFSSpec),
    BFN("_HIWindowSetProxyFSRef", b_HIWindowSetProxyFSRef),
    BFN("_HIWindowGetProxyFSRef", b_HIWindowGetProxyFSRef),
    BFN("_SetWindowProxyAlias", b_SetWindowProxyAlias),
    BFN("_GetWindowProxyAlias", b_GetWindowProxyAlias),
    BFN("_SetWindowProxyCreatorAndType", b_SetWindowProxyCreatorAndType),
    BFN("_SetWindowProxyIcon", b_SetWindowProxyIcon),
    BFN("_GetWindowProxyIcon", b_GetWindowProxyIcon),
    BFN("_RemoveWindowProxy", b_RemoveWindowProxy),
    BFN("_SetWindowModified", b_SetWindowModified_main),
    BFN("_IsWindowModified", b_IsWindowModified),
    BFN("_BeginWindowProxyDrag", b_BeginWindowProxyDrag),
    BFN("_EndWindowProxyDrag", b_EndWindowProxyDrag),
    BFN("_TrackWindowProxyDrag", b_TrackWindowProxyDrag),
    BFN("_TrackWindowProxyFromExistingDrag", b_TrackWindowProxyFromExistingDrag),
    BFN("_HIWindowTrackProxyDrag", b_HIWindowTrackProxyDrag),
    BFN("_IsWindowPathSelectClick", b_IsWindowPathSelectClick),
    BFN("_IsWindowPathSelectEvent", b_IsWindowPathSelectEvent),
    BFN("_WindowPathSelect", b_WindowPathSelect),
    BFN("_BeginCGContextForApplicationDockTile", b_BeginCGContextForApplicationDockTile),
    BFN("_EndCGContextForApplicationDockTile", b_EndCGContextForApplicationDockTile),
    BFN("_BeginQDContextForApplicationDockTile", b_BeginQDContextForApplicationDockTile),
    BFN("_EndQDContextForApplicationDockTile", b_EndQDContextForApplicationDockTile),
    BFN("_HIApplicationCreateDockTileContext", b_HIApplicationCreateDockTileContext),
    BFN("_SetApplicationDockTileImage", b_SetApplicationDockTileImage),
    BFN("_OverlayApplicationDockTileImage", b_OverlayApplicationDockTileImage),
    BFN("_RestoreApplicationDockTileImage", b_RestoreApplicationDockTileImage),
    BFN("_GetApplicationDockTileMenu", b_GetApplicationDockTileMenu),
    BFN("_SetApplicationDockTileMenu", b_SetApplicationDockTileMenu),
    BFN("_GetWindowDockTileMenu", b_GetWindowDockTileMenu),
    BFN("_SetWindowDockTileMenu", b_SetWindowDockTileMenu),
    BFN("_HIWindowCreateCollapsedDockTileContext", b_HIWindowCreateCollapsedDockTileContext),
    BFN("_HIWindowReleaseCollapsedDockTileContext", b_HIWindowReleaseCollapsedDockTileContext),
    BFN("_UpdateCollapsedWindowDockTile", b_UpdateCollapsedWindowDockTile),
    BFN("_CreateQDContextForCollapsedWindowDockTile", b_CreateQDContextForCollapsedWindowDockTile),
    BFN("_ReleaseQDContextForCollapsedWindowDockTile", b_ReleaseQDContextForCollapsedWindowDockTile),
    BFN("_CreateCGImageFromPixMaps", b_CreateCGImageFromPixMaps),
    BFN("_HIAboutBox", b_HIAboutBox),
    BFN("_ZoomRects", b_ZoomRects),
    BFN("_ZoomRegion", b_ZoomRects),
    BFN("_NewDragTrackingHandlerUPP", bridge_upp_new),
    BFN("_NewDragReceiveHandlerUPP", bridge_upp_new),
    BFN("_NewDragSendDataUPP", bridge_upp_new),
    BFN("_NewDragInputUPP", bridge_upp_new),
    BFN("_NewDragDrawingUPP", bridge_upp_new),
    BFN("_DisposeDragTrackingHandlerUPP", bridge_upp_dispose),
    BFN("_DisposeDragReceiveHandlerUPP", bridge_upp_dispose),
    BFN("_DisposeDragSendDataUPP", bridge_upp_dispose),
    BFN("_DisposeDragInputUPP", bridge_upp_dispose),
    BFN("_DisposeDragDrawingUPP", bridge_upp_dispose),
    BFN("_InvokeDragTrackingHandlerUPP", bridge_upp_invoke4),
    BFN("_InvokeDragReceiveHandlerUPP", bridge_upp_invoke3),
    BFN("_InvokeDragSendDataUPP", bridge_upp_invoke4),
    BFN("_InvokeDragInputUPP", bridge_upp_invoke4),
    BFN("_InvokeDragDrawingUPP", bridge_upp_invoke7),
};

void bridge_carbon_drag_toolbar_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
