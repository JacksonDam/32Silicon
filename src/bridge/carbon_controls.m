#import "carbon_controls.h"

#include "../log.h"

#include <math.h>

int ctl_tracing;

static struct hiclass *view_class;
static int ready;

struct kind_entry {
    const struct ctl_kind *kind;
    struct hiclass *cls;
};
static struct kind_entry *kinds;
static int nkinds;

static void view_teardown(struct hiobject *o);
static int32_t view_host_construct(struct hiobject *o);
static int32_t view_host_initialize(struct hiobject *o, uint32_t event);
static int32_t kind_host_construct(struct hiobject *o);

const struct ctl_kind ctl_kind_view = {.features = F_EMBED};
static const struct ctl_kind content_kind = {.features = F_EMBED | F_OPAQUE};
const struct ctl_kind ctl_kind_custom = {.code = 0};
static const struct ctl_kind window_button_kind = {.code = 'wbut', .class_id = "com.apple.HIWindowButtonView"};
static const struct ctl_kind grow_box_kind = {.code = 'grow', .class_id = "com.apple.higrowboxview"};

struct cview *ctl_view(struct hiobject *o)
{
    return o && o->kind == HI_VIEW && o->family && !o->destroyed ? o->family : NULL;
}

struct hiobject *ctl_live(uint32_t ref)
{
    struct hiobject *o = hiobject_live(ref);
    struct cview *cv = ctl_view(o);
    return cv && !cv->dying ? o : NULL;
}

struct cwindow *ctl_window(struct hiobject *v)
{
    struct cview *cv = ctl_view(v);
    return cv ? carbon_window(cv->window) : NULL;
}

int ctl_compositing(struct hiobject *v)
{
    struct cwindow *w = ctl_window(v);
    return !w || carbon_window_is_compositing(w);
}

int ctl_noncomp_space(struct hiobject *v)
{
    struct cview *cv = ctl_view(v);
    struct cwindow *w = cv ? carbon_window(cv->window) : NULL;
    return w && !carbon_window_is_compositing(w) && cv->role != ROLE_ROOT_VIEW && cv->role != ROLE_CONTENT_VIEW;
}

struct hiclass *ctl_view_class(void)
{
    ctl_ensure();
    return view_class;
}

void ctl_ensure(void)
{
    if (ready) return;
    ready = 1;
    view_class = hiclass_builtin(kHIViewClassID, NULL, HI_VIEW);
    view_class->host_construct = view_host_construct;
    view_class->host_initialize = view_host_initialize;
    ctl_kinds_init();
    ctl_register_kind(&window_button_kind);
    ctl_register_kind(&grow_box_kind);
}

void ctl_register_kind(const struct ctl_kind *kind)
{
    struct hiclass *cls = NULL;
    if (kind->class_id) {
        CFStringRef id = CFStringCreateWithCString(NULL, kind->class_id, kCFStringEncodingUTF8);
        cls = hiclass_find(id);
        if (!cls) {
            cls = hiclass_builtin(id, view_class, HI_VIEW);
            cls->host_construct = kind_host_construct;
        }
        CFRelease(id);
    }
    kinds = realloc(kinds, (size_t)(nkinds + 1) * sizeof(*kinds));
    kinds[nkinds++] = (struct kind_entry){kind, cls};
}

const struct ctl_kind *ctl_kind_for_code(uint32_t code)
{
    ctl_ensure();
    for (int k = 0; k < nkinds; ++k) {
        if (kinds[k].kind->code == code) return kinds[k].kind;
    }
    return NULL;
}

struct hiclass *ctl_class_for_kind(const struct ctl_kind *kind)
{
    ctl_ensure();
    for (int k = 0; k < nkinds; ++k) {
        if (kinds[k].kind == kind && kinds[k].cls) return kinds[k].cls;
    }
    return view_class;
}

static const struct ctl_kind *kind_for_class(struct hiclass *cls)
{
    for (struct hiclass *c = cls; c; c = c->base) {
        for (int k = 0; k < nkinds; ++k) {
            if (kinds[k].cls == c && kinds[k].kind->class_id && c->builtin) return kinds[k].kind;
        }
    }
    return NULL;
}

int ctl_is_kind(struct hiobject *v, uint32_t code)
{
    struct cview *cv = ctl_view(v);
    return cv && cv->kind && cv->kind->code == code && cv->kind_signature == kControlKindSignatureApple;
}

uint32_t ctl_features(struct hiobject *v)
{
    struct cview *cv = ctl_view(v);
    return cv ? cv->features : 0;
}

static void attach_object(struct hiobject *o, struct cview *cv)
{
    o->family = cv;
    o->teardown = view_teardown;
    cv->obj = o;
    cv->ref = o->ref;
    carbon_target_set_builtin(o->target, ctl_view_builtin, o);
}

void ctl_set_kind(struct hiobject *v, const struct ctl_kind *kind)
{
    struct cview *cv = v ? v->family : NULL;
    if (!cv) return;
    cv->kind = kind;
    cv->kind_signature = kind && kind->code ? kControlKindSignatureApple : 0;
    cv->kind_code = kind ? kind->code : 0;
    cv->features = kind ? kind->features : 0;
    if (kind && kind->init) kind->init(v);
}

static int32_t view_host_construct(struct hiobject *o)
{
    if (o->family) return noErr;
    struct cview *cv = calloc(1, sizeof(*cv));
    cv->active = 1;
    cv->enabled = 1;
    cv->drawing = 1;
    cv->text_truncation = -1;
    attach_object(o, cv);
    return noErr;
}

static int32_t kind_host_construct(struct hiobject *o)
{
    struct cview *cv = o->family;
    if (!cv || cv->kind) return noErr;
    const struct ctl_kind *kind = kind_for_class(o->cls);
    if (kind) ctl_set_kind(o, kind);
    return noErr;
}

static void ask_for_features(struct hiobject *o)
{
    uint32_t event = ctl_event(kEventControlInitialize, o), features = 0;
    ctl_send(event, o);
    struct cview *cv = ctl_view(o);
    if (cv && carbon_event_get_param(event, kEventParamControlFeatures, typeUInt32, 4, &features)) cv->features |= features;
    carbon_event_release(event);
}

static int32_t view_host_initialize(struct hiobject *o, uint32_t event)
{
    struct cview *cv = o->family;
    if (!cv) return noErr;
    float f[4];
    int16_t q[4];
    if (carbon_event_get_param(event, kEventParamBounds, typeHIRect, 16, f) && f[2] >= 0) {
        cv->frame = NSMakeRect(f[0], f[1], f[2], f[3]);
    } else if (carbon_event_get_param(event, kEventParamBounds, typeQDRectangle, 8, q)) {
        cv->frame = ctl_rect_from_qd(q);
    }
    if (o->cls->construct) ask_for_features(o);
    return noErr;
}

struct hiobject *ctl_new(const struct ctl_kind *kind, const CGRect *frame, int visible)
{
    ctl_ensure();
    struct cview *cv = calloc(1, sizeof(*cv));
    cv->active = 1;
    cv->enabled = 1;
    cv->drawing = 1;
    cv->text_truncation = -1;
    cv->visible = visible;
    if (frame) cv->frame = *frame;
    struct hiobject *o = hiobject_new(ctl_class_for_kind(kind), HI_VIEW, cv, 0);
    attach_object(o, cv);
    ctl_set_kind(o, kind);
    return o;
}

static void window_forgets(struct cwindow *w, struct hiobject *v)
{
    if (!w) return;
    if (w->focus_view == v) {
        w->focus_view = NULL;
        w->focus_part = 0;
    }
    if (w->root_control == v) w->root_control = NULL;
    if (w->framed && w->content_view == v) w->content_view = w->root_view;
    if (w->framed && w->root_view == v) w->root_view = w->content_view = NULL;
    if (w->default_button == v->ref) w->default_button = 0;
    if (w->cancel_button == v->ref) w->cancel_button = 0;
}

static void set_window(struct hiobject *v, uint32_t window)
{
    struct cview *cv = v->family;
    if (!cv) return;
    if (cv->window && cv->window != window) window_forgets(carbon_window(cv->window), v);
    cv->window = window;
    for (int k = 0; k < cv->nsubviews; ++k) set_window(cv->subviews[k], window);
}

enum { VISIBLE_ONLY = 1, BACK_FIRST = 2 };

static void collect(struct hiobject *v, struct hiobject ***list, int *n, int *cap, int how)
{
    struct cview *cv = ctl_view(v);
    if (!cv || ((how & VISIBLE_ONLY) && !cv->visible)) return;
    if (*n == *cap) {
        *cap = *cap ? *cap * 2 : 16;
        *list = realloc(*list, (size_t)*cap * sizeof(**list));
    }
    (*list)[(*n)++] = v;
    for (int k = 0; k < cv->nsubviews; ++k)
        collect(cv->subviews[(how & BACK_FIRST) ? k : cv->nsubviews - 1 - k], list, n, cap, how);
}

static void notify_window(struct hiobject *v, uint32_t old, uint32_t now)
{
    struct hiobject **list = NULL;
    int n = 0, cap = 0;
    if (old == now) return;
    collect(v, &list, &n, &cap, 0);
    for (int k = 0; k < n; ++k) hiobject_retain(list[k]);
    for (int k = 0; k < n; ++k) {
        uint32_t event = ctl_event(kEventControlOwningWindowChanged, list[k]);
        carbon_event_set_param(event, kEventParamControlOriginalOwningWindow, typeWindowRef, 4, &old);
        carbon_event_set_param(event, kEventParamControlCurrentOwningWindow, typeWindowRef, 4, &now);
        ctl_send_to_all(event, list[k]);
        carbon_event_release(event);
    }
    for (int k = 0; k < n; ++k) hiobject_release(list[k]);
    free(list);
}

static void notify_shown(struct hiobject *v, int again)
{
    struct hiobject **list = NULL;
    int n = 0, cap = 0;
    collect(v, &list, &n, &cap, VISIBLE_ONLY);
    for (int k = 0; k < n; ++k) hiobject_retain(list[k]);
    for (int k = 0; k < n; ++k) {
        struct cview *cv = ctl_view(list[k]);
        if (!cv || (cv->was_shown && !again)) continue;
        cv->was_shown = 1;
        ctl_notify_simple(kEventControlVisibilityChanged, list[k]);
    }
    for (int k = 0; k < n; ++k) hiobject_release(list[k]);
    free(list);
}

static void notify_hidden(struct hiobject *v, int hide)
{
    struct hiobject **list = NULL;
    int n = 0, cap = 0;
    collect(v, &list, &n, &cap, VISIBLE_ONLY | BACK_FIRST);
    if (hide) ((struct cview *)v->family)->visible = 0;
    for (int k = 0; k < n; ++k) hiobject_retain(list[k]);
    for (int k = n - 1; k >= 0; --k) {
        struct cview *cv = ctl_view(list[k]);
        if (cv) cv->was_shown = 0;
        ctl_notify_simple(kEventControlVisibilityChanged, list[k]);
    }
    for (int k = 0; k < n; ++k) hiobject_release(list[k]);
    free(list);
}

void ctl_window_shown(struct cwindow *w, int shown)
{
    if (!w->root_view || !carbon_window_is_compositing(w)) return;
    if (shown) notify_shown(w->root_view, 1);
    else notify_hidden(w->root_view, 0);
}

int ctl_on_screen(struct hiobject *v)
{
    struct cwindow *w = ctl_window(v);
    return w && (w->visible || !carbon_window_is_compositing(w)) && ctl_eff_visible(v);
}

int32_t ctl_remove(struct hiobject *v)
{
    struct cview *cv = ctl_view(v);
    if (!cv) return errUnknownControl;
    if (cv->role != ROLE_VIEW) return paramErr;
    if (!cv->superview) return noErr;
    uint32_t old = cv->window;
    ctl_remove_from_superview(v, 1);
    if (!ctl_view(v)) return noErr;
    set_window(v, 0);
    notify_window(v, old, 0);
    return noErr;
}

struct hiobject *ctl_root_control(struct cwindow *w, int make)
{
    if (!w) return NULL;
    if (carbon_window_is_compositing(w)) return w->content_view;
    if (w->root_control || !make || !w->content_view) return w->root_control;
    CGRect all = CGRectMake(-32768, -32768, 65535, 65535);
    struct hiobject *root = ctl_new(&ctl_kind_user_pane, &all, 1);
    struct cview *cv = root->family;
    cv->role = ROLE_ROOT_CONTROL;
    cv->features |= F_EMBED;
    w->root_control = root;
    struct cview *content = w->content_view->family;
    content->subviews = realloc(content->subviews, (size_t)(content->nsubviews + 1) * sizeof(*content->subviews));
    content->subviews[content->nsubviews++] = root;
    cv->superview = w->content_view;
    carbon_target_set_parent(root->target, w->content_view->target);
    set_window(root, w->ref);
    return root;
}

int32_t ctl_place(struct hiobject *v, uint32_t window)
{
    struct cwindow *w = carbon_window(window);
    if (!w) return noErr;
    struct hiobject *container = ctl_root_control(w, 1);
    if (!container) return errNoRootControl;
    return ctl_embed(v, container);
}

void ctl_show_new(struct hiobject *v)
{
    struct cview *cv = ctl_view(v);
    if (!cv || !cv->visible) return;
    if (ctl_compositing(v)) ctl_mark(v, NULL, 1);
    else ctl_draw(v, 0);
}

int32_t ctl_create(uint32_t window, uint32_t rect, const struct ctl_kind *kind, struct hiobject **out)
{
    *out = NULL;
    if (window && !carbon_window(window)) return errInvalidWindowRef;
    CGRect frame = CGRectZero;
    if (rect) {
        int16_t r[4];
        for (int k = 0; k < 4; ++k) r[k] = (int16_t)gr16(rect + 2 * (uint32_t)k);
        frame = ctl_rect_from_qd(r);
    }
    struct hiobject *v = ctl_new(kind, &frame, 1);
    *out = v;
    return noErr;
}

int ctl_contains(struct hiobject *ancestor, struct hiobject *v)
{
    for (struct hiobject *k = v; k; k = ((struct cview *)k->family)->superview) {
        if (k == ancestor) return 1;
        if (!k->family) break;
    }
    return 0;
}

int ctl_index_of(struct hiobject *v)
{
    struct cview *cv = ctl_view(v);
    struct cview *parent = cv ? ctl_view(cv->superview) : NULL;
    if (!parent) return -1;
    for (int k = 0; k < parent->nsubviews; ++k) {
        if (parent->subviews[k] == v) return k;
    }
    return -1;
}

static void forget_focus_in(struct hiobject *v)
{
    struct cwindow *w = ctl_window(v);
    if (w && w->focus_view && ctl_contains(v, w->focus_view)) {
        w->focus_view = NULL;
        w->focus_part = 0;
    }
}

void ctl_remove_from_superview(struct hiobject *v, int events)
{
    struct cview *cv = v->family;
    struct hiobject *super = cv ? cv->superview : NULL;
    struct cview *parent = super ? super->family : NULL;
    if (!parent) return;
    if (events && ctl_view(super)) {
        uint32_t event = ctl_event(kEventControlRemovingSubControl, super);
        carbon_event_set_param(event, kEventParamControlSubControl, typeControlRef, 4, &v->ref);
        ctl_send_to_all(event, super);
        carbon_event_release(event);
    }
    cv = v->family;
    parent = super->family;
    if (!cv || !parent || cv->superview != super) return;
    CGRect area = CGRectNull;
    struct cwindow *w = carbon_window(cv->window);
    if (events && w && carbon_window_is_compositing(w) && ctl_eff_visible(v)) area = ctl_visible_window_rect(v);
    for (int k = 0; k < parent->nsubviews; ++k) {
        if (parent->subviews[k] == v) {
            memmove(parent->subviews + k, parent->subviews + k + 1,
                    (size_t)(parent->nsubviews - k - 1) * sizeof(*parent->subviews));
            parent->nsubviews--;
            break;
        }
    }
    forget_focus_in(v);
    cv->superview = NULL;
    carbon_target_set_parent(v->target, 0);
    if (w && !CGRectIsNull(area)) ctl_mark_window_rect(w, area);
    if (parent->kind && parent->kind->changed && !parent->dying) parent->kind->changed(super, CHANGE_SUBVIEWS);
}

int32_t ctl_embed(struct hiobject *c, struct hiobject *container)
{
    struct cview *cv = ctl_view(c), *parent = ctl_view(container);
    if (!cv || !parent || cv->dying || parent->dying) return errUnknownControl;
    if (c == container) return errCantEmbedIntoSelf;
    if (cv->role != ROLE_VIEW) return errCantEmbedRoot;
    if (!(parent->features & F_EMBED)) return errControlIsNotEmbedder;
    if (ctl_contains(c, container)) return errCantEmbedIntoSelf;
    struct cwindow *pw = carbon_window(parent->window);
    if (parent->role == ROLE_CONTENT_VIEW && pw && !carbon_window_is_compositing(pw)) return errNeedsCompositedWindow;
    if (cv->superview) ctl_remove_from_superview(c, 1);
    cv = ctl_view(c);
    parent = ctl_view(container);
    if (!cv || !parent) return errUnknownControl;
    parent->subviews = realloc(parent->subviews, (size_t)(parent->nsubviews + 1) * sizeof(*parent->subviews));
    parent->subviews[parent->nsubviews++] = c;
    cv->superview = container;
    carbon_target_set_parent(c->target, container->target);
    uint32_t old = cv->window, now = parent->window;
    set_window(c, now);
    if (old != now && ctl_on_screen(c)) notify_shown(c, 0);
    if (!ctl_view(c) || !ctl_view(container)) return noErr;
    uint32_t event = ctl_event(kEventControlAddedSubControl, container);
    carbon_event_set_param(event, kEventParamControlSubControl, typeControlRef, 4, &c->ref);
    ctl_send_to_all(event, container);
    carbon_event_release(event);
    if (ctl_view(c)) notify_window(c, old, now);
    parent = ctl_view(container);
    if (parent && parent->kind && parent->kind->changed) parent->kind->changed(container, CHANGE_SUBVIEWS);
    struct cwindow *w = ctl_window(c);
    if (w && carbon_window_is_compositing(w) && ctl_eff_visible(c)) ctl_mark_subtree(c, NULL, 1);
    return noErr;
}

void carbon_views_create(struct cwindow *w)
{
    ctl_ensure();
    struct hiobject *root = ctl_new(&ctl_kind_view, NULL, 1);
    struct cview *rv = root->family;
    rv->role = ROLE_ROOT_VIEW;
    rv->window = w->ref;
    carbon_target_set_parent(root->target, w->target);
    struct hiobject *content = ctl_new(&content_kind, NULL, 1);
    struct cview *cv = content->family;
    cv->role = ROLE_CONTENT_VIEW;
    cv->window = w->ref;
    cv->signature = kHIViewWindowContentID.signature;
    cv->id = kHIViewWindowContentID.id;
    rv->subviews = calloc(1, sizeof(*rv->subviews));
    rv->subviews[0] = content;
    rv->nsubviews = 1;
    cv->superview = root;
    carbon_target_set_parent(content->target, root->target);
    w->root_view = root;
    w->content_view = content;
}

struct hiobject *ctl_canvas(struct cwindow *w) { return w->framed ? w->root_view : w->content_view; }

static struct hiobject *find_content(struct hiobject *v)
{
    struct cview *cv = ctl_view(v);
    if (!cv) return NULL;
    if (cv->signature == kHIViewWindowContentID.signature && cv->id == kHIViewWindowContentID.id) return v;
    for (int k = 0; k < cv->nsubviews; ++k) {
        struct hiobject *hit = find_content(cv->subviews[k]);
        if (hit) return hit;
    }
    return NULL;
}

int carbon_views_adopt(struct cwindow *w, struct hiobject *frame)
{
    struct cview *cv = ctl_view(frame);
    if (!cv || cv->role != ROLE_VIEW || cv->superview || cv->window) return 0;
    carbon_views_destroy(w);
    w->framed = 1;
    w->root_view = frame;
    w->content_view = find_content(frame);
    if (!w->content_view) w->content_view = frame;
    cv->role = ROLE_FRAME_VIEW;
    cv->visible = 1;
    carbon_target_set_parent(frame->target, w->target);
    set_window(frame, w->ref);
    notify_window(frame, 0, w->ref);
    return 1;
}

struct hiobject *ctl_window_part(struct cwindow *w, int32_t id, CGRect frame, int enabled)
{
    struct hiobject *v = w->part_views[id] ? ctl_live(w->part_views[id]) : NULL;
    if (!v) {
        v = ctl_new(id == kHIViewWindowGrowBoxID.id ? &grow_box_kind : &window_button_kind, &frame, 1);
        struct cview *cv = v->family;
        cv->role = ROLE_WINDOW_PART;
        cv->signature = 'wind';
        cv->id = id;
        cv->window = w->ref;
        cv->superview = w->root_view;
        carbon_target_set_parent(v->target, w->root_view->target);
        w->part_views[id] = v->ref;
    }
    struct cview *cv = v->family;
    if (!CGRectIsEmpty(frame)) cv->frame = frame;
    if (!enabled) cv->enabled = 0;
    return v;
}

void carbon_views_destroy(struct cwindow *w)
{
    struct hiobject *root = w->root_view;
    if (!root) return;
    w->destroying_views = 1;
    for (int k = 0; k < 8; ++k) {
        if (w->part_views[k]) hiobject_release(ctl_live(w->part_views[k]));
        w->part_views[k] = 0;
    }
    hiobject_release(root);
    w->root_view = NULL;
    w->content_view = NULL;
    w->root_control = NULL;
    w->focus_view = NULL;
    w->destroying_views = 0;
}

static void erase_and_invalidate(struct hiobject *v);

static void view_teardown(struct hiobject *o)
{
    struct cview *cv = o->family;
    if (!cv || cv->dying) return;
    struct cwindow *w = carbon_window(cv->window);
    if (w && !w->destroying_views && cv->visible && ctl_eff_visible(o) && w->visible) {
        if (carbon_window_is_compositing(w)) ctl_mark_window_rect(w, ctl_visible_window_rect(o));
        else erase_and_invalidate(o);
    }
    if (w && !w->destroying_views && ctl_on_screen(o)) notify_hidden(o, 1);
    cv->dying = 1;
    if (cv->superview) ctl_remove_from_superview(o, 1);
    while (cv->nsubviews > 0) {
        struct hiobject *sub = cv->subviews[cv->nsubviews - 1];
        int before = cv->nsubviews;
        if (w && !w->destroying_views && ctl_view(sub)) {
            uint32_t old = cv->window;
            hiobject_retain(sub);
            ctl_remove_from_superview(sub, 1);
            set_window(sub, 0);
            notify_window(sub, old, 0);
            hiobject_release(sub);
            hiobject_release(sub);
            continue;
        }
        hiobject_release(sub);
        if (cv->nsubviews == before && cv->subviews[before - 1] == sub) {
            struct cview *sc = sub->family;
            cv->nsubviews--;
            if (sc) {
                sc->superview = NULL;
                set_window(sub, 0);
            }
            carbon_target_set_parent(sub->target, 0);
        }
    }
    uint32_t event = ctl_event(kEventControlDispose, o);
    carbon_send(event, o->target, kEventTargetDontPropagate);
    carbon_event_release(event);
    if (cv->def_proc) ctl_cdef(o, MSG_DISPOSE, 0);
    if (cv->def_class) carbon_toolbox_class_release(cv->def_class);
    w = carbon_window(cv->window);
    window_forgets(w, o);
    if (cv->kind && cv->kind->dispose) cv->kind->dispose(o);
    ctl_areas_free(o);
    if (cv->title) CFRelease(cv->title);
    cv->title = NULL;
    for (int k = 0; k < cv->nproperties; ++k) free(cv->properties[k].bytes);
    free(cv->properties);
    cv->properties = NULL;
    cv->nproperties = 0;
    if (cv->image) CGImageRelease(cv->image);
    cv->image = NULL;
    if (cv->text_font) {
        CFTypeRef font = s32_cf_from_guest(cv->text_font);
        if (font) CFRelease(font);
        cv->text_font = 0;
    }
    free(cv->subviews);
    cv->subviews = NULL;
    wm_rgn_free(cv->needs_display);
    cv->needs_display = NULL;
}

uint32_t ctl_event(uint32_t kind, struct hiobject *v)
{
    uint32_t event = carbon_event_create(kEventClassControl, kind, nil);
    if (v) carbon_event_set_param(event, kEventParamDirectObject, typeControlRef, 4, &v->ref);
    return event;
}

int32_t ctl_send(uint32_t event, struct hiobject *v)
{
    if (!v || v->destroyed || !v->target) return eventNotHandledErr;
    return carbon_send(event, v->target, kEventTargetDontPropagate);
}

int32_t ctl_send_to_all(uint32_t event, struct hiobject *v)
{
    if (!v || v->destroyed || !v->target) return eventNotHandledErr;
    return carbon_send(event, v->target, kEventTargetDontPropagate | kEventTargetSendToAllHandlers);
}

int32_t ctl_notify(uint32_t event, struct hiobject *v)
{
    if (!v || v->destroyed || !v->target) return eventNotHandledErr;
    return carbon_send(event, v->target, 0);
}

static int handler_can_stop(uint32_t kind)
{
    return kind == kEventControlActivate || kind == kEventControlDeactivate || kind == kEventControlEnabledStateChanged;
}

void ctl_notify_simple(uint32_t kind, struct hiobject *v)
{
    uint32_t event = ctl_event(kind, v);
    if (handler_can_stop(kind)) ctl_send(event, v);
    else ctl_send_to_all(event, v);
    carbon_event_release(event);
}

int32_t ctl_cdef(struct hiobject *v, int16_t message, int32_t param)
{
    struct cview *cv = v ? v->family : NULL;
    if (!cv || !cv->def_proc) return 0;
    uint32_t args[4] = {(uint32_t)(int32_t)cv->variant, v->ref, (uint32_t)(int32_t)message, (uint32_t)param};
    if (ctl_tracing) s32_warn("controls: cdef %08x message %d param %08x", cv->def_proc, message, (uint32_t)param);
    return (int32_t)(uint32_t)cpu_call(cv->def_proc, args, 4);
}

int ctl_cdef_takes(struct hiobject *v, uint32_t feature)
{
    struct cview *cv = ctl_view(v);
    return cv && cv->def_proc && cv->new_messages && (!feature || (cv->features & feature));
}

int ctl_eff_visible(struct hiobject *v)
{
    for (struct hiobject *k = v; k; k = ((struct cview *)k->family)->superview) {
        struct cview *cv = k->family;
        if (!cv || !cv->visible) return 0;
        if (cv->role == ROLE_CONTENT_VIEW) return 1;
    }
    return 1;
}

int ctl_eff_active(struct hiobject *v)
{
    for (struct hiobject *k = v; k; k = ((struct cview *)k->family)->superview) {
        struct cview *cv = k->family;
        if (!cv || !cv->active) return 0;
        if (cv->role == ROLE_CONTENT_VIEW) return 1;
    }
    return 1;
}

int ctl_eff_enabled(struct hiobject *v)
{
    for (struct hiobject *k = v; k; k = ((struct cview *)k->family)->superview) {
        struct cview *cv = k->family;
        if (!cv || !cv->enabled) return 0;
        if (cv->role == ROLE_CONTENT_VIEW) return 1;
    }
    return 1;
}

int ctl_drawable(struct hiobject *v)
{
    struct cwindow *w = ctl_window(v);
    if (!w || !(w->visible || w->showing) || !ctl_eff_visible(v)) return 0;
    for (struct hiobject *k = v; k; k = ((struct cview *)k->family)->superview) {
        struct cview *cv = k->family;
        if (!cv || !cv->drawing) return 0;
    }
    return 1;
}

uint16_t ctl_get_hilite(struct hiobject *v)
{
    struct cview *cv = ctl_view(v);
    if (!cv) return 0;
    if (!ctl_eff_active(v)) return kControlInactivePart;
    if (!ctl_eff_enabled(v)) return kControlDisabledPart;
    return cv->hilite;
}

int ctl_window_active(struct hiobject *v)
{
    struct cwindow *w = ctl_window(v);
    return w && w->ref == carbon_active_window();
}

uint32_t ctl_theme_state(struct hiobject *v)
{
    struct cview *cv = ctl_view(v);
    if (!cv) return kThemeStateActive;
    if (!ctl_eff_enabled(v)) return kThemeStateUnavailable;
    if (!ctl_eff_active(v)) return kThemeStateInactive;
    if (cv->hilite && cv->hilite < 254) return kThemeStatePressed;
    return kThemeStateActive;
}

void ctl_rect_to_qd(CGRect r, int16_t out[4])
{
    if (CGRectIsNull(r)) {
        memset(out, 0, 8);
        return;
    }
    double top = floor(r.origin.y), left = floor(r.origin.x);
    double bottom = floor(r.origin.y + r.size.height), right = floor(r.origin.x + r.size.width);
    out[0] = (int16_t)fmax(-32768, fmin(32767, top));
    out[1] = (int16_t)fmax(-32768, fmin(32767, left));
    out[2] = (int16_t)fmax(-32768, fmin(32767, bottom));
    out[3] = (int16_t)fmax(-32768, fmin(32767, right));
}

CGRect ctl_rect_from_qd(const int16_t r[4])
{
    return CGRectMake(r[1], r[0], r[3] - r[1], r[2] - r[0]);
}

CGRect ctl_bounds(struct hiobject *v)
{
    struct cview *cv = ctl_view(v);
    if (!cv) return CGRectZero;
    return CGRectMake(cv->origin.x, cv->origin.y, cv->frame.size.width, cv->frame.size.height);
}

static CGPoint content_offset(struct cwindow *w)
{
    int16_t port[4], s[4];
    ctl_port_bounds(w->port, port);
    carbon_window_structure(w, s);
    return CGPointMake(w->guest[1] - s[1] - port[1], w->guest[0] - s[0] - port[0]);
}

CGPoint ctl_port_to_window(struct cwindow *w, CGPoint p)
{
    CGPoint o = content_offset(w);
    return CGPointMake(p.x + o.x, p.y + o.y);
}

CGPoint ctl_window_to_port(struct cwindow *w, CGPoint p)
{
    CGPoint o = content_offset(w);
    return CGPointMake(p.x - o.x, p.y - o.y);
}

CGPoint ctl_global_to_window(struct cwindow *w, double h, double v)
{
    double left = 0, top = 0;
    if (w) carbon_window_structure_origin(w, &left, &top);
    return CGPointMake(h - left, v - top);
}

CGPoint ctl_local_to_window(struct hiobject *v, CGPoint p)
{
    struct cview *cv = ctl_view(v);
    if (!cv) return p;
    if (ctl_noncomp_space(v)) {
        CGPoint port = CGPointMake(p.x + cv->frame.origin.x, p.y + cv->frame.origin.y);
        return ctl_port_to_window(carbon_window(cv->window), port);
    }
    CGPoint q = CGPointMake(p.x - cv->origin.x + cv->frame.origin.x, p.y - cv->origin.y + cv->frame.origin.y);
    return cv->superview ? ctl_local_to_window(cv->superview, q) : q;
}

CGPoint ctl_window_to_local(struct hiobject *v, CGPoint p)
{
    struct cview *cv = ctl_view(v);
    if (!cv) return p;
    if (ctl_noncomp_space(v)) {
        CGPoint port = ctl_window_to_port(carbon_window(cv->window), p);
        return CGPointMake(port.x - cv->frame.origin.x, port.y - cv->frame.origin.y);
    }
    CGPoint q = cv->superview ? ctl_window_to_local(cv->superview, p) : p;
    return CGPointMake(q.x - cv->frame.origin.x + cv->origin.x, q.y - cv->frame.origin.y + cv->origin.y);
}

CGPoint ctl_event_to_local(struct hiobject *v, CGPoint p)
{
    struct cview *cv = ctl_view(v);
    if (cv && ctl_noncomp_space(v)) return CGPointMake(p.x - cv->frame.origin.x, p.y - cv->frame.origin.y);
    return p;
}

CGPoint ctl_local_to_event(struct hiobject *v, CGPoint p)
{
    struct cview *cv = ctl_view(v);
    if (cv && ctl_noncomp_space(v)) return CGPointMake(p.x + cv->frame.origin.x, p.y + cv->frame.origin.y);
    return p;
}

CGPoint ctl_window_to_event(struct hiobject *v, CGPoint p)
{
    return ctl_local_to_event(v, ctl_window_to_local(v, p));
}

CGPoint ctl_event_to_window(struct hiobject *v, CGPoint p)
{
    return ctl_local_to_window(v, ctl_event_to_local(v, p));
}

CGRect ctl_window_rect(struct hiobject *v)
{
    struct cview *cv = ctl_view(v);
    if (!cv) return CGRectNull;
    CGPoint o = ctl_local_to_window(v, cv->origin);
    return CGRectMake(o.x, o.y, cv->frame.size.width, cv->frame.size.height);
}

CGRect ctl_visible_window_rect(struct hiobject *v)
{
    CGRect r = ctl_window_rect(v);
    struct cview *cv = ctl_view(v);
    if (!cv || ctl_noncomp_space(v)) return r;
    for (struct hiobject *k = cv->superview; k; k = ((struct cview *)k->family)->superview) {
        if (!k->family) break;
        r = CGRectIntersection(r, ctl_window_rect(k));
    }
    return r;
}

static void notify_bounds(struct hiobject *v, CGRect old, CGRect now)
{
    uint32_t attributes = 0;
    if (old.size.width != now.size.width || old.size.height != now.size.height) attributes |= kControlBoundsChangeSizeChanged;
    if (old.origin.x != now.origin.x || old.origin.y != now.origin.y) attributes |= kControlBoundsChangePositionChanged;
    uint32_t event = ctl_event(kEventControlBoundsChanged, v);
    carbon_event_set_param(event, kEventParamAttributes, typeUInt32, 4, &attributes);
    int16_t a[4], b[4];
    ctl_rect_to_qd(old, a);
    ctl_rect_to_qd(now, b);
    carbon_event_set_param(event, kEventParamOriginalBounds, typeQDRectangle, 8, a);
    carbon_event_set_param(event, kEventParamPreviousBounds, typeQDRectangle, 8, a);
    carbon_event_set_param(event, kEventParamCurrentBounds, typeQDRectangle, 8, b);
    ctl_send_to_all(event, v);
    carbon_event_release(event);
}

static void offset_embedded(struct hiobject *v, double dx, double dy)
{
    struct cview *cv = ctl_view(v);
    if (!cv) return;
    for (int k = 0; k < cv->nsubviews; ++k) {
        struct hiobject *sub = cv->subviews[k];
        struct cview *sc = ctl_view(sub);
        if (!sc) continue;
        CGRect old = sc->frame;
        sc->frame.origin.x += dx;
        sc->frame.origin.y += dy;
        offset_embedded(sub, dx, dy);
        notify_bounds(sub, old, sc->frame);
    }
}

static void set_frame(struct hiobject *v, CGRect frame, int toggles)
{
    struct cview *cv = ctl_view(v);
    if (!cv) return;
    if (frame.size.width < 0) frame.size.width = 0;
    if (frame.size.height < 0) frame.size.height = 0;
    CGRect old = cv->frame;
    toggles = toggles && ctl_toggles_visibility(v);
    if (toggles) ctl_notify_simple(kEventControlVisibilityChanged, v);
    if (!(cv = ctl_view(v))) return;
    if (CGRectEqualToRect(old, frame)) {
        if (toggles) ctl_notify_simple(kEventControlVisibilityChanged, v);
        return;
    }
    struct cwindow *w = carbon_window(cv->window);
    int comp = !w || carbon_window_is_compositing(w);
    int shown = w && w->visible && ctl_eff_visible(v) && (cv->role == ROLE_VIEW || cv->role == ROLE_FRAME_VIEW);
    if (shown && comp) ctl_mark_window_rect(w, ctl_visible_window_rect(v));
    if (shown && !comp) erase_and_invalidate(v);
    cv->frame = frame;
    if (!comp && cv->role == ROLE_VIEW) offset_embedded(v, frame.origin.x - old.origin.x, frame.origin.y - old.origin.y);
    notify_bounds(v, old, frame);
    cv = ctl_view(v);
    if (!cv) return;
    if (cv->kind && cv->kind->changed) cv->kind->changed(v, CHANGE_FRAME);
    if (comp && w && CGPointEqualToPoint(old.origin, frame.origin)) {
        uint32_t event = ctl_event(kEventControlInvalidateForSizeChange, v);
        ctl_send(event, v);
        carbon_event_release(event);
    }
    if (shown && comp) ctl_mark_window_rect(w, ctl_visible_window_rect(v));
    if (toggles) ctl_notify_simple(kEventControlVisibilityChanged, v);
    if (shown && !comp) ctl_draw(v, 0);
    ctl_layout_frame_changed(v, old, frame);
}

void ctl_set_frame(struct hiobject *v, CGRect frame) { set_frame(v, frame, 0); }

void ctl_set_frame_hidden(struct hiobject *v, CGRect frame) { set_frame(v, frame, 1); }

void carbon_views_geometry(struct cwindow *w)
{
    struct cview *root = ctl_view(w->root_view), *content = ctl_view(w->content_view);
    if (!root || !content) return;
    int16_t s[4];
    carbon_window_structure(w, s);
    if (w->framed) {
        ctl_set_frame(w->root_view, CGRectMake(0, 0, s[3] - s[1], s[2] - s[0]));
        return;
    }
    root->frame = NSMakeRect(0, 0, s[3] - s[1], s[2] - s[0]);
    CGRect now = CGRectMake(w->guest[1] - s[1], w->guest[0] - s[0], w->guest[3] - w->guest[1], w->guest[2] - w->guest[0]);
    if (CGRectEqualToRect(content->frame, now)) return;
    CGRect old = content->frame;
    content->frame = now;
    if (w->views_placed || old.size.width || old.size.height) {
        notify_bounds(w->content_view, old, now);
        ctl_layout_frame_changed(w->content_view, old, now);
    }
    w->views_placed = 1;
}

static int32_t pin(struct cview *cv, int32_t value)
{
    if (value < cv->minimum) return cv->minimum;
    return value > cv->maximum ? cv->maximum : value;
}

static int redraws(struct hiobject *v, int enabled)
{
    struct cview *cv = ctl_view(v);
    if (!cv || !ctl_compositing(v) || cv->def_proc || cv->def_class) return 1;
    return cv->kind && cv->kind != &ctl_kind_view && cv->kind != &content_kind && (enabled || cv->kind != &ctl_kind_user_pane);
}

static void value_changed(struct hiobject *v, int what)
{
    struct cview *cv = ctl_view(v);
    if (!cv) return;
    if (cv->kind && cv->kind->changed) cv->kind->changed(v, what);
    ctl_notify_simple(kEventControlValueFieldChanged, v);
    cv = ctl_view(v);
    if (!cv) return;
    if (cv->superview && cv->def_proc == 0) {
        struct cview *parent = ctl_view(cv->superview);
        if (parent && parent->def_proc && parent->new_messages && (parent->features & F_EMBED))
            ctl_cdef(cv->superview, MSG_SUB_VALUE_CHANGED, (int32_t)v->ref);
    }
    if (redraws(v, 0)) ctl_changed(v, cv->kind && cv->kind->indicator && what == CHANGE_VALUE ? kDrawControlIndicatorOnly : 0);
    if (ctl_view(v)) ctl_radio_changed(v);
}

void ctl_set_value(struct hiobject *v, int32_t value)
{
    struct cview *cv = ctl_view(v);
    if (!cv) return;
    value = pin(cv, value);
    if (value == cv->value) return;
    cv->value = value;
    value_changed(v, CHANGE_VALUE);
}

void ctl_set_range(struct hiobject *v, int32_t value, int32_t minimum, int32_t maximum)
{
    struct cview *cv = ctl_view(v);
    if (!cv) return;
    int changed = cv->minimum != minimum || cv->maximum != maximum;
    cv->minimum = minimum;
    cv->maximum = maximum;
    value = pin(cv, value);
    changed |= value != cv->value;
    cv->value = value;
    if (changed) value_changed(v, CHANGE_RANGE);
}

void ctl_set_minimum(struct hiobject *v, int32_t value)
{
    struct cview *cv = ctl_view(v);
    if (cv) ctl_set_range(v, cv->value, value, cv->maximum);
}

void ctl_set_maximum(struct hiobject *v, int32_t value)
{
    struct cview *cv = ctl_view(v);
    if (cv) ctl_set_range(v, cv->value, cv->minimum, value);
}

void ctl_set_view_size(struct hiobject *v, int32_t value)
{
    struct cview *cv = ctl_view(v);
    if (!cv || cv->view_size == value) return;
    cv->view_size = value;
    value_changed(v, CHANGE_RANGE);
}

int ctl_toggles_visibility(struct hiobject *v)
{
    struct cview *cv = ctl_view(v);
    struct cwindow *w = cv ? carbon_window(cv->window) : NULL;
    return w && !carbon_window_is_compositing(w) && cv->visible;
}

void ctl_set_title(struct hiobject *v, CFStringRef title)
{
    struct cview *cv = ctl_view(v);
    if (!cv) return;
    if (!title) title = CFSTR("");
    int same = cv->title && CFEqual(cv->title, title);
    if (!same) {
        CFStringRef copy = CFStringCreateCopy(NULL, title);
        if (cv->title) CFRelease(cv->title);
        cv->title = copy;
        if (cv->kind && cv->kind->changed) cv->kind->changed(v, CHANGE_TITLE);
    }
    int toggles = ctl_toggles_visibility(v);
    if (toggles) ctl_notify_simple(kEventControlVisibilityChanged, v);
    ctl_notify_simple(kEventControlTitleChanged, v);
    if (toggles) ctl_notify_simple(kEventControlVisibilityChanged, v);
    if ((!same || toggles) && redraws(v, 0)) ctl_changed(v, 0);
}

static void erase_and_invalidate(struct hiobject *v)
{
    struct cwindow *w = ctl_window(v);
    if (!w || !w->visible) return;
    struct qrgn *area = wm_rgn_new();
    if (ctl_region(v, kControlStructureMetaPart, area) == noErr) {
        ctl_erase_region(w->port, area);
        carbon_window_inval_local(w, area);
    }
    wm_rgn_free(area);
}

void ctl_set_visible(struct hiobject *v, int visible, int draw)
{
    struct cview *cv = ctl_view(v);
    if (!cv || !cv->visible == !visible) return;
    struct cwindow *w = carbon_window(cv->window);
    int comp = !w || carbon_window_is_compositing(w);
    if (w && cv->role == ROLE_WINDOW_PART) carbon_window_part_shown(w, cv->id, visible);
    if (!visible) {
        int shown = ctl_on_screen(v);
        if (w && w->visible && ctl_eff_visible(v)) {
            if (comp) ctl_mark_window_rect(w, ctl_visible_window_rect(v));
            else if (draw) erase_and_invalidate(v);
        }
        if (shown) notify_hidden(v, 1);
        else cv->visible = 0;
        return;
    }
    cv->visible = 1;
    if (ctl_on_screen(v)) notify_shown(v, 1);
    if (!ctl_view(v) || !w || !ctl_eff_visible(v)) return;
    if (comp) ctl_mark_subtree(v, NULL, 1);
    else if (draw) ctl_draw(v, 0);
}

static void state_change(struct hiobject *v, int which, int on)
{
    struct cview *cv = ctl_view(v);
    if (!cv) return;
    int *flag = which ? &cv->enabled : &cv->active;
    if (!*flag == !on) return;
    struct hiobject **list = NULL;
    int n = 0, cap = 0;
    collect(v, &list, &n, &cap, 0);
    int *before = calloc((size_t)(n ? n : 1), sizeof(int));
    for (int k = 0; k < n; ++k) before[k] = which ? ctl_eff_enabled(list[k]) : ctl_eff_active(list[k]);
    for (int k = 0; k < n; ++k) hiobject_retain(list[k]);
    *flag = on ? 1 : 0;
    for (int k = 0; k < n; ++k) {
        struct hiobject *x = list[k];
        if (!ctl_view(x)) continue;
        int now = which ? ctl_eff_enabled(x) : ctl_eff_active(x);
        if (now == before[k]) continue;
        if (which) {
            ctl_notify_simple(kEventControlEnabledStateChanged, x);
        } else {
            struct cview *xc = ctl_view(x);
            if (xc && xc->kind && xc->kind->changed) xc->kind->changed(x, CHANGE_STATE);
            ctl_notify_simple(now ? kEventControlActivate : kEventControlDeactivate, x);
        }
        if (redraws(x, which)) {
            struct cwindow *w = ctl_window(x);
            if (w && carbon_window_is_compositing(w)) ctl_mark(x, NULL, 1);
            else ctl_draw(x, kDrawControlEntireControl);
        }
    }
    for (int k = 0; k < n; ++k) hiobject_release(list[k]);
    free(before);
    free(list);
}

void ctl_set_active(struct hiobject *v, int active) { state_change(v, 0, active); }

void ctl_set_enabled(struct hiobject *v, int enabled) { state_change(v, 1, enabled); }

void ctl_hilite(struct hiobject *v, int part)
{
    struct cview *cv = ctl_view(v);
    if (!cv) return;
    if (part == kControlInactivePart) {
        ctl_set_active(v, 0);
        return;
    }
    if (part == kControlDisabledPart) {
        ctl_set_enabled(v, 0);
        return;
    }
    ctl_set_active(v, 1);
    ctl_set_enabled(v, 1);
    cv = ctl_view(v);
    if (!cv || cv->hilite == (uint16_t)part) return;
    int16_t previous = (int16_t)cv->hilite, current = (int16_t)part;
    cv->hilite = (uint16_t)part;
    struct cwindow *w = carbon_window(cv->window);
    if (!w || carbon_window_is_compositing(w)) {
        uint32_t event = ctl_event(kEventControlHiliteChanged, v);
        carbon_event_set_param(event, kEventParamControlPreviousPart, typeControlPartCode, 2, &previous);
        carbon_event_set_param(event, kEventParamControlCurrentPart, typeControlPartCode, 2, &current);
        ctl_send_to_all(event, v);
        carbon_event_release(event);
    }
    if (redraws(v, 0)) ctl_changed(v, 0);
}

void ctl_changed(struct hiobject *v, int16_t part)
{
    struct cwindow *w = ctl_window(v);
    if (!w) return;
    if (carbon_window_is_compositing(w)) ctl_mark(v, NULL, 1);
    else ctl_draw(v, part);
}

void ctl_changed_later(struct hiobject *v, const CGRect *local)
{
    struct cwindow *w = ctl_window(v);
    if (!w) return;
    if (carbon_window_is_compositing(w)) {
        ctl_mark(v, local, 1);
        return;
    }
    if (!w->visible || !ctl_eff_visible(v)) return;
    struct qrgn *area = wm_rgn_new();
    if (local) {
        CGPoint origin = ctl_window_to_port(w, ctl_local_to_window(v, local->origin));
        int16_t q[4];
        ctl_rect_to_qd(CGRectMake(origin.x, origin.y, local->size.width, local->size.height), q);
        wm_rgn_rect(area, q);
        carbon_window_inval_local(w, area);
    } else if (ctl_region(v, kControlStructureMetaPart, area) == noErr) {
        carbon_window_inval_local(w, area);
    }
    wm_rgn_free(area);
}
