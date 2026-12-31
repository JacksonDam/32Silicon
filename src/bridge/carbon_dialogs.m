#import "carbon_controls.h"

#include "carbon_dialogs.h"
#include "icon_internal.h"
#include "../log.h"
#include "../record.h"

#include <math.h>

enum {
    IT_USER = 0,
    IT_HELP = 1,
    IT_BUTTON = 4,
    IT_CHECK = 5,
    IT_RADIO = 6,
    IT_RESCTL = 7,
    IT_STATIC = 8,
    IT_EDIT = 16,
    IT_ICON = 32,
    IT_PICT = 64,
    IT_DISABLE = 128,
};

enum { DF_THEME_BG = 1, DF_HIERARCHY = 2, DF_MOVABLE_MODAL = 4, DF_COMPOSITING = 0x100 };
enum { E_ITEM_NOT_CONTROL = -30596, E_NO_TIMEOUT = -5640, E_RES_NOT_FOUND = -192 };
enum { EV_NULL = 0, EV_MDOWN = 1, EV_MUP = 2, EV_KEYDOWN = 3, EV_KEYUP = 4, EV_AUTOKEY = 5, EV_UPDATE = 6, EV_ACTIVATE = 8,
       EV_OS = 15 };
enum { M_CMD = 0x100, M_SHIFT = 0x200, M_ACTIVE = 1 };
enum { POS_NONE, POS_CENTER, POS_ALERT, POS_STAGGER };
enum { ON_MAIN, ON_PARENT, ON_PARENT_SCREEN };
enum { SA_NO_DISPOSE = 0x01, SA_NO_CLOSE_HELP = 0x10, AT_PLAIN = 3, ON_SYSTEM_DISK = -32768 };
enum { PROC_ALERT = 1044, PROC_MOVABLE_ALERT = 1045, PROC_SHEET = 1088, PROC_MODAL = 1042, PROC_MOVABLE_MODAL = 1043 };

struct ditem {
    uint8_t type;
    int16_t rect[4];
    uint32_t control;
    uint32_t text;
    uint32_t proc;
    uint32_t res;
    int16_t res_id;
    uint8_t help[8];
    int nhelp;
};

struct dialog {
    uint32_t window;
    struct ditem *items;
    int n, cap;
    uint32_t ditl;
    uint32_t flags;
    int16_t default_item, cancel_item;
    int marks_default;
    int focus;
    uint16_t mask;
    int16_t timeout_item;
    uint32_t timeout_secs;
    double dismiss_at;
    int tracks_cursor;
    int16_t font;
    uint32_t tsm_doc, tsm_rec;
    int tsmte;
    int alert_icon;
    uint32_t icon_control;
    int standard, sheet;
    int std_type;
    uint32_t std_icon;
    uint32_t std_target;
    uint32_t std_flags;
    uint16_t std_position;
    uint32_t parent_handler;
    CFTypeRef retained[8];
    int nretained;
    int hit_item;
    int disposing;
    struct dialog *next;
};

static struct dialog *dialogs;
static uint8_t params[4][256];
static int16_t dialog_font;
static int16_t last_alert_id = -32768;
static int alert_stage;
static int have_last_alert;
static int16_t stagger_at[2];
static int staggered;
static uint32_t user_draw_cb, std_filter_cb, handler_cb, sheet_cb, hit_cb;

static void (*tsm_created)(struct dialog *d);

uint32_t carbon_new_window(const int16_t bounds[4], const uint8_t *title, int visible, int16_t proc, uint32_t behind,
                           int go_away, uint32_t refcon);

static struct dialog *dlg_of(uint32_t ref)
{
    if (!ref) return NULL;
    for (struct dialog *d = dialogs; d; d = d->next) {
        if (d->window == ref && !d->disposing) return d;
    }
    return NULL;
}

static struct ditem *item_at(struct dialog *d, int k) { return d && k >= 1 && k <= d->n ? &d->items[k - 1] : NULL; }

static int base_of(const struct ditem *it) { return it->type & 0x7F; }

static int enabled(const struct ditem *it) { return !(it->type & IT_DISABLE); }

static int hidden(const struct ditem *it) { return it->rect[1] > 8192; }

static int hierarchy(const struct dialog *d) { return (d->flags & (DF_HIERARCHY | DF_COMPOSITING)) != 0; }

static int compositing(const struct dialog *d) { return (d->flags & DF_COMPOSITING) != 0; }

static int is_control_item(int base) { return base == IT_BUTTON || base == IT_CHECK || base == IT_RADIO || base == IT_RESCTL; }

static uint32_t port_of(struct dialog *d)
{
    struct cwindow *w = carbon_window(d->window);
    return w ? w->port : 0;
}

static uint32_t item_te(struct ditem *it)
{
    return base_of(it) == IT_EDIT && it->control ? te_control_handle(it->control) : 0;
}

static struct dialog *dialog_of_control(uint32_t control, int *index)
{
    if (!control) return NULL;
    for (struct dialog *d = dialogs; d; d = d->next) {
        for (int k = 0; k < d->n; ++k) {
            if (d->items[k].control == control) {
                if (index) *index = k + 1;
                return d;
            }
        }
    }
    return NULL;
}

static struct dialog *dialog_of_text(uint32_t h, int *index)
{
    if (!h) return NULL;
    for (struct dialog *d = dialogs; d; d = d->next) {
        for (int k = 0; k < d->n; ++k) {
            struct ditem *it = &d->items[k];
            uint32_t te = item_te(it);
            if ((base_of(it) == IT_STATIC && it->text == h) || (te && te_text_handle(te) == h)) {
                if (index) *index = k + 1;
                return d;
            }
        }
    }
    return NULL;
}

static uint32_t pstr(const uint8_t *bytes, int n)
{
    uint32_t g = gcalloc(1, 256);
    if (n > 255) n = 255;
    if (n < 0) n = 0;
    gw8(g, (uint8_t)n);
    if (n) memcpy(g2h(g + 1), bytes, (size_t)n);
    return g;
}

static int substitute(const uint8_t *in, int n, uint8_t out[256])
{
    int m = 0;
    for (int k = 0; k < n && m < 255; ++k) {
        if (in[k] == '^' && k + 1 < n && in[k + 1] >= '0' && in[k + 1] <= '3') {
            const uint8_t *p = params[in[k + 1] - '0'];
            for (int j = 0; j < p[0] && m < 255; ++j) out[m++] = p[1 + j];
            ++k;
            continue;
        }
        out[m++] = in[k];
    }
    return m;
}

static CFStringRef with_params(CFStringRef text)
{
    uint8_t raw[256], shown[256];
    CFIndex used = 0;
    CFStringGetBytes(text, CFRangeMake(0, CFStringGetLength(text)), kCFStringEncodingMacRoman, '?', false, raw, 255, &used);
    return ctl_mac_roman(shown, (size_t)substitute(raw, (int)used, shown));
}

static int handle_bytes(uint32_t h, uint8_t out[256])
{
    if (!h || !gr32(h)) return 0;
    uint32_t n = s32_handle_size(h);
    if (n > 255) n = 255;
    memcpy(out, g2h(gr32(h)), n);
    return (int)n;
}

static void show_static(struct ditem *it)
{
    if (!it->control || base_of(it) != IT_STATIC) return;
    uint8_t raw[256];
    int n = handle_bytes(it->text, raw);
    uint32_t buf = gmemdup(raw, (size_t)(n ? n : 1));
    DG("_SetControlData", it->control, 0, 'text', (uint32_t)n, buf);
    gfree(buf);
}

static int item_text(struct ditem *it, uint8_t out[256])
{
    if (base_of(it) == IT_STATIC) return handle_bytes(it->text, out);
    uint32_t te = item_te(it);
    if (!te) return 0;
    int32_t n = te_length(te);
    if (n > 255) n = 255;
    uint32_t h = te_text_handle(te);
    if (n > 0 && h && gr32(h)) memcpy(out, g2h(gr32(h)), (size_t)n);
    return n > 0 ? n : 0;
}

static void with_port(struct dialog *d, uint32_t *saved)
{
    *saved = ctl_current_port();
    uint32_t p = port_of(d);
    if (ctl_port_valid(p)) ctl_set_current_port(p);
}

static void restore_port(uint32_t saved) { ctl_set_current_port(saved); }

static int window_active(struct dialog *d) { return (uint8_t)DG("_IsWindowActive", d->window) != 0; }

static void focus_activate(struct dialog *d, int on)
{
    struct ditem *it = item_at(d, d->focus);
    uint32_t te = it ? item_te(it) : 0;
    if (te) te_activate(te, on);
}

static void set_focus(struct dialog *d, int k, int select_all)
{
    struct ditem *it = item_at(d, k);
    if (!it || base_of(it) != IT_EDIT) return;
    if (d->focus != k) {
        focus_activate(d, 0);
        d->focus = k;
        if (hierarchy(d)) DG("_SetKeyboardFocus", d->window, it->control, kControlEditTextPart);
        if (window_active(d)) focus_activate(d, 1);
    }
    uint32_t te = item_te(it);
    if (select_all && te) te_set_select(te, 0, 32767);
    if (d->tsm_rec && gr32(d->tsm_rec) && te) gw32(gr32(d->tsm_rec), te);
}

static int next_edit(struct dialog *d, int from)
{
    for (int step = 1; step <= d->n; ++step) {
        int k = (from - 1 + step) % d->n + 1;
        struct ditem *it = item_at(d, k);
        if (base_of(it) == IT_EDIT && !hidden(it)) return k;
    }
    return 0;
}

static void set_font_style(struct ditem *it, const uint8_t style[24])
{
    if (!it->control) return;
    uint32_t g = gmemdup(style, 24);
    DG("_SetControlFontStyle", it->control, g);
    gfree(g);
}

static void apply_dialog_font(struct dialog *d, struct ditem *it)
{
    int base = base_of(it);
    if (base != IT_STATIC && base != IT_EDIT) return;
    uint32_t te = item_te(it);
    if (te) te_set_font(te, d->font, 0, 12);
    if (!d->font) return;
    uint8_t style[24];
    memset(style, 0, sizeof(style));
    int16_t flags = kControlUseFontMask;
    memcpy(style, &flags, 2);
    memcpy(style + 2, &d->font, 2);
    set_font_style(it, style);
}

static void apply_dftb(struct dialog *d, uint32_t dftb, int first)
{
    uint32_t p = dftb ? gr32(dftb) : 0;
    uint32_t size = dftb ? s32_handle_size(dftb) : 0;
    if (!p || size < 4 || gr16(p) != 0) return;
    int count = (int16_t)gr16(p + 2);
    uint32_t at = 4;
    for (int k = 0; k < count; ++k) {
        if (at + 2 > size) return;
        int16_t kind = (int16_t)gr16(p + at);
        at += 2;
        if (kind != 1) continue;
        if (at + 25 > size) return;
        int16_t v[12];
        memcpy(v, g2h(p + at), 24);
        uint8_t nlen = gr8(p + at + 24);
        uint8_t name[256];
        name[0] = nlen;
        if (at + 25 + nlen > size) return;
        memcpy(name + 1, g2h(p + at + 25), nlen);
        at += 25 + nlen;
        struct ditem *it = item_at(d, first + k);
        if (!it) continue;
        uint16_t flags = (uint16_t)v[0];
        uint16_t cflags = flags & 0x01FF;
        if (flags & 0x0400) cflags |= kControlAddToMetaFontMask;
        int16_t font = v[1];
        if ((flags & 0x0200) && nlen) {
            uint32_t g = pstr(name + 1, nlen), out = gcalloc(1, 2);
            DG("_GetFNum", g, out);
            font = (int16_t)gr16(out);
            gfree(g);
            gfree(out);
            cflags |= kControlUseFontMask;
        }
        uint8_t style[24];
        memcpy(style, &cflags, 2);
        memcpy(style + 2, &font, 2);
        memcpy(style + 4, &v[2], 20);
        set_font_style(it, style);
        uint32_t te = item_te(it);
        if (te && (cflags & (kControlUseFontMask | kControlUseFaceMask | kControlUseSizeMask)))
            te_set_font(te, (cflags & kControlUseFontMask) ? font : d->font, (cflags & kControlUseFaceMask) ? v[3] : 0,
                        (cflags & kControlUseSizeMask) ? v[2] : 12);
    }
}

static void apply_ictb(struct dialog *d, uint32_t ictb, int first)
{
    uint32_t p = ictb ? gr32(ictb) : 0;
    uint32_t size = ictb ? s32_handle_size(ictb) : 0;
    if (!p) return;
    uint32_t end = size;
    for (uint32_t k = 0; 4 * k + 4 <= end; ++k) {
        uint16_t data = gr16(p + 4 * k), at = gr16(p + 4 * k + 2);
        if (at && at < end) end = at;
        struct ditem *it = item_at(d, first + (int)k);
        if (!it || !at || at + 20 > size) continue;
        int base = base_of(it);
        if (base != IT_STATIC && base != IT_EDIT) continue;
        int16_t v[10];
        memcpy(v, g2h(p + at), 20);
        uint16_t flags = 0;
        int16_t font = v[0];
        if (data & 0x8000) {
            uint32_t name = (uint16_t)v[0];
            if (name < size && name + 1 + gr8(p + name) <= size) {
                uint32_t g = pstr(g2h(p + name + 1), gr8(p + name)), out = gcalloc(1, 2);
                DG("_GetFNum", g, out);
                font = (int16_t)gr16(out);
                gfree(g);
                gfree(out);
                flags |= kControlUseFontMask;
            }
        } else if (data & 0x0001) {
            flags |= kControlUseFontMask;
        }
        if (data & 0x0002) flags |= kControlUseFaceMask;
        if (data & 0x0004) flags |= kControlUseSizeMask;
        else if (data & 0x0010) flags |= kControlAddFontSizeMask;
        if (data & 0x0008) flags |= kControlUseForeColorMask;
        if (data & 0x2000) flags |= kControlUseBackColorMask;
        if (data & 0x4000) flags |= kControlUseModeMask;
        if (!flags) continue;
        int16_t face = (int16_t)(v[1] & 0xFF);
        int16_t style[12] = {(int16_t)flags, font, v[2], face, v[9], 0, v[3], v[4], v[5], v[6], v[7], v[8]};
        set_font_style(it, (const uint8_t *)style);
        uint32_t te = item_te(it);
        if (te && (flags & (kControlUseFontMask | kControlUseFaceMask | kControlUseSizeMask | kControlAddFontSizeMask)))
            te_set_font(te, (flags & kControlUseFontMask) ? font : d->font, (flags & kControlUseFaceMask) ? face : 0,
                        (int16_t)((flags & kControlUseSizeMask) ? v[2] : (flags & kControlAddFontSizeMask) ? 12 + v[2] : 12));
    }
}

static void set_default_tags(struct dialog *d)
{
    for (int k = 1; k <= d->n; ++k) {
        struct ditem *it = item_at(d, k);
        if (base_of(it) != IT_BUTTON || !it->control) continue;
        uint8_t on = d->marks_default && k == d->default_item;
        uint32_t g = gmemdup(&on, 1);
        DG("_SetControlData", it->control, 0, kControlPushButtonDefaultTag, 1, g);
        gw8(g, (uint8_t)(k == d->cancel_item));
        DG("_SetControlData", it->control, 0, kControlPushButtonCancelTag, 1, g);
        gfree(g);
    }
    if (compositing(d) || d->standard) {
        struct ditem *def = item_at(d, d->default_item), *can = item_at(d, d->cancel_item);
        DG("_SetWindowDefaultButton", d->window, def && base_of(def) == IT_BUTTON ? def->control : 0);
        DG("_SetWindowCancelButton", d->window, can && base_of(can) == IT_BUTTON ? can->control : 0);
    }
}

static uint32_t res_handle(uint32_t type, int16_t id) { return DG("_GetResource", type, (uint32_t)(int32_t)id); }

static void make_control(struct dialog *d, struct ditem *it, const uint8_t *data, int len)
{
    int base = base_of(it);
    uint32_t r = dg_rect(it->rect);
    uint32_t w = d->window;
    uint32_t slot = gcalloc(1, 4);
    it->control = 0;
    switch (base) {
    case IT_BUTTON:
    case IT_CHECK:
    case IT_RADIO:
    case IT_EDIT: {
        uint32_t title = pstr(data, len);
        int16_t proc = base == IT_BUTTON ? 0 : base == IT_CHECK ? 1 : base == IT_RADIO ? 2 : 272;
        it->control = DG("_NewControl", w, r, title, 1, 0, 0, 1, (uint32_t)(int32_t)proc, 0);
        gfree(title);
        break;
    }
    case IT_RESCTL:
        it->res_id = len >= 2 ? (int16_t)(data[0] | data[1] << 8) : 0;
        it->control = DG("_GetNewControl", (uint32_t)(int32_t)it->res_id, w);
        if (it->control) DG("_MoveControl", it->control, (uint32_t)(int32_t)it->rect[1], (uint32_t)(int32_t)it->rect[0]);
        break;
    case IT_STATIC: {
        it->text = s32_handle_new((uint32_t)len, 1);
        if (len) memcpy(g2h(gr32(it->text)), data, (size_t)len);
        uint32_t title = pstr(data, len);
        it->control = DG("_NewControl", w, r, title, 1, 0, 0, 0, 288, 0);
        ctl_static_set_filter(it->control, with_params);
        gfree(title);
        break;
    }
    case IT_ICON:
    case IT_PICT: {
        if (len >= 2) it->res_id = (int16_t)(data[0] | data[1] << 8);
        uint32_t content = gcalloc(1, 8);
        if (base == IT_ICON) {
            uint32_t cicn = res_handle('cicn', it->res_id);
            it->res = cicn ? cicn : res_handle('ICON', it->res_id);
            gw16(content, (uint16_t)(cicn ? kControlContentCIconRes : kControlContentICONRes));
            gw16(content + 2, (uint16_t)it->res_id);
            DG("_CreateIconControl", w, r, content, 1, slot);
        } else {
            if (!it->res) it->res = res_handle('PICT', it->res_id);
            gw16(content, kControlContentPictHandle);
            gw32(content + 2, it->res);
            DG("_CreatePictureControl", w, r, content, 1, slot);
        }
        it->control = gr32(slot);
        gfree(content);
        break;
    }
    case IT_HELP:
        it->nhelp = len < 8 ? len : 8;
        memcpy(it->help, data, (size_t)it->nhelp);
        break;
    default: {
        DG("_CreateUserPaneControl", w, r, 0, slot);
        it->control = gr32(slot);
        if (it->control) {
            gw32(slot, user_draw_cb);
            DG("_SetControlData", it->control, 0, kControlUserPaneDrawProcTag, 4, slot);
        }
        break;
    }
    }
    gfree(slot);
    gfree(r);
    if (compositing(d) && it->control && hit_cb) {
        uint32_t spec = gcalloc(1, 8);
        gw32(spec, kEventClassControl);
        gw32(spec + 4, kEventControlHit);
        DG("_InstallEventHandler", DG("_GetControlEventTarget", it->control), hit_cb, 1, spec, d->window, 0);
        gfree(spec);
    }
    apply_dialog_font(d, it);
}

struct raw_item {
    uint8_t type;
    int16_t rect[4];
    uint8_t data[256];
    int len;
};

static int parse_ditl(uint32_t h, struct raw_item **out, int *count)
{
    *out = NULL;
    *count = 0;
    uint32_t p = h ? gr32(h) : 0;
    uint32_t size = h ? s32_handle_size(h) : 0;
    if (!p || size < 2) return 0;
    int n = (int16_t)gr16(p) + 1;
    if (n < 0) return 0;
    struct raw_item *items = calloc((size_t)(n ? n : 1), sizeof(*items));
    uint32_t at = 2;
    for (int k = 0; k < n; ++k) {
        if (at + 14 > size) {
            free(items);
            return 0;
        }
        uint8_t len = gr8(p + at + 13);
        if (at + 14 + len > size) {
            free(items);
            return 0;
        }
        memcpy(items[k].rect, g2h(p + at + 4), 8);
        items[k].type = gr8(p + at + 12);
        items[k].len = len;
        memcpy(items[k].data, g2h(p + at + 14), len);
        at += 14 + len + (len & 1);
    }
    *out = items;
    *count = n;
    return 1;
}

static void grow_items(struct dialog *d, int extra)
{
    if (d->n + extra <= d->cap) return;
    d->cap = (d->n + extra) * 2 + 4;
    d->items = realloc(d->items, sizeof(struct ditem) * (size_t)d->cap);
}

static void insert_raw(struct dialog *d, int at, const struct raw_item *raw)
{
    grow_items(d, 1);
    memmove(&d->items[at + 1], &d->items[at], sizeof(struct ditem) * (size_t)(d->n - at));
    ++d->n;
    struct ditem *it = &d->items[at];
    memset(it, 0, sizeof(*it));
    it->type = raw->type;
    memcpy(it->rect, raw->rect, 8);
    if (d->focus > at) ++d->focus;
    make_control(d, it, raw->data, raw->len);
}

static void remove_item(struct dialog *d, int k, int dispose_data)
{
    struct ditem *it = item_at(d, k);
    if (!it) return;
    if (d->focus == k) {
        focus_activate(d, 0);
        d->focus = 0;
    }
    if (it->control) DG("_DisposeControl", it->control);
    if (dispose_data && it->text) s32_handle_dispose(it->text);
    memmove(&d->items[k - 1], &d->items[k], sizeof(struct ditem) * (size_t)(d->n - k));
    --d->n;
    if (d->focus > k) --d->focus;
}

static void dialog_freed(uint32_t ref, void *context);

static void release_dialog(struct dialog *d)
{
    for (struct dialog **link = &dialogs; *link; link = &(*link)->next) {
        if (*link == d) {
            *link = d->next;
            break;
        }
    }
    for (int k = 0; k < d->nretained; ++k) CFRelease(d->retained[k]);
    if (d->std_icon) icon_ref_release(d->std_icon);
    free(d->items);
    free(d);
}

static void dialog_freed(uint32_t ref, void *context)
{
    struct dialog *d = context;
    if (carbon_window(ref)) return;
    for (struct dialog *e = dialogs; e; e = e->next) {
        if (e == d) {
            for (int k = 0; k < d->n; ++k) {
                if (d->items[k].text) s32_handle_dispose(d->items[k].text);
            }
            if (d->ditl) s32_handle_dispose(d->ditl);
            release_dialog(d);
            return;
        }
    }
}

static void plot_icon_ref(struct dialog *d, uint32_t ref, const int16_t r[4])
{
    uint32_t saved;
    with_port(d, &saved);
    uint32_t g = dg_rect(r);
    DG("_PlotIconRef", g, (uint32_t)kAlignNone, (uint32_t)kTransformNone, (uint32_t)kIconServicesNormalUsageFlag, ref);
    gfree(g);
    restore_port(saved);
}

static void plot_alert_icon(struct dialog *d, int kind, const int16_t r[4])
{
    uint32_t type = kind == 0 ? kAlertStopIcon : kind == 1 ? kAlertNoteIcon : kAlertCautionIcon;
    uint32_t out = gcalloc(1, 4);
    if (!DG("_GetIconRef", (uint32_t)(int32_t)ON_SYSTEM_DISK, (uint32_t)kSystemIconsCreator, type, out) && gr32(out)) {
        plot_icon_ref(d, gr32(out), r);
        DG("_ReleaseIconRef", gr32(out));
    }
    gfree(out);
}

static void draw_alert_icon(struct dialog *d)
{
    if (d->alert_icon < 0 || d->icon_control) return;
    int16_t r[4] = {10, 20, 42, 52};
    plot_alert_icon(d, d->alert_icon, r);
}

static const int16_t std_icon_rect[4] = {15, 24, 79, 88};

static int rect_meets(const int16_t a[4], const struct qrgn *rgn)
{
    if (!rgn) return 1;
    struct qrgn *t = wm_rgn_new();
    wm_rgn_copy(t, rgn);
    wm_rgn_sect_rect(t, a);
    int hit = !wm_rgn_empty(t);
    wm_rgn_free(t);
    return hit;
}

static void draw_dialog(struct dialog *d, const struct qrgn *rgn)
{
    uint32_t saved;
    with_port(d, &saved);
    if (d->icon_control) DG("_Draw1Control", d->icon_control);
    else draw_alert_icon(d);
    for (int k = 1; k <= d->n; ++k) {
        struct ditem *it = item_at(d, k);
        if (hidden(it) || !it->control) continue;
        if (rgn && !rect_meets(it->rect, rgn)) continue;
        DG("_Draw1Control", it->control);
    }
    struct ditem *f = item_at(d, d->focus);
    uint32_t te = f ? item_te(f) : 0;
    if (te && window_active(d)) te_redraw_selection(te);
    restore_port(saved);
}

static void b_user_draw(struct gcall *c)
{
    for (struct dialog *s = dialogs; s; s = s->next) {
        if (!s->standard || s->icon_control != A(c, 0)) continue;
        if (s->std_icon) plot_icon_ref(s, s->std_icon, std_icon_rect);
        else if (s->std_type <= 2) plot_alert_icon(s, s->std_type, std_icon_rect);
        return;
    }
    int k = 0;
    struct dialog *d = dialog_of_control(A(c, 0), &k);
    if (!d) return;
    struct ditem *it = item_at(d, k);
    if (!it || !it->proc) return;
    uint32_t saved;
    with_port(d, &saved);
    uint32_t args[2] = {d->window, (uint32_t)k};
    cpu_call(it->proc, args, 2);
    restore_port(saved);
}

static int32_t dialog_handler(struct dialog *d, uint32_t event)
{
    uint32_t cls = carbon_event_class(event), kind = carbon_event_kind(event);
    if (cls != kEventClassWindow) return eventNotHandledErr;
    switch (kind) {
    case kEventWindowActivated:
    case kEventWindowDeactivated: {
        int on = kind == kEventWindowActivated;
        uint32_t root = 0, slot = gcalloc(1, 4);
        if ((int32_t)DG("_GetRootControl", d->window, slot) == noErr) root = gr32(slot);
        gfree(slot);
        if (root) DG(on ? "_ActivateControl" : "_DeactivateControl", root);
        focus_activate(d, on);
        if (d->tsm_doc) DG(on ? "_ActivateTSMDocument" : "_DeactivateTSMDocument", d->tsm_doc);
        return eventNotHandledErr;
    }
    }
    return eventNotHandledErr;
}

static void b_handler(struct gcall *c)
{
    struct dialog *d = dlg_of(A(c, 2));
    R32(c, d ? (uint32_t)dialog_handler(d, A(c, 1)) : (uint32_t)eventNotHandledErr);
}

static void b_hit(struct gcall *c)
{
    struct dialog *d = dlg_of(A(c, 2));
    uint32_t control = 0;
    carbon_event_get_param(A(c, 1), kEventParamDirectObject, typeControlRef, 4, &control);
    int k = 0;
    if (d && dialog_of_control(control, &k) == d) {
        struct ditem *it = item_at(d, k);
        if (it && enabled(it)) d->hit_item = k;
    }
    R32(c, (uint32_t)eventNotHandledErr);
}

static void install_handler(struct dialog *d)
{
    uint32_t spec = gcalloc(1, 32);
    uint32_t kinds[4] = {kEventWindowUpdate, kEventWindowDrawContent, kEventWindowActivated, kEventWindowDeactivated};
    for (int k = 0; k < 4; ++k) {
        gw32(spec + 8 * (uint32_t)k, kEventClassWindow);
        gw32(spec + 8 * (uint32_t)k + 4, kinds[k]);
    }
    DG("_InstallEventHandler", DG("_GetWindowEventTarget", d->window), handler_cb, 4, spec, d->window, 0);
    gfree(spec);
}

static void ensure_callbacks(void);

static void available_bounds(uint32_t device, int16_t out[4])
{
    uint32_t g = gcalloc(1, 8);
    DG("_GetAvailableWindowPositioningBounds", device, g);
    memcpy(out, g2h(g), 8);
    gfree(g);
}

static uint32_t front_document(void)
{
    for (uint32_t w = DG0("_FrontNonFloatingWindow"); w; w = DG("_GetNextWindow", w)) {
        struct cwindow *cw = carbon_window(w);
        if (cw && cw->visible && cw->window_class == kDocumentWindowClass) return w;
    }
    return 0;
}

static void window_rect(uint32_t w, uint32_t region, int16_t out[4])
{
    uint32_t g = gcalloc(1, 8);
    DG("_GetWindowBounds", w, region, g);
    memcpy(out, g2h(g), 8);
    gfree(g);
}

static void place(uint32_t w, int how, int on)
{
    if (how == POS_NONE) return;
    int16_t area[4];
    uint32_t parent = on == ON_MAIN ? 0 : front_document();
    if (parent && on == ON_PARENT) {
        window_rect(parent, kWindowStructureRgn, area);
    } else if (parent) {
        uint32_t dev = gcalloc(1, 4);
        DG("_GetWindowGreatestAreaDevice", parent, kWindowStructureRgn, dev, 0);
        available_bounds(gr32(dev) ? gr32(dev) : DG0("_GetMainDevice"), area);
        gfree(dev);
    } else {
        available_bounds(DG0("_GetMainDevice"), area);
    }
    int16_t s[4];
    window_rect(w, kWindowStructureRgn, s);
    int width = s[3] - s[1], height = s[2] - s[0];
    int left, top;
    if (how == POS_STAGGER) {
        if (!staggered) {
            stagger_at[0] = area[0];
            stagger_at[1] = area[1];
            staggered = 1;
        }
        stagger_at[0] = (int16_t)(stagger_at[0] + 10);
        stagger_at[1] = (int16_t)(stagger_at[1] + 10);
        top = stagger_at[0];
        left = stagger_at[1];
    } else {
        left = area[1] + ((area[3] - area[1]) - width) / 2;
        int free = (area[2] - area[0]) - height;
        top = area[0] + (how == POS_CENTER ? free / 2 : free / 3);
    }
    int16_t screen[4];
    available_bounds(DG0("_GetMainDevice"), screen);
    if (parent && on != ON_MAIN) {
        uint32_t dev = gcalloc(1, 4);
        DG("_GetWindowGreatestAreaDevice", parent, kWindowStructureRgn, dev, 0);
        if (gr32(dev)) available_bounds(gr32(dev), screen);
        gfree(dev);
    }
    if (left + width > screen[3]) left = screen[3] - width;
    if (top + height > screen[2]) top = screen[2] - height;
    if (left < screen[1]) left = screen[1];
    if (top < screen[0]) top = screen[0];
    DG("_MoveWindowStructure", w, (uint32_t)left, (uint32_t)top);
}

static void place_word(uint32_t w, uint16_t word)
{
    int how = POS_NONE, on = ON_MAIN;
    switch (word & 0x3FFF) {
    case 0x280A: how = POS_CENTER; break;
    case 0x300A: how = POS_ALERT; break;
    case 0x380A: how = POS_STAGGER; break;
    default: return;
    }
    if ((word & 0xC000) == 0x8000) on = ON_PARENT;
    else if ((word & 0xC000) == 0x4000) on = ON_PARENT_SCREEN;
    place(w, how, on);
}

static void place_method(uint32_t w, uint16_t method)
{
    switch (method) {
    case 1: place(w, POS_CENTER, ON_MAIN); break;
    case 2: place(w, POS_CENTER, ON_PARENT); break;
    case 3: place(w, POS_CENTER, ON_PARENT_SCREEN); break;
    case 4: place(w, POS_STAGGER, ON_MAIN); break;
    case 5: place(w, POS_STAGGER, ON_PARENT); break;
    case 6:
    case 10: place(w, POS_STAGGER, ON_PARENT_SCREEN); break;
    case 7: place(w, POS_ALERT, ON_MAIN); break;
    case 8: place(w, POS_ALERT, ON_PARENT); break;
    case 0:
    case 9: place(w, POS_ALERT, ON_PARENT_SCREEN); break;
    }
}

struct dparams {
    int16_t rect[4];
    const uint8_t *title;
    int visible;
    int16_t proc;
    uint32_t behind;
    int go_away;
    uint32_t refcon;
    uint32_t items;
    int own_items;
    uint32_t flags;
    uint32_t dftb;
    uint32_t ictb;
    uint32_t dctb;
    uint16_t position;
    int alert;
};

static void content_color(uint32_t w, uint32_t ctab)
{
    uint32_t p = ctab ? gr32(ctab) : 0;
    uint32_t size = ctab ? s32_handle_size(ctab) : 0;
    if (!p || size < 8) return;
    int n = (int16_t)gr16(p + 6) + 1;
    if (n <= 0 || 8 + 8 * (uint32_t)n > size) return;
    for (int k = 0; k < n; ++k) {
        uint32_t e = p + 8 + 8 * (uint32_t)k;
        if ((int16_t)gr16(e) != 0) continue;
        uint32_t rgb = gmemdup(g2h(e + 2), 6);
        DG("_SetWindowContentColor", w, rgb);
        gfree(rgb);
    }
}

static struct dialog *make_dialog(const struct dparams *p)
{
    ensure_callbacks();
    struct raw_item *raw = NULL;
    int count = 0;
    if (!parse_ditl(p->items, &raw, &count)) return NULL;
    uint32_t w = carbon_new_window(p->rect, p->title, 0, p->proc, p->behind, p->go_away, p->refcon);
    if (!w) {
        free(raw);
        return NULL;
    }
    if (p->flags & DF_COMPOSITING) {
        uint32_t slot = gcalloc(1, 12);
        DG("_GetWindowClass", w, slot);
        DG("_GetWindowAttributes", w, slot + 4);
        uint32_t cls = gr32(slot), attrs = gr32(slot + 4);
        CFStringRef title = NULL;
        struct cwindow *cw = carbon_window(w);
        if (cw && cw->title) title = CFRetain(cw->title);
        DG("_DisposeWindow", w);
        uint32_t r = dg_rect(p->rect);
        DG("_CreateNewWindow", cls, attrs | kWindowCompositingAttribute | kWindowStandardHandlerAttribute | kWindowLiveResizeAttribute, r, slot + 8);
        gfree(r);
        w = gr32(slot + 8);
        gfree(slot);
        if (!w) {
            if (title) CFRelease(title);
            free(raw);
            return NULL;
        }
        DG("_SetWRefCon", w, p->refcon);
        if (title) {
            DG("_SetWindowTitleWithCFString", w, s32_cf_to_guest(title));
            CFRelease(title);
        }
    }
    struct dialog *d = calloc(1, sizeof(*d));
    d->window = w;
    d->flags = p->flags;
    d->default_item = 1;
    d->mask = 0x817E;
    d->font = dialog_font;
    d->alert_icon = -1;
    d->std_type = -1;
    d->next = dialogs;
    dialogs = d;
    if (p->own_items) d->ditl = p->items;
    s32_window_register_drawable_observer(w, dialog_freed, d);
    uint32_t port = port_of(d);
    ctl_port_set_text(port, d->font, -1, -1, -1);
    struct cwindow *cw = carbon_window(w);
    if (p->flags & DF_THEME_BG) {
        int alert = cw && (cw->window_class == kAlertWindowClass || cw->window_class == kMovableAlertWindowClass);
        DG("_SetThemeWindowBackground", w,
           (uint32_t)(alert ? kThemeBrushAlertBackgroundActive : kThemeBrushDialogBackgroundActive), 0);
    } else if (p->dctb) {
        content_color(w, p->dctb);
    }
    uint32_t slot = gcalloc(1, 4);
    DG("_CreateRootControl", w, slot);
    gfree(slot);
    install_handler(d);
    grow_items(d, count);
    for (int k = 0; k < count; ++k) insert_raw(d, d->n, &raw[k]);
    free(raw);
    if (p->dftb) apply_dftb(d, p->dftb, 1);
    else if (p->ictb) apply_ictb(d, p->ictb, 1);
    set_default_tags(d);
    int first = next_edit(d, d->n);
    if (first) {
        set_focus(d, first, hierarchy(d));
        if (!hierarchy(d)) te_set_select(item_te(item_at(d, first)), 0, 0);
    }
    if (tsm_created && p->refcon == 'tmTE') tsm_created(d);
    if (p->position) place_word(w, p->position);
    if (p->visible) DG("_ShowWindow", w);
    return d;
}

static void drop_parent_handler(struct dialog *d);

static void dispose_dialog(struct dialog *d)
{
    drop_parent_handler(d);
    d->disposing = 1;
    uint32_t w = d->window;
    if (d->tsm_doc) {
        DG("_DeleteTSMDocument", d->tsm_doc);
        d->tsm_doc = 0;
    }
    d->disposing = 0;
    DG("_DisposeWindow", w);
    if (carbon_window(w)) {
        for (struct dialog *e = dialogs; e; e = e->next) {
            if (e == d) {
                dialog_freed(0, d);
                break;
            }
        }
    }
}

BRIDGE(b_NewDialog)
{
    struct dparams p;
    memset(&p, 0, sizeof(p));
    if (!A(c, 1)) {
        R32(c, 0);
        return;
    }
    memcpy(p.rect, AP(c, 1), 8);
    p.title = AP(c, 2);
    p.visible = (uint8_t)A(c, 3);
    p.proc = (int16_t)A(c, 4);
    p.behind = A(c, 5);
    p.go_away = (uint8_t)A(c, 6);
    p.refcon = A(c, 7);
    p.items = A(c, 8);
    p.own_items = 1;
    struct dialog *d = make_dialog(&p);
    R32(c, d ? d->window : 0);
}

BRIDGE(b_NewFeaturesDialog)
{
    struct dparams p;
    memset(&p, 0, sizeof(p));
    if (!A(c, 1)) {
        R32(c, 0);
        return;
    }
    memcpy(p.rect, AP(c, 1), 8);
    p.title = AP(c, 2);
    p.visible = (uint8_t)A(c, 3);
    p.proc = (int16_t)A(c, 4);
    p.behind = A(c, 5);
    p.go_away = (uint8_t)A(c, 6);
    p.refcon = A(c, 7);
    p.items = A(c, 8);
    p.own_items = 1;
    p.flags = A(c, 9);
    struct dialog *d = make_dialog(&p);
    R32(c, d ? d->window : 0);
}

static uint32_t copy_handle(uint32_t h)
{
    uint32_t n = s32_handle_size(h);
    uint32_t out = s32_handle_new(n, 0);
    if (out && n) memcpy(g2h(gr32(out)), g2h(gr32(h)), n);
    return out;
}

static uint32_t get_new_dialog(int16_t id, uint32_t behind)
{
    uint32_t h = res_handle('DLOG', id);
    uint32_t p = h ? gr32(h) : 0, size = h ? s32_handle_size(h) : 0;
    if (!p || size < 21) return 0;
    struct dparams dp;
    memset(&dp, 0, sizeof(dp));
    memcpy(dp.rect, g2h(p), 8);
    dp.proc = (int16_t)gr16(p + 8);
    dp.visible = gr8(p + 10) != 0;
    dp.go_away = gr8(p + 12) != 0;
    dp.refcon = gr32(p + 14);
    int16_t items_id = (int16_t)gr16(p + 18);
    uint8_t title[256];
    uint8_t tl = gr8(p + 20);
    if (21 + (uint32_t)tl > size) tl = (uint8_t)(size - 21);
    title[0] = tl;
    memcpy(title + 1, g2h(p + 21), tl);
    uint32_t at = 21 + tl;
    if (at & 1) ++at;
    dp.position = at + 2 <= size ? gr16(p + at) : 0;
    dp.title = title;
    dp.behind = behind;
    uint32_t ditl = res_handle('DITL', items_id);
    if (!ditl || !gr32(ditl)) return 0;
    dp.items = copy_handle(ditl);
    dp.own_items = 1;
    uint32_t dlgx = res_handle('dlgx', id);
    if (dlgx && gr32(dlgx) && s32_handle_size(dlgx) >= 6 && gr16(gr32(dlgx)) == 0) dp.flags = gr32(gr32(dlgx) + 2);
    dp.dctb = res_handle('dctb', id);
    dp.dftb = res_handle('dftb', items_id);
    dp.ictb = res_handle('ictb', items_id);
    int visible = dp.visible;
    dp.visible = 0;
    struct dialog *d = make_dialog(&dp);
    if (!d) {
        s32_handle_dispose(dp.items);
        return 0;
    }
    if (visible) DG("_ShowWindow", d->window);
    return d->window;
}

BRIDGE(b_GetNewDialog) { R32(c, get_new_dialog((int16_t)A(c, 0), A(c, 2))); }

BRIDGE(b_DisposeDialog)
{
    struct dialog *d = dlg_of(A(c, 0));
    if (d) dispose_dialog(d);
}

BRIDGE(b_GetDialogWindow) { R32(c, A(c, 0)); }

BRIDGE(b_GetDialogFromWindow) { R32(c, dlg_of(A(c, 0)) ? A(c, 0) : 0); }

BRIDGE(b_GetDialogPort)
{
    struct dialog *d = dlg_of(A(c, 0));
    R32(c, d ? port_of(d) : 0);
}

BRIDGE(b_SetPortDialogPort)
{
    struct dialog *d = dlg_of(A(c, 0));
    if (d) ctl_set_current_port(port_of(d));
}

static uint32_t item_handle(struct dialog *d, struct ditem *it)
{
    int base = base_of(it);
    if (is_control_item(base)) return it->control;
    if (base == IT_HELP) return 0;
    if (hierarchy(d) && (base == IT_ICON || base == IT_PICT)) return it->control;
    if (base == IT_STATIC) return it->text;
    if (base == IT_EDIT) {
        uint32_t te = item_te(it);
        return te ? te_text_handle(te) : 0;
    }
    if (base == IT_ICON || base == IT_PICT) return it->res;
    return it->proc;
}

BRIDGE(b_GetDialogItem)
{
    struct dialog *d = dlg_of(A(c, 0));
    struct ditem *it = item_at(d, (int16_t)A(c, 1));
    static const int16_t empty[4] = {0, 0, 0, 0};
    if (A(c, 2)) gw16(A(c, 2), it ? it->type : 0);
    if (A(c, 3)) gw32(A(c, 3), it ? item_handle(d, it) : 0);
    if (A(c, 4)) memcpy(AP(c, 4), it ? it->rect : empty, 8);
}

static void move_item(struct dialog *d, struct ditem *it, const int16_t r[4])
{
    memcpy(it->rect, r, 8);
    if (!it->control || base_of(it) == IT_RESCTL) return;
    DG("_MoveControl", it->control, (uint32_t)(int32_t)r[1], (uint32_t)(int32_t)r[0]);
    DG("_SizeControl", it->control, (uint32_t)(int32_t)(r[3] - r[1]), (uint32_t)(int32_t)(r[2] - r[0]));
    (void)d;
}

BRIDGE(b_SetDialogItem)
{
    struct dialog *d = dlg_of(A(c, 0));
    struct ditem *it = item_at(d, (int16_t)A(c, 1));
    if (!it) return;
    uint8_t type = (uint8_t)A(c, 2);
    uint32_t h = A(c, 3);
    it->type = (uint8_t)((it->type & 0x7F) | (type & IT_DISABLE));
    int base = base_of(it);
    if (base == IT_USER || base > IT_PICT || (base != IT_HELP && base != IT_BUTTON && base != IT_CHECK && base != IT_RADIO &&
                                              base != IT_RESCTL && base != IT_STATIC && base != IT_EDIT && base != IT_ICON &&
                                              base != IT_PICT)) {
        it->proc = h;
        if (it->control) {
            uint32_t g = gcalloc(1, 4);
            gw32(g, h);
            DG("_SetControlData", it->control, 0, kControlUserItemDrawProcTag, 4, g);
            gfree(g);
        }
    } else if (!hierarchy(d) && (base == IT_ICON || base == IT_PICT) && h && h != it->res) {
        it->res = h;
        if (base == IT_PICT && it->control) {
            uint32_t content = gcalloc(1, 8);
            gw16(content, kControlContentPictHandle);
            gw32(content + 2, h);
            DG("_SetControlData", it->control, 0, kControlPictureHandleTag, 4, content + 2);
            gfree(content);
        }
    }
    if (A(c, 4)) {
        int16_t r[4];
        memcpy(r, AP(c, 4), 8);
        if (memcmp(r, it->rect, 8)) move_item(d, it, r);
    }
}

BRIDGE(b_GetDialogItemAsControl)
{
    struct dialog *d = dlg_of(A(c, 0));
    struct ditem *it = item_at(d, (int16_t)A(c, 1));
    uint32_t control = 0;
    if (it && it->control && base_of(it) != IT_HELP && (hierarchy(d) || is_control_item(base_of(it)))) control = it->control;
    if (A(c, 2)) gw32(A(c, 2), control);
    R32(c, control ? noErr : (uint32_t)E_ITEM_NOT_CONTROL);
}

static void inval_rect(struct dialog *d, const int16_t r[4])
{
    uint32_t g = dg_rect(r);
    DG("_InvalWindowRect", d->window, g);
    gfree(g);
}

static void shift_control(struct ditem *it, int across)
{
    if (!it->control) return;
    uint32_t g = gcalloc(1, 8);
    DG("_GetControlBounds", it->control, g);
    int16_t r[4];
    memcpy(r, g2h(g), 8);
    gfree(g);
    DG("_MoveControl", it->control, (uint32_t)(int32_t)(r[1] + across), (uint32_t)(int32_t)r[0]);
}

BRIDGE(b_HideDialogItem)
{
    struct dialog *d = dlg_of(A(c, 0));
    int k = (int16_t)A(c, 1);
    struct ditem *it = item_at(d, k);
    if (!it || it->rect[1] >= 8192) return;
    int16_t old[4];
    memcpy(old, it->rect, 8);
    it->rect[1] = (int16_t)(it->rect[1] + 16384);
    it->rect[3] = (int16_t)(it->rect[3] + 16384);
    shift_control(it, 16384);
    inval_rect(d, old);
    if (d->focus == k) {
        int next = next_edit(d, k);
        focus_activate(d, 0);
        d->focus = 0;
        if (next && next != k) set_focus(d, next, 0);
    }
}

BRIDGE(b_ShowDialogItem)
{
    struct dialog *d = dlg_of(A(c, 0));
    int k = (int16_t)A(c, 1);
    struct ditem *it = item_at(d, k);
    if (!it || it->rect[1] <= 8192) return;
    it->rect[1] = (int16_t)(it->rect[1] - 16384);
    it->rect[3] = (int16_t)(it->rect[3] - 16384);
    shift_control(it, -16384);
    int16_t r[4];
    memcpy(r, it->rect, 8);
    if (base_of(it) == IT_RESCTL && it->control) {
        uint32_t g = gcalloc(1, 8);
        DG("_GetControlBounds", it->control, g);
        memcpy(r, g2h(g), 8);
        gfree(g);
    }
    inval_rect(d, r);
    if (base_of(it) == IT_EDIT && !d->focus) set_focus(d, k, 0);
}

BRIDGE(b_MoveDialogItem)
{
    struct dialog *d = dlg_of(A(c, 0));
    struct ditem *it = item_at(d, (int16_t)A(c, 1));
    if (!it) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    int16_t h = (int16_t)A(c, 2), v = (int16_t)A(c, 3);
    int16_t r[4] = {v, h, (int16_t)(v + it->rect[2] - it->rect[0]), (int16_t)(h + it->rect[3] - it->rect[1])};
    move_item(d, it, r);
    if (base_of(it) == IT_RESCTL && it->control) DG("_MoveControl", it->control, (uint32_t)(int32_t)h, (uint32_t)(int32_t)v);
    R32(c, noErr);
}

BRIDGE(b_SizeDialogItem)
{
    struct dialog *d = dlg_of(A(c, 0));
    struct ditem *it = item_at(d, (int16_t)A(c, 1));
    if (!it) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    int16_t r[4] = {it->rect[0], it->rect[1], (int16_t)(it->rect[0] + (int16_t)A(c, 3)), (int16_t)(it->rect[1] + (int16_t)A(c, 2))};
    move_item(d, it, r);
    if (base_of(it) == IT_RESCTL && it->control)
        DG("_SizeControl", it->control, (uint32_t)(int32_t)(int16_t)A(c, 2), (uint32_t)(int32_t)(int16_t)A(c, 3));
    R32(c, noErr);
}

static int in_rect(const int16_t r[4], int16_t v, int16_t h) { return v >= r[0] && v < r[2] && h >= r[1] && h < r[3]; }

static int find_item(struct dialog *d, int16_t v, int16_t h)
{
    if (hierarchy(d)) {
        uint32_t slot = gcalloc(1, 2);
        uint32_t control = DG("_FindControlUnderMouse", dg_point(v, h), d->window, slot);
        gfree(slot);
        int k = 0;
        if (control && dialog_of_control(control, &k) == d && !hidden(item_at(d, k))) return k;
    }
    for (int k = 1; k <= d->n; ++k) {
        struct ditem *it = item_at(d, k);
        if (!hidden(it) && in_rect(it->rect, v, h)) return k;
    }
    return 0;
}

BRIDGE(b_FindDialogItem)
{
    struct dialog *d = dlg_of(A(c, 0));
    int k = d ? find_item(d, (int16_t)(A(c, 1) & 0xFFFF), (int16_t)(A(c, 1) >> 16)) : 0;
    R32(c, (uint32_t)(k - 1));
}

BRIDGE(b_CountDITL)
{
    struct dialog *d = dlg_of(A(c, 0));
    R32(c, d ? (uint32_t)d->n : 0);
}

static void content_size(struct dialog *d, int16_t *width, int16_t *height)
{
    int16_t r[4];
    window_rect(d->window, kWindowContentRgn, r);
    *width = (int16_t)(r[3] - r[1]);
    *height = (int16_t)(r[2] - r[0]);
}

static void append_items(struct dialog *d, uint32_t h, int method)
{
    struct raw_item *raw = NULL;
    int count = 0;
    if (!parse_ditl(h, &raw, &count)) return;
    int16_t width, height;
    content_size(d, &width, &height);
    int16_t dh = 0, dv = 0;
    if (method == 1) dh = width;
    else if (method == 2) dv = height;
    else if (method < 0) {
        struct ditem *ref = item_at(d, -method);
        if (ref) {
            dv = ref->rect[0];
            dh = ref->rect[1];
        }
    }
    int16_t max_r = width, max_b = height;
    for (int k = 0; k < count; ++k) {
        raw[k].rect[0] = (int16_t)(raw[k].rect[0] + dv);
        raw[k].rect[2] = (int16_t)(raw[k].rect[2] + dv);
        raw[k].rect[1] = (int16_t)(raw[k].rect[1] + dh);
        raw[k].rect[3] = (int16_t)(raw[k].rect[3] + dh);
        insert_raw(d, d->n, &raw[k]);
        if (raw[k].rect[3] > max_r && raw[k].rect[1] < 8192) max_r = raw[k].rect[3];
        if (raw[k].rect[2] > max_b) max_b = raw[k].rect[2];
    }
    free(raw);
    if ((method == 1 || method == 2) && (max_r > width || max_b > height))
        DG("_SizeWindow", d->window, (uint32_t)max_r, (uint32_t)max_b, 1);
}

BRIDGE(b_AppendDITL)
{
    struct dialog *d = dlg_of(A(c, 0));
    if (d) append_items(d, A(c, 1), (int16_t)A(c, 2));
}

BRIDGE(b_AppendDialogItemList)
{
    struct dialog *d = dlg_of(A(c, 0));
    int16_t id = (int16_t)A(c, 1);
    uint32_t h = res_handle('DITL', id);
    if (!d || !h || !gr32(h)) {
        R32(c, (uint32_t)E_RES_NOT_FOUND);
        return;
    }
    int first = d->n + 1;
    append_items(d, h, (int16_t)A(c, 2));
    uint32_t dftb = res_handle('dftb', id);
    if (dftb) apply_dftb(d, dftb, first);
    R32(c, noErr);
}

BRIDGE(b_ShortenDITL)
{
    struct dialog *d = dlg_of(A(c, 0));
    int n = (int16_t)A(c, 1);
    while (d && n-- > 0 && d->n > 0) remove_item(d, d->n, 1);
}

BRIDGE(b_InsertDialogItem)
{
    struct dialog *d = dlg_of(A(c, 0));
    int after = (int16_t)A(c, 1);
    uint8_t type = (uint8_t)A(c, 2);
    uint32_t h = A(c, 3);
    int base = type & 0x7F;
    if (!d || !A(c, 4) ||
        (base != IT_USER && base != IT_HELP && base != IT_BUTTON && base != IT_CHECK && base != IT_RADIO &&
         base != IT_RESCTL && base != IT_STATIC && base != IT_EDIT && base != IT_ICON && base != IT_PICT)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    struct raw_item raw;
    memset(&raw, 0, sizeof(raw));
    raw.type = type;
    memcpy(raw.rect, AP(c, 4), 8);
    if (base == IT_RESCTL && h && gr32(h) && s32_handle_size(h) >= 2) {
        memcpy(raw.data, g2h(gr32(h)), 2);
        raw.len = 2;
    } else if (base != IT_ICON && base != IT_PICT && base != IT_USER && base != IT_HELP && h) {
        raw.len = handle_bytes(h, raw.data);
    }
    if (after < 0) after = 0;
    if (after > d->n) after = d->n;
    if (base == IT_PICT || base == IT_ICON) {
        grow_items(d, 1);
        memmove(&d->items[after + 1], &d->items[after], sizeof(struct ditem) * (size_t)(d->n - after));
        ++d->n;
        struct ditem *it = &d->items[after];
        memset(it, 0, sizeof(*it));
        it->type = type;
        memcpy(it->rect, raw.rect, 8);
        it->res = h;
        if (base == IT_PICT) {
            make_control(d, it, raw.data, 0);
        } else {
            uint32_t r = dg_rect(it->rect), slot = gcalloc(1, 4), content = gcalloc(1, 8);
            gw16(content, kControlContentCIconHandle);
            gw32(content + 2, h);
            DG("_CreateIconControl", d->window, r, content, 1, slot);
            it->control = gr32(slot);
            gfree(r);
            gfree(slot);
            gfree(content);
        }
        if (d->focus > after) ++d->focus;
    } else {
        insert_raw(d, after, &raw);
        if (base == IT_USER && h) {
            struct ditem *it = &d->items[after];
            it->proc = h;
            uint32_t g = gcalloc(1, 4);
            gw32(g, h);
            if (it->control) DG("_SetControlData", it->control, 0, kControlUserItemDrawProcTag, 4, g);
            gfree(g);
        }
    }
    R32(c, noErr);
}

BRIDGE(b_RemoveDialogItems)
{
    struct dialog *d = dlg_of(A(c, 0));
    int k = (int16_t)A(c, 1), n = (int16_t)A(c, 2);
    if (!d || k < 1 || k > d->n || n < 0) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    for (int j = 0; j < n && k <= d->n; ++j) remove_item(d, k, (uint8_t)A(c, 3) != 0);
    R32(c, noErr);
}

static void redraw_item(struct dialog *d, struct ditem *it)
{
    if (!it->control || hidden(it)) return;
    uint32_t saved;
    with_port(d, &saved);
    DG("_Draw1Control", it->control);
    uint32_t te = item_te(it);
    if (te && window_active(d) && item_at(d, d->focus) == it) te_redraw_selection(te);
    restore_port(saved);
}

static void set_item_text(struct dialog *d, struct ditem *it, const uint8_t *bytes, int n)
{
    if (base_of(it) == IT_STATIC) {
        if (!it->text) it->text = s32_handle_new(0, 1);
        s32_handle_resize(it->text, (uint32_t)n);
        if (n) memcpy(g2h(gr32(it->text)), bytes, (size_t)n);
        show_static(it);
    } else {
        uint32_t te = item_te(it);
        if (te) te_set_text(te, bytes, n);
    }
    redraw_item(d, it);
}

BRIDGE(b_GetDialogItemText)
{
    uint32_t h = A(c, 0), out = A(c, 1);
    if (!out) return;
    uint8_t bytes[256];
    int n = 0;
    int k = 0;
    struct dialog *d = dialog_of_control(h, &k);
    if (!d) d = dialog_of_text(h, &k);
    struct hiobject *v = d ? NULL : ctl_live(h);
    if (d) {
        n = item_text(item_at(d, k), bytes);
    } else if (v && ctl_is_text(v)) {
        CFStringRef s = ctl_text_get(v);
        uint8_t ps[256];
        ctl_pstring(s, ps);
        if (s) CFRelease(s);
        n = ps[0];
        memcpy(bytes, ps + 1, (size_t)n);
    } else if (!v) {
        n = handle_bytes(h, bytes);
    }
    gw8(out, (uint8_t)n);
    if (n) memcpy(g2h(out + 1), bytes, (size_t)n);
}

BRIDGE(b_SetDialogItemText)
{
    uint32_t h = A(c, 0), s = A(c, 1);
    if (!h) return;
    int n = s ? gr8(s) : 0;
    uint8_t bytes[256];
    if (n) memcpy(bytes, g2h(s + 1), (size_t)n);
    int k = 0;
    struct dialog *d = dialog_of_control(h, &k);
    if (!d) d = dialog_of_text(h, &k);
    if (d) {
        set_item_text(d, item_at(d, k), bytes, n);
        return;
    }
    struct hiobject *v = ctl_live(h);
    if (v) {
        if (ctl_is_text(v)) {
            CFStringRef t = ctl_mac_roman(bytes, (size_t)n);
            ctl_text_put(v, t);
            CFRelease(t);
        }
        return;
    }
    s32_handle_resize(h, (uint32_t)n);
    if (n && gr32(h)) memcpy(g2h(gr32(h)), bytes, (size_t)n);
}

BRIDGE(b_SelectDialogItemText)
{
    struct dialog *d = dlg_of(A(c, 0));
    int k = (int16_t)A(c, 1);
    struct ditem *it = item_at(d, k);
    if (!it || base_of(it) != IT_EDIT) return;
    set_focus(d, k, 0);
    uint32_t te = item_te(it);
    if (te) te_set_select(te, (int16_t)A(c, 2), (int16_t)A(c, 3));
}

static void refresh_params(void)
{
    for (struct dialog *d = dialogs; d; d = d->next) {
        for (int k = 1; k <= d->n; ++k) {
            struct ditem *it = item_at(d, k);
            if (base_of(it) == IT_STATIC) show_static(it);
        }
    }
}

BRIDGE(b_ParamText)
{
    for (int k = 0; k < 4; ++k) {
        uint32_t s = A(c, (unsigned)k);
        if (!s) continue;
        uint8_t n = gr8(s);
        params[k][0] = n;
        memcpy(params[k] + 1, g2h(s + 1), n);
    }
    refresh_params();
}

BRIDGE(b_GetParamText)
{
    for (int k = 0; k < 4; ++k) {
        uint32_t s = A(c, (unsigned)k);
        if (s) memcpy(g2h(s), params[k], (size_t)params[k][0] + 1);
    }
}

BRIDGE(b_SetDialogDefaultItem)
{
    struct dialog *d = dlg_of(A(c, 0));
    if (!d) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    d->default_item = (int16_t)A(c, 1);
    d->marks_default = 1;
    set_default_tags(d);
    R32(c, noErr);
}

BRIDGE(b_SetDialogCancelItem)
{
    struct dialog *d = dlg_of(A(c, 0));
    if (!d) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    d->cancel_item = (int16_t)A(c, 1);
    set_default_tags(d);
    R32(c, noErr);
}

BRIDGE(b_GetDialogDefaultItem)
{
    struct dialog *d = dlg_of(A(c, 0));
    R32(c, d ? (uint32_t)(int32_t)d->default_item : 0);
}

BRIDGE(b_GetDialogCancelItem)
{
    struct dialog *d = dlg_of(A(c, 0));
    R32(c, d ? (uint32_t)(int32_t)d->cancel_item : 0);
}

BRIDGE(b_GetDialogKeyboardFocusItem)
{
    struct dialog *d = dlg_of(A(c, 0));
    R32(c, d && d->focus ? (uint32_t)d->focus : (uint32_t)-1);
}

static uint32_t dialog_te(struct dialog *d)
{
    struct ditem *f = item_at(d, d->focus);
    if (f && item_te(f)) return item_te(f);
    for (int k = 1; k <= d->n; ++k) {
        uint32_t te = item_te(item_at(d, k));
        if (te) return te;
    }
    return 0;
}

BRIDGE(b_GetDialogTextEditHandle)
{
    struct dialog *d = dlg_of(A(c, 0));
    R32(c, d ? dialog_te(d) : 0);
}

BRIDGE(b_SetDialogTracksCursor)
{
    struct dialog *d = dlg_of(A(c, 0));
    if (d) d->tracks_cursor = (uint8_t)A(c, 1) != 0;
    R32(c, d ? noErr : (uint32_t)paramErr);
}

static int16_t text_height_for(struct dialog *d, struct ditem *it)
{
    uint8_t raw[256], shown[256];
    int n = handle_bytes(it->text, raw);
    int m = substitute(raw, n, shown);
    return (int16_t)te_wrapped_height(port_of(d), shown, m, (int16_t)(it->rect[3] - it->rect[1]), d->font, 0, 0);
}

BRIDGE(b_AutoSizeDialog)
{
    struct dialog *d = dlg_of(A(c, 0));
    if (!d) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    int16_t total = 0;
    int visible = (uint8_t)DG("_IsWindowVisible", d->window) != 0;
    int hid = 0;
    for (int k = 1; k <= d->n; ++k) {
        struct ditem *it = item_at(d, k);
        if (base_of(it) != IT_STATIC || hidden(it)) continue;
        int16_t need = text_height_for(d, it), have = (int16_t)(it->rect[2] - it->rect[0]);
        if (need <= have) continue;
        if (visible && !hid) {
            DG("_HideWindow", d->window);
            hid = 1;
        }
        int16_t grow = (int16_t)(need - have), old_bottom = it->rect[2];
        int16_t r[4] = {it->rect[0], it->rect[1], (int16_t)(it->rect[2] + grow), it->rect[3]};
        move_item(d, it, r);
        for (int j = 1; j <= d->n; ++j) {
            struct ditem *o = item_at(d, j);
            if (j == k || o->rect[0] < old_bottom) continue;
            int16_t m[4] = {(int16_t)(o->rect[0] + grow), o->rect[1], (int16_t)(o->rect[2] + grow), o->rect[3]};
            move_item(d, o, m);
            if (base_of(o) == IT_RESCTL && o->control) {
                uint32_t g = gcalloc(1, 8);
                DG("_GetControlBounds", o->control, g);
                int16_t cb[4];
                memcpy(cb, g2h(g), 8);
                gfree(g);
                DG("_MoveControl", o->control, (uint32_t)(int32_t)cb[1], (uint32_t)(int32_t)(cb[0] + grow));
            }
        }
        total = (int16_t)(total + grow);
    }
    if (total > 0) {
        int16_t width, height;
        content_size(d, &width, &height);
        DG("_SizeWindow", d->window, (uint32_t)width, (uint32_t)(height + total), 1);
    }
    if (hid) DG("_ShowWindow", d->window);
    R32(c, noErr);
}

BRIDGE(b_DrawDialog)
{
    struct dialog *d = dlg_of(A(c, 0));
    if (d) draw_dialog(d, NULL);
}

BRIDGE(b_UpdateDialog)
{
    struct dialog *d = dlg_of(A(c, 0));
    if (!d) return;
    if (!A(c, 1)) {
        draw_dialog(d, NULL);
        return;
    }
    struct qrgn *r = wm_rgn_new();
    wm_rgn_read(A(c, 1), r);
    draw_dialog(d, r);
    wm_rgn_free(r);
}

static int item_ok(struct dialog *d, int k)
{
    struct ditem *it = item_at(d, k);
    return it && enabled(it) && !hidden(it);
}

static void flash(struct dialog *d, int k)
{
    struct ditem *it = item_at(d, k);
    if (!it || base_of(it) != IT_BUTTON || !it->control) return;
    DG("_HiliteControl", it->control, kControlButtonPart);
    uint32_t slot = gcalloc(1, 4);
    DG("_Delay", 8, slot);
    gfree(slot);
    if (it->control) DG("_HiliteControl", it->control, 0);
}

static void track_cursor(struct dialog *d)
{
    if (!d->tracks_cursor) return;
    uint32_t saved, pt = gcalloc(1, 4);
    with_port(d, &saved);
    DG("_GetMouse", pt);
    restore_port(saved);
    int16_t v = (int16_t)gr16(pt), h = (int16_t)gr16(pt + 2);
    gfree(pt);
    int over = 0;
    for (int k = 1; k <= d->n; ++k) {
        struct ditem *it = item_at(d, k);
        if (base_of(it) == IT_EDIT && !hidden(it) && in_rect(it->rect, v, h)) over = 1;
    }
    DG("_SetThemeCursor", (uint32_t)(over ? kThemeIBeamCursor : kThemeArrowCursor));
}

static int std_filter(struct dialog *d, uint32_t e, uint32_t item)
{
    uint16_t what = gr16(e);
    uint32_t message = gr32(e + 2);
    uint16_t mods = gr16(e + 14);
    if (what == EV_KEYDOWN || what == EV_AUTOKEY) {
        uint8_t ch = (uint8_t)message;
        int k = 0;
        if (ch == 0x0D || ch == 0x03) k = d->default_item;
        else if (ch == 0x1B || (ch == '.' && (mods & M_CMD))) k = d->cancel_item;
        if (k && item_ok(d, k) && base_of(item_at(d, k)) != IT_CHECK && base_of(item_at(d, k)) != IT_RADIO) {
            flash(d, k);
            if (item) gw16(item, (uint16_t)k);
            return 1;
        }
        return 0;
    }
    if (what == EV_NULL || (what == EV_OS && (message >> 24) == 0xFA)) track_cursor(d);
    return 0;
}

static void b_std_filter(struct gcall *c)
{
    struct dialog *d = dlg_of(A(c, 0));
    R32(c, d && A(c, 1) ? (uint32_t)std_filter(d, A(c, 1), A(c, 2)) : 0);
}

BRIDGE(b_StdFilterProc)
{
    struct dialog *d = dlg_of(A(c, 0));
    R32(c, d && A(c, 1) ? (uint32_t)std_filter(d, A(c, 1), A(c, 2)) : 0);
}

BRIDGE(b_GetStdFilterProc)
{
    ensure_callbacks();
    if (A(c, 0)) gw32(A(c, 0), std_filter_cb);
    R32(c, noErr);
}

static int is_dialog_event(uint32_t e)
{
    uint16_t what = gr16(e);
    if (what == EV_UPDATE || what == EV_ACTIVATE) return dlg_of(gr32(e + 2)) != NULL;
    uint32_t front = DG0("_FrontWindow");
    return dlg_of(front) && (uint8_t)DG("_IsWindowActive", front);
}

BRIDGE(b_IsDialogEvent) { R32(c, A(c, 0) ? (uint32_t)is_dialog_event(A(c, 0)) : 0); }

static void global_to_local(struct dialog *d, uint32_t where, int16_t *v, int16_t *h)
{
    uint32_t saved, pt = gcalloc(1, 4);
    gw32(pt, where);
    with_port(d, &saved);
    DG("_GlobalToLocal", pt);
    restore_port(saved);
    *v = (int16_t)gr16(pt);
    *h = (int16_t)gr16(pt + 2);
    gfree(pt);
}

static int dialog_select(uint32_t e, uint32_t dlg_out, uint32_t item_out)
{
    uint16_t what = gr16(e);
    uint32_t message = gr32(e + 2);
    uint16_t mods = gr16(e + 14);
    if (what == EV_UPDATE || what == EV_ACTIVATE) {
        struct dialog *d = dlg_of(message);
        if (!d) return 0;
        if (dlg_out) gw32(dlg_out, d->window);
        if (what == EV_UPDATE) {
            uint32_t saved;
            with_port(d, &saved);
            DG("_BeginUpdate", d->window);
            draw_dialog(d, NULL);
            DG("_EndUpdate", d->window);
            restore_port(saved);
        } else {
            int on = (mods & M_ACTIVE) != 0;
            uint32_t root = 0, slot = gcalloc(1, 4);
            if ((int32_t)DG("_GetRootControl", d->window, slot) == noErr) root = gr32(slot);
            gfree(slot);
            if (root) DG(on ? "_ActivateControl" : "_DeactivateControl", root);
            focus_activate(d, on);
        }
        return 0;
    }
    uint32_t front = DG0("_FrontWindow");
    struct dialog *d = dlg_of(front);
    if (!d) return 0;
    ctl_set_current_port(port_of(d));
    if (dlg_out) gw32(dlg_out, d->window);
    int result = 0, hit = 0;
    if (what == EV_MDOWN) {
        int16_t v, h;
        global_to_local(d, gr32(e + 10), &v, &h);
        int k = find_item(d, v, h);
        struct ditem *it = item_at(d, k);
        if (!it) return 0;
        int base = base_of(it);
        if (is_control_item(base) && it->control) {
            int16_t part = (int16_t)DG("_TrackControl", it->control, dg_point(v, h), 0);
            if (part && enabled(it)) result = 1, hit = k;
        } else if (base == IT_EDIT) {
            if (d->focus != k) set_focus(d, k, 0);
            uint32_t te = item_te(it);
            if (te) {
                if (d->tsm_doc) DG("_FixTSMDocument", d->tsm_doc);
                te_click(te, v, h, (mods & M_SHIFT) != 0);
            }
            if (enabled(it)) result = 1, hit = k;
        } else if (base != IT_HELP && enabled(it)) {
            result = 1, hit = k;
        }
    } else if (what == EV_KEYDOWN || what == EV_AUTOKEY) {
        uint8_t ch = (uint8_t)message;
        if (mods & M_CMD) return 0;
        if (ch == 0x09) {
            int next = next_edit(d, d->focus ? d->focus : d->n);
            if (next) set_focus(d, next, 1);
            return 0;
        }
        struct ditem *f = item_at(d, d->focus);
        uint32_t te = f ? item_te(f) : 0;
        if (!te) return 0;
        te_key(te, ch);
        redraw_item(d, f);
        if (enabled(f)) result = 1, hit = d->focus;
    } else if (what == EV_NULL) {
        struct ditem *f = item_at(d, d->focus);
        uint32_t te = f ? item_te(f) : 0;
        if (te) te_idle(te);
    }
    if (result && item_out) gw16(item_out, (uint16_t)hit);
    return result;
}

BRIDGE(b_DialogSelect) { R32(c, A(c, 0) ? (uint32_t)dialog_select(A(c, 0), A(c, 1), A(c, 2)) : 0); }

static int timed_out(struct dialog *d)
{
    return d->timeout_secs && CFAbsoluteTimeGetCurrent() >= d->dismiss_at;
}

static int modal_loop(struct dialog *d, uint32_t filter, int16_t *out)
{
    uint32_t w = d->window;
    int began = (int32_t)DG("_BeginAppModalStateForWindow", w) == noErr;
    uint32_t e = gcalloc(1, 16), item = gcalloc(1, 4), which = gcalloc(1, 4);
    int done = 0;
    while (!done) {
        if (!dlg_of(w)) break;
        memset(g2h(e), 0, 16);
        uint32_t sleep = DG0("_GetCaretTime");
        if (d->timeout_secs) {
            double left = (d->dismiss_at - CFAbsoluteTimeGetCurrent()) * 60.0;
            if (left < sleep) sleep = left > 1 ? (uint32_t)left : 1;
        }
        DG("_WaitNextEvent", d->mask, e, sleep, 0);
        if (!dlg_of(w)) break;
        uint16_t what = gr16(e);
        if (what == EV_MDOWN || what == EV_MUP || what == EV_KEYDOWN || what == EV_AUTOKEY || what == EV_KEYUP) {
            if (d->timeout_secs) d->dismiss_at = CFAbsoluteTimeGetCurrent() + d->timeout_secs;
        }
        if (timed_out(d)) {
            *out = d->timeout_item;
            d->timeout_secs = 0;
            done = 1;
            break;
        }
        gw16(item, 0);
        int handled;
        if (filter) {
            uint32_t args[3] = {w, e, item};
            handled = (uint8_t)cpu_call(filter, args, 3) != 0;
        } else {
            handled = std_filter(d, e, item);
        }
        if (!dlg_of(w)) break;
        if (handled) {
            *out = (int16_t)gr16(item);
            done = 1;
            break;
        }
        if (d->hit_item) {
            *out = (int16_t)d->hit_item;
            d->hit_item = 0;
            done = 1;
            break;
        }
        what = gr16(e);
        if (what == EV_MDOWN) {
            uint32_t slot = gcalloc(1, 4);
            int16_t part = (int16_t)DG("_FindWindow", gr32(e + 10), slot);
            uint32_t hitw = gr32(slot);
            gfree(slot);
            if (hitw == w && part == inDrag) {
                struct cwindow *cw = carbon_window(w);
                if (cw && (cw->window_class == kMovableModalWindowClass || cw->window_class == kMovableAlertWindowClass))
                    DG("_DragWindow", w, gr32(e + 10), 0);
                continue;
            }
            if (hitw != w || part != inContent) {
                DG("_SysBeep", 1);
                continue;
            }
        }
        if (is_dialog_event(e)) {
            gw32(which, 0);
            if (dialog_select(e, which, item) && gr32(which) == w) {
                *out = (int16_t)gr16(item);
                done = 1;
            }
        }
    }
    gfree(e);
    gfree(item);
    gfree(which);
    if (began && carbon_window(w)) DG("_EndAppModalStateForWindow", w);
    return done;
}

BRIDGE(b_ModalDialog)
{
    struct dialog *d = dlg_of(DG0("_FrontWindow"));
    if (!d) return;
    int16_t item = 0;
    if (modal_loop(d, A(c, 0), &item) && A(c, 1)) gw16(A(c, 1), (uint16_t)item);
}

static void edit_command(uint32_t ref, void (*fn)(uint32_t te))
{
    struct dialog *d = dlg_of(ref);
    struct ditem *f = d ? item_at(d, d->focus) : NULL;
    uint32_t te = f ? item_te(f) : 0;
    if (!te) return;
    fn(te);
    redraw_item(d, f);
}

BRIDGE(b_DialogCut) { edit_command(A(c, 0), te_cut); }
BRIDGE(b_DialogCopy) { edit_command(A(c, 0), te_copy); }
BRIDGE(b_DialogPaste) { edit_command(A(c, 0), te_paste); }
BRIDGE(b_DialogDelete) { edit_command(A(c, 0), te_delete); }

BRIDGE(b_SetDialogTimeout)
{
    struct dialog *d = dlg_of(A(c, 0));
    if (!d) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    d->timeout_item = (int16_t)A(c, 1);
    d->timeout_secs = A(c, 2);
    d->dismiss_at = CFAbsoluteTimeGetCurrent() + d->timeout_secs;
    R32(c, noErr);
}

BRIDGE(b_GetDialogTimeout)
{
    struct dialog *d = dlg_of(A(c, 0));
    if (!d || !d->timeout_secs) {
        R32(c, (uint32_t)(d ? E_NO_TIMEOUT : paramErr));
        return;
    }
    double left = d->dismiss_at - CFAbsoluteTimeGetCurrent();
    if (A(c, 1)) gw16(A(c, 1), (uint16_t)d->timeout_item);
    if (A(c, 2)) gw32(A(c, 2), d->timeout_secs);
    if (A(c, 3)) gw32(A(c, 3), left > 0 ? (uint32_t)floor(left) : 0);
    R32(c, noErr);
}

BRIDGE(b_SetModalDialogEventMask)
{
    struct dialog *d = dlg_of(A(c, 0));
    if (d) d->mask = (uint16_t)A(c, 1);
    R32(c, d ? noErr : (uint32_t)paramErr);
}

BRIDGE(b_GetModalDialogEventMask)
{
    struct dialog *d = dlg_of(A(c, 0));
    if (d && A(c, 1)) gw16(A(c, 1), d->mask);
    R32(c, d ? noErr : (uint32_t)paramErr);
}

BRIDGE(b_SetDialogFont) { dialog_font = (int16_t)A(c, 0); }

static void record_texts(struct dialog *d)
{
    char first[512] = "", rest[1024] = "";
    int seen = 0;
    for (int k = 1; k <= d->n; ++k) {
        struct ditem *it = item_at(d, k);
        if (base_of(it) != IT_STATIC) continue;
        uint8_t raw[256], shown[256];
        int n = handle_bytes(it->text, raw);
        int m = substitute(raw, n, shown);
        CFStringRef s = CFStringCreateWithBytes(NULL, shown, m, kCFStringEncodingMacRoman, false);
        char utf[768] = "";
        if (s) {
            CFStringGetCString(s, utf, sizeof(utf), kCFStringEncodingUTF8);
            CFRelease(s);
        }
        if (!seen++) snprintf(first, sizeof(first), "%s", utf);
        else {
            size_t l = strlen(rest);
            snprintf(rest + l, sizeof(rest) - l, "%s%s", l ? "\n" : "", utf);
        }
    }
    s32_record_alert(first, rest);
    if (s32_headless()) s32_warn("alert: %s%s%s", first, *rest ? " -- " : "", rest);
}

static int16_t run_alert(int16_t id, uint32_t filter, int icon)
{
    uint32_t h = res_handle('ALRT', id);
    uint32_t p = h ? gr32(h) : 0, size = h ? s32_handle_size(h) : 0;
    if (!p || size < 12) return -1;
    if (!have_last_alert || id != last_alert_id) alert_stage = 0;
    last_alert_id = id;
    have_last_alert = 1;
    uint16_t stages = gr16(p + 10);
    int nibble = (stages >> (4 * alert_stage)) & 0xF;
    int16_t after = (int16_t)(alert_stage < 3 ? alert_stage + 1 : 3);
    int beeps = nibble & 3;
    for (int k = 0; k < beeps; ++k) DG("_SysBeep", 1);
    if (!(nibble & 4)) {
        alert_stage = after;
        return -1;
    }
    struct dparams dp;
    memset(&dp, 0, sizeof(dp));
    memcpy(dp.rect, g2h(p), 8);
    int16_t items_id = (int16_t)gr16(p + 8);
    dp.position = size >= 14 ? gr16(p + 12) : 0;
    uint32_t ditl = res_handle('DITL', items_id);
    if (!ditl || !gr32(ditl)) return -1;
    uint32_t alrx = res_handle('alrx', id);
    uint32_t xp = alrx ? gr32(alrx) : 0, xs = alrx ? s32_handle_size(alrx) : 0;
    uint8_t title[256] = {0};
    int movable = 0;
    if (xp && xs >= 10) {
        uint16_t version = gr16(xp);
        dp.flags = gr32(xp + 2) & (DF_THEME_BG | DF_HIERARCHY | DF_COMPOSITING);
        movable = (gr32(xp + 2) & 4) != 0;
        uint32_t at = version == 0 ? 28 : 12;
        if (at < xs) {
            uint8_t n = gr8(xp + at);
            if (at + 1 + n > xs) n = (uint8_t)(xs - at - 1);
            title[0] = n;
            memcpy(title + 1, g2h(xp + at + 1), n);
        }
    }
    dp.title = movable ? title : NULL;
    dp.proc = movable ? PROC_MOVABLE_ALERT : PROC_ALERT;
    dp.behind = 0xFFFFFFFFu;
    dp.items = copy_handle(ditl);
    dp.own_items = 1;
    dp.dctb = res_handle('actb', id);
    dp.dftb = res_handle('dftb', items_id);
    dp.ictb = res_handle('ictb', items_id);
    dp.alert = 1;
    struct dialog *d = make_dialog(&dp);
    if (!d) {
        s32_handle_dispose(dp.items);
        return -1;
    }
    d->default_item = (nibble & 8) ? 2 : 1;
    d->marks_default = 1;
    d->cancel_item = d->default_item == 1 ? 2 : 1;
    set_default_tags(d);
    if (icon >= 0) {
        d->alert_icon = icon;
        uint32_t cicn = res_handle('cicn', (int16_t)icon), ic = cicn ? cicn : res_handle('ICON', (int16_t)icon);
        if (ic) {
            int16_t r[4] = {10, 20, 42, 52};
            uint32_t g = dg_rect(r), slot = gcalloc(1, 4), content = gcalloc(1, 8);
            gw16(content, (uint16_t)(cicn ? kControlContentCIconRes : kControlContentICONRes));
            gw16(content + 2, (uint16_t)icon);
            DG("_CreateIconControl", d->window, g, content, 1, slot);
            d->icon_control = gr32(slot);
            gfree(g);
            gfree(slot);
            gfree(content);
        }
    }
    record_texts(d);
    uint32_t w = d->window;
    DG("_ShowWindow", w);
    DG("_SelectWindow", w);
    int16_t item = -1;
    modal_loop(d, filter, &item);
    alert_stage = after;
    struct dialog *still = dlg_of(w);
    if (still) dispose_dialog(still);
    return item;
}

BRIDGE(b_Alert) { R32(c, (uint32_t)(int32_t)run_alert((int16_t)A(c, 0), A(c, 1), -1)); }
BRIDGE(b_StopAlert) { R32(c, (uint32_t)(int32_t)run_alert((int16_t)A(c, 0), A(c, 1), 0)); }
BRIDGE(b_NoteAlert) { R32(c, (uint32_t)(int32_t)run_alert((int16_t)A(c, 0), A(c, 1), 1)); }
BRIDGE(b_CautionAlert) { R32(c, (uint32_t)(int32_t)run_alert((int16_t)A(c, 0), A(c, 1), 2)); }

BRIDGE(b_GetAlertStage) { R32(c, (uint32_t)alert_stage); }

BRIDGE(b_ResetAlertStage)
{
    have_last_alert = 0;
    alert_stage = 0;
}

struct std_params {
    int help;
    CFStringRef titles[3];
    int16_t default_button, cancel_button;
    uint16_t position;
    uint32_t flags;
    uint32_t icon;
};

static CFStringRef default_title(int k)
{
    return k == 0 ? CFSTR("OK") : k == 1 ? CFSTR("Cancel") : CFSTR("Don't Save");
}

static void std_text_item(struct dialog *d, int16_t r[4], CFStringRef s, int16_t theme_font)
{
    grow_items(d, 1);
    struct ditem *it = &d->items[d->n++];
    memset(it, 0, sizeof(*it));
    it->type = IT_STATIC | IT_DISABLE;
    memcpy(it->rect, r, 8);
    CFIndex length = s ? CFStringGetLength(s) : 0, used = 0;
    if (s) CFStringGetBytes(s, CFRangeMake(0, length), kCFStringEncodingMacRoman, '?', false, NULL, 0, &used);
    if (used > 255) used = 255;
    uint8_t bytes[256];
    if (s) CFStringGetBytes(s, CFRangeMake(0, length), kCFStringEncodingMacRoman, '?', false, bytes, used, &used);
    it->text = s32_handle_new((uint32_t)used, 1);
    if (used) memcpy(g2h(gr32(it->text)), bytes, (size_t)used);
    uint32_t g = dg_rect(r), slot = gcalloc(1, 4);
    DG("_CreateStaticTextControl", d->window, g, 0, 0, slot);
    it->control = gr32(slot);
    gfree(g);
    gfree(slot);
    struct hiobject *v = ctl_live(it->control);
    if (v && s) {
        CFMutableStringRef copy = CFStringCreateMutableCopy(NULL, 0, s);
        ctl_text_put(v, copy);
        CFRelease(copy);
    }
    uint8_t style[24];
    memset(style, 0, sizeof(style));
    int16_t flags = kControlUseThemeFontIDMask;
    memcpy(style, &flags, 2);
    memcpy(style + 2, &theme_font, 2);
    set_font_style(it, style);
}

static double text_height(CFStringRef s, int font, double width)
{
    double w = 0, h = 0, b = 0;
    if (s && CFStringGetLength(s)) ctl_text_size(s, font, width, &w, &h, &b);
    return h;
}

static double text_width(CFStringRef s, int font)
{
    double w = 0, h = 0, b = 0;
    if (s) ctl_text_size(s, font, 0, &w, &h, &b);
    return w;
}

static struct dialog *make_standard(int type, CFStringRef error, CFStringRef expl, const struct std_params *p, int sheet,
                                    uint32_t target)
{
    ensure_callbacks();
    const int width = 474, margin = 24;
    int text_left = 104, text_w = 338;
    double eh = text_height(error, kThemeEmphasizedSystemFont, text_w);
    double xh = text_height(expl, kThemeSmallSystemFont, text_w);
    int16_t er[4] = {15, (int16_t)text_left, (int16_t)(15 + ceil(eh)), (int16_t)(text_left + text_w)};
    int16_t xr[4] = {(int16_t)(er[2] + 8), (int16_t)text_left, (int16_t)(er[2] + 8 + ceil(xh)), (int16_t)(text_left + text_w)};
    int text_bottom = expl ? xr[2] : er[2];
    int top = (text_bottom > 55 ? text_bottom : 55) + 29;
    int height = top + 40;
    int16_t bounds[4] = {100, 100, (int16_t)(100 + height), (int16_t)(100 + width)};
    uint8_t notitle[1] = {0};
    uint32_t w = carbon_new_window(bounds, notitle, 0, (int16_t)(sheet ? PROC_SHEET : PROC_MOVABLE_MODAL), 0xFFFFFFFFu, 0, 0);
    if (!w) return NULL;
    struct dialog *d = calloc(1, sizeof(*d));
    d->window = w;
    d->flags = DF_HIERARCHY | DF_THEME_BG;
    d->mask = 0x817E;
    d->font = 0;
    d->alert_icon = -1;
    d->standard = 1;
    d->sheet = sheet;
    d->std_type = type;
    if (p->icon && icon_ref_retain(p->icon)) d->std_icon = p->icon;
    d->std_target = target;
    d->std_flags = p->flags;
    d->std_position = p->position;
    d->next = dialogs;
    dialogs = d;
    s32_window_register_drawable_observer(w, dialog_freed, d);
    DG("_SetThemeWindowBackground", w, (uint32_t)kThemeBrushAlertBackgroundActive, 0);
    uint32_t slot = gcalloc(1, 4);
    DG("_CreateRootControl", w, slot);
    gfree(slot);
    install_handler(d);
    int right = width - margin;
    int16_t brs[4][4];
    for (int k = 0; k < 4; ++k) {
        CFStringRef t = k < 3 ? p->titles[k] : CFSTR("?");
        double tw = text_width(t, kThemePushButtonFont);
        int bw = k == 3 ? 20 : (int)ceil(tw) + 28;
        if (k < 3 && bw < 70) bw = 70;
        int left;
        if (k == 0 || k == 1) {
            left = right - bw;
            if (p->titles[k]) right = left - 12;
        } else if (k == 2) {
            left = text_left + 8;
        } else {
            left = 20;
        }
        int16_t r[4] = {(int16_t)top, (int16_t)left, (int16_t)(top + 20), (int16_t)(left + bw)};
        memcpy(brs[k], r, 8);
    }
    for (int k = 0; k < 4; ++k) {
        grow_items(d, 1);
        struct ditem *it = &d->items[d->n++];
        memset(it, 0, sizeof(*it));
        it->type = IT_BUTTON;
        memcpy(it->rect, brs[k], 8);
        CFStringRef t = k < 3 ? p->titles[k] : CFSTR("?");
        uint32_t g = dg_rect(brs[k]), out = gcalloc(1, 4);
        DG("_CreatePushButtonControl", w, g, t ? s32_cf_to_guest(t) : 0, out);
        it->control = gr32(out);
        gfree(g);
        gfree(out);
        int present = k < 3 ? p->titles[k] != NULL : p->help;
        if (!present) {
            it->rect[1] = (int16_t)(it->rect[1] + 16384);
            it->rect[3] = (int16_t)(it->rect[3] + 16384);
            if (it->control) DG("_HideControl", it->control);
        }
    }
    uint32_t g = dg_rect(std_icon_rect), out = gcalloc(1, 4);
    DG("_CreateUserPaneControl", w, g, 0, out);
    d->icon_control = gr32(out);
    if (d->icon_control) {
        gw32(out, user_draw_cb);
        DG("_SetControlData", d->icon_control, 0, kControlUserPaneDrawProcTag, 4, out);
    }
    gfree(g);
    gfree(out);
    std_text_item(d, er, error, kThemeEmphasizedSystemFont);
    if (expl) std_text_item(d, xr, expl, kThemeSmallSystemFont);
    d->default_item = p->default_button;
    d->marks_default = 1;
    d->cancel_item = p->cancel_button;
    set_default_tags(d);
    CFTypeRef keep[5] = {error, expl, p->titles[0], p->titles[1], p->titles[2]};
    for (int k = 0; k < 5; ++k) {
        if (keep[k]) d->retained[d->nretained++] = CFRetain(keep[k]);
    }
    if (!sheet) place_method(w, p->position);
    if (sheet) {
        uint32_t spec = gcalloc(1, 32);
        uint32_t pairs[8] = {kEventClassKeyboard, kEventRawKeyDown, kEventClassMouse, kEventMouseDown, kEventClassWindow,
                             kEventWindowSheetOpened, kEventClassWindow, kEventWindowSheetClosed};
        for (int k = 0; k < 8; ++k) gw32(spec + 4 * (uint32_t)k, pairs[k]);
        DG("_InstallEventHandler", DG("_GetWindowEventTarget", w), sheet_cb, 4, spec, w, 0);
        gfree(spec);
    }
    return d;
}

static CFStringRef title_from(uint32_t v, int k, int is_pascal)
{
    if (v == 0xFFFFFFFFu) return CFRetain(default_title(k));
    if (!v) return k == 0 ? CFRetain(default_title(0)) : NULL;
    if (is_pascal) return CFStringCreateWithBytes(NULL, g2h(v + 1), gr8(v), kCFStringEncodingMacRoman, false);
    CFTypeRef s = s32_cf_from_guest(v);
    if (s && CFGetTypeID(s) == CFStringGetTypeID()) return CFRetain(s);
    return k == 0 ? CFRetain(default_title(0)) : NULL;
}

static void read_cf_params(uint32_t p, struct std_params *out)
{
    memset(out, 0, sizeof(*out));
    if (!p) {
        out->titles[0] = CFRetain(default_title(0));
        out->default_button = 1;
        return;
    }
    out->help = gr8(p + 5) != 0;
    for (int k = 0; k < 3; ++k) out->titles[k] = title_from(gr32(p + 6 + 4 * (uint32_t)k), k, 0);
    out->default_button = (int16_t)gr16(p + 18);
    out->cancel_button = (int16_t)gr16(p + 20);
    out->position = gr16(p + 22);
    out->flags = gr32(p + 24);
    if (gr32(p) == kStdCFStringAlertVersionTwo) out->icon = gr32(p + 28);
}

static void free_params(struct std_params *p)
{
    for (int k = 0; k < 3; ++k) {
        if (p->titles[k]) CFRelease(p->titles[k]);
    }
}

static CFStringRef cf_arg(uint32_t v)
{
    CFTypeRef s = s32_cf_from_guest(v);
    return s && CFGetTypeID(s) == CFStringGetTypeID() ? s : NULL;
}

BRIDGE(b_CreateStandardAlert)
{
    int type = (int16_t)A(c, 0);
    CFStringRef error = cf_arg(A(c, 1)), expl = A(c, 2) ? cf_arg(A(c, 2)) : NULL;
    if (A(c, 4)) gw32(A(c, 4), 0);
    if (!error || type < 0 || type > 3) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    struct std_params p;
    read_cf_params(A(c, 3), &p);
    struct dialog *d = make_standard(type, error, expl, &p, 0, 0);
    free_params(&p);
    if (A(c, 4)) gw32(A(c, 4), d ? d->window : 0);
    R32(c, d ? noErr : (uint32_t)paramErr);
}

static void std_record(struct dialog *d)
{
    char a[1024] = "", b[1024] = "";
    CFStringRef error = d->nretained > 0 ? d->retained[0] : NULL;
    CFStringRef expl = NULL;
    struct ditem *x = item_at(d, 6);
    if (x && !hidden(x) && d->nretained > 1 && CFGetTypeID(d->retained[1]) == CFStringGetTypeID()) expl = d->retained[1];
    if (error) CFStringGetCString(error, a, sizeof(a), kCFStringEncodingUTF8);
    if (expl) CFStringGetCString(expl, b, sizeof(b), kCFStringEncodingUTF8);
    s32_record_alert(a, b);
    if (s32_headless()) s32_warn("alert: %s%s%s", a, *b ? " -- " : "", b);
}

static int32_t run_standard(struct dialog *d, uint32_t filter, int16_t *out)
{
    uint32_t w = d->window;
    place_method(w, d->std_position);
    std_record(d);
    DG("_ShowWindow", w);
    DG("_SelectWindow", w);
    int16_t item = 0;
    if (!modal_loop(d, filter, &item)) return noErr;
    if (out) *out = item;
    if (item == 4 && (d->std_flags & SA_NO_CLOSE_HELP)) return noErr;
    struct dialog *still = dlg_of(w);
    if (still) dispose_dialog(still);
    return noErr;
}

BRIDGE(b_RunStandardAlert)
{
    struct dialog *d = dlg_of(A(c, 0));
    if (!d || !d->standard) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    int16_t item = 0;
    int32_t err = run_standard(d, A(c, 1), &item);
    if (A(c, 2)) gw16(A(c, 2), (uint16_t)item);
    R32(c, (uint32_t)err);
}

BRIDGE(b_StandardAlert)
{
    int type = (int16_t)A(c, 0);
    uint32_t pe = A(c, 1), px = A(c, 2), pp = A(c, 3);
    if (!pe || type < 0 || type > 3) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    CFStringRef error = CFStringCreateWithBytes(NULL, g2h(pe + 1), gr8(pe), kCFStringEncodingMacRoman, false);
    CFStringRef expl = px ? CFStringCreateWithBytes(NULL, g2h(px + 1), gr8(px), kCFStringEncodingMacRoman, false) : NULL;
    struct std_params p;
    memset(&p, 0, sizeof(p));
    uint32_t filter = 0;
    if (pp) {
        p.help = gr8(pp + 1) != 0;
        filter = gr32(pp + 2);
        for (int k = 0; k < 3; ++k) p.titles[k] = title_from(gr32(pp + 6 + 4 * (uint32_t)k), k, 1);
        p.default_button = (int16_t)gr16(pp + 18);
        p.cancel_button = (int16_t)gr16(pp + 20);
        p.position = gr16(pp + 22);
    } else {
        p.titles[0] = CFRetain(default_title(0));
        p.default_button = 1;
    }
    struct dialog *d = make_standard(type, error, expl, &p, 0, 0);
    free_params(&p);
    CFRelease(error);
    if (expl) CFRelease(expl);
    int16_t item = 0;
    int32_t err = d ? run_standard(d, filter, &item) : paramErr;
    if (A(c, 4)) gw16(A(c, 4), (uint16_t)item);
    R32(c, (uint32_t)err);
}

static void send_command(uint32_t target, uint32_t command)
{
    if (!target || !command) return;
    uint32_t e = carbon_event_create(kEventClassCommand, kEventCommandProcess, nil);
    uint8_t cmd[14];
    memset(cmd, 0, sizeof(cmd));
    memcpy(cmd + 4, &command, 4);
    carbon_event_set_param(e, kEventParamDirectObject, typeHICommand, 14, cmd);
    carbon_send(e, target, 0);
    carbon_event_release(e);
}

static void drop_parent_handler(struct dialog *d)
{
    if (!d->parent_handler) return;
    DG("_RemoveEventHandler", d->parent_handler);
    d->parent_handler = 0;
}

static void close_sheet(struct dialog *d, uint32_t command)
{
    uint32_t w = d->window, target = d->std_target;
    drop_parent_handler(d);
    int keep = (d->std_flags & SA_NO_DISPOSE) != 0;
    DG("_HideSheetWindow", w);
    if (!keep) {
        struct dialog *still = dlg_of(w);
        if (still) dispose_dialog(still);
    }
    send_command(target, command);
    if (carbon_window(w)) send_command(carbon_window_target(w), command);
}

static uint32_t command_for(int item)
{
    switch (item) {
    case 1: return kHICommandOK;
    case 2: return kHICommandCancel;
    case 3: return 'othr';
    case 4: return kHICommandAppHelp;
    }
    return 0;
}

static void sheet_hit(struct dialog *d, int item)
{
    if (item == 4) {
        send_command(d->std_target, kHICommandAppHelp);
        return;
    }
    close_sheet(d, command_for(item));
}

static void b_sheet(struct gcall *c)
{
    struct dialog *d = dlg_of(A(c, 2));
    uint32_t e = A(c, 1);
    R32(c, (uint32_t)eventNotHandledErr);
    if (!d) return;
    if (carbon_event_class(e) == kEventClassWindow) {
        if (carbon_event_kind(e) == kEventWindowSheetOpened && !d->parent_handler) {
            uint32_t slot = gcalloc(1, 4), spec = gcalloc(1, 8);
            DG("_GetSheetWindowParent", d->window, slot);
            uint32_t parent = gr32(slot);
            gw32(spec, kEventClassKeyboard);
            gw32(spec + 4, kEventRawKeyDown);
            if (parent) DG("_InstallEventHandler", DG("_GetWindowEventTarget", parent), sheet_cb, 1, spec, d->window, slot);
            d->parent_handler = parent ? gr32(slot) : 0;
            gfree(slot);
            gfree(spec);
        } else if (carbon_event_kind(e) == kEventWindowSheetClosed) {
            drop_parent_handler(d);
        }
        return;
    }
    if (carbon_event_class(e) == kEventClassKeyboard) {
        uint8_t ch = 0;
        uint32_t mods = 0;
        carbon_event_get_param(e, kEventParamKeyMacCharCodes, typeChar, 1, &ch);
        carbon_event_get_param(e, kEventParamKeyModifiers, typeUInt32, 4, &mods);
        int k = 0;
        if (ch == 0x0D || ch == 0x03) k = d->default_item;
        else if (ch == 0x1B || (ch == '.' && (mods & cmdKey))) k = d->cancel_item;
        if (!k || !item_ok(d, k)) return;
        flash(d, k);
        R32(c, noErr);
        sheet_hit(d, k);
        return;
    }
    double gh = 0, gv = 0;
    if (!carbon_event_get_point(e, kEventParamMouseLocation, &gh, &gv)) return;
    int16_t cr[4];
    window_rect(d->window, kWindowContentRgn, cr);
    int16_t v = (int16_t)lround(gv) - cr[0], h = (int16_t)lround(gh) - cr[1];
    int k = find_item(d, v, h);
    struct ditem *it = item_at(d, k);
    if (!it || base_of(it) != IT_BUTTON || !it->control) return;
    R32(c, noErr);
    uint32_t saved;
    with_port(d, &saved);
    int16_t part = (int16_t)DG("_TrackControl", it->control, dg_point(v, h), 0);
    restore_port(saved);
    if (part && enabled(it)) sheet_hit(d, k);
}

BRIDGE(b_CreateStandardSheet)
{
    int type = (int16_t)A(c, 0);
    CFStringRef error = cf_arg(A(c, 1)), expl = A(c, 2) ? cf_arg(A(c, 2)) : NULL;
    if (A(c, 5)) gw32(A(c, 5), 0);
    if (!error || type < 0 || type > 3) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    struct std_params p;
    read_cf_params(A(c, 3), &p);
    struct dialog *d = make_standard(type, error, expl, &p, 1, A(c, 4));
    free_params(&p);
    if (A(c, 5)) gw32(A(c, 5), d ? d->window : 0);
    R32(c, d ? noErr : (uint32_t)paramErr);
}

BRIDGE(b_CloseStandardSheet)
{
    struct dialog *d = dlg_of(A(c, 0));
    if (!d || !d->sheet) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    close_sheet(d, A(c, 1));
    R32(c, noErr);
}

static int classic_keys(struct hiobject *v)
{
    struct dialog *d = dialog_of_control(v->ref, NULL);
    return d && !compositing(d);
}

static void ensure_callbacks(void)
{
    if (user_draw_cb) return;
    user_draw_cb = bridge_callback(b_user_draw, "Dialog Manager user item drawing");
    std_filter_cb = bridge_callback(b_std_filter, "StdFilterProc");
    handler_cb = bridge_callback(b_handler, "Dialog Manager dialog handler");
    sheet_cb = bridge_callback(b_sheet, "Dialog Manager standard sheet handler");
    hit_cb = bridge_callback(b_hit, "Dialog Manager control hit handler");
}

static void (*tsm_hook)(uint32_t window);

static void tsm_created_bridge(struct dialog *d)
{
    d->tsmte = 1;
    if (tsm_hook) tsm_hook(d->window);
}

void dlg_set_tsm_hook(void (*hook)(uint32_t window))
{
    tsm_hook = hook;
    tsm_created = tsm_created_bridge;
}

uint32_t dlg_tsm_doc(uint32_t window, int set, uint32_t value)
{
    struct dialog *d = dlg_of(window);
    if (!d) return 0;
    if (set) d->tsm_doc = value;
    return d->tsm_doc;
}

uint32_t dlg_tsm_rec(uint32_t window, int set, uint32_t value)
{
    struct dialog *d = dlg_of(window);
    if (!d) return 0;
    if (set) d->tsm_rec = value;
    return d->tsm_rec;
}

int dlg_is_tsmte(uint32_t window)
{
    struct dialog *d = dlg_of(window);
    return d && d->tsmte;
}

uint32_t dlg_text_te(uint32_t window)
{
    struct dialog *d = dlg_of(window);
    return d ? dialog_te(d) : 0;
}

int dlg_exists(uint32_t window) { return dlg_of(window) != NULL; }

/* not from a cooperative thread: the main one waits for its turn then */
#define ALERT_ON_MAIN(name) \
    static void name##_main(struct gcall *c) \
    { \
        if (s32_cooperative_thread()) name(c); \
        else s32_bridge_on_main(c, name); \
    }

ALERT_ON_MAIN(b_NewDialog)
ALERT_ON_MAIN(b_NewFeaturesDialog)
ALERT_ON_MAIN(b_GetNewDialog)
ALERT_ON_MAIN(b_DisposeDialog)
ALERT_ON_MAIN(b_ModalDialog)
ALERT_ON_MAIN(b_Alert)
ALERT_ON_MAIN(b_StopAlert)
ALERT_ON_MAIN(b_NoteAlert)
ALERT_ON_MAIN(b_CautionAlert)
ALERT_ON_MAIN(b_CreateStandardAlert)
ALERT_ON_MAIN(b_RunStandardAlert)
ALERT_ON_MAIN(b_StandardAlert)
ALERT_ON_MAIN(b_CreateStandardSheet)

static const struct bridge_def defs[] = {
    BFN("_NewDialog", b_NewDialog_main),
    BFN("_NewColorDialog", b_NewDialog_main),
    BFN("_NewFeaturesDialog", b_NewFeaturesDialog_main),
    BFN("_GetNewDialog", b_GetNewDialog_main),
    BFN("_DisposeDialog", b_DisposeDialog_main),
    BFN("_GetDialogWindow", b_GetDialogWindow),
    BFN("_GetDialogFromWindow", b_GetDialogFromWindow),
    BFN("_GetDialogPort", b_GetDialogPort),
    BFN("_SetPortDialogPort", b_SetPortDialogPort),
    BFN("_GetDialogItem", b_GetDialogItem),
    BFN("_SetDialogItem", b_SetDialogItem),
    BFN("_GetDialogItemAsControl", b_GetDialogItemAsControl),
    BFN("_HideDialogItem", b_HideDialogItem),
    BFN("_ShowDialogItem", b_ShowDialogItem),
    BFN("_MoveDialogItem", b_MoveDialogItem),
    BFN("_SizeDialogItem", b_SizeDialogItem),
    BFN("_FindDialogItem", b_FindDialogItem),
    BFN("_CountDITL", b_CountDITL),
    BFN("_AppendDITL", b_AppendDITL),
    BFN("_AppendDialogItemList", b_AppendDialogItemList),
    BFN("_ShortenDITL", b_ShortenDITL),
    BFN("_InsertDialogItem", b_InsertDialogItem),
    BFN("_RemoveDialogItems", b_RemoveDialogItems),
    BFN("_GetDialogItemText", b_GetDialogItemText),
    BFN("_SetDialogItemText", b_SetDialogItemText),
    BFN("_SelectDialogItemText", b_SelectDialogItemText),
    BFN("_ParamText", b_ParamText),
    BFN("_GetParamText", b_GetParamText),
    BFN("_SetDialogDefaultItem", b_SetDialogDefaultItem),
    BFN("_SetDialogCancelItem", b_SetDialogCancelItem),
    BFN("_GetDialogDefaultItem", b_GetDialogDefaultItem),
    BFN("_GetDialogCancelItem", b_GetDialogCancelItem),
    BFN("_GetDialogKeyboardFocusItem", b_GetDialogKeyboardFocusItem),
    BFN("_GetDialogTextEditHandle", b_GetDialogTextEditHandle),
    BFN("_SetDialogTracksCursor", b_SetDialogTracksCursor),
    BFN("_AutoSizeDialog", b_AutoSizeDialog),
    BFN("_DrawDialog", b_DrawDialog),
    BFN("_UpdateDialog", b_UpdateDialog),
    BFN("_ModalDialog", b_ModalDialog_main),
    BFN("_StdFilterProc", b_StdFilterProc),
    BFN("_GetStdFilterProc", b_GetStdFilterProc),
    BFN("_IsDialogEvent", b_IsDialogEvent),
    BFN("_DialogSelect", b_DialogSelect),
    BFN("_DialogCut", b_DialogCut),
    BFN("_DialogCopy", b_DialogCopy),
    BFN("_DialogPaste", b_DialogPaste),
    BFN("_DialogDelete", b_DialogDelete),
    BFN("_SetDialogTimeout", b_SetDialogTimeout),
    BFN("_GetDialogTimeout", b_GetDialogTimeout),
    BFN("_SetModalDialogEventMask", b_SetModalDialogEventMask),
    BFN("_GetModalDialogEventMask", b_GetModalDialogEventMask),
    BFN("_SetDialogFont", b_SetDialogFont),
    BFN("_Alert", b_Alert_main),
    BFN("_StopAlert", b_StopAlert_main),
    BFN("_NoteAlert", b_NoteAlert_main),
    BFN("_CautionAlert", b_CautionAlert_main),
    BFN("_GetAlertStage", b_GetAlertStage),
    BFN("_ResetAlertStage", b_ResetAlertStage),
    BFN("_CreateStandardAlert", b_CreateStandardAlert_main),
    BFN("_RunStandardAlert", b_RunStandardAlert_main),
    BFN("_StandardAlert", b_StandardAlert_main),
    BFN("_CreateStandardSheet", b_CreateStandardSheet_main),
    BFN("_CloseStandardSheet", b_CloseStandardSheet),
    BFN("_NewUserItemUPP", bridge_upp_new),
    BFN("_DisposeUserItemUPP", bridge_upp_dispose),
    BFN("_InvokeUserItemUPP", bridge_upp_invoke2),
    BFN("_NewModalFilterYDUPP", bridge_upp_new),
    BFN("_DisposeModalFilterUPP", bridge_upp_dispose),
    BFN("_DisposeModalFilterYDUPP", bridge_upp_dispose),
    BFN("_InvokeModalFilterUPP", bridge_upp_invoke3),
    BFN("_InvokeModalFilterYDUPP", bridge_upp_invoke4),
};

void bridge_carbon_dialogs_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
    te_set_classic_keys(classic_keys);
}
