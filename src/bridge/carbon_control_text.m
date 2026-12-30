#import "carbon_controls.h"

#include "image_data.h"
#include "../log.h"

#include <math.h>

struct static_data {
    CFStringRef (*filter)(CFStringRef text);
    CFStringRef text;
    int multiline;
    int16_t truncation;
};

struct text_data {
    CFMutableStringRef text;
    uint32_t txn;
    int32_t sel_start, sel_end;
    int sel_pending;
    int32_t anchor;
    int password;
    int locked;
    int single_line;
    int classic;
    int changed;
    uint32_t key_filter;
    uint32_t validation;
    uint32_t post_update;
    uint32_t inline_pre;
    uint32_t inline_post;
    int32_t key_script;
    int spell;
    int spell_auto;
    double scroll;
    CFRunLoopTimerRef blink;
    int caret_off;
    int clicks;
    int32_t click_at;
    CFAbsoluteTime click_time;
};

struct ctl_etxt_backend {
    CFStringRef (*copy_text)(struct hiobject *v);
    void (*set_text)(struct hiobject *v, CFStringRef text);
    void (*get_selection)(struct hiobject *v, int32_t *start, int32_t *end);
    void (*set_selection)(struct hiobject *v, int32_t start, int32_t end);
    uint32_t (*te_handle)(struct hiobject *v);
    void (*created)(struct hiobject *v);
    void (*disposed)(struct hiobject *v);
    int (*classic_keys)(struct hiobject *v);
    int (*active)(struct hiobject *v, int *caret);
};

static const struct ctl_etxt_backend *etxt_backend;

void ctl_set_etxt_backend(const struct ctl_etxt_backend *backend) { etxt_backend = backend; }

static struct static_data *static_of(struct hiobject *v) { return ((struct cview *)v->family)->kd; }
static struct text_data *text_of(struct hiobject *v) { return ((struct cview *)v->family)->kd; }

void ctl_static_set_filter(uint32_t control, CFStringRef (*filter)(CFStringRef text))
{
    struct hiobject *v = ctl_live(control);
    struct cview *cv = v ? ctl_view(v) : NULL;
    if (cv && cv->kind && cv->kind->code == kControlKindStaticText) static_of(v)->filter = filter;
}

static CFStringRef static_shown(struct static_data *d)
{
    if (!d->text) return CFRetain(CFSTR(""));
    return d->filter ? d->filter(d->text) : CFRetain(d->text);
}

static void static_init(struct hiobject *v)
{
    struct static_data *d = calloc(1, sizeof(*d));
    d->multiline = 1;
    d->truncation = -1;
    d->text = CFStringCreateCopy(NULL, CFSTR(""));
    ((struct cview *)v->family)->kd = d;
}

static void static_classic(struct hiobject *v, int16_t variant)
{
    (void)variant;
    struct cview *cv = ctl_view(v);
    struct static_data *d = cv->kd;
    if (d->text) CFRelease(d->text);
    d->text = CFStringCreateCopy(NULL, cv->title ? cv->title : CFSTR(""));
}

static void static_dispose(struct hiobject *v)
{
    struct cview *cv = v->family;
    struct static_data *d = cv->kd;
    if (d && d->text) CFRelease(d->text);
    free(d);
    cv->kd = NULL;
}

static int flush_of(struct hiobject *v)
{
    struct cview *cv = ctl_view(v);
    int16_t flags, just;
    memcpy(&flags, cv->font_style, 2);
    memcpy(&just, cv->font_style + 10, 2);
    if (cv->text_hflush) return cv->text_hflush;
    if (flags & kControlUseJustMask) {
        if (just == teFlushRight || just == teJustRight) return kHIThemeTextHorizontalFlushRight;
        if (just == teCenter || just == teJustCenter) return kHIThemeTextHorizontalFlushCenter;
    }
    return kHIThemeTextHorizontalFlushLeft;
}

static void static_draw(struct hiobject *v, CGContextRef cg, int16_t part)
{
    (void)part;
    struct cview *cv = ctl_view(v);
    struct static_data *d = cv->kd;
    int16_t flags;
    memcpy(&flags, cv->font_style, 2);
    if (flags & kControlUseBackColorMask) {
        uint16_t rgb[3];
        memcpy(rgb, cv->font_style + 18, 6);
        CGContextSetRGBFillColor(cg, rgb[0] / 65535.0, rgb[1] / 65535.0, rgb[2] / 65535.0, 1);
        CGContextFillRect(cg, ctl_bounds(v));
    }
    HIThemeTextInfo info;
    memset(&info, 0, sizeof(info));
    info.state = ctl_eff_active(v) && ctl_eff_enabled(v) ? kThemeStateActive : kThemeStateInactive;
    info.fontID = (ThemeFontID)ctl_text_font_id(v, kThemeSystemFont);
    info.horizontalFlushness = (HIThemeTextHorizontalFlush)flush_of(v);
    info.verticalFlushness = cv->text_vflush ? (HIThemeTextVerticalFlush)cv->text_vflush : kHIThemeTextVerticalFlushTop;
    int truncate = !d->multiline && d->truncation >= 0;
    info.truncationPosition = truncate ? (d->truncation == 1 ? kHIThemeTextTruncationMiddle : kHIThemeTextTruncationEnd)
                                       : kHIThemeTextTruncationNone;
    info.truncationMaxLines = truncate || !d->multiline ? 1 : 0;
    if (flags & kControlUseForeColorMask) {
        uint16_t rgb[3];
        memcpy(rgb, cv->font_style + 12, 6);
        CGContextSetRGBFillColor(cg, rgb[0] / 65535.0, rgb[1] / 65535.0, rgb[2] / 65535.0, 1);
    } else {
        CGColorRef color = ctl_text_color(v);
        CGContextSetFillColorWithColor(cg, color);
        CGColorRelease(color);
    }
    HIRect box = ctl_bounds(v);
    CFStringRef shown = static_shown(d);
    if (CFStringGetLength(shown)) HIThemeDrawTextBox(shown, &box, &info, cg, kHIThemeOrientationNormal);
    CFRelease(shown);
}

static void static_set(struct hiobject *v, CFStringRef text)
{
    struct static_data *d = static_of(v);
    CFStringRef copy = CFStringCreateCopy(NULL, text ? text : CFSTR(""));
    if (d->text) CFRelease(d->text);
    d->text = copy;
    ctl_changed(v, 0);
}

static int32_t static_data_tag(struct hiobject *v, struct ctl_data_req *r)
{
    struct static_data *d = static_of(v);
    switch (r->tag) {
    case kControlStaticTextTextTag: {
        if (r->get) {
            CFIndex length = CFStringGetLength(d->text), used = 0;
            CFStringGetBytes(d->text, CFRangeMake(0, length), kCFStringEncodingMacRoman, '?', false, NULL, 0, &used);
            uint8_t *bytes = malloc((size_t)used + 1);
            CFStringGetBytes(d->text, CFRangeMake(0, length), kCFStringEncodingMacRoman, '?', false, bytes, used, &used);
            int32_t status = ctl_data_bytes(r, bytes, (int32_t)used);
            free(bytes);
            return status;
        }
        CFStringRef s = ctl_mac_roman(r->buffer ? g2h(r->buffer) : (void *)"", r->buffer ? (size_t)r->size : 0);
        r->actual = r->size;
        static_set(v, s);
        CFRelease(s);
        return noErr;
    }
    case kControlStaticTextCFStringTag: {
        CFStringRef s = d->text;
        if (r->get) return ctl_data_cfstring(r, &s, 0);
        CFStringRef fresh = NULL;
        int32_t status = ctl_data_cfstring(r, &fresh, 1);
        if (status == noErr) {
            static_set(v, fresh);
            if (fresh) CFRelease(fresh);
        }
        return status;
    }
    case kControlStaticTextIsMultilineTag: {
        int32_t status = ctl_data_bool(r, &d->multiline);
        if (!r->get && status == noErr) ctl_changed(v, 0);
        return status;
    }
    case kControlStaticTextTruncTag: {
        int32_t status = ctl_data_s16(r, &d->truncation);
        if (!r->get && status == noErr) ctl_changed(v, 0);
        return status;
    }
    case kControlStaticTextStyleTag: return eventNotHandledErr;
    case 'thei': {
        if (!r->get) return errDataNotSupported;
        struct cview *cv = ctl_view(v);
        double w = 0, h = 0, b = 0;
        CFStringRef shown = static_shown(d);
        ctl_text_size(shown, ctl_text_font_id(v, kThemeSystemFont), d->multiline ? cv->frame.size.width : 0, &w, &h, &b);
        CFRelease(shown);
        int16_t height = (int16_t)ceil(h);
        return ctl_data_s16(r, &height);
    }
    default: return eventNotHandledErr;
    }
}

static int32_t static_handle(struct hiobject *v, uint32_t event, uint32_t kind)
{
    if (kind != kEventControlGetOptimalBounds) return eventNotHandledErr;
    struct cview *cv = ctl_view(v);
    struct static_data *d = static_of(v);
    double w = 0, h = 0, b = 0;
    CFStringRef shown = static_shown(d);
    ctl_text_size(shown, ctl_text_font_id(v, kThemeSystemFont), d->multiline ? cv->frame.size.width : 0, &w, &h, &b);
    CFRelease(shown);
    int16_t q[4];
    ctl_rect_to_qd(cv->frame, q);
    if (!d->multiline) q[3] = (int16_t)(q[1] + ceil(w));
    q[2] = (int16_t)(q[0] + ceil(h));
    int16_t baseline = (int16_t)lround(b);
    carbon_event_set_param(event, kEventParamControlOptimalBounds, typeQDRectangle, 8, q);
    carbon_event_set_param(event, kEventParamControlOptimalBaselineOffset, typeSInt16, 2, &baseline);
    return noErr;
}

static const struct ctl_kind static_kind = {
    .code = kControlKindStaticText,
    .class_id = "com.apple.HIStaticTextView",
    .features = F_DATA | F_CALC_BEST,
    .sizes = SIZE_NORMAL | SIZE_SMALL | SIZE_MINI | SIZE_LARGE | SIZE_AUTO,
    .has_text = 1,
    .init = static_init,
    .classic = static_classic,
    .dispose = static_dispose,
    .draw = static_draw,
    .data = static_data_tag,
    .handle = static_handle,
};

static void stop_blink(struct text_data *d)
{
    if (!d->blink) return;
    CFRunLoopTimerInvalidate(d->blink);
    CFRelease(d->blink);
    d->blink = NULL;
}

static void text_init(struct hiobject *v)
{
    struct text_data *d = calloc(1, sizeof(*d));
    d->text = CFStringCreateMutable(NULL, 0);
    ((struct cview *)v->family)->kd = d;
}

static void text_dispose(struct hiobject *v)
{
    struct cview *cv = v->family;
    struct text_data *d = cv->kd;
    if (d) stop_blink(d);
    if (d && d->classic && etxt_backend && etxt_backend->disposed) etxt_backend->disposed(v);
    if (d && d->txn) ctl_txn_backend->dispose(v, d->txn);
    if (d && d->text) CFRelease(d->text);
    free(d);
    cv->kd = NULL;
}

static CFStringRef model_copy(struct hiobject *v)
{
    struct text_data *d = text_of(v);
    if (d->txn) return ctl_txn_backend->copy_text(d->txn, 0);
    if (d->classic && etxt_backend && etxt_backend->copy_text) return etxt_backend->copy_text(v);
    return CFStringCreateCopy(NULL, d->text);
}

static void model_selection(struct hiobject *v, int32_t *start, int32_t *end)
{
    struct text_data *d = text_of(v);
    if (d->classic && etxt_backend && etxt_backend->get_selection) {
        etxt_backend->get_selection(v, start, end);
        return;
    }
    if (d->txn) {
        int32_t sel[2] = {0, 0};
        ctl_txn_backend->selection(d->txn, sel, 0);
        d->sel_start = sel[0];
        d->sel_end = sel[1];
    }
    *start = d->sel_start;
    *end = d->sel_end;
}

static void model_select(struct hiobject *v, int32_t start, int32_t end)
{
    struct text_data *d = text_of(v);
    CFStringRef text = model_copy(v);
    int32_t length = (int32_t)CFStringGetLength(text);
    CFRelease(text);
    if (start < 0) start = 0;
    if (end < start) end = start;
    if (start > length) start = length;
    if (end > length) end = length;
    if (d->classic && etxt_backend && etxt_backend->set_selection) etxt_backend->set_selection(v, start, end);
    if (d->txn) ctl_txn_backend->selection(d->txn, (int32_t[2]){start, end}, 1);
    d->sel_start = start;
    d->sel_end = end;
    d->anchor = start;
}

static void model_extend(struct hiobject *v, int32_t to)
{
    struct text_data *d = text_of(v);
    int32_t anchor = d->anchor;
    model_select(v, anchor < to ? anchor : to, anchor < to ? to : anchor);
    d->anchor = anchor;
}

static void model_store(struct hiobject *v, CFStringRef text)
{
    struct text_data *d = text_of(v);
    if (d->classic && etxt_backend && etxt_backend->set_text) etxt_backend->set_text(v, text);
    CFStringReplaceAll(d->text, text ? text : CFSTR(""));
    if (d->txn) ctl_txn_backend->put_text(d->txn, d->text, 0);
}

uint32_t ctl_text_object(struct hiobject *v)
{
    struct text_data *d = text_of(v);
    if (!d->txn && !d->classic && ctl_txn_backend) {
        int32_t start, end;
        model_selection(v, &start, &end);
        d->txn = ctl_txn_backend->create_field(v, d->text);
        model_select(v, start, end);
    }
    return d->txn;
}

static void model_set(struct hiobject *v, CFStringRef text)
{
    struct text_data *d = text_of(v);
    model_store(v, text);
    int32_t end = (int32_t)CFStringGetLength(d->text);
    model_select(v, end, end);
}

void ctl_text_init_model(struct hiobject *v, CFStringRef text, int password, int classic)
{
    struct text_data *d = text_of(v);
    d->password = password;
    d->classic = classic;
    if (classic && etxt_backend && etxt_backend->created) etxt_backend->created(v);
    model_set(v, text);
}

static void text_classic(struct hiobject *v, int16_t variant)
{
    struct cview *cv = ctl_view(v);
    int password = cv->kind->code == kControlKindEditText ? (variant & 7) == 2 : (variant & 7) == 2;
    ctl_text_init_model(v, cv->title ? cv->title : CFSTR(""), password, cv->kind->code == kControlKindEditText);
}

int ctl_is_text(struct hiobject *v)
{
    struct cview *cv = ctl_view(v);
    if (!cv || !cv->kind) return 0;
    uint32_t code = cv->kind->code;
    return code == kControlKindStaticText || code == kControlKindEditText || code == kControlKindEditUnicodeText ||
           code == kControlKindHIComboBox || code == kControlKindHISearchField;
}

CFStringRef ctl_text_get(struct hiobject *v)
{
    struct cview *cv = ctl_view(v);
    if (cv->kind->code == kControlKindStaticText) return CFStringCreateCopy(NULL, static_of(v)->text);
    if (!cv->kd) return CFStringCreateCopy(NULL, CFSTR(""));
    return model_copy(v);
}

void ctl_text_put(struct hiobject *v, CFStringRef text)
{
    struct cview *cv = ctl_view(v);
    if (cv->kind->code == kControlKindStaticText) {
        static_set(v, text);
        return;
    }
    if (!cv->kd) return;
    model_set(v, text);
    ctl_changed(v, 0);
}

static CFStringRef bullets(CFIndex n)
{
    CFMutableStringRef s = CFStringCreateMutable(NULL, 0);
    UniChar dot = 0x2022;
    for (CFIndex k = 0; k < n; ++k) CFStringAppendCharacters(s, &dot, 1);
    return s;
}

static CFStringRef shown_text(struct hiobject *v)
{
    struct text_data *d = text_of(v);
    CFStringRef text = model_copy(v);
    if (!d->password) return text;
    CFStringRef dots = bullets(CFStringGetLength(text));
    CFRelease(text);
    return dots;
}

static int32_t roman_bytes(struct ctl_data_req *r, CFStringRef s)
{
    CFIndex length = CFStringGetLength(s), used = 0;
    CFStringGetBytes(s, CFRangeMake(0, length), kCFStringEncodingMacRoman, '?', false, NULL, 0, &used);
    uint8_t *bytes = malloc((size_t)used + 1);
    CFStringGetBytes(s, CFRangeMake(0, length), kCFStringEncodingMacRoman, '?', false, bytes, used, &used);
    int32_t status = ctl_data_bytes(r, bytes, (int32_t)used);
    free(bytes);
    return status;
}

static void replace_selection(struct hiobject *v, CFStringRef with)
{
    int32_t start, end;
    model_selection(v, &start, &end);
    CFStringRef text = model_copy(v);
    CFMutableStringRef next = CFStringCreateMutableCopy(NULL, 0, text);
    CFRelease(text);
    CFStringReplace(next, CFRangeMake(start, end - start), with ? with : CFSTR(""));
    model_store(v, next);
    CFRelease(next);
    int32_t caret = start + (int32_t)(with ? CFStringGetLength(with) : 0);
    model_select(v, caret, caret);
}

static void show_caret(struct hiobject *v);

static int text_focused(struct hiobject *v)
{
    struct cwindow *w = ctl_window(v);
    return w && w->focus_view == v;
}

static int32_t text_data_tag(struct hiobject *v, struct ctl_data_req *r)
{
    struct text_data *d = text_of(v);
    if (!d) return eventNotHandledErr;
    switch (r->tag) {
    case kControlEditTextTextTag:
    case kControlEditTextFixedTextTag: {
        if (r->get) {
            CFStringRef s = model_copy(v);
            int32_t status = roman_bytes(r, s);
            CFRelease(s);
            return status;
        }
        CFStringRef s = ctl_mac_roman(r->buffer ? g2h(r->buffer) : (void *)"", r->buffer ? (size_t)r->size : 0);
        r->actual = r->size;
        model_set(v, s);
        CFRelease(s);
        ctl_changed(v, 0);
        return noErr;
    }
    case kControlEditTextPasswordTag: {
        if (!r->get) return errDataNotSupported;
        CFStringRef s = model_copy(v);
        int32_t status = roman_bytes(r, s);
        CFRelease(s);
        return status;
    }
    case kControlEditTextCFStringTag: {
        if (r->get) {
            CFStringRef s = model_copy(v);
            int32_t status = ctl_data_cfstring(r, &s, 0);
            CFRelease(s);
            return status;
        }
        CFStringRef fresh = NULL;
        int32_t status = ctl_data_cfstring(r, &fresh, 1);
        if (status == noErr) {
            model_set(v, fresh ? fresh : CFSTR(""));
            if (fresh) CFRelease(fresh);
            ctl_changed(v, 0);
        }
        return status;
    }
    case kControlEditTextPasswordCFStringTag: {
        if (!d->password) return errDataNotSupported;
        CFStringRef s = model_copy(v);
        int32_t status;
        if (r->get) {
            status = ctl_data_cfstring(r, &s, 0);
        } else {
            CFStringRef fresh = NULL;
            status = ctl_data_cfstring(r, &fresh, 1);
            if (status == noErr) {
                model_set(v, fresh ? fresh : CFSTR(""));
                if (fresh) CFRelease(fresh);
            }
        }
        CFRelease(s);
        return status;
    }
    case kControlEditTextSelectionTag: {
        int32_t start = 0, end = 0;
        int focused = text_focused(v);
        if (focused) model_selection(v, &start, &end);
        int16_t sel[2] = {(int16_t)start, (int16_t)end};
        int32_t status = ctl_data_fixed(r, sel, 4);
        if (!r->get && status == noErr && (focused || !d->classic)) {
            model_select(v, sel[0], sel[1]);
            d->sel_pending = !focused;
            ctl_changed(v, 0);
        }
        return status;
    }
    case kControlEditTextCharCount: {
        if (!r->get) return errDataNotSupported;
        CFStringRef s = model_copy(v);
        uint32_t count = (uint32_t)CFStringGetLength(s);
        CFRelease(s);
        return ctl_data_u32(r, &count);
    }
    case kControlEditTextLockedTag: {
        int32_t status = ctl_data_bool(r, &d->locked);
        if (!r->get && status == noErr && d->locked && text_focused(v)) ctl_set_focus(ctl_window(v), v, kControlFocusNoPart, 0);
        return status;
    }
    case kControlEditTextSingleLineTag:
        if (d->classic) return errDataNotSupported;
        return ctl_data_bool(r, &d->single_line);
    case kControlEditTextKeyFilterTag: return ctl_data_u32(r, &d->key_filter);
    case kControlEditTextValidationProcTag: return ctl_data_u32(r, &d->validation);
    case kControlEditUnicodeTextPostUpdateProcTag: return ctl_data_u32(r, &d->post_update);
    case kControlEditTextInlinePreUpdateProcTag:
        if (!d->classic) return eventNotHandledErr;
        return ctl_data_u32(r, &d->inline_pre);
    case kControlEditTextInlinePostUpdateProcTag:
        if (!d->classic) return eventNotHandledErr;
        return ctl_data_u32(r, &d->inline_post);
    case kControlEditTextKeyScriptBehaviorTag: return ctl_data_s32(r, &d->key_script);
    case kControlEditTextSpellCheckingTag: return ctl_data_bool(r, &d->spell);
    case kControlEditTextSpellCheckAsYouTypeTag: return ctl_data_bool(r, &d->spell_auto);
    case kControlEditTextInsertTextBufferTag: {
        if (r->get) {
            int32_t start, end;
            model_selection(v, &start, &end);
            CFStringRef s = model_copy(v);
            CFStringRef part = CFStringCreateWithSubstring(NULL, s, CFRangeMake(start, end - start));
            int32_t status = roman_bytes(r, part);
            CFRelease(part);
            CFRelease(s);
            return status;
        }
        CFStringRef s = ctl_mac_roman(r->buffer ? g2h(r->buffer) : (void *)"", r->buffer ? (size_t)r->size : 0);
        r->actual = r->size;
        replace_selection(v, s);
        CFRelease(s);
        ctl_changed(v, 0);
        return noErr;
    }
    case kControlEditTextInsertCFStringRefTag: {
        if (r->get) {
            int32_t start, end;
            model_selection(v, &start, &end);
            CFStringRef s = model_copy(v);
            CFStringRef part = CFStringCreateWithSubstring(NULL, s, CFRangeMake(start, end - start));
            int32_t status = ctl_data_cfstring(r, &part, 0);
            CFRelease(part);
            CFRelease(s);
            return status;
        }
        CFStringRef fresh = NULL;
        int32_t status = ctl_data_cfstring(r, &fresh, 1);
        if (status == noErr) {
            replace_selection(v, fresh);
            if (fresh) CFRelease(fresh);
            ctl_changed(v, 0);
        }
        return status;
    }
    case kControlEditTextTEHandleTag: {
        if (!d->classic) return eventNotHandledErr;
        uint32_t te = etxt_backend && etxt_backend->te_handle ? etxt_backend->te_handle(v) : 0;
        if (!te) return errDataNotSupported;
        if (!r->get) return errDataNotSupported;
        return ctl_data_u32(r, &te);
    }
    default: return eventNotHandledErr;
    }
}

static int16_t text_focus(struct hiobject *v, int16_t part, int everything)
{
    (void)everything;
    struct text_data *d = text_of(v);
    if (part == kControlFocusNoPart) {
        if (d && d->changed && !d->classic) {
            d->changed = 0;
            uint32_t event = carbon_event_create(kEventClassTextField, kEventTextAccepted, nil);
            carbon_event_set_param(event, kEventParamDirectObject, typeControlRef, 4, &v->ref);
            carbon_send(event, v->target, kEventTargetSendToAllHandlers | kEventTargetDontPropagate);
            carbon_event_release(event);
        }
        return kControlFocusNoPart;
    }
    if (d && !text_focused(v)) {
        if (!d->sel_pending) {
            CFStringRef s = model_copy(v);
            model_select(v, 0, (int32_t)CFStringGetLength(s));
            CFRelease(s);
        }
        d->sel_pending = 0;
    }
    if (d) show_caret(v);
    return kControlEditTextPart;
}

static CGRect ctl_text_box(struct hiobject *v)
{
    struct cview *cv = ctl_view(v);
    return cv->kind->text_box ? cv->kind->text_box(v) : CGRectInset(ctl_bounds(v), 3, 2);
}

struct text_layout {
    CGRect box;
    CTLineRef *lines;
    CFIndex *starts;
    int n;
    int one_line;
    double height, ascent, top, scroll_x;
};

static void layout_free(struct text_layout *l)
{
    for (int k = 0; k < l->n; ++k) CFRelease(l->lines[k]);
    free(l->lines);
    free(l->starts);
}

static void layout_add(struct text_layout *l, CTLineRef line, CFIndex start)
{
    l->lines = realloc(l->lines, (size_t)(l->n + 1) * sizeof(*l->lines));
    l->starts = realloc(l->starts, (size_t)(l->n + 1) * sizeof(*l->starts));
    l->lines[l->n] = line;
    l->starts[l->n++] = start;
}

static int is_break(UniChar ch) { return ch == '\r' || ch == '\n' || ch == 0x2028 || ch == 0x2029; }

static int layout_line(const struct text_layout *l, int32_t index)
{
    int line = 0;
    while (line + 1 < l->n && l->starts[line + 1] <= index) ++line;
    return line;
}

static double layout_x(const struct text_layout *l, int line, int32_t index)
{
    CGFloat second = 0;
    double width = CTLineGetTypographicBounds(l->lines[line], NULL, NULL, NULL);
    double x = CTLineGetOffsetForStringIndex(l->lines[line], index - l->starts[line], &second);
    return x > width ? width : x;
}

static double layout_indent(struct hiobject *v, const struct text_layout *l, int line)
{
    double spare = l->box.size.width - CTLineGetTypographicBounds(l->lines[line], NULL, NULL, NULL);
    if (spare <= 0) return 0;
    switch (flush_of(v)) {
    case kHIThemeTextHorizontalFlushCenter: return floor(spare / 2);
    case kHIThemeTextHorizontalFlushRight: return spare;
    default: return 0;
    }
}

static int text_editing(struct hiobject *v, int *caret)
{
    struct text_data *d = text_of(v);
    if (d->classic && etxt_backend && etxt_backend->active && etxt_backend->active(v, caret)) return 1;
    *caret = !d->caret_off;
    return text_focused(v);
}

static struct text_layout layout_make(struct hiobject *v)
{
    struct text_data *d = text_of(v);
    struct text_layout l;
    memset(&l, 0, sizeof(l));
    l.box = ctl_text_box(v);
    CTFontRef font = CTFontCreateUIFontForLanguage(
        HIThemeGetUIFontType((ThemeFontID)ctl_text_font_id(v, kThemeApplicationFont)), 0, NULL);
    if (!font) font = CTFontCreateUIFontForLanguage(kCTFontUIFontSystem, 13, NULL);
    l.ascent = CTFontGetAscent(font);
    l.height = ceil(l.ascent + CTFontGetDescent(font) + CTFontGetLeading(font));
    l.one_line = d->single_line || l.box.size.height < 2 * l.height;
    CFStringRef text = shown_text(v);
    int32_t length = (int32_t)CFStringGetLength(text);
    const void *keys[] = {kCTFontAttributeName, kCTForegroundColorFromContextAttributeName}, *values[] = {font, kCFBooleanTrue};
    CFDictionaryRef attributes = CFDictionaryCreate(NULL, keys, values, 2, &kCFTypeDictionaryKeyCallBacks,
                                                    &kCFTypeDictionaryValueCallBacks);
    CFAttributedStringRef styled = CFAttributedStringCreate(NULL, text, attributes);
    if (l.one_line || !length) {
        layout_add(&l, CTLineCreateWithAttributedString(styled), 0);
    } else {
        CTTypesetterRef setter = CTTypesetterCreateWithAttributedString(styled);
        for (CFIndex at = 0; at < length;) {
            CFIndex end = at;
            while (end < length && !is_break(CFStringGetCharacterAtIndex(text, end))) ++end;
            CFIndex count = end > at ? CTTypesetterSuggestLineBreak(setter, at, l.box.size.width) : 0;
            int broken = at + count >= end && end < length;
            if (at + count > end) count = end - at;
            CFAttributedStringRef part = CFAttributedStringCreateWithSubstring(NULL, styled, CFRangeMake(at, count));
            layout_add(&l, CTLineCreateWithAttributedString(part), at);
            CFRelease(part);
            at += count + broken;
            if (broken && at == length) {
                part = CFAttributedStringCreateWithSubstring(NULL, styled, CFRangeMake(at, 0));
                layout_add(&l, CTLineCreateWithAttributedString(part), at);
                CFRelease(part);
            }
            if (!count && !broken) break;
        }
        CFRelease(setter);
    }
    CFRelease(styled);
    CFRelease(attributes);
    CFRelease(text);
    CFRelease(font);
    int32_t start = 0, end = 0;
    model_selection(v, &start, &end);
    int32_t caret = !start && end == length ? 0 : d->anchor == start ? end : start;
    int line = layout_line(&l, caret), on = 0, editing = text_editing(v, &on);
    if (l.one_line) {
        double x = layout_x(&l, 0, caret), view = l.box.size.width - 1;
        double most = CTLineGetTypographicBounds(l.lines[0], NULL, NULL, NULL) - view;
        if (!editing) d->scroll = 0;
        else if (x < d->scroll) d->scroll = x;
        else if (x > d->scroll + view) d->scroll = x - view;
        if (d->scroll > most) d->scroll = most;
        if (d->scroll < 0) d->scroll = 0;
        l.scroll_x = d->scroll;
        l.top = l.box.origin.y + floor((l.box.size.height - l.height) / 2);
    } else {
        double y = line * l.height, view = l.box.size.height - l.height;
        double most = l.n * l.height - l.box.size.height;
        if (!editing) d->scroll = 0;
        else if (y < d->scroll) d->scroll = y;
        else if (y > d->scroll + view) d->scroll = y - view;
        if (d->scroll > most) d->scroll = most;
        if (d->scroll < 0) d->scroll = 0;
        l.top = l.box.origin.y - d->scroll;
    }
    return l;
}

static int32_t layout_index(struct hiobject *v, const struct text_layout *l, CGPoint p)
{
    int line = l->one_line ? 0 : (int)floor((p.y - l->top) / l->height);
    if (line < 0) line = 0;
    if (line >= l->n) line = l->n - 1;
    double x = p.x - l->box.origin.x + l->scroll_x - layout_indent(v, l, line);
    CFIndex at = x <= 0 ? 0 : CTLineGetStringIndexForPosition(l->lines[line], CGPointMake(x, 0));
    CFIndex most = CTLineGetGlyphCount(l->lines[line]) ? CTLineGetStringRange(l->lines[line]).length : 0;
    if (at == kCFNotFound || at > most) at = most;
    return (int32_t)(l->starts[line] + at);
}

int32_t ctl_text_index(struct hiobject *v, CGPoint local)
{
    struct text_layout l = layout_make(v);
    int32_t index = layout_index(v, &l, local);
    layout_free(&l);
    return index;
}

static void blink_tick(CFRunLoopTimerRef t, void *info)
{
    (void)t;
    struct hiobject *v = info;
    struct cview *cv = v->destroyed ? NULL : v->family;
    if (!cv || !cv->kd) return;
    struct text_data *d = cv->kd;
    int32_t start = 0, end = 0;
    if (!text_focused(v)) {
        stop_blink(d);
        return;
    }
    model_selection(v, &start, &end);
    if (start != end || !ctl_eff_active(v) || !ctl_drawable(v)) return;
    d->caret_off = !d->caret_off;
    ctl_changed(v, 0);
}

static void show_caret(struct hiobject *v)
{
    struct text_data *d = text_of(v);
    d->caret_off = 0;
    if (d->blink) {
        CFRunLoopTimerSetNextFireDate(d->blink, CFAbsoluteTimeGetCurrent() + 0.5);
        return;
    }
    CFRunLoopTimerContext context = {0, v, NULL, NULL, NULL};
    d->blink = CFRunLoopTimerCreate(NULL, CFAbsoluteTimeGetCurrent() + 0.5, 0.5, 0, 0, blink_tick, &context);
    CFRunLoopAddTimer(CFRunLoopGetMain(), d->blink, kCFRunLoopCommonModes);
}

void ctl_text_draw_content(struct hiobject *v, CGContextRef cg)
{
    struct text_layout l = layout_make(v);
    int32_t start = 0, end = 0;
    int caret = 0, focused = text_editing(v, &caret), active = ctl_eff_active(v);
    if (focused) model_selection(v, &start, &end);
    CGContextSaveGState(cg);
    CGContextClipToRect(cg, CGRectMake(l.box.origin.x - 1, l.box.origin.y - 1, l.box.size.width + 2, l.box.size.height + 2));
    CGContextSetTextMatrix(cg, CGAffineTransformMakeScale(1, -1));
    for (int k = 0; k < l.n; ++k) {
        double x = l.box.origin.x + layout_indent(v, &l, k) - l.scroll_x, y = l.top + k * l.height;
        CFIndex from = l.starts[k], to = k + 1 < l.n ? l.starts[k + 1] : INT32_MAX;
        if (start != end && start < to && end > from) {
            double a = layout_x(&l, k, start > from ? start : (int32_t)from);
            double b = end < to ? layout_x(&l, k, end) : l.one_line || k + 1 == l.n ? layout_x(&l, k, end) : l.box.size.width;
            HIThemeSetFill(active ? kThemeBrushPrimaryHighlightColor : kThemeBrushSecondaryHighlightColor, NULL, cg,
                           kHIThemeOrientationNormal);
            CGContextFillRect(cg, CGRectMake(x + a, y, b - a, l.height));
        }
        CGColorRef color = ctl_text_color(v);
        CGContextSetFillColorWithColor(cg, color);
        CGColorRelease(color);
        CGContextSetTextPosition(cg, x, y + round(l.ascent));
        CTLineDraw(l.lines[k], cg);
        if (focused && active && start == end && caret && layout_line(&l, start) == k) {
            CGContextSetRGBFillColor(cg, 0, 0, 0, 1);
            CGContextFillRect(cg, CGRectMake(floor(x + layout_x(&l, k, start)), y, 1, l.height));
        }
    }
    CGContextRestoreGState(cg);
    layout_free(&l);
}

static void text_draw(struct hiobject *v, CGContextRef cg, int16_t part)
{
    (void)part;
    HIRect r = ctl_bounds(v);
    HIThemeFrameDrawInfo frame;
    memset(&frame, 0, sizeof(frame));
    frame.kind = kHIThemeFrameTextFieldSquare;
    frame.state = ctl_eff_active(v) && ctl_eff_enabled(v) ? kThemeStateActive : kThemeStateInactive;
    int caret = 0;
    frame.isFocused = text_editing(v, &caret) && ctl_eff_active(v);
    CGContextSetRGBFillColor(cg, 1, 1, 1, 1);
    CGContextFillRect(cg, CGRectInset(r, 1, 1));
    HIRect inner = CGRectInset(r, 1, 1);
    HIThemeDrawFrame(&inner, &frame, cg, kHIThemeOrientationNormal);
    ctl_text_draw_content(v, cg);
}

static int16_t text_hit(struct hiobject *v, CGPoint p) { return CGRectContainsPoint(ctl_bounds(v), p) ? kControlEditTextPart : 0; }

static int text_part(struct hiobject *v, int16_t part, CGRect *r)
{
    if (part != kControlEditTextPart) return 0;
    *r = ctl_bounds(v);
    return 1;
}

static int32_t should_change(struct hiobject *v, int32_t start, int32_t length, CFStringRef candidate, CFStringRef *replacement,
                             int *cancel)
{
    struct text_data *d = text_of(v);
    *replacement = candidate ? CFRetain(candidate) : NULL;
    *cancel = 0;
    if (d->classic) return noErr;
    uint32_t event = carbon_event_create(kEventClassTextField, kEventTextShouldChangeInRange, nil);
    carbon_event_set_param(event, kEventParamDirectObject, typeControlRef, 4, &v->ref);
    int32_t range[2] = {start, length};
    carbon_event_set_param(event, kEventParamTextSelection, typeCFRange, 8, range);
    uint32_t guest = candidate ? s32_cf_to_guest(candidate) : 0;
    if (candidate) carbon_event_set_param(event, kEventParamCandidateText, typeCFStringRef, 4, &guest);
    int32_t status = carbon_send(event, v->target, kEventTargetDontPropagate);
    if (status == userCanceledErr) {
        *cancel = 1;
    } else if (status == noErr) {
        uint32_t ref = 0;
        if (*replacement) CFRelease(*replacement);
        *replacement = NULL;
        if (carbon_event_get_param(event, kEventParamReplacementText, typeCFStringRef, 4, &ref) && ref) {
            CFTypeRef s = s32_cf_from_guest(ref);
            if (s && CFGetTypeID(s) == CFStringGetTypeID()) *replacement = CFRetain(s);
        }
    }
    carbon_event_release(event);
    return noErr;
}

static void did_change(struct hiobject *v)
{
    struct text_data *d = text_of(v);
    d->changed = 1;
    if (d->classic) return;
    uint32_t event = carbon_event_create(kEventClassTextField, kEventTextDidChange, nil);
    carbon_event_set_param(event, kEventParamDirectObject, typeControlRef, 4, &v->ref);
    carbon_send(event, v->target, kEventTargetDontPropagate);
    carbon_event_release(event);
}

static void user_edit(struct hiobject *v, int32_t start, int32_t end, CFStringRef insert)
{
    CFStringRef replacement = NULL;
    int cancel = 0;
    should_change(v, start, end - start, insert, &replacement, &cancel);
    if (cancel) {
        if (replacement) CFRelease(replacement);
        return;
    }
    model_select(v, start, end);
    replace_selection(v, replacement);
    if (replacement) CFRelease(replacement);
    did_change(v);
    ctl_changed(v, 0);
}

static void accepted(struct hiobject *v)
{
    struct text_data *d = text_of(v);
    d->changed = 0;
    if (d->classic) return;
    uint32_t event = carbon_event_create(kEventClassTextField, kEventTextAccepted, nil);
    carbon_event_set_param(event, kEventParamDirectObject, typeControlRef, 4, &v->ref);
    carbon_send(event, v->target, kEventTargetSendToAllHandlers | kEventTargetDontPropagate);
    carbon_event_release(event);
}

static int32_t text_command(struct hiobject *v, uint32_t command);

static int32_t word_edge(struct hiobject *v, int32_t from, int back)
{
    struct text_data *d = text_of(v);
    CFStringRef text = model_copy(v);
    CFCharacterSetRef word = CFCharacterSetGetPredefined(kCFCharacterSetAlphaNumeric);
    int32_t length = (int32_t)CFStringGetLength(text), at = from, step = back ? -1 : 1;
#define NEXT_IS_WORD() CFCharacterSetIsCharacterMember(word, CFStringGetCharacterAtIndex(text, back ? at - 1 : at))
#define MORE() (back ? at > 0 : at < length)
    if (d->classic) {
        if (MORE() && !NEXT_IS_WORD()) at += step;
        else
            while (MORE() && NEXT_IS_WORD()) at += step;
    } else {
        while (MORE() && !NEXT_IS_WORD()) at += step;
        while (MORE() && NEXT_IS_WORD()) at += step;
    }
#undef NEXT_IS_WORD
#undef MORE
    CFRelease(text);
    return at;
}

static int32_t word_start(struct hiobject *v, int32_t at)
{
    CFStringRef text = model_copy(v);
    CFCharacterSetRef word = CFCharacterSetGetPredefined(kCFCharacterSetAlphaNumeric);
    while (at > 0 && CFCharacterSetIsCharacterMember(word, CFStringGetCharacterAtIndex(text, at - 1))) --at;
    CFRelease(text);
    return at;
}

static int32_t word_end(struct hiobject *v, int32_t at)
{
    CFStringRef text = model_copy(v);
    CFCharacterSetRef word = CFCharacterSetGetPredefined(kCFCharacterSetAlphaNumeric);
    int32_t length = (int32_t)CFStringGetLength(text);
    while (at < length && CFCharacterSetIsCharacterMember(word, CFStringGetCharacterAtIndex(text, at))) ++at;
    CFRelease(text);
    return at;
}

static int32_t text_key(struct hiobject *v, UniChar ch, uint16_t code, uint32_t modifiers)
{
    struct text_data *d = text_of(v);
    if (d->key_filter) {
        uint32_t gcode = gcalloc(1, 2), gch = gcalloc(1, 2), gmod = gcalloc(1, 2);
        gw16(gcode, code);
        gw16(gch, ch < 256 ? ch : '?');
        gw16(gmod, (uint16_t)modifiers);
        uint32_t args[4] = {v->ref, gcode, gch, gmod};
        int32_t verdict = (int32_t)(int16_t)cpu_call(d->key_filter, args, 4);
        gfree(gcode);
        gfree(gch);
        gfree(gmod);
        if (verdict == kControlKeyFilterBlockKey) return noErr;
    }
    show_caret(v);
    int32_t start, end;
    model_selection(v, &start, &end);
    CFStringRef text = model_copy(v);
    int32_t length = (int32_t)CFStringGetLength(text);
    CFRelease(text);
    if ((modifiers & cmdKey) && ch >= 0x20 && ch != 0x7F) {
        switch (ch | 0x20) {
        case 'a': return text_command(v, kHICommandSelectAll);
        case 'c': return text_command(v, kHICommandCopy);
        case 'v': return text_command(v, kHICommandPaste);
        case 'x': return text_command(v, kHICommandCut);
        default: return eventNotHandledErr;
        }
    }
    switch (ch) {
    case 0x0D: {
        struct cwindow *w = ctl_window(v);
        if (!d->locked && !(w && w->default_button)) {
            user_edit(v, start, end, d->single_line ? CFSTR(" ") : CFSTR("\r"));
            accepted(v);
            return noErr;
        }
    }
    case 0x03:
        accepted(v);
        return eventNotHandledErr;
    case 0x09:
    case 0x1B:
        return eventNotHandledErr;
    case 0x08:
        if (d->locked) return noErr;
        if (start == end && start > 0) user_edit(v, modifiers & optionKey ? word_edge(v, start, 1) : start - 1, start, CFSTR(""));
        else if (start != end) user_edit(v, start, end, CFSTR(""));
        return noErr;
    case 0x7F:
        if (d->locked) return noErr;
        if (start == end && end < length) user_edit(v, start, end + 1, CFSTR(""));
        else if (start != end) user_edit(v, start, end, CFSTR(""));
        return noErr;
    case 0x1C:
    case 0x1D: {
        int left = ch == 0x1C, extend = (modifiers & shiftKey) != 0;
        if (d->classic && (modifiers & cmdKey)) return noErr;
        int32_t at = !extend ? (left ? start : end) : d->anchor == start ? end : start;
        int32_t to = (modifiers & cmdKey)       ? (left ? 0 : length)
                     : (modifiers & optionKey)  ? word_edge(v, at, left)
                     : !extend && start != end  ? at
                     : left                     ? at - 1
                                                : at + 1;
        if (to < 0) to = 0;
        if (to > length) to = length;
        if (extend) model_extend(v, to);
        else model_select(v, to, to);
        ctl_changed(v, 0);
        return noErr;
    }
    case 0x01:
    case 0x04: return noErr;
    case 0x1E:
        if (modifiers & shiftKey) model_select(v, 0, end);
        else model_select(v, 0, 0);
        ctl_changed(v, 0);
        return noErr;
    case 0x1F:
        if (modifiers & shiftKey) model_select(v, start, length);
        else model_select(v, length, length);
        ctl_changed(v, 0);
        return noErr;
    default:
        if (ch < 0x20) return eventNotHandledErr;
        if (d->locked) return noErr;
        {
            CFStringRef s = CFStringCreateWithCharacters(NULL, &ch, 1);
            user_edit(v, start, end, s);
            CFRelease(s);
        }
        return noErr;
    }
}

static int32_t text_command(struct hiobject *v, uint32_t command)
{
    struct text_data *d = text_of(v);
    int32_t start, end;
    model_selection(v, &start, &end);
    CFStringRef text = model_copy(v);
    CFStringRef selected = CFStringCreateWithSubstring(NULL, text, CFRangeMake(start, end - start));
    int32_t status = eventNotHandledErr;
    int ok = 0;
    switch (command) {
    case kHICommandSelectAll:
        model_select(v, 0, (int32_t)CFStringGetLength(text));
        ctl_changed(v, 0);
        status = noErr;
        break;
    case kHICommandCopy:
    case kHICommandCut:
        if (d->password) break;
        if (start != end) {
            uint32_t scrap_slot = gcalloc(1, 4);
            ctl_guest_call("_ClearCurrentScrap", NULL, 0, &ok);
            ctl_guest_call("_GetCurrentScrap", &scrap_slot, 1, &ok);
            CFIndex n = CFStringGetLength(selected);
            UniChar *units = malloc((size_t)(n ? n : 1) * 2);
            CFStringGetCharacters(selected, CFRangeMake(0, n), units);
            uint32_t data = gmemdup(units, (size_t)n * 2);
            uint32_t args[5] = {gr32(scrap_slot), 'utxt', 0, (uint32_t)n * 2, data};
            ctl_guest_call("_PutScrapFlavor", args, 5, &ok);
            gfree(data);
            free(units);
            gfree(scrap_slot);
            if (command == kHICommandCut && !d->locked) user_edit(v, start, end, CFSTR(""));
        }
        status = noErr;
        break;
    case kHICommandPaste: {
        if (d->locked) {
            status = noErr;
            break;
        }
        uint32_t scrap_slot = gcalloc(1, 4), size_slot = gcalloc(1, 4);
        ctl_guest_call("_GetCurrentScrap", &scrap_slot, 1, &ok);
        uint32_t args[3] = {gr32(scrap_slot), 'utxt', size_slot};
        if (ok && (int32_t)ctl_guest_call("_GetScrapFlavorSize", args, 3, &ok) == noErr) {
            uint32_t n = gr32(size_slot);
            uint32_t data = gcalloc(1, n ? n : 2);
            uint32_t dargs[4] = {gr32(scrap_slot), 'utxt', size_slot, data};
            if ((int32_t)ctl_guest_call("_GetScrapFlavorData", dargs, 4, &ok) == noErr) {
                CFStringRef s = CFStringCreateWithCharacters(NULL, g2h(data), gr32(size_slot) / 2);
                user_edit(v, start, end, s);
                CFRelease(s);
            }
            gfree(data);
        }
        gfree(scrap_slot);
        gfree(size_slot);
        status = noErr;
        break;
    }
    case kHICommandClear:
        if (!d->locked && start != end) user_edit(v, start, end, CFSTR(""));
        status = noErr;
        break;
    default: break;
    }
    if (status == noErr && d->validation && (command == kHICommandCut || command == kHICommandPaste || command == kHICommandClear))
        cpu_call(d->validation, &v->ref, 1);
    CFRelease(selected);
    CFRelease(text);
    return status;
}

static void track_text(struct hiobject *v, CGPoint p, uint32_t event)
{
    struct text_data *d = text_of(v);
    uint32_t modifiers = 0;
    carbon_event_get_param(event, kEventParamKeyModifiers, typeUInt32, 4, &modifiers);
    int32_t at = ctl_text_index(v, p);
    CFAbsoluteTime now = CFAbsoluteTimeGetCurrent();
    int ok = 0;
    uint32_t ticks = ctl_guest_call("_GetDblTime", NULL, 0, &ok);
    int again = !(modifiers & shiftKey) && at == d->click_at && now - d->click_time < (ok ? ticks : 30) / 60.0;
    d->clicks = again ? d->clicks + 1 : 1;
    d->click_at = at;
    d->click_time = now;
    int32_t from = at, to = at;
    if (d->clicks == 2) {
        from = word_start(v, at);
        to = word_end(v, at);
    } else if (d->clicks > 2) {
        from = 0;
        to = INT32_MAX;
    }
    if (modifiers & shiftKey) model_extend(v, at);
    else model_select(v, from, to);
    show_caret(v);
    ctl_changed(v, 0);
    hiobject_retain(v);
    for (;;) {
        struct track_event e;
        int kind = carbon_track_next(1, -1, 0, 0, &e);
        if (kind == TRACK_UP || kind == TRACK_RELEASED || !ctl_view(v)) break;
        if (d->clicks != 1) continue;
        CGPoint q = ctl_event_to_local(v, ctl_window_to_event(v, ctl_global_to_window(ctl_window(v), e.h, e.v)));
        int32_t index = ctl_text_index(v, q);
        if (index == to) continue;
        to = index;
        d->click_at = -1;
        model_extend(v, index);
        ctl_changed(v, 0);
    }
    hiobject_release(v);
}

static int32_t text_handle(struct hiobject *v, uint32_t event, uint32_t kind)
{
    uint32_t cls = carbon_event_class(event);
    if (cls == kEventClassTextInput && kind == kEventTextInputUnicodeForKeyEvent) {
        if (text_of(v)->classic && etxt_backend && etxt_backend->classic_keys && etxt_backend->classic_keys(v))
            return eventNotHandledErr;
        UniChar units[16];
        uint32_t type = 0;
        int n = 0;
        uint8_t raw[512];
        if (carbon_event_get_param(event, kEventParamTextInputSendText, typeUnicodeText, sizeof(raw), raw)) {
            (void)type;
            memcpy(units, raw, sizeof(units));
            n = 1;
        }
        uint32_t key = 0, modifiers = 0, code = 0;
        carbon_event_get_param(event, kEventParamTextInputSendKeyboardEvent, typeEventRef, 4, &key);
        if (key) {
            carbon_event_get_param(key, kEventParamKeyModifiers, typeUInt32, 4, &modifiers);
            carbon_event_get_param(key, kEventParamKeyCode, typeUInt32, 4, &code);
        }
        if (!n) return eventNotHandledErr;
        return text_key(v, units[0], (uint16_t)code, modifiers);
    }
    if (kind == KIND_HANDLE_KEY && cls == kEventClassKeyboard) {
        uint8_t ch = 0;
        uint32_t code = 0, modifiers = 0;
        carbon_event_get_param(event, kEventParamKeyMacCharCodes, typeChar, 1, &ch);
        carbon_event_get_param(event, kEventParamKeyCode, typeUInt32, 4, &code);
        carbon_event_get_param(event, kEventParamKeyModifiers, typeUInt32, 4, &modifiers);
        UniChar u = ch;
        if (ch >= 0x80) {
            CFStringRef s = ctl_mac_roman(&ch, 1);
            if (CFStringGetLength(s)) u = CFStringGetCharacterAtIndex(s, 0);
            CFRelease(s);
        }
        return text_key(v, u, (uint16_t)code, modifiers);
    }
    if (cls == kEventClassCommand && kind == kEventCommandProcess) {
        uint8_t cmd[14];
        if (!carbon_event_get_param(event, kEventParamDirectObject, typeHICommand, 14, cmd)) return eventNotHandledErr;
        uint32_t command;
        memcpy(&command, cmd + 4, 4);
        return text_command(v, command);
    }
    if (cls == kEventClassControl && kind == kEventControlSetCursor) {
        uint32_t set = bridge_lookup("_SetThemeCursor");
        uint32_t cursor = kThemeIBeamCursor;
        if (set) cpu_call(set, &cursor, 1);
        return noErr;
    }
    if (cls == kEventClassControl && kind == kEventControlTrack) {
        float f[2];
        if (!carbon_event_get_param(event, kEventParamMouseLocation, typeHIPoint, 8, f)) return eventNotHandledErr;
        track_text(v, ctl_event_to_local(v, CGPointMake(f[0], f[1])), event);
        int16_t part = kControlEditTextPart;
        carbon_event_set_param(event, kEventParamControlPart, typeControlPartCode, 2, &part);
        return noErr;
    }
    if (cls == kEventClassControl && kind == kEventControlGetOptimalBounds) {
        struct cview *cv = ctl_view(v);
        int16_t q[4];
        ctl_rect_to_qd(cv->frame, q);
        q[2] = (int16_t)(q[0] + 22);
        int16_t baseline = 15;
        carbon_event_set_param(event, kEventParamControlOptimalBounds, typeQDRectangle, 8, q);
        carbon_event_set_param(event, kEventParamControlOptimalBaselineOffset, typeSInt16, 2, &baseline);
        return noErr;
    }
    return eventNotHandledErr;
}

static const struct ctl_kind unicode_text_kind = {
    .code = kControlKindEditUnicodeText,
    .class_id = "com.apple.HITextField",
    .features = F_FOCUS | F_DATA | F_FOCUS_ON_CLICK | F_CALC_BEST,
    .text_input = 1,
    .sizes = SIZE_NORMAL | SIZE_SMALL | SIZE_MINI | SIZE_AUTO,
    .has_text = 1,
    .init = text_init,
    .classic = text_classic,
    .dispose = text_dispose,
    .draw = text_draw,
    .hit = text_hit,
    .part_rect = text_part,
    .data = text_data_tag,
    .focus = text_focus,
    .handle = text_handle,
};

static const struct ctl_kind classic_text_kind = {
    .code = kControlKindEditText,
    .class_id = NULL,
    .features = F_FOCUS | F_DATA | F_FOCUS_ON_CLICK | F_CALC_BEST,
    .text_input = 1,
    .sizes = SIZE_NORMAL | SIZE_SMALL | SIZE_MINI | SIZE_AUTO,
    .has_text = 1,
    .init = text_init,
    .classic = text_classic,
    .dispose = text_dispose,
    .draw = text_draw,
    .hit = text_hit,
    .part_rect = text_part,
    .data = text_data_tag,
    .focus = text_focus,
    .handle = text_handle,
};

const struct ctl_kind *ctl_unicode_text_kind(void) { return &unicode_text_kind; }

struct image_data {
    CGImageRef image;
    int opaque;
    double alpha;
    int scale;
    uint32_t transform;
};

static struct image_data *image_of(struct hiobject *v) { return ((struct cview *)v->family)->kd; }

static void image_init(struct hiobject *v)
{
    struct image_data *d = calloc(1, sizeof(*d));
    d->alpha = 1.0;
    ((struct cview *)v->family)->kd = d;
}

static void image_dispose(struct hiobject *v)
{
    struct cview *cv = v->family;
    struct image_data *d = cv->kd;
    if (d && d->image) CGImageRelease(d->image);
    free(d);
    cv->kd = NULL;
}

void ctl_image_set(struct hiobject *v, CGImageRef image)
{
    struct image_data *d = image_of(v);
    if (image) CGImageRetain(image);
    if (d->image) CGImageRelease(d->image);
    d->image = image;
    ctl_changed(v, 0);
}

static void image_draw(struct hiobject *v, CGContextRef cg, int16_t part)
{
    (void)part;
    struct image_data *d = image_of(v);
    CGRect b = ctl_bounds(v);
    if (d->opaque) {
        CGContextSetRGBFillColor(cg, 1, 1, 1, 1);
        CGContextFillRect(cg, b);
    }
    if (!d->image) return;
    CGImageRef image = d->image;
    CGImageRef transformed = NULL;
    CGImageRef ctl_transformed_image(CGImageRef image, uint32_t transform);
    if ((d->transform & kHIImageViewAutoTransformOnDisable) && !ctl_eff_enabled(v))
        transformed = ctl_transformed_image(image, kHITransformDisabled);
    else if ((d->transform & kHIImageViewAutoTransformOnDeactivate) && !ctl_eff_active(v))
        transformed = ctl_transformed_image(image, kHITransformDisabled);
    if (transformed) image = transformed;
    CGRect r = d->scale ? b : CGRectMake(b.origin.x, b.origin.y, CGImageGetWidth(image), CGImageGetHeight(image));
    CGContextSaveGState(cg);
    CGContextClipToRect(cg, b);
    if (!d->opaque) CGContextSetAlpha(cg, d->alpha);
    CGContextTranslateCTM(cg, r.origin.x, r.origin.y + r.size.height);
    CGContextScaleCTM(cg, 1, -1);
    s32_draw_image(cg, CGRectMake(0, 0, r.size.width, r.size.height), image);
    CGContextRestoreGState(cg);
    if (transformed) CGImageRelease(transformed);
}

static int32_t image_data_tag(struct hiobject *v, struct ctl_data_req *r)
{
    struct image_data *d = image_of(v);
    if (r->tag != kHIImageViewImageTag) return eventNotHandledErr;
    r->actual = 4;
    if (r->get) {
        if (!r->buffer) return noErr;
        if (r->size != 4) return errDataSizeMismatch;
        gw32(r->buffer, d->image ? s32_cf_to_guest(d->image) : 0);
        return noErr;
    }
    if (r->size != 4 || !r->buffer) return errDataSizeMismatch;
    CGImageRef image = (CGImageRef)s32_cf_from_guest(gr32(r->buffer));
    ctl_image_set(v, image);
    return noErr;
}

static int32_t image_handle(struct hiobject *v, uint32_t event, uint32_t kind)
{
    uint32_t cls = carbon_event_class(event);
    struct cview *cv = ctl_view(v);
    struct image_data *d = image_of(v);
    if (cls == kEventClassScrollable && kind == kEventScrollableGetInfo) {
        float image[2] = {d->image ? (float)CGImageGetWidth(d->image) : 0, d->image ? (float)CGImageGetHeight(d->image) : 0};
        float view_size[2] = {(float)cv->frame.size.width, (float)cv->frame.size.height};
        float line[2] = {10, 10};
        float origin[2] = {(float)cv->origin.x, (float)cv->origin.y};
        carbon_event_set_param(event, kEventParamImageSize, typeHISize, 8, image);
        carbon_event_set_param(event, kEventParamViewSize, typeHISize, 8, view_size);
        carbon_event_set_param(event, kEventParamLineSize, typeHISize, 8, line);
        carbon_event_set_param(event, kEventParamOrigin, typeHIPoint, 8, origin);
        return noErr;
    }
    if (cls == kEventClassScrollable && kind == kEventScrollableScrollTo) {
        float origin[2];
        if (!carbon_event_get_param(event, kEventParamOrigin, typeHIPoint, 8, origin)) return eventNotHandledErr;
        cv->origin = CGPointMake(origin[0], origin[1]);
        ctl_mark(v, NULL, 1);
        return noErr;
    }
    return eventNotHandledErr;
}

static const struct ctl_kind image_kind = {
    .code = kControlKindHIImageView,
    .class_id = "com.apple.HIImageView",
    .features = F_DATA,
    .init = image_init,
    .dispose = image_dispose,
    .draw = image_draw,
    .data = image_data_tag,
    .handle = image_handle,
};

const struct ctl_kind *ctl_image_kind(void) { return &image_kind; }
const struct ctl_kind *ctl_static_kind(void) { return &static_kind; }
const struct ctl_kind *ctl_classic_text_kind(void) { return &classic_text_kind; }

const struct ctl_kind *ctl_text_kind_for_proc(int16_t proc_id)
{
    switch (proc_id) {
    case kControlStaticTextProc: return &static_kind;
    case kControlEditTextProc:
    case kControlEditTextPasswordProc:
    case kControlEditTextInlineInputProc: return &classic_text_kind;
    case kControlEditUnicodeTextProc:
    case kControlEditUnicodeTextPasswordProc: return &unicode_text_kind;
    default: return NULL;
    }
}

void ctl_kinds_register_text(void)
{
    ctl_register_kind(&static_kind);
    ctl_register_kind(&unicode_text_kind);
    ctl_register_kind(&classic_text_kind);
    ctl_register_kind(&image_kind);
}

static void apply_style(struct hiobject *v, uint32_t style)
{
    struct cview *cv = ctl_view(v);
    if (style) memcpy(cv->font_style, g2h(style), 24);
}

static CFStringRef string_arg(uint32_t ref)
{
    CFTypeRef s = s32_cf_from_guest(ref);
    return s && CFGetTypeID(s) == CFStringGetTypeID() ? s : NULL;
}

BRIDGE(b_CreateStaticTextControl)
{
    struct hiobject *v = NULL;
    int32_t status = ctl_create_and_place(A(c, 0), A(c, 1), &static_kind, NULL, &v);
    if (v) {
        CFStringRef text = string_arg(A(c, 2));
        struct static_data *d = static_of(v);
        if (d->text) CFRelease(d->text);
        d->text = CFStringCreateCopy(NULL, text ? text : CFSTR(""));
        apply_style(v, A(c, 3));
        ctl_create_finish(v, A(c, 0));
    }
    if (A(c, 4)) gw32(A(c, 4), v && status == noErr ? v->ref : 0);
    R32(c, (uint32_t)status);
}

static void create_edit(struct gcall *c, int classic, unsigned style_arg, unsigned out)
{
    struct hiobject *v = NULL;
    int32_t status = ctl_create_and_place(A(c, 0), A(c, 1), classic ? &classic_text_kind : &unicode_text_kind, NULL, &v);
    if (v) {
        CFStringRef text = string_arg(A(c, 2));
        ctl_text_init_model(v, text ? text : CFSTR(""), (uint8_t)A(c, 3), classic);
        apply_style(v, A(c, style_arg));
        ctl_create_finish(v, A(c, 0));
    }
    if (A(c, out)) gw32(A(c, out), v && status == noErr ? v->ref : 0);
    R32(c, (uint32_t)status);
}

BRIDGE(b_CreateEditUnicodeTextControl) { create_edit(c, 0, 4, 5); }
BRIDGE(b_CreateEditTextControl) { create_edit(c, 1, 5, 6); }

static struct hiobject *image_view(struct gcall *c)
{
    struct hiobject *v = ctl_live(A(c, 0));
    return v && ctl_is_kind(v, kControlKindHIImageView) ? v : NULL;
}

BRIDGE(b_HIImageViewCreate)
{
    if (A(c, 1)) gw32(A(c, 1), 0);
    if (!A(c, 1)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    struct hiobject *v = ctl_new(&image_kind, NULL, 0);
    CGImageRef image = (CGImageRef)s32_cf_from_guest(A(c, 0));
    if (image) {
        image_of(v)->image = CGImageRetain(image);
        ctl_view(v)->frame = CGRectMake(0, 0, CGImageGetWidth(image), CGImageGetHeight(image));
    }
    gw32(A(c, 1), v->ref);
    R32(c, noErr);
}

BRIDGE(b_HIImageViewSetImage)
{
    struct hiobject *v = image_view(c);
    CGImageRef image = (CGImageRef)s32_cf_from_guest(A(c, 1));
    if (!v) {
        R32(c, (uint32_t)(carbon_nib_set_image(A(c, 0), image) ? noErr : paramErr));
        return;
    }
    ctl_image_set(v, image);
    R32(c, noErr);
}

BRIDGE(b_HIImageViewCopyImage)
{
    struct hiobject *v = image_view(c);
    CGImageRef image = v ? image_of(v)->image : NULL;
    if (image) CGImageRetain(image);
    R32(c, image ? s32_cf_to_guest(image) : 0);
}

BRIDGE(b_HIImageViewSetOpaque)
{
    struct hiobject *v = image_view(c);
    if (!v) {
        R32(c, carbon_nib_is_control(A(c, 0)) ? noErr : (uint32_t)paramErr);
        return;
    }
    image_of(v)->opaque = (uint8_t)A(c, 1) != 0;
    struct cview *cv = ctl_view(v);
    if (image_of(v)->opaque) cv->features |= F_OPAQUE;
    else cv->features &= ~(uint32_t)F_OPAQUE;
    ctl_changed(v, 0);
    R32(c, noErr);
}

BRIDGE(b_HIImageViewIsOpaque)
{
    struct hiobject *v = image_view(c);
    R32(c, v ? (uint32_t)image_of(v)->opaque : 0);
}

BRIDGE(b_HIImageViewSetAlpha)
{
    struct hiobject *v = image_view(c);
    if (!v) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    image_of(v)->alpha = AF(c, 1);
    ctl_changed(v, 0);
    R32(c, noErr);
}

BRIDGE(b_HIImageViewGetAlpha)
{
    struct hiobject *v = image_view(c);
    RD(c, v ? image_of(v)->alpha : 0);
}

BRIDGE(b_HIImageViewSetScaleToFit)
{
    struct hiobject *v = image_view(c);
    if (!v) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    image_of(v)->scale = (uint8_t)A(c, 1) != 0;
    ctl_changed(v, 0);
    R32(c, noErr);
}

BRIDGE(b_HIImageViewGetScaleToFit)
{
    struct hiobject *v = image_view(c);
    R32(c, v ? (uint32_t)image_of(v)->scale : 0);
}

BRIDGE(b_HIImageViewSetAutoTransform)
{
    struct hiobject *v = image_view(c);
    if (!v) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    image_of(v)->transform = A(c, 1);
    ctl_changed(v, 0);
    R32(c, noErr);
}

BRIDGE(b_HIImageViewGetAutoTransform)
{
    struct hiobject *v = image_view(c);
    R32(c, v ? image_of(v)->transform : 0);
}

static const struct bridge_def defs[] = {
    BFN("_CreateStaticTextControl", b_CreateStaticTextControl),
    BFN("_CreateEditUnicodeTextControl", b_CreateEditUnicodeTextControl),
    BFN("_CreateEditTextControl", b_CreateEditTextControl),
    BFN("_HIImageViewCreate", b_HIImageViewCreate),
    BFN("_HIImageViewSetImage", b_HIImageViewSetImage),
    BFN("_HIImageViewCopyImage", b_HIImageViewCopyImage),
    BFN("_HIImageViewSetOpaque", b_HIImageViewSetOpaque),
    BFN("_HIImageViewIsOpaque", b_HIImageViewIsOpaque),
    BFN("_HIImageViewSetAlpha", b_HIImageViewSetAlpha),
    BFN("_HIImageViewGetAlpha", b_HIImageViewGetAlpha),
    BFN("_HIImageViewSetScaleToFit", b_HIImageViewSetScaleToFit),
    BFN("_HIImageViewGetScaleToFit", b_HIImageViewGetScaleToFit),
    BFN("_HIImageViewSetAutoTransform", b_HIImageViewSetAutoTransform),
    BFN("_HIImageViewGetAutoTransform", b_HIImageViewGetAutoTransform),
    BFN("_NewControlEditTextValidationUPP", bridge_upp_new),
    BFN("_DisposeControlEditTextValidationUPP", bridge_upp_dispose),
    BFN("_InvokeControlEditTextValidationUPP", bridge_upp_invoke1),
    BFN("_NewEditUnicodePostUpdateUPP", bridge_upp_new),
    BFN("_DisposeEditUnicodePostUpdateUPP", bridge_upp_dispose),
    BFN("_InvokeEditUnicodePostUpdateUPP", bridge_upp_invoke5),
};

void bridge_carbon_control_text_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
