#import "carbon_controls.h"

#include "../log.h"

void ctl_text_init_model(struct hiobject *v, CFStringRef text, int password, int classic);

struct hiobject *ctl_nib_view(uint32_t window, struct hiobject *container, NSString *cls, const int16_t r[4],
                              CFStringRef title, uint32_t signature, int32_t id, uint32_t command, int size,
                              int justification, int default_button, int has_subviews, const struct ctl_nib *more)
{
    struct cwindow *w = carbon_window(window);
    if (!w || !ctl_view(container)) return NULL;
    CGRect frame = ctl_rect_from_qd(r);
    const struct ctl_kind *kind = &ctl_kind_user_pane;
    if ([cls isEqualToString:@"IBCarbonButton"]) kind = ctl_kind_for_code(kControlKindPushButton);
    else if ([cls isEqualToString:@"IBCarbonStaticText"]) kind = ctl_kind_for_code(kControlKindStaticText);
    else if ([cls isEqualToString:@"IBCarbonEditText"]) kind = ctl_kind_for_code(kControlKindEditText);
    else if ([cls isEqualToString:@"IBCarbonImageView"]) kind = ctl_kind_for_code(kControlKindHIImageView);
    else if ([cls isEqualToString:@"IBCarbonCheckBox"]) kind = ctl_kind_for_code(kControlKindCheckBox);
    else if ([cls isEqualToString:@"IBCarbonRadioButton"]) kind = ctl_kind_for_code(kControlKindRadioButton);
    else if ([cls isEqualToString:@"IBCarbonBevelButton"]) kind = ctl_kind_for_code(kControlKindBevelButton);
    else if ([cls isEqualToString:@"IBCarbonPopupButton"]) kind = ctl_kind_for_code(kControlKindPopupButton);
    else if ([cls isEqualToString:@"IBCarbonSlider"]) kind = ctl_kind_for_code(kControlKindSlider);
    else if ([cls isEqualToString:@"IBCarbonProgressBar"]) kind = ctl_kind_for_code(kControlKindProgressBar);
    else if ([cls isEqualToString:@"IBCarbonPicture"]) kind = ctl_kind_for_code(kControlKindPicture);
    else if ([cls isEqualToString:@"IBCarbonTab"]) kind = ctl_kind_for_code(kControlKindTabs);
    else if ([cls isEqualToString:@"IBCarbonRadioGroup"]) kind = ctl_kind_for_code(kControlKindRadioGroup);
    else if ([cls isEqualToString:@"IBCarbonRoundButton"]) kind = ctl_kind_for_code(kControlKindRoundButton);
    else if ([cls isEqualToString:@"IBCarbonSeparator"]) kind = ctl_kind_for_code(kControlKindSeparator);
    else if ([cls isEqualToString:@"IBCarbonLittleArrows"]) kind = ctl_kind_for_code(kControlKindLittleArrows);
    else if ([cls isEqualToString:@"IBCarbonChasingArrows"]) kind = ctl_kind_for_code(kControlKindChasingArrows);
    else if ([cls isEqualToString:@"IBCarbonRelevanceBar"]) kind = ctl_kind_for_code(kControlKindRelevanceBar);
    else if ([cls isEqualToString:@"IBCarbonIcon"]) kind = ctl_kind_for_code(kControlKindIcon);
    else if ([cls isEqualToString:@"IBCarbonDBListView"]) kind = ctl_kind_for_code(kControlKindDataBrowser);
    else if ([cls isEqualToString:@"IBCarbonGroupBox"])
        kind = ctl_kind_for_code(more->title_kind == CTL_NIB_TITLE_CHECK   ? kControlKindCheckGroupBox
                                 : more->title_kind == CTL_NIB_TITLE_POPUP ? kControlKindPopupGroupBox
                                                                           : kControlKindGroupBox);
    struct hiobject *v = NULL;
    int32_t status = more->class_id ? hiobject_create(more->class_id, more->init_event, &v) : noErr;
    if (v && ctl_view(v)) {
        ctl_set_frame(v, frame);
    } else {
        if (v) hiobject_release(v);
        if (more->class_id) s32_warn("nib: a view of the class %s could not be made (%d)", [(NSString *)more->class_id UTF8String], (int)status);
        else if (kind == &ctl_kind_user_pane && ![cls isEqualToString:@"IBCarbonUserPane"]) s32_warn("nib: %s becomes a user pane", [cls UTF8String]);
        v = ctl_new(kind, &frame, 0);
        status = -1;
    }
    const int custom = more->class_id && status == noErr;
    struct cview *cv = ctl_view(v);
    cv->signature = signature;
    cv->id = id;
    cv->command = command;
    if (title && kind->code != kControlKindStaticText && kind->code != kControlKindEditText) {
        if (cv->title) CFRelease(cv->title);
        cv->title = CFStringCreateCopy(NULL, title);
    }
    if (kind->code == kControlKindStaticText) {
        uint32_t ref = s32_cf_to_guest(title ? title : CFSTR(""));
        uint32_t buffer = gmemdup(&ref, 4);
        ctl_set_data(v, 0, kControlStaticTextCFStringTag, buffer, 4);
        gfree(buffer);
        if (justification) {
            int16_t flags = kControlUseJustMask;
            int16_t just = justification == 1 ? teCenter : justification == -1 ? teFlushRight : teFlushLeft;
            memcpy(cv->font_style, &flags, 2);
            memcpy(cv->font_style + 10, &just, 2);
        }
    } else if (kind->code == kControlKindEditText) {
        ctl_text_init_model(v, title ? title : CFSTR(""), 0, 1);
    }
    if (kind == &ctl_kind_user_pane && !custom) cv->features |= more->features | (has_subviews ? F_EMBED : 0);
    if (!custom) ctl_nib_configure(v, more);
    if (size) {
        int16_t s16 = (int16_t)size;
        uint32_t buffer = gmemdup(&s16, 2);
        ctl_set_data(v, 0, kControlSizeTag, buffer, 2);
        gfree(buffer);
    }
    cv = ctl_view(v);
    if (ctl_embed(v, container) != noErr) {
        hiobject_release(v);
        return NULL;
    }
    cv = ctl_view(v);
    if (!cv) return NULL;
    cv->visible = !more->hidden;
    if (more->disabled) ctl_set_enabled(v, 0);
    if (default_button && kind->code == kControlKindPushButton) {
        uint8_t on = 1;
        uint32_t buffer = gmemdup(&on, 1);
        ctl_set_data(v, 0, kControlPushButtonDefaultTag, buffer, 1);
        gfree(buffer);
        w->default_button = v->ref;
    }
    if (carbon_window_is_compositing(w)) ctl_mark(v, NULL, 1);
    return v;
}

static void fourcc(uint32_t v, char out[5])
{
    for (int k = 0; k < 4; ++k) {
        char ch = (char)(v >> (24 - 8 * k));
        out[k] = ch >= 32 && ch < 127 ? ch : '.';
    }
    out[4] = 0;
}

void ctl_describe_view(struct hiobject *v, char *out, size_t size)
{
    struct cview *cv = ctl_view(v);
    char cls[128] = "?", sig[5], ksig[5], kcode[5], text[128] = "";
    if (v->cls && v->cls->id) CFStringGetCString(v->cls->id, cls, sizeof(cls), kCFStringEncodingUTF8);
    fourcc(cv->signature, sig);
    fourcc(cv->kind_signature, ksig);
    fourcc(cv->kind_code, kcode);
    CFStringRef s = ctl_is_text(v) ? ctl_text_get(v) : (cv->title ? CFRetain(cv->title) : NULL);
    if (s) {
        CFStringGetCString(s, text, sizeof(text), kCFStringEncodingUTF8);
        CFRelease(s);
    }
    snprintf(out, size, "%s %s %s '%s' %d \"%s\" value %d", cls, ksig, kcode, sig, (int)cv->id, text, (int)cv->value);
}

int carbon_choose_popup(struct cwindow *w, double x, double y, const char *item)
{
    if (!w || !w->root_view) return 0;
    double left = 0, top = 0;
    carbon_window_structure_origin(w, &left, &top);
    CGPoint window = ctl_global_to_window(w, w->guest[1] + x, w->guest[0] + y);
    (void)left;
    (void)top;
    struct hiobject *v = ctl_view_for_mouse(w->root_view, window);
    while (v && !ctl_is_kind(v, kControlKindPopupButton)) v = ctl_view(v) ? ctl_view(v)->superview : NULL;
    if (!v) return 0;
    uint32_t menu = 0;
    uint32_t buffer = gcalloc(1, 4);
    if (ctl_get_data(v, 0, kControlPopupButtonMenuRefTag, buffer, 4, NULL) == noErr) menu = gr32(buffer);
    gfree(buffer);
    CFStringRef want = CFStringCreateWithCString(NULL, item, kCFStringEncodingUTF8);
    int found = 0;
    for (int k = 1; menu && k <= ctl_menu_count(menu) && !found; ++k) {
        CFStringRef text = ctl_menu_item_text(menu, k);
        if (text && want && CFStringCompare(text, want, kCFCompareCaseInsensitive) == kCFCompareEqualTo) found = k;
        if (text) CFRelease(text);
    }
    if (want) CFRelease(want);
    if (!found) return 0;
    ctl_set_value(v, found);
    if (ctl_view(v)) ctl_hit(v, kControlMenuPart, 0, 1);
    return 1;
}
