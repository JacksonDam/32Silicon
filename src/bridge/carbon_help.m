#import "carbon_menus.h"
#import "carbon_controls.h"
#include "cf.h"

#include "../log.h"

CFBundleRef cf_main_bundle(void);

enum { REC_SIZE = 534, CONTENT = 14, CONTENT_SIZE = 260 };
enum { SOURCE_NONE, SOURCE_WINDOW, SOURCE_CONTROL, SOURCE_TITLE, SOURCE_ITEM, SOURCE_DISPLAY };

struct entry {
    uint32_t ref;
    struct help_content content;
    uint32_t proc;
};

static struct entry *entries;
static int nentries;
static int displayed = 1;
static int32_t tag_delay = 1500;
static int used;
static CFRunLoopTimerRef timer;
static NSPanel *panel;

static struct {
    int active;
    struct help_content content;
    int source;
    uint32_t object;
    uint32_t proc;
    uint8_t tracking[24];
    int16_t where[2];
} tag;

static uint32_t rd32(const uint8_t *p)
{
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

static int16_t rd16(const uint8_t *p)
{
    int16_t v;
    memcpy(&v, p, 2);
    return v;
}

static int known_type(uint32_t t)
{
    return t == kHMNoContent || t == kHMCFStringContent || t == kHMCFStringLocalizedContent || t == kHMPascalStrContent ||
           t == kHMStringResContent || t == kHMTEHandleContent || t == kHMTextResContent || t == kHMStrResContent;
}

static int is_cf(uint32_t t) { return t == kHMCFStringContent || t == kHMCFStringLocalizedContent; }

static int32_t content_set(struct help_content *dst, const uint8_t *rec)
{
    if (!rec) {
        menu_help_dispose(dst);
        return noErr;
    }
    struct help_content next;
    memset(&next, 0, sizeof(next));
    next.set = 1;
    memcpy(next.rec, rec, REC_SIZE);
    for (int k = 0; k < 2; ++k) {
        const uint8_t *c = rec + CONTENT + CONTENT_SIZE * k;
        if (!is_cf(rd32(c))) continue;
        CFStringRef s = (CFStringRef)s32_cf_from_guest(rd32(c + 4));
        if (s) next.strings[k] = CFRetain(s);
    }
    menu_help_dispose(dst);
    *dst = next;
    used = 1;
    return noErr;
}

static int32_t content_get(const struct help_content *src, uint8_t *out)
{
    if (!src || !src->set) return errWindowPropertyNotFound;
    memcpy(out, src->rec, REC_SIZE);
    return noErr;
}

static int displayable(const struct help_content *h)
{
    return known_type(rd32(h->rec + CONTENT)) && known_type(rd32(h->rec + CONTENT + CONTENT_SIZE));
}

static struct entry *entry_for(uint32_t ref, int make)
{
    for (int k = 0; k < nentries; ++k) {
        if (entries[k].ref == ref) return &entries[k];
    }
    if (!make) return NULL;
    entries = realloc(entries, (size_t)(nentries + 1) * sizeof(*entries));
    struct entry *e = &entries[nentries++];
    memset(e, 0, sizeof(*e));
    e->ref = ref;
    return e;
}

void carbon_help_object_destroyed(uint32_t ref)
{
    for (int k = 0; k < nentries; ++k) {
        if (entries[k].ref != ref) continue;
        menu_help_dispose(&entries[k].content);
        entries[k] = entries[--nentries];
        break;
    }
    if (tag.active && tag.object == ref) tag.source = SOURCE_NONE;
}

static NSString *string_resource(uint32_t type, int16_t id, int16_t index)
{
    uint32_t h = carbon_get_resource(type, id);
    if (!h || !gr32(h)) return nil;
    const uint8_t *p = gp(gr32(h));
    uint32_t size = s32_handle_size(h);
    if (type == 'TEXT') return [[[NSString alloc] initWithBytes:p length:size encoding:NSMacOSRomanStringEncoding] autorelease];
    if (type == 'STR ') {
        if (!size || p[0] + 1u > size) return nil;
        return [[[NSString alloc] initWithBytes:p + 1 length:p[0] encoding:NSMacOSRomanStringEncoding] autorelease];
    }
    if (size < 2) return nil;
    int16_t count = rd16(p);
    uint32_t at = 2;
    for (int k = 1; k <= count && at < size; ++k) {
        uint32_t n = p[at];
        if (at + 1 + n > size) return nil;
        if (k == index) return [[[NSString alloc] initWithBytes:p + at + 1 length:n encoding:NSMacOSRomanStringEncoding] autorelease];
        at += 1 + n;
    }
    return nil;
}

static NSString *content_text(const struct help_content *h, int index)
{
    if (!h->set) return nil;
    const uint8_t *c = h->rec + CONTENT + CONTENT_SIZE * index;
    uint32_t type = rd32(c);
    switch (type) {
    case kHMCFStringContent:
        return h->strings[index] ? (NSString *)h->strings[index] : nil;
    case kHMCFStringLocalizedContent: {
        CFBundleRef b = cf_main_bundle();
        if (!h->strings[index]) return nil;
        if (!b) return (NSString *)h->strings[index];
        return [(NSString *)CFBundleCopyLocalizedString(b, h->strings[index], h->strings[index], NULL) autorelease];
    }
    case kHMPascalStrContent:
        return [[[NSString alloc] initWithBytes:c + 5 length:c[4] encoding:NSMacOSRomanStringEncoding] autorelease];
    case kHMStringResContent:
        return string_resource('STR#', rd16(c + 4), rd16(c + 6));
    case kHMStrResContent:
        return string_resource('STR ', rd16(c + 4), 0);
    case kHMTextResContent:
        return string_resource('TEXT', rd16(c + 4), 0);
    case kHMTEHandleContent: {
        uint32_t handle = rd32(c + 4);
        if (!handle || !gr32(handle)) return nil;
        return [[[NSString alloc] initWithBytes:gp(gr32(handle)) length:s32_handle_size(handle)
                                       encoding:NSMacOSRomanStringEncoding] autorelease];
    }
    default:
        return nil;
    }
}

static NSString *tag_text(const struct help_content *h)
{
    int maximum = (carbon_input_state()->modifiers & cmdKey) && rd32(h->rec + CONTENT + CONTENT_SIZE) != kHMNoContent;
    NSString *text = content_text(h, maximum);
    return text ? text : content_text(h, 0);
}

static void hide_panel(void)
{
    if (panel) [panel orderOut:nil];
}

static void show_panel(const struct help_content *h)
{
    if (s32_headless()) return;
    NSString *text = tag_text(h);
    if (![text length]) return;
    carbon_ui_ensure_app();
    if (!panel) {
        panel = [[NSPanel alloc] initWithContentRect:NSMakeRect(0, 0, 100, 20) styleMask:NSWindowStyleMaskBorderless
                                             backing:NSBackingStoreBuffered defer:YES];
        [panel setLevel:NSStatusWindowLevel];
        [panel setBackgroundColor:[NSColor colorWithCalibratedRed:1 green:1 blue:0.8 alpha:1]];
        [panel setHidesOnDeactivate:NO];
        [panel setIgnoresMouseEvents:YES];
        NSTextField *field = [NSTextField labelWithString:@""];
        [field setFont:[NSFont toolTipsFontOfSize:0]];
        [panel setContentView:field];
    }
    NSTextField *field = (NSTextField *)[panel contentView];
    [field setStringValue:text];
    NSSize size = [field fittingSize];
    size.width += 8;
    size.height += 4;
    int16_t r[4];
    memcpy(r, h->rec + 4, 8);
    int16_t side = rd16(h->rec + 12);
    double top = r[0], left = r[1], bottom = r[2], right = r[3], x, y;
    if (side == kHMOutsideTopScriptAligned || side == kHMOutsideTopLeftAligned || side == kHMOutsideTopRightAligned ||
        side == kHMOutsideTopCenterAligned) {
        y = top - size.height;
        x = side == kHMOutsideTopRightAligned ? right - size.width : side == kHMOutsideTopCenterAligned ? (left + right - size.width) / 2 : left;
    } else if (side == kHMOutsideLeftCenterAligned || side == kHMOutsideLeftTopAligned || side == kHMOutsideLeftBottomAligned) {
        x = left - size.width;
        y = side == kHMOutsideLeftTopAligned ? top : side == kHMOutsideLeftBottomAligned ? bottom - size.height : (top + bottom - size.height) / 2;
    } else if (side == kHMOutsideRightCenterAligned || side == kHMOutsideRightTopAligned || side == kHMOutsideRightBottomAligned) {
        x = right;
        y = side == kHMOutsideRightTopAligned ? top : side == kHMOutsideRightBottomAligned ? bottom - size.height : (top + bottom - size.height) / 2;
    } else if (side >= kHMInsideRightCenterAligned) {
        x = (left + right - size.width) / 2;
        y = (top + bottom - size.height) / 2;
    } else {
        y = bottom;
        x = side == kHMOutsideBottomLeftAligned || side == kHMOutsideBottomScriptAligned ? left
          : side == kHMOutsideBottomRightAligned ? right - size.width
                                                 : (left + right - size.width) / 2;
    }
    NSPoint origin = carbon_global_to_screen(x, y + size.height);
    [panel setFrame:NSMakeRect(origin.x, origin.y, size.width, size.height) display:YES];
    [panel orderFront:nil];
}

static uint32_t guest_record(const uint8_t *rec)
{
    uint32_t g = gcalloc(1, REC_SIZE);
    if (rec) memcpy(gp(g), rec, REC_SIZE);
    return g;
}

static int32_t call_proc(int source, uint32_t proc, uint32_t object, const int16_t where[2], const uint8_t *tracking,
                         int16_t request, uint32_t provided, uint32_t rec)
{
    uint32_t point = (uint32_t)(uint16_t)where[0] | ((uint32_t)(uint16_t)where[1] << 16);
    if (source == SOURCE_WINDOW || source == SOURCE_CONTROL) {
        uint32_t args[5] = {object, point, (uint32_t)(int32_t)request, provided, rec};
        return (int32_t)(uint32_t)cpu_call(proc, args, 5);
    }
    if (source == SOURCE_TITLE) {
        uint32_t args[4] = {object, (uint32_t)(int32_t)request, provided, rec};
        return (int32_t)(uint32_t)cpu_call(proc, args, 4);
    }
    uint32_t data = gcalloc(1, 24);
    if (tracking) memcpy(gp(data), tracking, 24);
    uint32_t args[4] = {data, (uint32_t)(int32_t)request, provided, rec};
    int32_t status = (int32_t)(uint32_t)cpu_call(proc, args, 4);
    gfree(data);
    return status;
}

static void tag_hide(void)
{
    if (!tag.active) return;
    int source = tag.source;
    uint32_t proc = tag.proc, object = tag.object;
    uint8_t tracking[24];
    memcpy(tracking, tag.tracking, 24);
    int16_t where[2] = {tag.where[0], tag.where[1]};
    struct help_content content = tag.content;
    tag.active = 0;
    tag.source = SOURCE_NONE;
    memset(&tag.content, 0, sizeof(tag.content));
    hide_panel();
    if (proc && source != SOURCE_NONE && source != SOURCE_DISPLAY) {
        uint32_t provided = gcalloc(1, 2);
        uint32_t rec = guest_record(content.rec);
        call_proc(source, proc, object, where, tracking, kHMDisposeContent, provided, rec);
        gfree(rec);
        gfree(provided);
    }
    menu_help_dispose(&content);
}

static void tag_show(const struct help_content *content, int source, uint32_t object, uint32_t proc, const int16_t where[2],
                     const uint8_t *tracking)
{
    tag_hide();
    tag.active = 1;
    struct help_content copy;
    memset(&copy, 0, sizeof(copy));
    content_set(&copy, content->rec);
    tag.content = copy;
    tag.source = source;
    tag.object = object;
    tag.proc = proc;
    tag.where[0] = where[0];
    tag.where[1] = where[1];
    if (tracking) memcpy(tag.tracking, tracking, 24);
    show_panel(&tag.content);
}

static int rect_empty(const uint8_t *rec)
{
    int16_t r[4];
    memcpy(r, rec + 4, 8);
    return r[2] <= r[0] || r[3] <= r[1];
}

static int ask(int source, uint32_t proc, uint32_t object, const int16_t where[2], const uint8_t *tracking,
               struct help_content *own, struct help_content *out, int *stop)
{
    *stop = 0;
    if (proc) {
        uint32_t provided = gcalloc(1, 2);
        gw16(provided, kHMContentNotProvided);
        uint32_t rec = gcalloc(1, REC_SIZE);
        gw32(rec, kMacHelpVersion);
        gw32(rec + CONTENT, kHMNoContent);
        gw32(rec + CONTENT + CONTENT_SIZE, kHMNoContent);
        int32_t status = call_proc(source, proc, object, where, tracking, kHMSupplyContent, provided, rec);
        int16_t answer = (int16_t)gr16(provided);
        int ok = status == noErr && answer == kHMContentProvided && content_set(out, gp(rec)) == noErr && displayable(out);
        gfree(rec);
        gfree(provided);
        if (ok) return 2;
        if (answer == kHMContentNotProvidedDontPropagate) *stop = 1;
    }
    if (own && own->set) {
        content_set(out, own->rec);
        return displayable(out);
    }
    return 0;
}

static void offer(struct help_content *found, int how, int source, uint32_t object, uint32_t proc, const int16_t where[2],
                  const uint8_t *tracking, const double bounds[4])
{
    if (rect_empty(found->rec)) {
        int16_t r[4] = {(int16_t)floor(bounds[0]), (int16_t)floor(bounds[1]), (int16_t)ceil(bounds[2]), (int16_t)ceil(bounds[3])};
        memcpy(found->rec + 4, r, 8);
    }
    int16_t r[4];
    memcpy(r, found->rec + 4, 8);
    if (where[0] >= r[0] && where[0] < r[2] && where[1] >= r[1] && where[1] < r[3])
        tag_show(found, how == 2 ? source : SOURCE_DISPLAY, object, how == 2 ? proc : 0, where, tracking);
    else if (how == 2) {
        uint32_t provided = gcalloc(1, 2);
        uint32_t rec = guest_record(found->rec);
        call_proc(source, proc, object, where, tracking, kHMDisposeContent, provided, rec);
        gfree(rec);
        gfree(provided);
    }
    menu_help_dispose(found);
}

static int over_tag(double v, double h)
{
    int16_t r[4];
    memcpy(r, tag.content.rec + 4, 8);
    return tag.active && tag.source != SOURCE_NONE && v >= r[0] && v < r[2] && h >= r[1] && h < r[3];
}

static void timer_fired(void)
{
    if (!displayed) return;
    struct carbon_input *in = carbon_input_state();
    int16_t where[2] = {(int16_t)floor(in->v), (int16_t)floor(in->h)};
    struct help_content found;
    memset(&found, 0, sizeof(found));
    int stop = 0, how;
    struct session *s = menu_session();
    if (s && s->under_menu && s->under_item) {
        struct menu *m = s->under_menu;
        struct mitem *it = menu_item(m, (uint32_t)s->under_item);
        uint8_t tracking[24] = {0};
        memcpy(tracking, &m->ref, 4);
        uint16_t index = (uint16_t)s->under_item;
        memcpy(tracking + 4, &index, 2);
        memcpy(tracking + 6, &index, 2);
        if (it && (how = ask(SOURCE_ITEM, m->item_help_proc, m->ref, where, tracking, &it->help, &found, &stop))) {
            double b[4] = {in->v, in->h, in->v + 1, in->h + 1};
            offer(&found, how, SOURCE_ITEM, m->ref, m->item_help_proc, where, tracking, b);
        }
        return;
    }
    int part = 0;
    struct cwindow *w = carbon_window(carbon_window_at(in->h, in->v, &part));
    if (!w) return;
    double left = 0, top = 0;
    carbon_window_structure_origin(w, &left, &top);
    struct hiobject *root = w->root_view;
    if (root) {
        CGPoint wp = ctl_global_to_window(w, in->h, in->v);
        for (struct hiobject *v = ctl_view_for_mouse(root, wp); v && v != root; v = ctl_view(v) ? ctl_view(v)->superview : NULL) {
            struct entry *e = entry_for(v->ref, 0);
            if (!e) continue;
            if (tag.object == v->ref && over_tag(in->v, in->h)) return;
            if ((how = ask(SOURCE_CONTROL, e->proc, v->ref, where, NULL, &e->content, &found, &stop))) {
                CGRect r = ctl_window_rect(v);
                double b[4] = {top + CGRectGetMinY(r), left + CGRectGetMinX(r), top + CGRectGetMaxY(r), left + CGRectGetMaxX(r)};
                offer(&found, how, SOURCE_CONTROL, v->ref, e->proc, where, NULL, b);
                return;
            }
            if (stop) return;
        }
    }
    struct entry *e = entry_for(w->ref, 0);
    if (tag.object == w->ref && over_tag(in->v, in->h)) return;
    if (e && (how = ask(SOURCE_WINDOW, e->proc, w->ref, where, NULL, &e->content, &found, &stop))) {
        int16_t r[4];
        carbon_window_structure(w, r);
        double b[4] = {r[0], r[1], r[2], r[3]};
        offer(&found, how, SOURCE_WINDOW, w->ref, e->proc, where, NULL, b);
    }
}

static double delay_seconds(void) { return tag_delay >= 0 ? tag_delay / 1000.0 : -tag_delay / 1000000.0; }

void carbon_help_note_input(uint32_t event)
{
    int moved = carbon_event_class(event) == kEventClassMouse && carbon_event_kind(event) == kEventMouseMoved;
    if (tag.active && !moved) tag_hide();
    double h, v;
    if (!moved || !carbon_event_get_point(event, kEventParamMouseLocation, &h, &v) || !over_tag(v, h)) hide_panel();
    if (!used || !displayed || !moved) return;
    if (!timer) {
        timer = CFRunLoopTimerCreateWithHandler(NULL, CFAbsoluteTimeGetCurrent() + 1e9, 1e9, 0, 0, ^(CFRunLoopTimerRef t) {
            (void)t;
            CFRunLoopTimerSetNextFireDate(timer, CFAbsoluteTimeGetCurrent() + 1e9);
            @autoreleasepool {
                timer_fired();
            }
        });
        CFRunLoopAddTimer(CFRunLoopGetMain(), timer, kCFRunLoopCommonModes);
    }
    CFRunLoopTimerSetNextFireDate(timer, CFAbsoluteTimeGetCurrent() + delay_seconds());
}

NSString *menu_help_tip(struct menu *m, int index)
{
    struct mitem *it = menu_item(m, (uint32_t)index);
    if (!it) return nil;
    struct help_content found;
    memset(&found, 0, sizeof(found));
    int stop = 0;
    uint8_t tracking[24] = {0};
    memcpy(tracking, &m->ref, 4);
    uint16_t i = (uint16_t)index;
    memcpy(tracking + 4, &i, 2);
    memcpy(tracking + 6, &i, 2);
    int16_t where[2] = {0, 0};
    int how = ask(SOURCE_ITEM, m->item_help_proc, m->ref, where, tracking, &it->help, &found, &stop);
    if (!how) return nil;
    NSString *text = [[content_text(&found, 0) copy] autorelease];
    if (how == 2) {
        uint32_t provided = gcalloc(1, 2);
        uint32_t rec = guest_record(found.rec);
        call_proc(SOURCE_ITEM, m->item_help_proc, m->ref, where, tracking, kHMDisposeContent, provided, rec);
        gfree(rec);
        gfree(provided);
    }
    menu_help_dispose(&found);
    return text;
}

static int32_t object_status(uint32_t ref, int window)
{
    if (!ref) return paramErr;
    if (window) return carbon_window(ref) ? noErr : errInvalidWindowRef;
    return ctl_live(ref) ? noErr : errUnknownControl;
}

static void set_content(struct gcall *c, int window)
{
    int32_t status = object_status(A(c, 0), window);
    if (status == noErr) {
        struct entry *e = entry_for(A(c, 0), 1);
        status = content_set(&e->content, A(c, 1) ? AP(c, 1) : NULL);
    }
    R32(c, (uint32_t)status);
}

static void get_content(struct gcall *c, int window)
{
    int32_t status = object_status(A(c, 0), window);
    if (status == noErr && !A(c, 1)) status = paramErr;
    if (status == noErr) {
        struct entry *e = entry_for(A(c, 0), 0);
        status = content_get(e ? &e->content : NULL, AP(c, 1));
    }
    R32(c, (uint32_t)status);
}

static void install_proc(struct gcall *c, int window)
{
    int32_t status = object_status(A(c, 0), window);
    if (status == noErr) {
        entry_for(A(c, 0), 1)->proc = A(c, 1);
        used = 1;
    }
    R32(c, (uint32_t)status);
}

static void get_proc(struct gcall *c, int window)
{
    int32_t status = object_status(A(c, 0), window);
    if (status == noErr && !A(c, 1)) status = paramErr;
    if (status == noErr) {
        struct entry *e = entry_for(A(c, 0), 0);
        gw32(A(c, 1), e ? e->proc : 0);
    }
    R32(c, (uint32_t)status);
}

BRIDGE(b_HMSetControlHelpContent) { set_content(c, 0); }
BRIDGE(b_HMGetControlHelpContent) { get_content(c, 0); }
BRIDGE(b_HMSetWindowHelpContent) { set_content(c, 1); }
BRIDGE(b_HMGetWindowHelpContent) { get_content(c, 1); }
BRIDGE(b_HMInstallControlContentCallback) { install_proc(c, 0); }
BRIDGE(b_HMInstallWindowContentCallback) { install_proc(c, 1); }
BRIDGE(b_HMGetControlContentCallback) { get_proc(c, 0); }
BRIDGE(b_HMGetWindowContentCallback) { get_proc(c, 1); }

static struct help_content *menu_content(struct gcall *c, int32_t *status)
{
    struct menu *m = menu_from_ref(A(c, 0));
    if (!m) {
        *status = menuInvalidErr;
        return NULL;
    }
    uint16_t index = (uint16_t)A(c, 1);
    if (!index) {
        *status = noErr;
        return &m->title_help;
    }
    struct mitem *it = menu_item(m, index);
    *status = it ? noErr : paramErr;
    return it ? &it->help : NULL;
}

BRIDGE(b_HMSetMenuItemHelpContent)
{
    int32_t status;
    struct help_content *h = menu_content(c, &status);
    if (h) status = content_set(h, A(c, 2) ? AP(c, 2) : NULL);
    R32(c, (uint32_t)status);
}

BRIDGE(b_HMGetMenuItemHelpContent)
{
    int32_t status;
    struct help_content *h = menu_content(c, &status);
    if (h && !A(c, 2)) status = paramErr;
    if (h && A(c, 2)) status = content_get(h, AP(c, 2));
    R32(c, (uint32_t)status);
}

static void menu_proc(struct gcall *c, int title, int get)
{
    struct menu *m = menu_from_ref(A(c, 0));
    if (!m) {
        R32(c, (uint32_t)menuInvalidErr);
        return;
    }
    uint32_t *slot = title ? &m->title_help_proc : &m->item_help_proc;
    if (get) {
        if (!A(c, 1)) {
            R32(c, (uint32_t)paramErr);
            return;
        }
        gw32(A(c, 1), *slot);
    } else {
        *slot = A(c, 1);
        used = 1;
    }
    R32(c, noErr);
}

BRIDGE(b_HMInstallMenuTitleContentCallback) { menu_proc(c, 1, 0); }
BRIDGE(b_HMInstallMenuItemContentCallback) { menu_proc(c, 0, 0); }
BRIDGE(b_HMGetMenuTitleContentCallback) { menu_proc(c, 1, 1); }
BRIDGE(b_HMGetMenuItemContentCallback) { menu_proc(c, 0, 1); }

BRIDGE(b_HMAreHelpTagsDisplayed) { R32(c, (uint32_t)displayed); }

BRIDGE(b_HMSetHelpTagsDisplayed)
{
    displayed = (uint8_t)A(c, 0) != 0;
    if (!displayed && tag.active && tag.source != SOURCE_DISPLAY) hide_panel();
    R32(c, noErr);
}

BRIDGE(b_HMSetTagDelay)
{
    tag_delay = (int32_t)A(c, 0);
    R32(c, noErr);
}

BRIDGE(b_HMGetTagDelay)
{
    if (A(c, 0)) gw32(A(c, 0), (uint32_t)tag_delay);
    R32(c, A(c, 0) ? noErr : (uint32_t)paramErr);
}

BRIDGE(b_HMDisplayTag)
{
    const uint8_t *rec = A(c, 0) ? AP(c, 0) : NULL;
    if (!rec) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    struct help_content h;
    memset(&h, 0, sizeof(h));
    int32_t status = content_set(&h, rec);
    if (status == noErr) {
        int16_t where[2] = {0, 0};
        tag_show(&h, SOURCE_DISPLAY, 0, 0, where, NULL);
    }
    menu_help_dispose(&h);
    R32(c, (uint32_t)status);
}

BRIDGE(b_HMHideTag)
{
    tag_hide();
    R32(c, noErr);
}

BRIDGE(b_HMHideTagWithOptions)
{
    int delayed = !s32_headless() && panel && tag.active && !(A(c, 0) & kHMHideTagImmediately);
    NSPanel *p = panel;
    if (delayed) panel = nil;
    tag_hide();
    if (delayed) {
        panel = p;
        s32_main_turn_after(0.75, ^{
            if (!tag.active) [p orderOut:nil];
        });
    }
    R32(c, noErr);
}

BRIDGE(b_HMBalloonNoErr) { R32(c, noErr); }

static struct menu *help_menu;
static uint16_t help_first;

static int32_t help_book_command(void)
{
    if (s32_headless()) return noErr;
    CFBundleRef b = cf_main_bundle();
    CFTypeRef book = b ? CFBundleGetValueForInfoDictionaryKey(b, CFSTR("CFBundleHelpBookName")) : NULL;
    if (!book || CFGetTypeID(book) != CFStringGetTypeID()) return noErr;
    CFURLRef url = CFBundleCopyBundleURL(b);
    NSBundle *bundle = url ? [NSBundle bundleWithURL:(NSURL *)url] : nil;
    if (url) CFRelease(url);
    if (bundle) [[NSHelpManager sharedHelpManager] registerBooksInBundle:bundle];
    [[NSHelpManager sharedHelpManager] openHelpAnchor:@"" inBook:(NSString *)book];
    return noErr;
}

int32_t menu_help_builtin(struct menu *m, uint32_t event)
{
    if (m != help_menu || carbon_event_class(event) != kEventClassCommand || carbon_event_kind(event) != kEventCommandProcess)
        return eventNotHandledErr;
    uint8_t bytes[14];
    if (!carbon_event_get_param(event, kEventParamDirectObject, typeHICommand, 14, bytes)) return eventNotHandledErr;
    uint32_t command;
    memcpy(&command, bytes + 4, 4);
    return command == kHICommandAppHelp ? help_book_command() : eventNotHandledErr;
}

BRIDGE(b_HMGetHelpMenu)
{
    if (!A(c, 0)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (!help_menu || !menu_from_ref(help_menu->ref)) {
        help_menu = menu_new(kHMHelpMenuID, 0);
        menu_set_title(help_menu, CFSTR("Help"));
        CFBundleRef b = cf_main_bundle();
        CFTypeRef book = b ? CFBundleGetValueForInfoDictionaryKey(b, CFSTR("CFBundleHelpBookName")) : NULL;
        if (book && CFGetTypeID(book) == CFStringGetTypeID()) {
            CFStringRef text = CFStringCreateWithFormat(NULL, NULL, CFSTR("%@ Help"), menu_application_name());
            int index = menu_append(help_menu, text, 0, kHICommandAppHelp);
            menu_set_key(menu_item(help_menu, (uint32_t)index), '?');
            CFRelease(text);
        }
        help_first = (uint16_t)(help_menu->nitems + 1);
        menu_insert(help_menu, 0);
        menu_release(help_menu);
    }
    gw32(A(c, 0), help_menu->ref);
    if (A(c, 1)) gw16(A(c, 1), help_first);
    R32(c, noErr);
}

static const struct bridge_def defs[] = {
    BFN("_HMSetControlHelpContent", b_HMSetControlHelpContent),
    BFN("_HMGetControlHelpContent", b_HMGetControlHelpContent),
    BFN("_HMSetWindowHelpContent", b_HMSetWindowHelpContent),
    BFN("_HMGetWindowHelpContent", b_HMGetWindowHelpContent),
    BFN("_HMSetMenuItemHelpContent", b_HMSetMenuItemHelpContent),
    BFN("_HMGetMenuItemHelpContent", b_HMGetMenuItemHelpContent),
    BFN("_HMInstallControlContentCallback", b_HMInstallControlContentCallback),
    BFN("_HMInstallWindowContentCallback", b_HMInstallWindowContentCallback),
    BFN("_HMInstallMenuTitleContentCallback", b_HMInstallMenuTitleContentCallback),
    BFN("_HMInstallMenuItemContentCallback", b_HMInstallMenuItemContentCallback),
    BFN("_HMGetControlContentCallback", b_HMGetControlContentCallback),
    BFN("_HMGetWindowContentCallback", b_HMGetWindowContentCallback),
    BFN("_HMGetMenuTitleContentCallback", b_HMGetMenuTitleContentCallback),
    BFN("_HMGetMenuItemContentCallback", b_HMGetMenuItemContentCallback),
    BFN("_HMAreHelpTagsDisplayed", b_HMAreHelpTagsDisplayed),
    BFN("_HMSetHelpTagsDisplayed", b_HMSetHelpTagsDisplayed),
    BFN("_HMSetTagDelay", b_HMSetTagDelay),
    BFN("_HMGetTagDelay", b_HMGetTagDelay),
    BFN("_HMDisplayTag", b_HMDisplayTag),
    BFN("_HMHideTag", b_HMHideTag),
    BFN("_HMHideTagWithOptions", b_HMHideTagWithOptions),
    BFN("_HMSetMenuHelpFromBalloonRsrc", b_HMBalloonNoErr),
    BFN("_HMSetDialogHelpFromBalloonRsrc", b_HMBalloonNoErr),
    BFN("_HMGetHelpMenu", b_HMGetHelpMenu),
    BFN("_NewHMControlContentUPP", bridge_upp_new),
    BFN("_NewHMWindowContentUPP", bridge_upp_new),
    BFN("_NewHMMenuTitleContentUPP", bridge_upp_new),
    BFN("_NewHMMenuItemContentUPP", bridge_upp_new),
    BFN("_DisposeHMControlContentUPP", bridge_upp_dispose),
    BFN("_DisposeHMWindowContentUPP", bridge_upp_dispose),
    BFN("_DisposeHMMenuTitleContentUPP", bridge_upp_dispose),
    BFN("_DisposeHMMenuItemContentUPP", bridge_upp_dispose),
    BFN("_InvokeHMControlContentUPP", bridge_upp_invoke5),
    BFN("_InvokeHMWindowContentUPP", bridge_upp_invoke5),
    BFN("_InvokeHMMenuTitleContentUPP", bridge_upp_invoke4),
    BFN("_InvokeHMMenuItemContentUPP", bridge_upp_invoke4),
};

void menu_help_register(void) { bridge_register(defs, sizeof(defs) / sizeof(defs[0])); }
