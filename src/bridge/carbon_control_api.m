#import "carbon_controls.h"

#include "../log.h"

#include <math.h>

uint32_t s32_collection_new(void);
void s32_collection_dispose(uint32_t ref);
int s32_collection_get(uint32_t ref, uint32_t tag, int32_t id, void *out, int32_t size, int32_t *actual);
void s32_collection_add(uint32_t ref, uint32_t tag, int32_t id, const void *data, int32_t size);
void ctl_new_control_kind(int16_t proc_id, const struct ctl_kind **kind, int16_t *variant);
void ctl_classic_init(struct hiobject *v, int16_t variant);

static struct hiobject *control(struct gcall *c, unsigned i) { return ctl_live(A(c, i)); }

static void invoke9(struct gcall *c)
{
    uint64_t result = c->args[9] ? cpu_call(c->args[9], c->args, 9) : 0;
    c->eax = (uint32_t)result;
}

static CGPoint point_arg(uint32_t value) { return CGPointMake((int16_t)(value >> 16), (int16_t)(value & 0xFFFF)); }

static void read_rect(uint32_t a, int16_t r[4])
{
    for (int k = 0; k < 4; ++k) r[k] = a ? (int16_t)gr16(a + 2 * (uint32_t)k) : 0;
}

static void write_rect(uint32_t a, const int16_t r[4])
{
    for (int k = 0; k < 4; ++k) gw16(a + 2 * (uint32_t)k, (uint16_t)r[k]);
}

CFStringRef ctl_mac_roman(const uint8_t *p, size_t n)
{
    CFStringRef s = CFStringCreateWithBytes(NULL, p, (CFIndex)n, kCFStringEncodingMacRoman, false);
    return s ? s : CFStringCreateWithCString(NULL, "", kCFStringEncodingMacRoman);
}

void ctl_pstring(CFStringRef s, uint8_t out[256])
{
    out[0] = 0;
    if (!s) return;
    CFIndex length = CFStringGetLength(s), used = 0;
    CFStringGetBytes(s, CFRangeMake(0, length), kCFStringEncodingMacRoman, '?', false, out + 1, 255, &used);
    out[0] = (uint8_t)(used > 255 ? 255 : used);
}

static CFStringRef pascal_arg(uint32_t a)
{
    if (!a) return CFStringCreateWithCString(NULL, "", kCFStringEncodingMacRoman);
    return ctl_mac_roman(g2h(a + 1), gr8(a));
}

uint32_t ctl_guest_call(const char *name, const uint32_t *args, int n, int *ok)
{
    uint32_t fn = bridge_lookup(name);
    if (ok) *ok = fn != 0;
    return fn ? (uint32_t)cpu_call(fn, args, (unsigned)n) : 0;
}

struct cdef_registration {
    int16_t res_id;
    uint32_t type;
    uint32_t value;
    uint32_t conversion;
};
static struct cdef_registration *cdefs;
static int ncdefs;

static struct cdef_registration *registered_cdef(int16_t res_id)
{
    for (int k = 0; k < ncdefs; ++k) {
        if (cdefs[k].res_id == res_id) return &cdefs[k];
    }
    return NULL;
}

static void apply_collection(struct hiobject *v, uint32_t collection)
{
    struct cview *cv = ctl_view(v);
    if (!cv || !collection) return;
    int16_t r[4];
    int32_t n;
    if (s32_collection_get(collection, kControlCollectionTagBounds, 0, r, 8, &n) && n == 8) cv->frame = ctl_rect_from_qd(r);
    int32_t value;
    if (s32_collection_get(collection, kControlCollectionTagMinimum, 0, &value, 4, &n) && n == 4) cv->minimum = value;
    if (s32_collection_get(collection, kControlCollectionTagMaximum, 0, &value, 4, &n) && n == 4) cv->maximum = value;
    if (s32_collection_get(collection, kControlCollectionTagValue, 0, &value, 4, &n) && n == 4) cv->value = value;
    if (s32_collection_get(collection, kControlCollectionTagViewSize, 0, &value, 4, &n) && n == 4) cv->view_size = value;
    uint32_t u;
    if (s32_collection_get(collection, kControlCollectionTagRefCon, 0, &u, 4, &n) && n == 4) cv->refcon = u;
    if (s32_collection_get(collection, kControlCollectionTagIDSignature, 0, &u, 4, &n) && n == 4) cv->signature = u;
    if (s32_collection_get(collection, kControlCollectionTagIDID, 0, &u, 4, &n) && n == 4) cv->id = (int32_t)u;
    if (s32_collection_get(collection, kControlCollectionTagCommand, 0, &u, 4, &n) && n == 4) cv->command = u;
    int16_t variant;
    if (s32_collection_get(collection, kControlCollectionTagVarCode, 0, &variant, 2, &n) && n == 2) cv->variant = variant;
    if (s32_collection_get(collection, kControlCollectionTagUnicodeTitle, 0, NULL, 0, &n) && n > 0) {
        uint16_t *units = malloc((size_t)n);
        s32_collection_get(collection, kControlCollectionTagUnicodeTitle, 0, units, n, &n);
        if (cv->title) CFRelease(cv->title);
        cv->title = CFStringCreateWithCharacters(NULL, units, n / 2);
        free(units);
    } else if (s32_collection_get(collection, kControlCollectionTagTitle, 0, NULL, 0, &n) && n > 0) {
        uint8_t *bytes = malloc((size_t)n);
        s32_collection_get(collection, kControlCollectionTagTitle, 0, bytes, n, &n);
        if (cv->title) CFRelease(cv->title);
        cv->title = ctl_mac_roman(bytes, (size_t)n);
        free(bytes);
    }
    if (cv->value > cv->maximum) cv->value = cv->maximum;
    if (cv->value < cv->minimum) cv->value = cv->minimum;
}

static int32_t init_cdef(struct hiobject *v, uint32_t proc, uint32_t collection)
{
    struct cview *cv = ctl_view(v);
    cv->def_proc = proc;
    cv->features = 0;
    int32_t status = ctl_cdef(v, MSG_INIT, (int32_t)collection);
    if (status != noErr) return status;
    if ((uint32_t)ctl_cdef(v, MSG_TEST_NEW_MSG_SUPPORT, 0) == kControlSupportsNewMessages) {
        cv->new_messages = 1;
        cv->features = (uint32_t)ctl_cdef(v, MSG_GET_FEATURES, 0);
    }
    return noErr;
}

static int32_t init_object_class(struct hiobject *v, uint32_t class_ref, uint32_t collection)
{
    struct cview *cv = ctl_view(v);
    if (!carbon_toolbox_class_install(class_ref, v->target)) return paramErr;
    cv->def_class = class_ref;
    cv->features = 0;
    uint32_t event = ctl_event(kEventControlInitialize, v);
    carbon_event_set_param(event, kEventParamInitCollection, typeCollection, 4, &collection);
    int32_t status = ctl_send(event, v);
    uint32_t features = 0;
    if (carbon_event_get_param(event, kEventParamControlFeatures, typeUInt32, 4, &features)) cv->features = features;
    carbon_event_release(event);
    return status == eventNotHandledErr ? noErr : status;
}

static void finish(struct hiobject *v, uint32_t window, int visible)
{
    struct cview *cv = ctl_view(v);
    if (!cv) return;
    cv->visible = 0;
    if (window) ctl_place(v, window);
    cv = ctl_view(v);
    if (!cv) return;
    cv->visible = visible;
    if (visible) ctl_show_new(v);
}

static struct hiobject *new_control(uint32_t window, const int16_t r[4], CFStringRef title, int visible, int16_t value,
                                    int16_t minimum, int16_t maximum, int16_t proc_id, uint32_t refcon)
{
    const struct ctl_kind *kind = NULL;
    int16_t variant = (int16_t)(proc_id & 15);
    struct cdef_registration *reg = registered_cdef((int16_t)(proc_id >> 4));
    if (!reg) ctl_new_control_kind(proc_id, &kind, &variant);
    if (!reg && !kind) return NULL;
    CGRect frame = ctl_rect_from_qd(r);
    struct hiobject *v = ctl_new(reg ? &ctl_kind_custom : kind, &frame, 0);
    struct cview *cv = ctl_view(v);
    cv->proc_id = proc_id;
    cv->value = value;
    cv->minimum = minimum;
    cv->maximum = maximum;
    cv->refcon = refcon;
    if (cv->title) CFRelease(cv->title);
    cv->title = CFStringCreateCopy(NULL, title);
    if (reg) {
        uint32_t collection = s32_collection_new();
        if (reg->conversion) {
            uint32_t rect = gmemdup(r, 8);
            uint8_t ptitle[256];
            ctl_pstring(title, ptitle);
            uint32_t gtitle = gmemdup(ptitle, 256);
            uint32_t args[9] = {rect, (uint32_t)(int32_t)value, (uint32_t)(visible != 0), (uint32_t)(int32_t)maximum,
                                (uint32_t)(int32_t)minimum, (uint32_t)(int32_t)proc_id, refcon, gtitle, collection};
            cpu_call(reg->conversion, args, 9);
            gfree(rect);
            gfree(gtitle);
        }
        cv->value = cv->minimum = cv->maximum = 0;
        cv->refcon = 0;
        CFRelease(cv->title);
        cv->title = CFSTR("");
        apply_collection(v, collection);
        int32_t status = reg->type == kControlDefObjectClass ? init_object_class(v, reg->value, collection)
                                                              : init_cdef(v, reg->value, collection);
        s32_collection_dispose(collection);
        if (status != noErr) {
            cv->def_proc = 0;
            hiobject_release(v);
            return NULL;
        }
    } else {
        cv->variant = variant;
        ctl_classic_init(v, variant);
        if (cv->value > cv->maximum) cv->value = cv->maximum;
        if (cv->value < cv->minimum) cv->value = cv->minimum;
    }
    cv->variant = variant;
    finish(v, window, visible);
    return v;
}

BRIDGE(b_NewControl)
{
    int16_t r[4];
    read_rect(A(c, 1), r);
    CFStringRef title = pascal_arg(A(c, 2));
    struct hiobject *v = new_control(A(c, 0), r, title, (uint8_t)A(c, 3), (int16_t)A(c, 4), (int16_t)A(c, 5),
                                     (int16_t)A(c, 6), (int16_t)A(c, 7), A(c, 8));
    CFRelease(title);
    R32(c, v ? v->ref : 0);
}

BRIDGE(b_GetNewControl)
{
    uint32_t h = carbon_get_resource('CNTL', (int16_t)A(c, 0));
    uint32_t p = h ? gr32(h) : 0;
    if (!p) {
        R32(c, 0);
        return;
    }
    int16_t r[4];
    read_rect(p, r);
    int16_t value = (int16_t)gr16(p + 8);
    int visible = gr8(p + 10) != 0;
    int16_t maximum = (int16_t)gr16(p + 12), minimum = (int16_t)gr16(p + 14), proc_id = (int16_t)gr16(p + 16);
    uint32_t refcon = gr32(p + 18);
    CFStringRef title = ctl_mac_roman(g2h(p + 23), gr8(p + 22));
    struct hiobject *v = new_control(A(c, 1), r, title, visible, value, minimum, maximum, proc_id, refcon);
    CFRelease(title);
    uint32_t release = bridge_lookup("_ReleaseResource");
    if (release) cpu_call(release, &h, 1);
    R32(c, v ? v->ref : 0);
}

BRIDGE(b_CreateCustomControl)
{
    if (A(c, 4)) gw32(A(c, 4), 0);
    struct cwindow *w = A(c, 0) ? carbon_window(A(c, 0)) : NULL;
    if ((A(c, 0) && !w) || !A(c, 2) || !A(c, 4)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    int16_t r[4];
    read_rect(A(c, 1), r);
    uint32_t type = gr32(A(c, 2)), value = gr32(A(c, 2) + 4);
    if (type != kControlDefProcPtr && type != kControlDefObjectClass) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    CGRect frame = ctl_rect_from_qd(r);
    struct hiobject *v = ctl_new(&ctl_kind_custom, &frame, 0);
    uint32_t collection = A(c, 3), made = 0;
    if (!collection) collection = made = s32_collection_new();
    apply_collection(v, collection);
    struct cview *cv = ctl_view(v);
    cv->frame = frame;
    int32_t status = type == kControlDefObjectClass ? init_object_class(v, value, collection) : init_cdef(v, value, collection);
    if (made) s32_collection_dispose(made);
    if (status != noErr) {
        cv->def_proc = 0;
        hiobject_release(v);
        R32(c, (uint32_t)status);
        return;
    }
    finish(v, A(c, 0), 1);
    gw32(A(c, 4), v->ref);
    R32(c, noErr);
}

BRIDGE(b_RegisterControlDefinition)
{
    int16_t id = (int16_t)A(c, 0);
    for (int k = 0; k < ncdefs; ++k) {
        if (cdefs[k].res_id == id) {
            cdefs[k] = cdefs[--ncdefs];
            break;
        }
    }
    if (A(c, 1)) {
        cdefs = realloc(cdefs, (size_t)(ncdefs + 1) * sizeof(*cdefs));
        cdefs[ncdefs++] = (struct cdef_registration){id, gr32(A(c, 1)), gr32(A(c, 1) + 4), A(c, 2)};
    }
    R32(c, noErr);
}

BRIDGE(b_SendControlMessage)
{
    struct hiobject *v = control(c, 0);
    if (!v) {
        R32(c, 0);
        return;
    }
    uint32_t event = ctl_event(kEventControlArbitraryMessage, v);
    int16_t message = (int16_t)A(c, 1);
    uint32_t param = A(c, 2);
    carbon_event_set_param(event, kEventParamControlMessage, typeSInt16, 2, &message);
    carbon_event_set_param(event, kEventParamControlParam, typeRefCon, 4, &param);
    int32_t result = 0;
    if (ctl_send(event, v) == noErr) carbon_event_get_param(event, kEventParamControlResult, typeSInt32, 4, &result);
    carbon_event_release(event);
    R32(c, (uint32_t)result);
}

BRIDGE(b_DisposeControl)
{
    struct hiobject *v = control(c, 0);
    if (!v) return;
    struct cview *cv = ctl_view(v);
    struct cwindow *w = carbon_window(cv->window);
    if (cv->role == ROLE_ROOT_CONTROL && w) {
        uint32_t kill = bridge_lookup("_KillControls");
        uint32_t window = w->ref;
        if (kill) cpu_call(kill, &window, 1);
        return;
    }
    hiobject_release(v);
}

static void kill_below(struct hiobject *v)
{
    struct cview *cv = ctl_view(v);
    while (cv && cv->nsubviews > 0) {
        struct hiobject *sub = cv->subviews[cv->nsubviews - 1];
        int before = cv->nsubviews;
        hiobject_release(sub);
        cv = ctl_view(v);
        if (cv && cv->nsubviews == before && cv->subviews[before - 1] == sub) ctl_remove_from_superview(sub, 1);
        cv = ctl_view(v);
    }
}

BRIDGE(b_KillControls)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) return;
    if (carbon_window_is_compositing(w)) {
        if (w->content_view) kill_below(w->content_view);
        return;
    }
    struct hiobject *root = w->root_control;
    if (!root) return;
    kill_below(root);
}

BRIDGE(b_CreateRootControl)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    if (carbon_window_is_compositing(w) || w->root_control) {
        if (A(c, 1)) gw32(A(c, 1), 0);
        R32(c, (uint32_t)errRootAlreadyExists);
        return;
    }
    struct hiobject *root = ctl_root_control(w, 1);
    if (A(c, 1)) gw32(A(c, 1), root ? root->ref : 0);
    R32(c, root ? noErr : (uint32_t)errNoRootControl);
}

BRIDGE(b_GetRootControl)
{
    struct cwindow *w = carbon_window(A(c, 0));
    struct hiobject *root = w ? ctl_root_control(w, 0) : NULL;
    if (A(c, 1)) gw32(A(c, 1), root ? root->ref : 0);
    R32(c, root ? noErr : (uint32_t)(w ? errNoRootControl : errInvalidWindowRef));
}

BRIDGE(b_EmbedControl)
{
    struct hiobject *v = control(c, 0), *container = control(c, 1);
    R32(c, (uint32_t)(v && container ? ctl_embed(v, container) : errUnknownControl));
}

static int rect_contains(CGRect outer, CGRect inner)
{
    return inner.origin.x >= outer.origin.x && inner.origin.y >= outer.origin.y &&
           inner.origin.x + inner.size.width <= outer.origin.x + outer.size.width &&
           inner.origin.y + inner.size.height <= outer.origin.y + outer.size.height;
}

static struct hiobject *deepest_embedder(struct hiobject *v, struct hiobject *skip, CGRect target)
{
    struct cview *cv = ctl_view(v);
    if (!cv || v == skip || !cv->visible || !(cv->features & F_EMBED)) return NULL;
    if (cv->role == ROLE_VIEW && !rect_contains(ctl_window_rect(v), target)) return NULL;
    for (int k = cv->nsubviews - 1; k >= 0; --k) {
        struct hiobject *inner = deepest_embedder(cv->subviews[k], skip, target);
        if (inner) return inner;
    }
    return v;
}

BRIDGE(b_AutoEmbedControl)
{
    struct hiobject *v = control(c, 0);
    struct cwindow *w = carbon_window(A(c, 1));
    if (!v || !w) {
        R32(c, (uint32_t)(v ? errInvalidWindowRef : errUnknownControl));
        return;
    }
    struct hiobject *root = ctl_root_control(w, 0);
    if (!root) {
        R32(c, (uint32_t)errNoRootControl);
        return;
    }
    struct cview *cv = ctl_view(v);
    CGRect target = ctl_window_rect(v);
    if (cv->window != w->ref) {
        CGPoint o = carbon_window_is_compositing(w) ? cv->frame.origin : ctl_port_to_window(w, cv->frame.origin);
        target = CGRectMake(o.x, o.y, cv->frame.size.width, cv->frame.size.height);
    }
    struct hiobject *container = deepest_embedder(root, v, target);
    R32(c, (uint32_t)ctl_embed(v, container ? container : root));
}

BRIDGE(b_GetSuperControl)
{
    struct hiobject *v = control(c, 0);
    struct cview *cv = ctl_view(v);
    uint32_t super = cv && cv->superview && cv->role != ROLE_ROOT_CONTROL ? cv->superview->ref : 0;
    if (cv && cv->role == ROLE_ROOT_CONTROL) super = 0;
    if (A(c, 1)) gw32(A(c, 1), super);
    R32(c, (uint32_t)(v ? noErr : errUnknownControl));
}

BRIDGE(b_CountSubControls)
{
    struct cview *cv = ctl_view(control(c, 0));
    if (A(c, 1)) gw16(A(c, 1), cv ? (uint16_t)cv->nsubviews : 0);
    R32(c, (uint32_t)(cv ? noErr : errUnknownControl));
}

BRIDGE(b_GetIndexedSubControl)
{
    struct cview *cv = ctl_view(control(c, 0));
    uint16_t index = (uint16_t)A(c, 1);
    if (!cv) {
        R32(c, (uint32_t)errUnknownControl);
        return;
    }
    if (index < 1 || index > cv->nsubviews) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (A(c, 2)) gw32(A(c, 2), cv->subviews[index - 1]->ref);
    R32(c, noErr);
}

BRIDGE(b_SetControlSupervisor)
{
    struct cview *cv = ctl_view(control(c, 0));
    if (!cv) {
        R32(c, (uint32_t)errUnknownControl);
        return;
    }
    cv->supervisor = A(c, 1) ? ctl_live(A(c, 1)) : NULL;
    R32(c, noErr);
}

static uint32_t short_range(int32_t v) { return (uint32_t)(int32_t)(int16_t)((v & 0x7fff) | (v < 0 ? 0x8000 : 0)); }

BRIDGE(b_GetControlValue)
{
    struct cview *cv = ctl_view(control(c, 0));
    R32(c, cv ? short_range(cv->value) : 0);
}
BRIDGE(b_GetControlMinimum)
{
    struct cview *cv = ctl_view(control(c, 0));
    R32(c, cv ? short_range(cv->minimum) : 0);
}
BRIDGE(b_GetControlMaximum)
{
    struct cview *cv = ctl_view(control(c, 0));
    R32(c, cv ? short_range(cv->maximum) : 0);
}
BRIDGE(b_GetControl32BitValue)
{
    struct cview *cv = ctl_view(control(c, 0));
    R32(c, cv ? (uint32_t)cv->value : 0);
}
BRIDGE(b_GetControl32BitMinimum)
{
    struct cview *cv = ctl_view(control(c, 0));
    R32(c, cv ? (uint32_t)cv->minimum : 0);
}
BRIDGE(b_GetControl32BitMaximum)
{
    struct cview *cv = ctl_view(control(c, 0));
    R32(c, cv ? (uint32_t)cv->maximum : 0);
}
BRIDGE(b_GetControlViewSize)
{
    struct cview *cv = ctl_view(control(c, 0));
    R32(c, cv ? (uint32_t)cv->view_size : 0);
}
BRIDGE(b_SetControlValue) { ctl_set_value(control(c, 0), (int16_t)A(c, 1)); }
BRIDGE(b_SetControlMinimum) { ctl_set_minimum(control(c, 0), (int16_t)A(c, 1)); }
BRIDGE(b_SetControlMaximum) { ctl_set_maximum(control(c, 0), (int16_t)A(c, 1)); }
BRIDGE(b_SetControl32BitValue) { ctl_set_value(control(c, 0), (int32_t)A(c, 1)); }
BRIDGE(b_SetControl32BitMinimum) { ctl_set_minimum(control(c, 0), (int32_t)A(c, 1)); }
BRIDGE(b_SetControl32BitMaximum) { ctl_set_maximum(control(c, 0), (int32_t)A(c, 1)); }
BRIDGE(b_SetControlViewSize) { ctl_set_view_size(control(c, 0), (int32_t)A(c, 1)); }

BRIDGE(b_SetControlTitle)
{
    struct hiobject *v = control(c, 0);
    if (!v) return;
    CFStringRef s = pascal_arg(A(c, 1));
    ctl_set_title(v, s);
    CFRelease(s);
}

BRIDGE(b_GetControlTitle)
{
    struct cview *cv = ctl_view(control(c, 0));
    uint8_t p[256];
    ctl_pstring(cv ? cv->title : NULL, p);
    if (A(c, 1)) memcpy(AP(c, 1), p, (size_t)p[0] + 1);
}

BRIDGE(b_SetControlTitleWithCFString)
{
    struct hiobject *v = control(c, 0);
    CFTypeRef s = s32_cf_from_guest(A(c, 1));
    if (!v) {
        R32(c, (uint32_t)errUnknownControl);
        return;
    }
    if (s && CFGetTypeID(s) != CFStringGetTypeID()) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    ctl_set_title(v, s);
    R32(c, noErr);
}

BRIDGE(b_CopyControlTitleAsCFString)
{
    struct cview *cv = ctl_view(control(c, 0));
    if (!cv) {
        if (A(c, 1)) gw32(A(c, 1), 0);
        R32(c, (uint32_t)errUnknownControl);
        return;
    }
    CFStringRef copy = CFStringCreateCopy(NULL, cv->title ? cv->title : CFSTR(""));
    if (A(c, 1)) gw32(A(c, 1), s32_cf_to_guest(copy));
    R32(c, noErr);
}

BRIDGE(b_HiliteControl) { ctl_hilite(control(c, 0), (uint16_t)A(c, 1)); }

BRIDGE(b_GetControlHilite) { R32(c, ctl_get_hilite(control(c, 0))); }

BRIDGE(b_IsControlHilited)
{
    uint16_t h = ctl_get_hilite(control(c, 0));
    R32(c, h >= 1 && h <= 253);
}

BRIDGE(b_ShowControl) { ctl_set_visible(control(c, 0), 1, 1); }
BRIDGE(b_HideControl) { ctl_set_visible(control(c, 0), 0, 1); }

BRIDGE(b_SetControlVisibility)
{
    struct hiobject *v = control(c, 0);
    if (!v) {
        R32(c, (uint32_t)errUnknownControl);
        return;
    }
    ctl_set_visible(v, (uint8_t)A(c, 1), (uint8_t)A(c, 2));
    R32(c, noErr);
}

BRIDGE(b_IsControlVisible)
{
    struct hiobject *v = control(c, 0);
    R32(c, v ? (uint32_t)(ctl_window(v) ? ctl_on_screen(v) : ctl_eff_visible(v)) : 0);
}

static void state_call(struct gcall *c, int which, int on)
{
    struct hiobject *v = control(c, 0);
    if (!v) {
        R32(c, (uint32_t)errUnknownControl);
        return;
    }
    if (which) ctl_set_enabled(v, on);
    else ctl_set_active(v, on);
    R32(c, noErr);
}

BRIDGE(b_ActivateControl) { state_call(c, 0, 1); }
BRIDGE(b_DeactivateControl) { state_call(c, 0, 0); }
BRIDGE(b_EnableControl) { state_call(c, 1, 1); }
BRIDGE(b_DisableControl) { state_call(c, 1, 0); }
BRIDGE(b_IsControlActive)
{
    struct hiobject *v = control(c, 0);
    R32(c, v ? (uint32_t)ctl_eff_active(v) : 0);
}
BRIDGE(b_IsControlEnabled)
{
    struct hiobject *v = control(c, 0);
    R32(c, v ? (uint32_t)ctl_eff_enabled(v) : 0);
}

BRIDGE(b_GetControlBounds)
{
    struct cview *cv = ctl_view(control(c, 0));
    int16_t r[4] = {0, 0, 0, 0};
    if (cv) ctl_rect_to_qd(cv->frame, r);
    if (A(c, 1)) write_rect(A(c, 1), r);
    R32(c, A(c, 1));
}

BRIDGE(b_SetControlBounds)
{
    struct hiobject *v = control(c, 0);
    if (!v || !A(c, 1)) return;
    int16_t r[4];
    read_rect(A(c, 1), r);
    ctl_set_frame(v, ctl_rect_from_qd(r));
}

BRIDGE(b_MoveControl)
{
    struct hiobject *v = control(c, 0);
    struct cview *cv = ctl_view(v);
    if (!cv) return;
    CGRect f = cv->frame;
    f.origin = CGPointMake((int16_t)A(c, 1), (int16_t)A(c, 2));
    ctl_set_frame_hidden(v, f);
}

BRIDGE(b_SizeControl)
{
    struct hiobject *v = control(c, 0);
    struct cview *cv = ctl_view(v);
    if (!cv) return;
    CGRect f = cv->frame;
    f.size = CGSizeMake((int16_t)A(c, 1), (int16_t)A(c, 2));
    ctl_set_frame_hidden(v, f);
}

BRIDGE(b_GetControlRegion)
{
    struct hiobject *v = control(c, 0);
    if (!v) {
        R32(c, (uint32_t)errUnknownControl);
        return;
    }
    struct qrgn *r = wm_rgn_new();
    int32_t status = ctl_region(v, (int16_t)A(c, 1), r);
    if (status == noErr) wm_rgn_write(A(c, 2), r);
    wm_rgn_free(r);
    R32(c, (uint32_t)status);
}

int ctl_optimal_known(struct hiobject *v, int16_t r[4], int16_t *baseline)
{
    struct cview *cv = ctl_view(v);
    ctl_rect_to_qd(cv->frame, r);
    *baseline = 0;
    uint32_t event = ctl_event(kEventControlGetOptimalBounds, v);
    int32_t status = ctl_send(event, v);
    if (status == noErr) {
        int16_t q[4];
        float f[4];
        if (carbon_event_get_param(event, kEventParamControlOptimalBounds, typeQDRectangle, 8, q)) {
            int16_t h = (int16_t)(q[2] - q[0]), w = (int16_t)(q[3] - q[1]);
            r[2] = (int16_t)(r[0] + h);
            r[3] = (int16_t)(r[1] + w);
        } else if (carbon_event_get_param(event, kEventParamControlOptimalBounds, typeHIRect, 16, f)) {
            r[2] = (int16_t)(r[0] + lround(f[3]));
            r[3] = (int16_t)(r[1] + lround(f[2]));
        }
        carbon_event_get_param(event, kEventParamControlOptimalBaselineOffset, typeSInt16, 2, baseline);
    }
    carbon_event_release(event);
    return status == noErr;
}

int32_t ctl_optimal(struct hiobject *v, int16_t r[4], int16_t *baseline)
{
    if (!ctl_view(v)) return errUnknownControl;
    ctl_optimal_known(v, r, baseline);
    return noErr;
}

BRIDGE(b_GetBestControlRect)
{
    struct hiobject *v = control(c, 0);
    int16_t r[4] = {0, 0, 0, 0}, baseline = 0;
    int32_t status = ctl_optimal(v, r, &baseline);
    if (A(c, 1)) write_rect(A(c, 1), r);
    if (A(c, 2)) gw16(A(c, 2), (uint16_t)baseline);
    R32(c, (uint32_t)status);
}

BRIDGE(b_SetControlID)
{
    struct cview *cv = ctl_view(control(c, 0));
    if (!cv || !A(c, 1)) {
        R32(c, (uint32_t)(cv ? paramErr : errUnknownControl));
        return;
    }
    cv->signature = gr32(A(c, 1));
    cv->id = (int32_t)gr32(A(c, 1) + 4);
    R32(c, noErr);
}

BRIDGE(b_GetControlID)
{
    struct cview *cv = ctl_view(control(c, 0));
    if (!cv || !A(c, 1)) {
        R32(c, (uint32_t)(cv ? paramErr : errUnknownControl));
        return;
    }
    gw32(A(c, 1), cv->signature);
    gw32(A(c, 1) + 4, (uint32_t)cv->id);
    R32(c, noErr);
}

BRIDGE(b_SetControlCommandID)
{
    struct cview *cv = ctl_view(control(c, 0));
    if (cv) cv->command = A(c, 1);
    R32(c, (uint32_t)(cv ? noErr : errUnknownControl));
}

BRIDGE(b_GetControlCommandID)
{
    struct cview *cv = ctl_view(control(c, 0));
    if (A(c, 1)) gw32(A(c, 1), cv ? cv->command : 0);
    R32(c, (uint32_t)(cv ? noErr : errUnknownControl));
}

BRIDGE(b_GetControlKind)
{
    struct hiobject *v = control(c, 0);
    if (!v || !A(c, 1)) {
        R32(c, (uint32_t)(v ? paramErr : errUnknownControl));
        return;
    }
    uint32_t buffer = gcalloc(1, 8);
    int32_t actual = 0;
    int32_t status = ctl_get_data(v, 0, kControlKindTag, buffer, 8, &actual);
    if (status == noErr) memcpy(AP(c, 1), g2h(buffer), 8);
    gfree(buffer);
    R32(c, (uint32_t)status);
}

BRIDGE(b_GetControlVariant)
{
    struct cview *cv = ctl_view(control(c, 0));
    R32(c, cv ? (uint32_t)(int32_t)cv->variant : 0);
}

BRIDGE(b_IsValidControlHandle) { R32(c, control(c, 0) != NULL); }

/* no control has colors of its own */
BRIDGE(b_GetAuxiliaryControlRecord)
{
    if (A(c, 1)) gw32(A(c, 1), 0);
    R32(c, 0);
}

BRIDGE(b_GetControlOwner)
{
    struct cview *cv = ctl_view(control(c, 0));
    R32(c, cv && carbon_window(cv->window) ? cv->window : 0);
}

BRIDGE(b_SetControlReference)
{
    struct cview *cv = ctl_view(control(c, 0));
    if (cv) cv->refcon = A(c, 1);
}

BRIDGE(b_GetControlReference)
{
    struct cview *cv = ctl_view(control(c, 0));
    R32(c, cv ? cv->refcon : 0);
}

BRIDGE(b_SetControlAction)
{
    struct cview *cv = ctl_view(control(c, 0));
    if (cv) cv->action = A(c, 1);
}

BRIDGE(b_GetControlAction)
{
    struct cview *cv = ctl_view(control(c, 0));
    R32(c, cv ? cv->action : 0);
}

BRIDGE(b_SetControlDataHandle)
{
    struct cview *cv = ctl_view(control(c, 0));
    if (cv) cv->data_handle = A(c, 1);
}

BRIDGE(b_GetControlDataHandle)
{
    struct cview *cv = ctl_view(control(c, 0));
    R32(c, cv ? cv->data_handle : 0);
}

static struct property *find_property(struct cview *cv, uint32_t creator, uint32_t tag)
{
    for (int k = 0; k < cv->nproperties; ++k) {
        struct property *p = &cv->properties[k];
        if (p->creator == creator && p->tag == tag && !(p->attributes & 0x80000000u)) return p;
    }
    return NULL;
}

BRIDGE(b_SetControlProperty)
{
    struct cview *cv = ctl_view(control(c, 0));
    if (!cv) {
        R32(c, (uint32_t)controlHandleInvalidErr);
        return;
    }
    uint32_t size = A(c, 3);
    struct property *p = find_property(cv, A(c, 1), A(c, 2));
    if (!p) {
        cv->properties = realloc(cv->properties, (size_t)(cv->nproperties + 1) * sizeof(*cv->properties));
        p = &cv->properties[cv->nproperties++];
        memset(p, 0, sizeof(*p));
        p->creator = A(c, 1);
        p->tag = A(c, 2);
    }
    free(p->bytes);
    p->bytes = malloc(size ? size : 1);
    if (size && A(c, 4)) memcpy(p->bytes, AP(c, 4), size);
    p->size = size;
    R32(c, noErr);
}

/* A program may still read its properties while the control is being disposed, when every other call finds it invalid:
   that is how handlers of kEventControlDispose find the object to delete. */
BRIDGE(b_GetControlProperty)
{
    struct cview *cv = ctl_view(hiobject_live(A(c, 0)));
    if (!cv) {
        R32(c, (uint32_t)controlHandleInvalidErr);
        return;
    }
    struct property *p = find_property(cv, A(c, 1), A(c, 2));
    if (!p) {
        R32(c, (uint32_t)controlPropertyNotFoundErr);
        return;
    }
    uint32_t size = A(c, 3);
    if (A(c, 4)) gw32(A(c, 4), p->size);
    if (A(c, 5)) memcpy(AP(c, 5), p->bytes, size < p->size ? size : p->size);
    R32(c, noErr);
}

BRIDGE(b_GetControlPropertySize)
{
    struct cview *cv = ctl_view(hiobject_live(A(c, 0)));
    struct property *p = cv ? find_property(cv, A(c, 1), A(c, 2)) : NULL;
    if (p && A(c, 3)) gw32(A(c, 3), p->size);
    R32(c, (uint32_t)(!cv ? controlHandleInvalidErr : p ? noErr : controlPropertyNotFoundErr));
}

BRIDGE(b_RemoveControlProperty)
{
    struct cview *cv = ctl_view(control(c, 0));
    if (!cv) {
        R32(c, (uint32_t)controlHandleInvalidErr);
        return;
    }
    struct property *p = find_property(cv, A(c, 1), A(c, 2));
    if (!p) {
        R32(c, (uint32_t)controlPropertyNotFoundErr);
        return;
    }
    free(p->bytes);
    int k = (int)(p - cv->properties);
    memmove(cv->properties + k, cv->properties + k + 1, (size_t)(cv->nproperties - k - 1) * sizeof(*cv->properties));
    cv->nproperties--;
    R32(c, noErr);
}

BRIDGE(b_GetControlPropertyAttributes)
{
    struct cview *cv = ctl_view(control(c, 0));
    struct property *p = cv ? find_property(cv, A(c, 1), A(c, 2)) : NULL;
    if (p && A(c, 3)) gw32(A(c, 3), p->attributes);
    R32(c, (uint32_t)(!cv ? controlHandleInvalidErr : p ? noErr : controlPropertyNotFoundErr));
}

BRIDGE(b_ChangeControlPropertyAttributes)
{
    struct cview *cv = ctl_view(control(c, 0));
    struct property *p = cv ? find_property(cv, A(c, 1), A(c, 2)) : NULL;
    if (p) p->attributes = (p->attributes | A(c, 3)) & ~A(c, 4) & 0x7FFFFFFFu;
    R32(c, (uint32_t)(!cv ? controlHandleInvalidErr : p ? noErr : controlPropertyNotFoundErr));
}

BRIDGE(b_GetControlDataSize)
{
    struct hiobject *v = control(c, 0);
    int32_t actual = 0;
    int32_t status = v ? ctl_get_data(v, (int16_t)A(c, 1), A(c, 2), 0, 0, &actual) : errUnknownControl;
    if (A(c, 3)) gw32(A(c, 3), status == noErr ? (uint32_t)actual : 0);
    R32(c, (uint32_t)status);
}

BRIDGE(b_GetControlData)
{
    struct hiobject *v = control(c, 0);
    if (!v) {
        if (carbon_nib_is_control(A(c, 0))) {
            R32(c, (uint32_t)errDataNotSupported);
            return;
        }
        R32(c, (uint32_t)errUnknownControl);
        return;
    }
    int32_t actual = 0;
    int32_t status = ctl_get_data(v, (int16_t)A(c, 1), A(c, 2), A(c, 4), (int32_t)A(c, 3), &actual);
    if (A(c, 5)) gw32(A(c, 5), (uint32_t)actual);
    R32(c, (uint32_t)status);
}

BRIDGE(b_SetControlData)
{
    struct hiobject *v = control(c, 0);
    if (!v) {
        if (carbon_nib_set_text(A(c, 0), A(c, 2), A(c, 3), A(c, 4))) {
            R32(c, noErr);
            return;
        }
        R32(c, (uint32_t)(carbon_nib_is_control(A(c, 0)) ? errDataNotSupported : errUnknownControl));
        return;
    }
    R32(c, (uint32_t)ctl_set_data(v, (int16_t)A(c, 1), A(c, 2), A(c, 4), (int32_t)A(c, 3)));
}

BRIDGE(b_GetControlFeatures)
{
    struct hiobject *v = control(c, 0);
    struct cview *cv = ctl_view(v);
    if (cv && cv->def_proc && cv->new_messages) cv->features = (uint32_t)ctl_cdef(v, MSG_GET_FEATURES, 0);
    if (A(c, 1)) gw32(A(c, 1), cv ? cv->features & ~(uint32_t)F_HIVIEW_ONLY : 0);
    R32(c, (uint32_t)(cv ? noErr : errUnknownControl));
}

BRIDGE(b_SetControlFontStyle)
{
    struct hiobject *v = control(c, 0);
    R32(c, (uint32_t)(v ? ctl_set_data(v, 0, kControlFontStyleTag, A(c, 1), 24) : errUnknownControl));
}

BRIDGE(b_DrawControls)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (w) ctl_draw_window(w);
}

BRIDGE(b_Draw1Control)
{
    struct hiobject *v = control(c, 0);
    struct cwindow *w = ctl_window(v);
    if (!v || !w) return;
    struct cview *cv = ctl_view(v);
    if (cv->role == ROLE_ROOT_CONTROL) {
        ctl_draw_window(w);
        return;
    }
    if (carbon_window_is_compositing(w)) {
        ctl_mark_subtree(v, NULL, 1);
        ctl_render(w, NULL);
        return;
    }
    ctl_draw(v, kDrawControlEntireControl);
}

BRIDGE(b_UpdateControls)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) return;
    struct qrgn *area = wm_rgn_new();
    if (A(c, 1)) wm_rgn_read(A(c, 1), area);
    else wm_vis_get(w->port, area);
    if (carbon_window_is_compositing(w)) {
        if (ctl_canvas(w)) ctl_mark_region(ctl_canvas(w), area, 1);
        ctl_render(w, NULL);
    } else {
        ctl_update(w, area);
    }
    wm_rgn_free(area);
}

BRIDGE(b_DrawControlInCurrentPort)
{
    struct hiobject *v = control(c, 0);
    if (v) ctl_draw_in_port(v, ctl_current_port());
}

BRIDGE(b_SetUpControlBackground)
{
    struct hiobject *v = control(c, 0);
    if (!v) {
        R32(c, (uint32_t)controlHandleInvalidErr);
        return;
    }
    ctl_setup_background(v, ctl_current_port(), (int16_t)A(c, 1), (uint8_t)A(c, 2));
    R32(c, noErr);
}

BRIDGE(b_SetUpControlTextColor)
{
    struct hiobject *v = control(c, 0);
    if (!v) {
        R32(c, (uint32_t)controlHandleInvalidErr);
        return;
    }
    ctl_setup_text_color(v, ctl_current_port(), (int16_t)A(c, 1), (uint8_t)A(c, 2));
    R32(c, noErr);
}

BRIDGE(b_SetControlColorProc)
{
    struct cview *cv = ctl_view(control(c, 0));
    if (!cv) {
        R32(c, (uint32_t)controlHandleInvalidErr);
        return;
    }
    cv->color_proc = A(c, 1);
    R32(c, noErr);
}

BRIDGE(b_TestControl)
{
    struct hiobject *v = control(c, 0);
    R32(c, v ? (uint32_t)(uint16_t)ctl_test(v, point_arg(A(c, 1)), 1) : 0);
}

static CGPoint event_point_to_window(struct cwindow *w, CGPoint p)
{
    if (!carbon_window_is_compositing(w)) return ctl_port_to_window(w, p);
    return ctl_canvas(w) ? ctl_local_to_window(ctl_canvas(w), p) : p;
}

BRIDGE(b_FindControl)
{
    struct cwindow *w = carbon_window(A(c, 1));
    int16_t part = 0;
    struct hiobject *hit = w ? ctl_find(w, event_point_to_window(w, point_arg(A(c, 0))), &part, 1, 0) : NULL;
    if (A(c, 2)) gw32(A(c, 2), hit ? hit->ref : 0);
    R32(c, hit ? (uint32_t)(uint16_t)part : 0);
}

BRIDGE(b_FindControlUnderMouse)
{
    struct cwindow *w = carbon_window(A(c, 1));
    int16_t part = 0;
    struct hiobject *hit = w ? ctl_find(w, event_point_to_window(w, point_arg(A(c, 0))), &part, 0, 1) : NULL;
    if (A(c, 2)) gw16(A(c, 2), hit ? (uint16_t)part : 0);
    R32(c, hit ? hit->ref : 0);
}

BRIDGE(b_TrackControl)
{
    struct hiobject *v = control(c, 0);
    uint32_t modifiers = carbon_input_state()->modifiers;
    R32(c, v ? (uint32_t)(uint16_t)ctl_handle_click(v, point_arg(A(c, 1)), modifiers, A(c, 2), 1) : 0);
}

BRIDGE(b_HandleControlClick)
{
    struct hiobject *v = control(c, 0);
    R32(c, v ? (uint32_t)(uint16_t)ctl_handle_click(v, point_arg(A(c, 1)), (uint16_t)A(c, 2), A(c, 3), 1) : 0);
}

BRIDGE(b_DragControl)
{
    struct hiobject *v = control(c, 0);
    struct cview *cv = ctl_view(v);
    struct cwindow *w = ctl_window(v);
    if (!cv || !w) return;
    if (cv->def_proc && ctl_cdef(v, MSG_DRAG, 0) != 0) return;
    CGPoint start = point_arg(A(c, 1));
    int16_t limit[4] = {-32767, -32767, 32767, 32767}, slop[4] = {-32767, -32767, 32767, 32767};
    if (A(c, 2)) read_rect(A(c, 2), limit);
    if (A(c, 3)) read_rect(A(c, 3), slop);
    int16_t axis = (int16_t)A(c, 4);
    struct qrgn *outline = wm_rgn_new();
    int16_t box[4];
    ctl_region(v, kControlStructureMetaPart, outline);
    wm_rgn_bounds(outline, box);
    wm_rgn_free(outline);
    CGPoint start_event = ctl_window_to_event(v, ctl_port_to_window(w, start));
    (void)start_event;
    hiobject_retain(v);
    int dh = 0, dv = 0;
    CGPoint at = start;
    for (;;) {
        struct track_event e;
        int kind = carbon_track_next(1, -1, 0, 0, &e);
        at = ctl_window_to_port(w, ctl_global_to_window(w, e.h, e.v));
        dh = (int)lround(at.x - start.x);
        dv = (int)lround(at.y - start.y);
        if (axis == hAxisOnly) dv = 0;
        if (axis == vAxisOnly) dh = 0;
        if (box[1] + dh < limit[1]) dh = limit[1] - box[1];
        if (box[3] + dh > limit[3]) dh = limit[3] - box[3];
        if (box[0] + dv < limit[0]) dv = limit[0] - box[0];
        if (box[2] + dv > limit[2]) dv = limit[2] - box[2];
        if (kind == TRACK_UP || kind == TRACK_RELEASED || !ctl_view(v)) break;
    }
    cv = ctl_view(v);
    if (cv && (dh || dv) && at.x >= slop[1] && at.x < slop[3] && at.y >= slop[0] && at.y < slop[2]) {
        CGRect f = cv->frame;
        f.origin.x += dh;
        f.origin.y += dv;
        ctl_set_frame(v, f);
    }
    hiobject_release(v);
}

BRIDGE(b_GetControlClickActivation)
{
    struct hiobject *v = control(c, 0);
    if (!v) {
        R32(c, (uint32_t)errUnknownControl);
        return;
    }
    uint32_t event = ctl_event(kEventControlGetClickActivation, v);
    CGPoint p = point_arg(A(c, 1));
    float f[2] = {(float)p.x, (float)p.y};
    carbon_event_set_param(event, kEventParamMouseLocation, typeHIPoint, 8, f);
    uint32_t modifiers = (uint16_t)A(c, 2);
    carbon_event_set_param(event, kEventParamKeyModifiers, typeUInt32, 4, &modifiers);
    uint32_t result = kActivateAndIgnoreClick;
    if (ctl_send(event, v) == noErr)
        carbon_event_get_param(event, kEventParamClickActivation, typeClickActivationResult, 4, &result);
    carbon_event_release(event);
    if (A(c, 3)) gw32(A(c, 3), result);
    R32(c, noErr);
}

BRIDGE(b_HandleControlSetCursor)
{
    struct hiobject *v = control(c, 0);
    if (!v) {
        R32(c, (uint32_t)errUnknownControl);
        return;
    }
    uint32_t event = ctl_event(kEventControlSetCursor, v);
    CGPoint p = point_arg(A(c, 1));
    float f[2] = {(float)p.x, (float)p.y};
    carbon_event_set_param(event, kEventParamMouseLocation, typeHIPoint, 8, f);
    uint32_t modifiers = (uint16_t)A(c, 2);
    carbon_event_set_param(event, kEventParamKeyModifiers, typeUInt32, 4, &modifiers);
    int32_t status = ctl_send(event, v);
    carbon_event_release(event);
    if (A(c, 3)) gw8(A(c, 3), status == noErr);
    R32(c, noErr);
}

BRIDGE(b_GetKeyboardFocus)
{
    struct cwindow *w = carbon_window(A(c, 0));
    struct hiobject *v = ctl_focus_of(w);
    if (A(c, 1)) gw32(A(c, 1), v ? v->ref : 0);
    R32(c, (uint32_t)(w ? noErr : errInvalidWindowRef));
}

BRIDGE(b_SetKeyboardFocus)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    struct hiobject *v = control(c, 1);
    if (!v) {
        R32(c, (uint32_t)errUnknownControl);
        return;
    }
    R32(c, (uint32_t)ctl_set_focus(w, v, (int16_t)A(c, 2), ctl_focus_everything_default()));
}

BRIDGE(b_ClearKeyboardFocus)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    if (!carbon_window_is_compositing(w) && !w->root_control) {
        R32(c, (uint32_t)errNoRootControl);
        return;
    }
    struct hiobject *v = ctl_focus_of(w);
    if (v) ctl_set_focus(w, v, kControlFocusNoPart, 0);
    R32(c, noErr);
}

static void advance(struct gcall *c, int backward)
{
    struct cwindow *w = carbon_window(A(c, 0));
    if (!w) {
        R32(c, (uint32_t)errInvalidWindowRef);
        return;
    }
    if (carbon_window_is_compositing(w)) {
        R32(c, (uint32_t)errCouldntSetFocus);
        return;
    }
    if (!w->root_control) {
        R32(c, (uint32_t)errNoRootControl);
        return;
    }
    R32(c, (uint32_t)ctl_advance_focus(w->root_control, backward, 0, 1));
}

BRIDGE(b_AdvanceKeyboardFocus) { advance(c, 0); }
BRIDGE(b_ReverseKeyboardFocus) { advance(c, 1); }

BRIDGE(b_HandleControlKey)
{
    struct hiobject *v = control(c, 0);
    struct cview *cv = ctl_view(v);
    if (!cv) {
        R32(c, 0);
        return;
    }
    int16_t code = (int16_t)A(c, 1), ch = (int16_t)A(c, 2);
    uint16_t modifiers = (uint16_t)A(c, 3);
    if (cv->def_proc) {
        if (ctl_cdef_takes(v, F_FOCUS)) {
            uint32_t rec = gcalloc(1, 6);
            gw16(rec, modifiers);
            gw16(rec + 2, (uint16_t)code);
            gw16(rec + 4, (uint16_t)ch);
            ctl_cdef(v, MSG_KEY_DOWN, (int32_t)rec);
            gfree(rec);
        }
        R32(c, (uint32_t)cv->focus_part);
        return;
    }
    if (cv->kind == &ctl_kind_user_pane && cv->user_procs[4]) {
        uint32_t args[4] = {v->ref, (uint32_t)(int32_t)code, (uint32_t)(int32_t)ch, modifiers};
        R32(c, (uint32_t)cpu_call(cv->user_procs[4], args, 4));
        return;
    }
    if (cv->kind && cv->kind->handle) {
        uint32_t event = carbon_key_event(kEventRawKeyDown, (uint8_t)ch, (uint32_t)code, modifiers, NULL, 0);
        int32_t status = cv->kind->handle(v, event, KIND_HANDLE_KEY);
        carbon_event_release(event);
        R32(c, status == noErr ? (uint32_t)(uint16_t)kControlEditTextPart : 0);
        return;
    }
    R32(c, 0);
}

int32_t ctl_create_and_place(uint32_t window, uint32_t rect, const struct ctl_kind *kind, CFStringRef title,
                             struct hiobject **out)
{
    *out = NULL;
    if (window && !carbon_window(window)) return errInvalidWindowRef;
    int16_t r[4] = {0, 0, 0, 0};
    if (rect) read_rect(rect, r);
    CGRect frame = ctl_rect_from_qd(r);
    struct hiobject *v = ctl_new(kind, &frame, 0);
    struct cview *cv = ctl_view(v);
    if (title) {
        if (cv->title) CFRelease(cv->title);
        cv->title = CFStringCreateCopy(NULL, title);
    }
    *out = v;
    return noErr;
}

void ctl_create_finish(struct hiobject *v, uint32_t window)
{
    finish(v, window, 1);
}

static CFStringRef string_arg(uint32_t ref)
{
    CFTypeRef s = s32_cf_from_guest(ref);
    return s && CFGetTypeID(s) == CFStringGetTypeID() ? s : NULL;
}

static void create_output(struct gcall *c, unsigned out, struct hiobject *v, int32_t status)
{
    if (A(c, out)) gw32(A(c, out), v && status == noErr ? v->ref : 0);
    R32(c, (uint32_t)status);
}

BRIDGE(b_CreatePushButtonControl)
{
    struct hiobject *v = NULL;
    int32_t status = ctl_create_and_place(A(c, 0), A(c, 1), ctl_kind_for_code(kControlKindPushButton), string_arg(A(c, 2)), &v);
    if (v) {
        ctl_create_finish(v, A(c, 0));
    }
    create_output(c, 3, v, status);
}

static void check_like(struct gcall *c, uint32_t code)
{
    struct hiobject *v = NULL;
    int32_t status = ctl_create_and_place(A(c, 0), A(c, 1), ctl_kind_for_code(code), string_arg(A(c, 2)), &v);
    if (v) {
        struct cview *cv = ctl_view(v);
        cv->minimum = 0;
        cv->maximum = 2;
        cv->value = (int32_t)A(c, 3) < 0 ? 0 : (int32_t)A(c, 3) > 2 ? 2 : (int32_t)A(c, 3);
        if ((uint8_t)A(c, 4)) cv->features |= F_AUTO_TOGGLE;
        ctl_create_finish(v, A(c, 0));
    }
    create_output(c, 5, v, status);
}

BRIDGE(b_CreateCheckBoxControl) { check_like(c, kControlKindCheckBox); }
BRIDGE(b_CreateRadioButtonControl) { check_like(c, kControlKindRadioButton); }

BRIDGE(b_CreateScrollBarControl)
{
    struct hiobject *v = NULL;
    int32_t status = ctl_create_and_place(A(c, 0), A(c, 1), ctl_kind_for_code(kControlKindScrollBar), NULL, &v);
    if (v) {
        struct cview *cv = ctl_view(v);
        cv->minimum = (int32_t)A(c, 3);
        cv->maximum = (int32_t)A(c, 4);
        cv->value = (int32_t)A(c, 2);
        if (cv->value > cv->maximum) cv->value = cv->maximum;
        if (cv->value < cv->minimum) cv->value = cv->minimum;
        cv->view_size = (int32_t)A(c, 5);
        if ((uint8_t)A(c, 6)) {
            cv->features |= F_LIVE;
            cv->features &= ~(uint32_t)F_GHOST;
            cv->proc_id = kControlScrollBarLiveProc;
            cv->action = A(c, 7);
        } else {
            cv->proc_id = kControlScrollBarProc;
        }
        ctl_create_finish(v, A(c, 0));
    }
    create_output(c, 8, v, status);
}

BRIDGE(b_CreateUserPaneControl)
{
    struct hiobject *v = NULL;
    int32_t status = ctl_create_and_place(A(c, 0), A(c, 1), &ctl_kind_user_pane, NULL, &v);
    if (v) {
        struct cview *cv = ctl_view(v);
        cv->features = A(c, 2);
        ctl_create_finish(v, A(c, 0));
    }
    create_output(c, 3, v, status);
}

static struct hiobject *find_id(struct hiobject *v, uint32_t signature, int32_t id, int inner_first)
{
    struct cview *cv = ctl_view(v);
    if (!cv) return NULL;
    int match = cv->signature == signature && cv->id == id;
    if (match && !inner_first) return v;
    for (int k = cv->nsubviews - 1; k >= 0; --k) {
        struct hiobject *hit = find_id(cv->subviews[k], signature, id, inner_first);
        if (hit) return hit;
    }
    return match ? v : NULL;
}

struct hiobject *ctl_find_by_id(struct hiobject *start, uint32_t signature, int32_t id) { return find_id(start, signature, id, 0); }

BRIDGE(b_GetControlByID)
{
    struct cwindow *w = carbon_window(A(c, 0));
    uint32_t signature = A(c, 1) ? gr32(A(c, 1)) : 0;
    int32_t id = A(c, 1) ? (int32_t)gr32(A(c, 1) + 4) : 0;
    struct hiobject *hit = w && w->root_view ? find_id(w->root_view, signature, id, 1) : NULL;
    uint32_t found = hit ? hit->ref : 0;
    if (!found && w) found = carbon_nib_find_control(w->ref, signature, id);
    if (A(c, 2)) gw32(A(c, 2), found);
    R32(c, found ? noErr : (uint32_t)errUnknownControl);
}

static const struct bridge_def defs[] = {
    BFN("_NewControl", b_NewControl),
    BFN("_GetNewControl", b_GetNewControl),
    BFN("_DisposeControl", b_DisposeControl),
    BFN("_KillControls", b_KillControls),
    BFN("_CreateRootControl", b_CreateRootControl),
    BFN("_GetRootControl", b_GetRootControl),
    BFN("_CreateCustomControl", b_CreateCustomControl),
    BFN("_RegisterControlDefinition", b_RegisterControlDefinition),
    BFN("_SendControlMessage", b_SendControlMessage),
    BFN("_EmbedControl", b_EmbedControl),
    BFN("_AutoEmbedControl", b_AutoEmbedControl),
    BFN("_GetSuperControl", b_GetSuperControl),
    BFN("_CountSubControls", b_CountSubControls),
    BFN("_GetIndexedSubControl", b_GetIndexedSubControl),
    BFN("_SetControlSupervisor", b_SetControlSupervisor),
    BFN("_GetControlValue", b_GetControlValue),
    BFN("_SetControlValue", b_SetControlValue),
    BFN("_GetControlMinimum", b_GetControlMinimum),
    BFN("_SetControlMinimum", b_SetControlMinimum),
    BFN("_GetControlMaximum", b_GetControlMaximum),
    BFN("_SetControlMaximum", b_SetControlMaximum),
    BFN("_GetControl32BitValue", b_GetControl32BitValue),
    BFN("_SetControl32BitValue", b_SetControl32BitValue),
    BFN("_GetControl32BitMinimum", b_GetControl32BitMinimum),
    BFN("_SetControl32BitMinimum", b_SetControl32BitMinimum),
    BFN("_GetControl32BitMaximum", b_GetControl32BitMaximum),
    BFN("_SetControl32BitMaximum", b_SetControl32BitMaximum),
    BFN("_GetControlViewSize", b_GetControlViewSize),
    BFN("_SetControlViewSize", b_SetControlViewSize),
    BFN("_SetControlTitle", b_SetControlTitle),
    BFN("_GetControlTitle", b_GetControlTitle),
    BFN("_SetControlTitleWithCFString", b_SetControlTitleWithCFString),
    BFN("_CopyControlTitleAsCFString", b_CopyControlTitleAsCFString),
    BFN("_HiliteControl", b_HiliteControl),
    BFN("_GetControlHilite", b_GetControlHilite),
    BFN("_IsControlHilited", b_IsControlHilited),
    BFN("_ShowControl", b_ShowControl),
    BFN("_HideControl", b_HideControl),
    BFN("_SetControlVisibility", b_SetControlVisibility),
    BFN("_IsControlVisible", b_IsControlVisible),
    BFN("_ActivateControl", b_ActivateControl),
    BFN("_DeactivateControl", b_DeactivateControl),
    BFN("_IsControlActive", b_IsControlActive),
    BFN("_EnableControl", b_EnableControl),
    BFN("_DisableControl", b_DisableControl),
    BFN("_IsControlEnabled", b_IsControlEnabled),
    BFN("_GetControlBounds", b_GetControlBounds),
    BFN("_SetControlBounds", b_SetControlBounds),
    BFN("_MoveControl", b_MoveControl),
    BFN("_SizeControl", b_SizeControl),
    BFN("_GetControlRegion", b_GetControlRegion),
    BFN("_GetBestControlRect", b_GetBestControlRect),
    BFN("_SetControlID", b_SetControlID),
    BFN("_GetControlID", b_GetControlID),
    BFN("_SetControlCommandID", b_SetControlCommandID),
    BFN("_GetControlCommandID", b_GetControlCommandID),
    BFN("_GetControlKind", b_GetControlKind),
    BFN("_GetControlVariant", b_GetControlVariant),
    BFN("_IsValidControlHandle", b_IsValidControlHandle),
    BFN("_GetControlOwner", b_GetControlOwner),
    BFN("_GetAuxiliaryControlRecord", b_GetAuxiliaryControlRecord),
    BFN("_SetControlReference", b_SetControlReference),
    BFN("_GetControlReference", b_GetControlReference),
    BFN("_SetControlAction", b_SetControlAction),
    BFN("_GetControlAction", b_GetControlAction),
    BFN("_GetControlDataHandle", b_GetControlDataHandle),
    BFN("_SetControlDataHandle", b_SetControlDataHandle),
    BFN("_GetControlProperty", b_GetControlProperty),
    BFN("_SetControlProperty", b_SetControlProperty),
    BFN("_GetControlPropertySize", b_GetControlPropertySize),
    BFN("_RemoveControlProperty", b_RemoveControlProperty),
    BFN("_GetControlPropertyAttributes", b_GetControlPropertyAttributes),
    BFN("_ChangeControlPropertyAttributes", b_ChangeControlPropertyAttributes),
    BFN("_GetControlDataSize", b_GetControlDataSize),
    BFN("_GetControlData", b_GetControlData),
    BFN("_SetControlData", b_SetControlData),
    BFN("_GetControlFeatures", b_GetControlFeatures),
    BFN("_SetControlFontStyle", b_SetControlFontStyle),
    BFN("_DrawControls", b_DrawControls),
    BFN("_Draw1Control", b_Draw1Control),
    BFN("_UpdateControls", b_UpdateControls),
    BFN("_DrawControlInCurrentPort", b_DrawControlInCurrentPort),
    BFN("_SetUpControlBackground", b_SetUpControlBackground),
    BFN("_SetUpControlTextColor", b_SetUpControlTextColor),
    BFN("_SetControlColorProc", b_SetControlColorProc),
    BFN("_TestControl", b_TestControl),
    BFN("_FindControl", b_FindControl),
    BFN("_FindControlUnderMouse", b_FindControlUnderMouse),
    BFN("_TrackControl", b_TrackControl),
    BFN("_HandleControlClick", b_HandleControlClick),
    BFN("_DragControl", b_DragControl),
    BFN("_GetControlClickActivation", b_GetControlClickActivation),
    BFN("_HandleControlSetCursor", b_HandleControlSetCursor),
    BFN("_GetKeyboardFocus", b_GetKeyboardFocus),
    BFN("_SetKeyboardFocus", b_SetKeyboardFocus),
    BFN("_AdvanceKeyboardFocus", b_AdvanceKeyboardFocus),
    BFN("_ReverseKeyboardFocus", b_ReverseKeyboardFocus),
    BFN("_ClearKeyboardFocus", b_ClearKeyboardFocus),
    BFN("_HandleControlKey", b_HandleControlKey),
    BFN("_CreatePushButtonControl", b_CreatePushButtonControl),
    BFN("_CreateCheckBoxControl", b_CreateCheckBoxControl),
    BFN("_CreateRadioButtonControl", b_CreateRadioButtonControl),
    BFN("_CreateScrollBarControl", b_CreateScrollBarControl),
    BFN("_CreateUserPaneControl", b_CreateUserPaneControl),
    BFN("_GetControlByID", b_GetControlByID),
    BFN("_NewControlActionUPP", bridge_upp_new),
    BFN("_DisposeControlActionUPP", bridge_upp_dispose),
    BFN("_InvokeControlActionUPP", bridge_upp_invoke2),
    BFN("_NewControlDefUPP", bridge_upp_new),
    BFN("_DisposeControlDefUPP", bridge_upp_dispose),
    BFN("_InvokeControlDefUPP", bridge_upp_invoke4),
    BFN("_NewControlKeyFilterUPP", bridge_upp_new),
    BFN("_DisposeControlKeyFilterUPP", bridge_upp_dispose),
    BFN("_InvokeControlKeyFilterUPP", bridge_upp_invoke4),
    BFN("_NewControlCNTLToCollectionUPP", bridge_upp_new),
    BFN("_DisposeControlCNTLToCollectionUPP", bridge_upp_dispose),
    BFN("_InvokeControlCNTLToCollectionUPP", invoke9),
    BFN("_NewControlColorUPP", bridge_upp_new),
    BFN("_DisposeControlColorUPP", bridge_upp_dispose),
    BFN("_InvokeControlColorUPP", bridge_upp_invoke4),
    BFN("_NewControlUserPaneDrawUPP", bridge_upp_new),
    BFN("_DisposeControlUserPaneDrawUPP", bridge_upp_dispose),
    BFN("_InvokeControlUserPaneDrawUPP", bridge_upp_invoke2),
    BFN("_NewControlUserPaneHitTestUPP", bridge_upp_new),
    BFN("_DisposeControlUserPaneHitTestUPP", bridge_upp_dispose),
    BFN("_InvokeControlUserPaneHitTestUPP", bridge_upp_invoke2),
    BFN("_NewControlUserPaneTrackingUPP", bridge_upp_new),
    BFN("_DisposeControlUserPaneTrackingUPP", bridge_upp_dispose),
    BFN("_InvokeControlUserPaneTrackingUPP", bridge_upp_invoke3),
    BFN("_NewControlUserPaneIdleUPP", bridge_upp_new),
    BFN("_DisposeControlUserPaneIdleUPP", bridge_upp_dispose),
    BFN("_InvokeControlUserPaneIdleUPP", bridge_upp_invoke1),
    BFN("_NewControlUserPaneKeyDownUPP", bridge_upp_new),
    BFN("_DisposeControlUserPaneKeyDownUPP", bridge_upp_dispose),
    BFN("_InvokeControlUserPaneKeyDownUPP", bridge_upp_invoke4),
    BFN("_NewControlUserPaneActivateUPP", bridge_upp_new),
    BFN("_DisposeControlUserPaneActivateUPP", bridge_upp_dispose),
    BFN("_InvokeControlUserPaneActivateUPP", bridge_upp_invoke2),
    BFN("_NewControlUserPaneFocusUPP", bridge_upp_new),
    BFN("_DisposeControlUserPaneFocusUPP", bridge_upp_dispose),
    BFN("_InvokeControlUserPaneFocusUPP", bridge_upp_invoke2),
    BFN("_NewControlUserPaneBackgroundUPP", bridge_upp_new),
    BFN("_DisposeControlUserPaneBackgroundUPP", bridge_upp_dispose),
    BFN("_InvokeControlUserPaneBackgroundUPP", bridge_upp_invoke2),
};

void bridge_carbon_controls_register(void)
{
    ctl_ensure();
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
