#import "carbon_menus.h"
#import "carbon_controls.h"
#include "cf.h"
#include "cgdisplay.h"

#include "../log.h"

static uint32_t guest(const char *name, const uint32_t *args, int n)
{
    uint32_t fn = bridge_lookup(name);
    return fn ? (uint32_t)cpu_call(fn, args, (unsigned)n) : 0;
}

enum { MENU_CONTENT_SIGNATURE = 'menu', MENU_CONTENT_ID = 0 };

static void init_menu_content_id(uint32_t a)
{
    gw32(a, MENU_CONTENT_SIGNATURE);
    gw32(a + 4, MENU_CONTENT_ID);
}

struct registration {
    int16_t proc;
    uint32_t spec[3];
};
static struct registration *registrations;
static int nregistrations;

struct view_entry {
    uint32_t view;
    uint32_t menu;
    int item;
};
static struct view_entry *views;
static int nviews;

struct image {
    uint32_t gworld;
    uint32_t context;
    int16_t width, height;
};

int menu_custom(struct menu *m) { return m && (m->def_proc || m->def_class); }

static int is_mdef(struct menu *m) { return m && m->def_proc && !m->def_class; }

int menu_registered_definition(int16_t proc, uint32_t spec[3])
{
    for (int k = 0; k < nregistrations; ++k) {
        if (registrations[k].proc != proc) continue;
        memcpy(spec, registrations[k].spec, sizeof(registrations[k].spec));
        return 1;
    }
    return 0;
}

static void display_size(double *width, double *height)
{
    *width = 1440;
    *height = 900;
    if (!s32_headless()) {
        uint32_t w, h;
        s32_display_mode(&w, &h, NULL);
        *width = w;
        *height = h;
    } else {
        NSArray *screens = [NSScreen screens];
        if ([screens count]) {
            NSRect f = [[screens objectAtIndex:0] frame];
            *width = f.size.width;
            *height = f.size.height;
        }
    }
}

static uint32_t pack_point(double h, double v) { return (uint32_t)(uint16_t)(int16_t)lround(v) | ((uint32_t)(uint16_t)(int16_t)lround(h) << 16); }

int32_t menu_def_call(struct menu *m, int16_t message, uint32_t rect, uint32_t point, uint32_t which)
{
    if (!is_mdef(m)) return paramErr;
    uint32_t args[5] = {(uint32_t)(int32_t)message, m->ref, rect, point, which};
    cpu_call(m->def_proc, args, 5);
    return noErr;
}

static struct image *image_of(struct menu *m) { return m->image; }

static void image_free(struct menu *m)
{
    struct image *im = m->image;
    if (!im) return;
    m->image = NULL;
    if (im->context) {
        CFTypeRef cg = s32_cf_from_guest(im->context);
        if (cg) CFRelease(cg);
    }
    if (im->gworld) guest("_DisposeGWorld", &im->gworld, 1);
    free(im);
}

static struct image *image_make(struct menu *m, int16_t width, int16_t height)
{
    struct image *im = image_of(m);
    if (im && im->width == width && im->height == height) return im;
    image_free(m);
    im = calloc(1, sizeof(*im));
    im->width = width > 0 ? width : 1;
    im->height = height > 0 ? height : 1;
    uint32_t out = gcalloc(1, 4), rect = gcalloc(1, 8);
    int16_t r[4] = {0, 0, im->height, im->width};
    memcpy(gp(rect), r, 8);
    uint32_t args[6] = {out, 32, rect, 0, 0, 0};
    if ((int32_t)guest("_NewGWorld", args, 6) == noErr) im->gworld = gr32(out);
    gfree(rect);
    gfree(out);
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGContextRef cg = CGBitmapContextCreate(NULL, (size_t)im->width, (size_t)im->height, 8, 0, space,
                                            kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Host);
    CGColorSpaceRelease(space);
    if (cg) {
        CGContextTranslateCTM(cg, 0, im->height);
        CGContextScaleCTM(cg, 1, -1);
        im->context = s32_cf_to_guest(cg);
    }
    m->image = im;
    return im;
}

struct saved_port {
    uint32_t port, device;
};

static struct saved_port enter_port(struct image *im)
{
    struct saved_port saved = {0, 0};
    uint32_t out = gcalloc(1, 8);
    uint32_t get[2] = {out, out + 4};
    guest("_GetGWorld", get, 2);
    saved.port = gr32(out);
    saved.device = gr32(out + 4);
    gfree(out);
    if (im && im->gworld) {
        uint32_t set[2] = {im->gworld, 0};
        guest("_SetGWorld", set, 2);
    }
    return saved;
}

static void leave_port(struct saved_port saved)
{
    uint32_t set[2] = {saved.port, saved.device};
    if (saved.port) guest("_SetGWorld", set, 2);
}

static void write_rect(uint32_t g, const double r[4])
{
    int16_t q[4] = {(int16_t)lround(r[0]), (int16_t)lround(r[1]), (int16_t)lround(r[2]), (int16_t)lround(r[3])};
    memcpy(gp(g), q, 8);
}

static void tracking_data(uint8_t *d, struct menu *m, struct frame *f)
{
    memset(d, 0, 24);
    memcpy(d, &m->ref, 4);
    uint16_t selected = (uint16_t)f->found_selected, under = (uint16_t)f->found_under;
    memcpy(d + 4, &selected, 2);
    memcpy(d + 6, &under, 2);
    double fr[4];
    menu_frame_rect(f, fr);
    int32_t top = f->has_virtual ? f->virtual_top : (int32_t)lround(fr[0]);
    int32_t bottom = f->has_virtual ? f->virtual_bottom : (int32_t)lround(fr[2]);
    memcpy(d + 16, &top, 4);
    memcpy(d + 20, &bottom, 4);
}

void menu_def_size_for_pop_up(struct menu *m)
{
    if (!is_mdef(m) || m->pop_up_sized) return;
    menu_calc_size(m);
    m->pop_up_sized = 1;
}

void menu_def_opened(struct session *s, struct frame *f)
{
    struct menu *m = f->m;
    if (!is_mdef(m)) return;
    uint32_t rect = gcalloc(1, 8), which = gcalloc(1, 32);
    if (s->kind != SESSION_BAR && m == s->root && f->level == 0) {
        double w, h;
        display_size(&w, &h);
        double avail[4] = {menu_bar_height(), 0, h, w};
        write_rect(rect, avail);
        gw16(which, (uint16_t)s->popup_item);
        menu_def_call(m, kMenuPopUpMsg, rect, pack_point(s->popup_top, s->popup_left), which);
        int16_t r[4];
        memcpy(r, gp(rect), 8);
        if (r[2] > r[0] && r[3] > r[1]) {
            f->has_bounds = 1;
            f->top = r[0];
            f->left = r[1];
            for (int k = 0; k < 4; ++k) f->bounds[k] = r[k];
            f->has_virtual = 1;
            f->virtual_top = (int16_t)gr16(which);
            f->virtual_bottom = f->virtual_top + (r[2] - r[0]);
        }
    }
    double fr[4];
    menu_frame_rect(f, fr);
    struct image *im = image_make(m, (int16_t)lround(fr[3] - fr[1]), (int16_t)lround(fr[2] - fr[0]));
    write_rect(rect, fr);
    struct saved_port saved = enter_port(im);
    for (int k = 0; k < 2; ++k) {
        gw16(which, 0);
        menu_def_call(m, kMenuThemeSavvyMsg, rect, 0, which);
    }
    tracking_data(gp(which), m, f);
    gw32(which + 24, im ? im->context : 0);
    menu_def_call(m, kMenuDrawMsg, rect, 0, which);
    leave_port(saved);
    int32_t top, bottom;
    memcpy(&top, gp(which + 16), 4);
    memcpy(&bottom, gp(which + 20), 4);
    if (top || bottom) {
        f->has_virtual = 1;
        f->virtual_top = top;
        f->virtual_bottom = bottom;
    }
    gfree(rect);
    gfree(which);
}

void menu_def_closed(struct menu *m)
{
    if (menu_custom(m)) image_free(m);
}

static int view_find(struct frame *f, double h, double v)
{
    struct menu *m = f->m;
    uint32_t view = m->content_views[kThemeMenuTypePullDown];
    if (!view) return 0;
    uint32_t event = carbon_event_create(kEventClassControl, kEventControlHitTest, nil);
    carbon_event_set_param(event, kEventParamDirectObject, typeControlRef, 4, &view);
    float p[2] = {(float)(h - f->left), (float)(v - f->top)};
    carbon_event_set_param(event, kEventParamMouseLocation, typeHIPoint, 8, p);
    struct hiobject *o = hiobject_live(view);
    int16_t part = 0;
    if (o && carbon_send(event, o->target, kEventTargetDontPropagate) == noErr)
        carbon_event_get_param(event, kEventParamControlPart, typeControlPartCode, 2, &part);
    carbon_event_release(event);
    return part > 0 && part <= m->nitems ? part : 0;
}

int menu_def_find_item(struct frame *f, double h, double v)
{
    struct menu *m = f->m;
    if (!menu_custom(m)) return -1;
    if (!is_mdef(m)) {
        int item = view_find(f, h, v);
        f->custom_find = 1;
        f->found_under = f->found_selected = item;
        menu_item_rect(f, item ? item : 1, f->found_rect);
        return item;
    }
    uint32_t rect = gcalloc(1, 8), which = gcalloc(1, 28);
    double fr[4];
    menu_frame_rect(f, fr);
    write_rect(rect, fr);
    tracking_data(gp(which), m, f);
    struct image *im = image_of(m);
    gw32(which + 24, im ? im->context : 0);
    struct saved_port saved = enter_port(im);
    menu_def_call(m, kMenuFindItemMsg, rect, pack_point(h, v), which);
    leave_port(saved);
    f->custom_find = 1;
    f->found_selected = (int16_t)gr16(which + 4);
    f->found_under = (int16_t)gr16(which + 6);
    int16_t r[4];
    memcpy(r, gp(which + 8), 8);
    for (int k = 0; k < 4; ++k) f->found_rect[k] = r[k];
    gfree(rect);
    gfree(which);
    return f->found_under > 0 && f->found_under <= m->nitems ? f->found_under : 0;
}

static void send_hilite(struct frame *f, int selected)
{
    struct menu *m = f->m;
    uint32_t rect = gcalloc(1, 8), which = gcalloc(1, 8);
    double fr[4];
    menu_frame_rect(f, fr);
    write_rect(rect, fr);
    gw16(which, (uint16_t)f->hilited);
    gw16(which + 2, (uint16_t)selected);
    struct image *im = image_of(m);
    gw32(which + 4, im ? im->context : 0);
    struct saved_port saved = enter_port(im);
    menu_def_call(m, kMenuHiliteItemMsg, rect, 0, which);
    leave_port(saved);
    f->hilited = selected;
    gfree(rect);
    gfree(which);
}

void menu_def_hilite(struct session *s, struct frame *f)
{
    (void)s;
    if (is_mdef(f->m) && f->custom_find && f->found_selected != f->hilited) send_hilite(f, f->found_selected);
}

void menu_def_flash(struct frame *f, int item, int times)
{
    for (int k = 0; is_mdef(f->m) && k < times; ++k) {
        send_hilite(f, 0);
        send_hilite(f, item);
    }
}

void menu_def_draw_items(struct menu *m)
{
    struct session *s = menu_session();
    if (!is_mdef(m) || !s) return;
    struct frame *f = NULL;
    for (int k = 0; k < s->nopen; ++k) {
        if (s->open[k].m == m) f = &s->open[k];
    }
    if (!f) return;
    int first = 0, last = 0;
    for (int k = 0; k < m->nitems; ++k) {
        if (!m->items[k].invalid) continue;
        if (!first) first = k + 1;
        last = k + 1;
    }
    if (!first) return;
    uint32_t rect = gcalloc(1, 8), which = gcalloc(1, 12), data = gcalloc(1, 24);
    double fr[4];
    menu_frame_rect(f, fr);
    write_rect(rect, fr);
    tracking_data(gp(data), m, f);
    gw16(which, (uint16_t)first);
    gw16(which + 2, (uint16_t)last);
    gw32(which + 4, data);
    struct image *im = image_of(m);
    gw32(which + 8, im ? im->context : 0);
    struct saved_port saved = enter_port(im);
    menu_def_call(m, kMenuDrawItemsMsg, rect, 0, which);
    leave_port(saved);
    gfree(rect);
    gfree(which);
    gfree(data);
}

int32_t menu_def_size(struct menu *m, uint32_t event)
{
    if (is_mdef(m)) {
        int16_t width = m->width, height = m->height;
        double w, h;
        display_size(&w, &h);
        uint32_t rect = gcalloc(1, 8), which = gcalloc(1, 4);
        menu_def_call(m, kMenuSizeMsg, rect, pack_point(w, h - menu_bar_height()), which);
        gfree(rect);
        gfree(which);
        float size[2] = {(float)m->width, (float)m->height};
        m->width = width;
        m->height = height;
        carbon_event_set_param(event, kEventParamDimensions, typeHISize, 8, size);
        return noErr;
    }
    uint32_t view = m->content_views[kThemeMenuTypePullDown];
    struct hiobject *o = view ? hiobject_live(view) : NULL;
    if (!o) return eventNotHandledErr;
    uint32_t query = carbon_event_create(kEventClassControl, kEventControlGetOptimalBounds, nil);
    carbon_event_set_param(query, kEventParamDirectObject, typeControlRef, 4, &view);
    float bounds[4] = {0, 0, 0, 0};
    int32_t status = carbon_send(query, o->target, kEventTargetDontPropagate);
    int got = status == noErr && carbon_event_get_param(query, kEventParamControlOptimalBounds, typeHIRect, 16, bounds);
    carbon_event_release(query);
    if (!got) return eventNotHandledErr;
    float size[2] = {bounds[2], bounds[3]};
    carbon_event_set_param(event, kEventParamDimensions, typeHISize, 8, size);
    return noErr;
}

void menu_def_dispose(struct menu *m)
{
    if (is_mdef(m)) menu_def_call(m, kMenuDisposeMsg, 0, 0, 0);
    image_free(m);
}

static void clear_definition(struct menu *m)
{
    m->def_type = 0;
    m->def_proc = 0;
    if (m->def_class) CFRelease(m->def_class);
    m->def_class = NULL;
    if (m->def_init) carbon_event_release(m->def_init);
    m->def_init = 0;
}

int32_t menu_apply_definition(struct menu *m, const uint32_t spec[3])
{
    if (spec[0] == kMenuDefProcPtr) {
        if (!spec[1]) return paramErr;
        clear_definition(m);
        m->def_type = kMenuDefProcPtr;
        m->def_proc = spec[1];
        uint32_t err = gcalloc(1, 2);
        uint32_t rect = gcalloc(1, 8);
        menu_def_call(m, kMenuInitMsg, rect, 0, err);
        int16_t status = (int16_t)gr16(err);
        gfree(err);
        gfree(rect);
        if (status != noErr) clear_definition(m);
        return status;
    }
    if (spec[0] == kMenuDefClassID) {
        CFStringRef id = (CFStringRef)s32_cf_from_guest(spec[1]);
        if (!id || CFGetTypeID(id) != CFStringGetTypeID()) return paramErr;
        clear_definition(m);
        m->def_type = kMenuDefClassID;
        m->def_class = CFStringCreateCopy(NULL, id);
        if (spec[2]) {
            uint32_t copy = guest("_CopyEvent", &spec[2], 1);
            m->def_init = copy;
        }
        return noErr;
    }
    return paramErr;
}

static int read_spec(uint32_t g, uint32_t spec[3])
{
    if (!g) return 0;
    spec[0] = gr32(g);
    spec[1] = gr32(g + 4);
    spec[2] = gr32(g + 8);
    return 1;
}

BRIDGE(b_CreateCustomMenu)
{
    uint32_t spec[3];
    if (A(c, 3)) gw32(A(c, 3), 0);
    if (!read_spec(A(c, 0), spec) || !A(c, 3) || (spec[0] != kMenuDefProcPtr && spec[0] != kMenuDefClassID)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    menu_root();
    struct menu *m = menu_new((int16_t)A(c, 1), A(c, 2));
    uint32_t ref = m->ref;
    int32_t status = menu_apply_definition(m, spec);
    if (status != noErr) {
        if (menu_from_ref(ref)) menu_release(m);
        R32(c, (uint32_t)status);
        return;
    }
    gw32(A(c, 3), ref);
    R32(c, noErr);
}

BRIDGE(b_SetMenuDefinition)
{
    struct menu *m = menu_from_ref(A(c, 0));
    uint32_t spec[3];
    if (!m) {
        R32(c, (uint32_t)menuInvalidErr);
        return;
    }
    if (!read_spec(A(c, 1), spec)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (is_mdef(m)) menu_def_call(m, kMenuDisposeMsg, 0, 0, 0);
    menu_retain(m);
    int32_t status = menu_apply_definition(m, spec);
    if (menu_from_ref(A(c, 0))) {
        m->size_invalid = 1;
        menu_release(m);
    }
    R32(c, (uint32_t)status);
}

BRIDGE(b_GetMenuDefinition)
{
    struct menu *m = menu_from_ref(A(c, 0));
    if (!m) {
        R32(c, (uint32_t)menuInvalidErr);
        return;
    }
    if (!menu_custom(m)) {
        R32(c, (uint32_t)menuUsesSystemDefErr);
        return;
    }
    if (!A(c, 1)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    gw32(A(c, 1), m->def_type);
    if (m->def_type == kMenuDefProcPtr) {
        gw32(A(c, 1) + 4, m->def_proc);
        gw32(A(c, 1) + 8, 0);
    } else {
        gw32(A(c, 1) + 4, s32_cf_to_guest(m->def_class));
        gw32(A(c, 1) + 8, m->def_init);
    }
    R32(c, noErr);
}

BRIDGE(b_RegisterMenuDefinition)
{
    int16_t proc = (int16_t)A(c, 0);
    uint32_t spec[3];
    for (int k = 0; k < nregistrations; ++k) {
        if (registrations[k].proc != proc) continue;
        registrations[k] = registrations[--nregistrations];
        break;
    }
    if (read_spec(A(c, 1), spec)) {
        if (spec[0] != kMenuDefProcPtr && spec[0] != kMenuDefClassID) {
            R32(c, (uint32_t)paramErr);
            return;
        }
        if (spec[0] == kMenuDefClassID) {
            CFStringRef id = (CFStringRef)s32_cf_from_guest(spec[1]);
            if (id) CFRetain(id);
        }
        registrations = realloc(registrations, (size_t)(nregistrations + 1) * sizeof(*registrations));
        registrations[nregistrations].proc = proc;
        memcpy(registrations[nregistrations].spec, spec, sizeof(spec));
        ++nregistrations;
    }
    R32(c, noErr);
}

static struct view_entry *view_entry(uint32_t view)
{
    for (int k = 0; k < nviews; ++k) {
        if (views[k].view == view) return &views[k];
    }
    return NULL;
}

static void view_note(uint32_t view, uint32_t menu, int item)
{
    struct view_entry *e = view_entry(view);
    if (!e) {
        views = realloc(views, (size_t)(nviews + 1) * sizeof(*views));
        e = &views[nviews++];
    }
    e->view = view;
    e->menu = menu;
    e->item = item;
}

static void view_forget(uint32_t view)
{
    for (int k = 0; k < nviews; ++k) {
        if (views[k].view != view) continue;
        views[k] = views[--nviews];
        return;
    }
}

static struct hiclass *menu_view_class, *standard_view_class;

static int32_t menu_view_initialize(struct hiobject *o, uint32_t event)
{
    uint32_t menu = 0;
    uint16_t item = 0;
    if (carbon_event_get_param(event, kEventParamMenuRef, typeMenuRef, 4, &menu)) {
        int has_item = carbon_event_get_param(event, kEventParamMenuItemIndex, typeMenuItemIndex, 2, &item);
        struct view_entry *e = view_entry(o->ref);
        if (!has_item && e) item = (uint16_t)e->item;
        view_note(o->ref, menu, item);
    }
    return noErr;
}

static void menu_view_destruct(struct hiobject *o) { view_forget(o->ref); }

static const struct ctl_kind menu_view_kind = {.code = 'menu', .class_id = "com.apple.HIMenuView", .features = F_EMBED};
static const struct ctl_kind standard_view_kind = {.code = 'smnu', .class_id = "com.apple.HIStandardMenuView", .features = F_EMBED};

void menu_views_register(void)
{
    ctl_ensure();
    ctl_register_kind(&menu_view_kind);
    menu_view_class = hiclass_find(kHIMenuViewClassID);
    if (menu_view_class) {
        menu_view_class->host_initialize = menu_view_initialize;
        menu_view_class->host_destruct = menu_view_destruct;
        standard_view_class = hiclass_builtin(kHIStandardMenuViewClassID, menu_view_class, HI_VIEW);
    }
    ctl_register_kind(&standard_view_kind);
}

static int view_of_menu_class(struct hiobject *o)
{
    return o && menu_view_class && hiclass_is(o->cls, kHIMenuViewClassID);
}

static uint32_t make_view(CFStringRef cls, uint32_t init, struct menu *m, int item)
{
    uint32_t event = init ? guest("_CopyEvent", &init, 1) : 0;
    if (!event) event = carbon_event_create(kEventClassHIObject, kEventHIObjectInitialize, nil);
    carbon_event_set_param(event, kEventParamMenuRef, typeMenuRef, 4, &m->ref);
    if (item) {
        uint16_t index = (uint16_t)item;
        carbon_event_set_param(event, kEventParamMenuItemIndex, typeMenuItemIndex, 2, &index);
    }
    struct hiobject *o = NULL;
    int32_t status = hiobject_create(cls, event, &o);
    carbon_event_release(event);
    if (status != noErr || !o) return 0;
    if (!view_entry(o->ref)) view_note(o->ref, m->ref, item);
    return o->ref;
}

BRIDGE(b_HIMenuGetContentView)
{
    struct menu *m = menu_from_ref(A(c, 0));
    uint32_t type = (uint16_t)A(c, 1);
    if (!m) {
        R32(c, (uint32_t)menuInvalidErr);
        return;
    }
    if (!A(c, 2) || type > kThemeMenuTypeHierarchical) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (is_mdef(m)) {
        gw32(A(c, 2), 0);
        R32(c, noErr);
        return;
    }
    if (!m->content_views[type] || !hiobject_live(m->content_views[type])) {
        uint32_t view = make_view(m->def_class ? m->def_class : kHIStandardMenuViewClassID, m->def_init, m, 0);
        if (view) {
            uint32_t args[3] = {view, MENU_CONTENT_SIGNATURE, MENU_CONTENT_ID};
            guest("_HIViewSetID", args, 3);
        }
        m->content_views[type] = view;
    }
    gw32(A(c, 2), m->content_views[type]);
    R32(c, m->content_views[type] ? noErr : (uint32_t)paramErr);
}

BRIDGE(b_HIMenuViewGetMenu)
{
    struct hiobject *o = hiobject_live(A(c, 0));
    struct view_entry *e = view_of_menu_class(o) ? view_entry(o->ref) : NULL;
    struct menu *m = e ? menu_from_ref(e->menu) : NULL;
    R32(c, m ? m->ref : 0);
}

BRIDGE(b_HIMenuSetItemViewClass)
{
    struct menu *m = menu_from_ref(A(c, 0));
    struct mitem *it = m ? menu_item(m, A(c, 1)) : NULL;
    if (!m || !it) {
        R32(c, (uint32_t)(m ? paramErr : menuInvalidErr));
        return;
    }
    if (is_mdef(m)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    CFStringRef id = (CFStringRef)s32_cf_from_guest(A(c, 2));
    if (it->view_class) CFRelease(it->view_class);
    it->view_class = id ? CFStringCreateCopy(NULL, id) : NULL;
    if (it->view_init) carbon_event_release(it->view_init);
    uint32_t init = A(c, 3);
    it->view_init = init ? guest("_CopyEvent", &init, 1) : 0;
    R32(c, noErr);
}

BRIDGE(b_HIMenuCopyItemViewClass)
{
    struct menu *m = menu_from_ref(A(c, 0));
    struct mitem *it = m ? menu_item(m, A(c, 1)) : NULL;
    if (!m || !it) {
        R32(c, (uint32_t)(m ? paramErr : menuInvalidErr));
        return;
    }
    if (is_mdef(m)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (A(c, 2)) gw32(A(c, 2), it->view_class ? s32_cf_to_guest(CFStringCreateCopy(NULL, it->view_class)) : 0);
    if (A(c, 3)) gw32(A(c, 3), it->view_init ? guest("_CopyEvent", &it->view_init, 1) : 0);
    R32(c, noErr);
}

BRIDGE(b_HIMenuGetItemView)
{
    struct menu *m = menu_from_ref(A(c, 0));
    struct mitem *it = m ? menu_item(m, A(c, 1)) : NULL;
    uint32_t type = (uint16_t)A(c, 2);
    if (!m || !it) {
        R32(c, (uint32_t)(m ? paramErr : menuInvalidErr));
        return;
    }
    if (is_mdef(m) || !A(c, 3) || type > kThemeMenuTypeHierarchical) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (!it->view_class) {
        gw32(A(c, 3), 0);
        R32(c, noErr);
        return;
    }
    if (!it->views[type] || !hiobject_live(it->views[type])) {
        int index = (int)(it - m->items) + 1;
        uint32_t view = make_view(it->view_class, it->view_init, m, index);
        it = menu_item(m, (uint32_t)index);
        if (view && it) {
            uint32_t slot = gcalloc(1, 4), args[3] = {m->ref, type, slot};
            guest("_HIMenuGetContentView", args, 3);
            uint32_t content = gr32(slot);
            gfree(slot);
            if (content) {
                uint32_t add[2] = {content, view};
                guest("_HIViewAddSubview", add, 2);
            }
            it->views[type] = view;
        }
    }
    gw32(A(c, 3), it ? it->views[type] : 0);
    R32(c, noErr);
}

BRIDGE(b_HIMenuItemViewGetEnclosingMenuItem)
{
    for (struct hiobject *o = hiobject_live(A(c, 0)); o; o = ctl_view(o) ? ctl_view(o)->superview : NULL) {
        struct view_entry *e = view_entry(o->ref);
        struct menu *m = e && e->item ? menu_from_ref(e->menu) : NULL;
        if (!m) continue;
        for (int k = 0; k < m->nitems; ++k) {
            for (int t = 0; t < 3; ++t) {
                if (m->items[k].views[t] != o->ref) continue;
                if (A(c, 1)) gw32(A(c, 1), m->ref);
                if (A(c, 2)) gw16(A(c, 2), (uint16_t)(k + 1));
                R32(c, 1);
                return;
            }
        }
    }
    R32(c, 0);
}

BRIDGE(b_HIMenuItemViewCancelMenuTracking)
{
    struct view_entry *e = NULL;
    for (struct hiobject *o = hiobject_live(A(c, 0)); o && !e; o = ctl_view(o) ? ctl_view(o)->superview : NULL)
        e = view_entry(o->ref);
    struct menu *m = e ? menu_from_ref(e->menu) : NULL;
    struct session *s = menu_session();
    if (!m || !s) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    R32(c, (uint32_t)menu_cancel_tracking(s->root, A(c, 2)));
}

void menu_views_dispose(struct menu *m)
{
    for (int t = 0; t < 3; ++t) {
        struct hiobject *o = hiobject_live(m->content_views[t]);
        m->content_views[t] = 0;
        if (o) hiobject_release(o);
    }
}

void menu_item_views_dispose(struct mitem *it)
{
    for (int t = 0; t < 3; ++t) {
        struct hiobject *o = hiobject_live(it->views[t]);
        it->views[t] = 0;
        if (o) hiobject_release(o);
    }
}

static CGContextRef context_arg(uint32_t g, uint32_t *port_context)
{
    *port_context = 0;
    if (g) return (CGContextRef)s32_cf_from_guest(g);
    uint32_t out = gcalloc(1, 8), get[2] = {out, out + 4};
    guest("_GetGWorld", get, 2);
    uint32_t port = gr32(out);
    gfree(out);
    if (!port) return NULL;
    uint32_t slot = gcalloc(1, 4), args[2] = {port, slot};
    guest("_CreateCGContextForPort", args, 2);
    *port_context = gr32(slot);
    gfree(slot);
    return *port_context ? (CGContextRef)s32_cf_from_guest(*port_context) : NULL;
}

static void context_done(uint32_t port_context)
{
    if (port_context) guest("_CGContextRelease", &port_context, 1);
}

static CGRect qd_rect(const int16_t r[4]) { return CGRectMake(r[1], r[0], r[3] - r[1], r[2] - r[0]); }

BRIDGE(b_EraseMenuBackground)
{
    struct menu *m = menu_from_ref(A(c, 0));
    if (!m || !A(c, 1)) {
        R32(c, (uint32_t)(m ? paramErr : menuInvalidErr));
        return;
    }
    int16_t r[4];
    memcpy(r, AP(c, 1), 8);
    uint32_t port_context = 0;
    CGContextRef cg = context_arg(A(c, 2), &port_context);
    if (cg) CGContextClearRect(cg, qd_rect(r));
    context_done(port_context);
    R32(c, noErr);
}

BRIDGE(b_ScrollMenuImage)
{
    struct menu *m = menu_from_ref(A(c, 0));
    if (!m || !A(c, 1)) {
        R32(c, (uint32_t)(m ? paramErr : menuInvalidErr));
        return;
    }
    int16_t r[4];
    memcpy(r, AP(c, 1), 8);
    int dh = (int)A(c, 2), dv = (int)A(c, 3);
    uint32_t port_context = 0;
    CGContextRef cg = context_arg(A(c, 4), &port_context);
    uint8_t *data = cg ? CGBitmapContextGetData(cg) : NULL;
    if (data && CGBitmapContextGetBitsPerPixel(cg) == 32) {
        size_t row = CGBitmapContextGetBytesPerRow(cg), height = CGBitmapContextGetHeight(cg), width = CGBitmapContextGetWidth(cg);
        int top = r[0] < 0 ? 0 : r[0], left = r[1] < 0 ? 0 : r[1];
        int bottom = r[2] > (int)height ? (int)height : r[2], right = r[3] > (int)width ? (int)width : r[3];
        int w = right - left, h = bottom - top;
        if (w > 0 && h > 0) {
            uint8_t *copy = malloc((size_t)w * 4 * (size_t)h);
            for (int y = 0; y < h; ++y) memcpy(copy + (size_t)y * w * 4, data + (size_t)(top + y) * row + (size_t)left * 4, (size_t)w * 4);
            for (int y = 0; y < h; ++y) {
                int ty = top + y + dv;
                if (ty < top || ty >= bottom) continue;
                for (int x = 0; x < w; ++x) {
                    int tx = left + x + dh;
                    if (tx < left || tx >= right) continue;
                    memcpy(data + (size_t)ty * row + (size_t)tx * 4, copy + ((size_t)y * w + (size_t)x) * 4, 4);
                }
            }
            free(copy);
        }
    }
    context_done(port_context);
    R32(c, noErr);
}

static const struct bridge_def defs[] = {
    BFN("_CreateCustomMenu", b_CreateCustomMenu),
    BFN("_RegisterMenuDefinition", b_RegisterMenuDefinition),
    BFN("_SetMenuDefinition", b_SetMenuDefinition),
    BFN("_GetMenuDefinition", b_GetMenuDefinition),
    BFN("_EraseMenuBackground", b_EraseMenuBackground),
    BFN("_ScrollMenuImage", b_ScrollMenuImage),
    BFN("_HIMenuGetContentView", b_HIMenuGetContentView),
    BFN("_HIMenuViewGetMenu", b_HIMenuViewGetMenu),
    BFN("_HIMenuSetItemViewClass", b_HIMenuSetItemViewClass),
    BFN("_HIMenuCopyItemViewClass", b_HIMenuCopyItemViewClass),
    BFN("_HIMenuGetItemView", b_HIMenuGetItemView),
    BFN("_HIMenuItemViewGetEnclosingMenuItem", b_HIMenuItemViewGetEnclosingMenuItem),
    BFN("_HIMenuItemViewCancelMenuTracking", b_HIMenuItemViewCancelMenuTracking),
    BFN("_NewMenuDefUPP", bridge_upp_new),
    BFN("_DisposeMenuDefUPP", bridge_upp_dispose),
    BFN("_InvokeMenuDefUPP", bridge_upp_invoke5),
    BDATA("_kHIViewMenuContentID", 8, init_menu_content_id),
};

void menu_defs_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
    menu_views_register();
}
