#import "carbon_menus.h"

#include "../log.h"
#include "keyboard_layouts.h"

int carbon_target_has_handler(uint32_t target, uint32_t cls, uint32_t kind);
uint32_t carbon_ui_mode(void);
void carbon_set_ui_mode(uint32_t mode, uint32_t options);
uint32_t carbon_user_focus_target(void);

enum { HOST_CHOICE_PARAM = 'S32h', REPLAY_PARAM = 'S32r' };

static struct session *session;
static struct menu *hilite_title;
static int16_t the_menu = -1;
static uint32_t choice;
static int16_t flash_count = 1;
static uint32_t last_focus, last_active;
static int idle_ready;
static int help_chosen;

static struct {
    int armed;
    int taken;
    uint32_t menu;
    uint16_t index;
    uint32_t down, up;
} pending;

struct session *menu_session(void) { return session; }

int menu_bar_visible(void)
{
    uint32_t mode = carbon_ui_mode();
    return mode != kUIModeAllHidden && mode != kUIModeAllSuppressed;
}

int carbon_menu_bar_visible(void) { return menu_bar_visible(); }

static uint32_t input_modifiers(void) { return carbon_input_state()->modifiers; }

static int list_has(struct menu **list, int n, struct menu *m)
{
    for (int k = 0; k < n; ++k) {
        if (list[k] == m) return 1;
    }
    return 0;
}

static void hicommand(uint8_t out[14], struct menu *m, int index)
{
    struct mitem *it = menu_item(m, (uint32_t)index);
    uint32_t attributes = kHICommandFromMenu, command = it ? it->command : 0;
    uint16_t i = (uint16_t)index;
    memcpy(out, &attributes, 4);
    memcpy(out + 4, &command, 4);
    memcpy(out + 8, &m->ref, 4);
    memcpy(out + 12, &i, 2);
}

static uint32_t command_event(uint32_t kind, struct menu *m, int index, uint32_t context)
{
    uint32_t event = carbon_event_create(kEventClassCommand, kind, nil);
    uint8_t bytes[14];
    hicommand(bytes, m, index);
    carbon_event_set_param(event, kEventParamDirectObject, typeHICommand, 14, bytes);
    carbon_event_set_param(event, kEventParamMenuContext, typeUInt32, 4, &context);
    return event;
}

static int32_t send_process(struct menu *m, int index, uint32_t context)
{
    uint32_t event = command_event(kEventCommandProcess, m, index, context);
    uint32_t modifiers = input_modifiers();
    carbon_event_set_param(event, kEventParamKeyModifiers, typeUInt32, 4, &modifiers);
    int32_t status = menu_send(event, m, 0);
    carbon_event_release(event);
    return status;
}

static int has_enabled(struct menu *m)
{
    for (int k = 0; k < m->nitems; ++k) {
        if (!(m->items[k].attributes & kMenuItemAttrDisabled) && !menu_item_separator(&m->items[k])) return 1;
    }
    return 0;
}

static void update_status(struct menu *m, int index, uint32_t context)
{
    uint32_t ref = m->ref;
    uint32_t event = command_event(kEventCommandUpdateStatus, m, index, context);
    int32_t status = menu_send(event, m, 0);
    carbon_event_release(event);
    struct mitem *it = menu_from_ref(ref) ? menu_item(m, (uint32_t)index) : NULL;
    if (it && status == eventNotHandledErr && (it->attributes & kMenuItemAttrAutoDisable)) {
        it->attributes |= kMenuItemAttrDisabled;
        menu_session_note_change(m, it);
    }
}

static void enable_menu(struct menu *m, uint32_t context, int for_key)
{
    uint32_t ref = m->ref;
    uint32_t event = menu_event(kEventMenuEnableItems, m, context);
    uint8_t key = (uint8_t)(for_key != 0);
    carbon_event_set_param(event, kEventParamEnableMenuForKeyEvent, typeBoolean, 1, &key);
    int32_t status = menu_send(event, m, 0);
    carbon_event_release(event);
    if (!menu_from_ref(ref)) return;
    if (status == eventNotHandledErr) {
        for (int k = 0; k < m->nitems && menu_from_ref(ref); ++k) {
            if (!menu_item_separator(&m->items[k])) update_status(m, k + 1, context);
        }
    }
    if (!menu_from_ref(ref)) return;
    if (!for_key) m->needs_enabling = 0;
    if (m->attributes & kMenuAttrAutoDisable) {
        int on = has_enabled(m);
        if (on != m->enabled) {
            m->enabled = on;
            menu_top_changed(m);
        }
    }
    menu_mirror_note_change(m);
}

static int top_slot(struct menu *m)
{
    int slot = 0;
    for (int k = 0; k < menu_top_count(); ++k) {
        struct menu *t = menu_top(k);
        if (!t || (t->attributes & kMenuAttrHidden)) continue;
        if (t == m) return slot;
        ++slot;
    }
    return -1;
}

static struct menu *title_at(double h, double v, int *slot_out)
{
    if (!carbon_menu_bar_hit(h, v)) return NULL;
    int slot = 0;
    for (int k = 0; k < menu_top_count(); ++k) {
        struct menu *t = menu_top(k);
        if (!t || (t->attributes & kMenuAttrHidden)) continue;
        if (h >= 100.0 * slot && h < 100.0 * slot + 100) {
            *slot_out = slot;
            return t;
        }
        ++slot;
    }
    return NULL;
}

int carbon_menu_bar_hit(double h, double v)
{
    int edge = menu_bar_edge();
    return menu_bar_visible() && v >= edge - menu_bar_height() && v < edge && h >= 0;
}

static struct menu *reach(struct menu *from, struct menu *target, int depth)
{
    if (!from || depth > 32) return NULL;
    if (from == target) return from;
    for (int k = 0; k < from->nitems; ++k) {
        struct menu *sub = menu_submenu(&from->items[k]);
        if (sub && sub != from && reach(sub, target, depth + 1)) return from;
    }
    return NULL;
}

static struct menu *top_leading_to(struct menu *m)
{
    for (int k = 0; k < menu_top_count(); ++k) {
        struct menu *t = menu_top(k);
        if (t && reach(t, m, 0)) return t;
    }
    return NULL;
}

static void hilite(struct menu *title)
{
    hilite_title = title;
    if (title) the_menu = title->id;
}

static void unhilite(void)
{
    if (hilite_title) the_menu = 0;
    hilite_title = NULL;
}

static uint32_t tracking_context(struct session *s)
{
    if (s->kind == SESSION_BAR) return kMenuContextMenuBarTracking | kMenuContextMenuBar;
    return kMenuContextPopUpTracking | (s->kind == SESSION_CONTEXT ? kMenuContextContextualMenu : 0);
}

static uint32_t session_context(struct session *s, struct menu *m, int level)
{
    uint32_t base = tracking_context(s);
    if (s->kind == SESSION_BAR) {
        if (m == s->root) return base;
        return base | (level == 0 ? kMenuContextPullDown : kMenuContextSubmenu);
    }
    if (m == s->root && level == 0) return base | kMenuContextPopUp;
    return base | kMenuContextSubmenu;
}

static int frame_level(struct session *s, struct menu *m)
{
    for (int k = 0; k < s->nopen; ++k) {
        if (s->open[k].m == m) return k;
    }
    return -1;
}

uint32_t menu_session_context(struct menu *m)
{
    if (!session) return 0;
    int level = frame_level(session, m);
    return session_context(session, m, level < 0 ? 1 : level);
}

static void send_all(uint32_t event, struct menu *m, int32_t *status)
{
    int32_t s = menu_send(event, m, kEventTargetSendToAllHandlers);
    if (status) *status = s;
    carbon_event_release(event);
}

void menu_session_target(struct session *s, struct menu *m, int index, int level)
{
    uint32_t context = session_context(s, m, level);
    uint32_t event = menu_event(kEventMenuTargetItem, m, context);
    uint16_t i = (uint16_t)index;
    struct mitem *it = index ? menu_item(m, (uint32_t)index) : NULL;
    uint32_t command = it ? it->command : 0;
    carbon_event_set_param(event, kEventParamMenuItemIndex, typeMenuItemIndex, 2, &i);
    carbon_event_set_param(event, kEventParamMenuCommand, typeMenuCommand, 4, &command);
    send_all(event, m, NULL);
}

static void close_frame(struct session *s, struct frame *f)
{
    struct menu *m = f->m;
    m->open = 0;
    if (s->under_menu == m) {
        s->under_menu = NULL;
        s->under_item = 0;
    }
    send_all(menu_event(kEventMenuClosed, m, tracking_context(s) | kMenuContextPullDown), m, NULL);
    menu_def_closed(m);
    menu_release(m);
}

void menu_session_close_from(struct session *s, int level)
{
    while (s->nopen > level) {
        struct frame f = s->open[--s->nopen];
        close_frame(s, &f);
    }
}

static double offset_before(struct menu *m, int index)
{
    uint32_t mods = menu_display_modifiers();
    double offset = 0;
    for (int k = 0; k < index - 1 && k < m->nitems; ++k) offset += menu_item_shown(m, k, mods) ? menu_item_height(m, k) : 0;
    return offset;
}

static int open_frame(struct session *s, struct menu *m, double top, double left, int level)
{
    menu_session_close_from(s, level);
    if (s->nopen >= 16 || s->cancelled) return 0;
    uint32_t ref = m->ref, context = session_context(s, m, level);
    int first = !list_has(s->populated, s->npopulated, m);
    if (first && s->npopulated < 64) {
        menu_retain(m);
        s->populated[s->npopulated++] = m;
    }
    if (first) {
        menu_send_populate(m, context, 0, 0);
        if (s->cancelled || !menu_from_ref(ref)) return 0;
    }
    uint32_t event = menu_event(kEventMenuOpening, m, context);
    uint8_t flag = (uint8_t)first;
    carbon_event_set_param(event, kEventParamMenuFirstOpen, typeBoolean, 1, &flag);
    int32_t status;
    send_all(event, m, &status);
    if (!menu_from_ref(ref) || (status == userCanceledErr && !s->cancelled)) return 0;
    if (!list_has(s->opened, s->nopened, m) && s->nopened < 64) {
        menu_retain(m);
        s->opened[s->nopened++] = m;
    }
    if (s->cancelled) return 0;
    menu_retain(m);
    s->open[s->nopen].m = m;
    s->open[s->nopen].top = top;
    s->open[s->nopen].left = left;
    s->open[s->nopen].level = level;
    s->nopen++;
    m->open = 1;
    if (first) enable_menu(m, context, 0);
    if (s->cancelled || !menu_from_ref(ref)) return 0;
    if (m->size_invalid) menu_calc_size(m);
    menu_def_opened(s, &s->open[s->nopen - 1]);
    if (m->pending_selection) {
        int item = m->pending_selection;
        m->pending_selection = 0;
        if (menu_item(m, (uint32_t)item)) {
            s->under_menu = m;
            s->under_item = item;
            s->under_title = NULL;
            menu_session_target(s, m, item, level);
        }
    }
    return !s->cancelled;
}

int menu_session_open(struct session *s, struct menu *m, double top, double left, int level)
{
    if (s->kind != SESSION_BAR || level > 0) return open_frame(s, m, top, left, level);
    struct frame old[16];
    int n = s->nopen;
    memcpy(old, s->open, sizeof(old));
    s->nopen = 0;
    int opened = open_frame(s, m, top, left, 0);
    if (opened) hilite(m == menu_application() ? NULL : m);
    while (n > 0) close_frame(s, &old[--n]);
    return opened;
}

void menu_frame_rect(struct frame *f, double out[4])
{
    out[0] = f->top;
    out[1] = f->left;
    out[2] = f->top + (f->has_bounds ? f->bounds[2] - f->bounds[0] : offset_before(f->m, f->m->nitems + 1));
    out[3] = f->left + (f->has_bounds ? f->bounds[3] - f->bounds[1] : f->m->width);
}

static int frame_contains(struct frame *f, double h, double v)
{
    double r[4];
    menu_frame_rect(f, r);
    return v >= r[0] && v < r[2] && h >= r[1] && h < r[3];
}

static int frame_item_at(struct frame *f, double h, double v)
{
    int custom = menu_def_find_item(f, h, v);
    if (custom >= 0) return custom;
    if (!frame_contains(f, h, v)) return 0;
    uint32_t mods = menu_display_modifiers();
    double bottom = f->top;
    for (int k = 0; k < f->m->nitems; ++k) {
        if (!menu_item_shown(f->m, k, mods)) continue;
        bottom += menu_item_height(f->m, k);
        if (v < bottom) return k + 1;
    }
    return 0;
}

void menu_item_rect(struct frame *f, int index, double out[4])
{
    double r[4];
    menu_frame_rect(f, r);
    double top = f->top + offset_before(f->m, index);
    out[0] = top;
    out[1] = r[1];
    out[2] = top + (index >= 1 && index <= f->m->nitems ? menu_item_height(f->m, index - 1) : 19);
    out[3] = r[3];
}

void menu_session_leave_item(struct session *s)
{
    struct menu *m = s->under_menu;
    int level = m && s->under_item ? frame_level(s, m) : -1;
    s->under_menu = NULL;
    s->under_item = 0;
    if (level >= 0) menu_session_target(s, m, 0, level);
}

static void session_point(struct session *s, double h, double v)
{
    if (s->kind == SESSION_BAR) {
        int slot = 0;
        struct menu *t = title_at(h, v, &slot);
        if (t) {
            menu_session_leave_item(s);
            if (s->cancelled) return;
            s->under_title = t;
            if (!(s->nopen && s->open[0].m == t)) menu_session_open(s, t, menu_bar_edge() + 4, 100.0 * slot, 0);
            return;
        }
    }
    for (int k = s->nopen - 1; k >= 0; --k) {
        struct frame *f = &s->open[k];
        int custom = menu_custom(f->m);
        if (!custom && !frame_contains(f, h, v)) continue;
        struct menu *m = f->m;
        int index = frame_item_at(f, h, v);
        if (!index && custom && !frame_contains(f, h, v)) {
            menu_def_hilite(s, f);
            continue;
        }
        if (!index) {
            s->under_title = NULL;
            menu_def_hilite(s, f);
            menu_session_leave_item(s);
            return;
        }
        if (s->under_menu != m || s->under_item != index) {
            s->under_menu = m;
            s->under_item = index;
            s->under_title = NULL;
            menu_def_hilite(s, f);
            menu_session_target(s, m, index, k);
            if (s->cancelled || k >= s->nopen || s->open[k].m != m) return;
        }
        struct mitem *it = menu_item(m, (uint32_t)index);
        struct menu *sub = it ? menu_submenu(it) : NULL;
        if (sub && !(s->nopen > k + 1 && s->open[k + 1].m == sub) && frame_level(s, sub) < 0) {
            double r[4];
            menu_item_rect(f, index, r);
            menu_session_open(s, sub, r[0], r[3], k + 1);
        }
        return;
    }
    s->under_title = NULL;
    menu_session_leave_item(s);
}

static void session_end(struct session *s, uint32_t reason)
{
    menu_session_close_from(s, 0);
    uint32_t root_context = tracking_context(s);
    struct menu *targets[65];
    int n = 0;
    for (int tops = 0; tops < 2; ++tops) {
        for (int k = 0; k < s->nopened; ++k) {
            if (s->opened[k] != s->root && menu_is_top(s->opened[k]) == tops) targets[n++] = s->opened[k];
        }
    }
    targets[n++] = s->root;
    for (int k = 0; k < n; ++k) {
        if (!menu_from_ref(targets[k]->ref)) continue;
        uint32_t event = menu_event(kEventMenuEndTracking, targets[k], root_context);
        carbon_event_set_param(event, kEventParamDirectObject, typeMenuRef, 4, &s->root->ref);
        carbon_event_set_param(event, kEventParamMenuDismissed, typeUInt32, 4, &reason);
        menu_send(event, targets[k], kEventTargetSendToAllHandlers | (k < n - 1 ? kEventTargetDontPropagate : 0));
        carbon_event_release(event);
    }
}

static void session_free(struct session *s)
{
    for (int k = 0; k < s->npopulated; ++k) menu_release(s->populated[k]);
    for (int k = 0; k < s->nopened; ++k) menu_release(s->opened[k]);
    menu_release(s->root);
    free(s);
}

void menu_session_end_now(struct session *s, uint32_t reason)
{
    session_end(s, reason);
    if (session == s) session = NULL;
    session_free(s);
}

struct session *menu_session_begin(int kind, struct menu *root, int host)
{
    if (session) return NULL;
    struct session *s = calloc(1, sizeof(*s));
    s->kind = kind;
    s->host = host;
    s->root = root;
    menu_retain(root);
    session = s;
    uint32_t event = menu_event(kEventMenuBeginTracking, root, tracking_context(s));
    uint32_t mode = kMenuTrackingModeMouse;
    carbon_event_set_param(event, kEventParamCurrentMenuTrackingMode, typeMenuTrackingMode, 4, &mode);
    int32_t status;
    send_all(event, root, &status);
    if (status == userCanceledErr) {
        session = NULL;
        session_free(s);
        return NULL;
    }
    return s;
}

int32_t menu_session_finish(struct session *s, int choose)
{
    struct menu *chosen = NULL;
    int item = 0;
    if (!s->cancelled && choose) {
        if (s->chosen_menu) {
            chosen = s->chosen_menu;
            item = s->chosen_item;
        } else if (s->under_menu && s->under_item && menu_from_ref(s->under_menu->ref)) {
            int index = s->under_item;
            int level = frame_level(s, s->under_menu);
            if (level >= 0 && s->open[level].custom_find) index = s->open[level].found_selected;
            if (menu_item(s->under_menu, (uint32_t)index) && menu_item_choosable(s->under_menu, index - 1)) {
                chosen = s->under_menu;
                item = index;
            }
        }
    }
    int chosen_level = chosen ? frame_level(s, chosen) : -1;
    if (chosen_level >= 0) menu_def_flash(&s->open[chosen_level], item, flash_count);
    struct menu *deepest = s->nopen ? s->open[s->nopen - 1].m : NULL;
    if (s->under_menu) choice = ((uint32_t)(uint16_t)s->under_menu->id << 16) | (uint16_t)s->under_item;
    else choice = deepest ? (uint32_t)(uint16_t)deepest->id << 16 : 0;
    uint32_t context = tracking_context(s);
    int cancelled = s->cancelled;
    if (chosen) menu_retain(chosen);
    uint32_t reason = s->cancelled ? s->reason : chosen ? kHIMenuDismissedBySelection : kHIMenuDismissedByMouseUp;
    session_end(s, reason);
    int kind = s->kind;
    session = NULL;
    session_free(s);
    int32_t result = 0;
    help_chosen = 0;
    if (chosen && menu_from_ref(chosen->ref)) {
        int16_t id = chosen->id;
        struct mitem *picked = menu_item(chosen, (uint32_t)item);
        if (picked && picked->temporary) {
            help_chosen = 1;
            result = (int32_t)(((uint32_t)(uint16_t)id << 16) | (uint16_t)item);
        } else if (send_process(chosen, item, context) == eventNotHandledErr) {
            result = (int32_t)(((uint32_t)(uint16_t)id << 16) | (uint16_t)item);
        }
        if (kind == SESSION_BAR && result) hilite(top_leading_to(chosen));
        else if (kind == SESSION_BAR) unhilite();
    } else if (kind == SESSION_BAR) {
        if (cancelled) unhilite();
        hilite(NULL);
    }
    menu_release(chosen);
    return result;
}

static void track_session(struct session *s, int have_start, double h, double v)
{
    if (have_start && !s->cancelled) session_point(s, h, v);
    while (!s->cancelled) {
        struct track_event e;
        int kind = carbon_track_next(1, -1, 0, 0, &e);
        if (!have_start || e.h != h || e.v != v) session_point(s, e.h, e.v);
        have_start = 1;
        h = e.h;
        v = e.v;
        if (kind == TRACK_UP || kind == TRACK_RELEASED) break;
    }
}

static int pending_take(int32_t *result)
{
    if (!pending.armed) return 0;
    struct menu *m = menu_from_ref(pending.menu);
    pending.armed = 0;
    if (!m) return 0;
    if (pending.up) carbon_queue_remove_event(pending.up, 1);
    pending.up = pending.down = 0;
    *result = (int32_t)(((uint32_t)(uint16_t)m->id << 16) | pending.index);
    choice = (uint32_t)*result;
    hilite(top_leading_to(m));
    return 1;
}

static int32_t menu_select(double h, double v)
{
    int32_t result = 0;
    if (pending_take(&result)) return result;
    if (session) return 0;
    struct session *s = menu_session_begin(SESSION_BAR, menu_root(), 0);
    if (!s) return 0;
    track_session(s, 1, h, v);
    return menu_session_finish(s, 1);
}

void carbon_menu_select_at(double h, double v)
{
    menu_select(h, v);
    unhilite();
}

int menu_last_help_chosen(void) { return help_chosen; }

int32_t menu_pop_up(struct menu *m, double top, double left, int item, int kind, int *handled)
{
    if (session) return 0;
    menu_def_size_for_pop_up(m);
    if (m->size_invalid) menu_calc_size(m);
    int preselected = menu_item(m, (uint32_t)item) && menu_item_shown(m, item - 1, menu_display_modifiers());
    int asked = item;
    if (!preselected) item = 1;
    double frame_top = top - offset_before(m, item);
    if (menu_host_available()) return menu_host_pop_up(m, frame_top, left, top, item, kind, handled);
    struct session *s = menu_session_begin(kind, m, 0);
    if (!s) return 0;
    s->popup_item = asked;
    s->popup_top = top;
    s->popup_left = left;
    if (preselected && kind == SESSION_POPUP && !menu_custom(m)) m->pending_selection = item;
    if (menu_session_open(s, m, frame_top, left, 0)) {
        struct carbon_input *in = carbon_input_state();
        track_session(s, frame_contains(&s->open[0], in->h, in->v), in->h, in->v);
    }
    int32_t result = menu_session_finish(s, 1);
    if (handled) *handled = help_chosen;
    return result;
}

BRIDGE(b_MenuSelect)
{
    uint32_t point = A(c, 0);
    R32(c, (uint32_t)menu_select((int16_t)(point >> 16), (int16_t)(point & 0xFFFF)));
}

BRIDGE(b_PopUpMenuSelect)
{
    struct menu *m = menu_from_ref(A(c, 0));
    R32(c, m ? (uint32_t)menu_pop_up(m, (int16_t)A(c, 1), (int16_t)A(c, 2), (uint16_t)A(c, 3), SESSION_POPUP, NULL) : 0);
}

BRIDGE(b_MenuChoice) { R32(c, choice); }
BRIDGE(b_LMGetTheMenu) { R32(c, (uint32_t)(int32_t)the_menu); }

BRIDGE(b_HiliteMenu)
{
    int16_t id = (int16_t)A(c, 0);
    struct menu *m = id ? menu_handle(id) : NULL;
    if (m && menu_is_top(m)) hilite(m);
    else unhilite();
}

BRIDGE(b_CancelMenuTracking)
{
    struct menu *root = menu_from_ref(A(c, 0));
    if (session && root && session->root == root) {
        session->cancelled = 1;
        session->reason = A(c, 2) ? A(c, 2) : kHIMenuDismissedByCancelMenuTracking;
        menu_host_cancel();
    }
    R32(c, noErr);
}

int32_t menu_cancel_tracking(struct menu *root, uint32_t reason)
{
    if (!session || (root && session->root != root)) return paramErr;
    session->cancelled = 1;
    session->reason = reason ? reason : kHIMenuDismissedByCancelMenuTracking;
    menu_host_cancel();
    return noErr;
}

BRIDGE(b_GetMenuTrackingData)
{
    struct menu *m = A(c, 0) ? menu_from_ref(A(c, 0)) : NULL;
    struct session *s = session;
    int level = -1;
    if (s && s->nopen) level = m ? frame_level(s, m) : s->nopen - 1;
    if (level < 0 || !A(c, 1)) {
        R32(c, (uint32_t)(level < 0 ? menuNotFoundErr : paramErr));
        return;
    }
    struct frame *f = &s->open[level];
    uint8_t *d = AP(c, 1);
    memset(d, 0, 24);
    memcpy(d, &f->m->ref, 4);
    uint16_t under = s->under_menu == f->m ? (uint16_t)s->under_item : 0;
    uint16_t selected = under && menu_item_choosable(f->m, under - 1) ? under : 0;
    if (f->custom_find) {
        under = f->found_under;
        selected = f->found_selected;
    }
    memcpy(d + 4, &selected, 2);
    memcpy(d + 6, &under, 2);
    if (under) {
        double r[4];
        menu_item_rect(f, under, r);
        if (f->custom_find) memcpy(r, f->found_rect, sizeof(r));
        int16_t rect[4] = {(int16_t)lround(r[0]), (int16_t)lround(r[1]), (int16_t)lround(r[2]), (int16_t)lround(r[3])};
        memcpy(d + 8, rect, 8);
    }
    double fr[4];
    menu_frame_rect(f, fr);
    int32_t top = f->has_virtual ? f->virtual_top : (int32_t)lround(fr[0]),
            bottom = f->has_virtual ? f->virtual_bottom : (int32_t)lround(fr[2]);
    memcpy(d + 16, &top, 4);
    memcpy(d + 20, &bottom, 4);
    R32(c, noErr);
}

BRIDGE(b_GetMenuType)
{
    struct menu *m = menu_from_ref(A(c, 0));
    int level = session && m ? frame_level(session, m) : -1;
    if (level < 0) {
        R32(c, (uint32_t)(m ? paramErr : menuInvalidErr));
        return;
    }
    uint16_t type = level > 0 ? kThemeMenuTypeHierarchical
                  : session->kind == SESSION_BAR ? kThemeMenuTypePullDown
                                                 : kThemeMenuTypePopUp;
    if (A(c, 1)) gw16(A(c, 1), type);
    R32(c, noErr);
}

BRIDGE(b_HIMenuSetSelection)
{
    struct menu *m = menu_from_ref(A(c, 0));
    uint16_t item = (uint16_t)A(c, 2);
    if (!m) {
        R32(c, (uint32_t)menuInvalidErr);
        return;
    }
    if (item && !menu_item(m, item)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    int level = session ? frame_level(session, m) : -1;
    if (level >= 0) {
        session->under_menu = m;
        session->under_item = item;
        session->under_title = NULL;
        menu_session_target(session, m, item, level);
    } else {
        m->pending_selection = (int16_t)item;
    }
    R32(c, noErr);
}

struct key_try {
    uint8_t upper;
    uint16_t unicode;
    uint32_t modifiers;
};

struct key_match {
    uint8_t ch;
    uint16_t unicode;
    struct key_try tries[8];
    int exact, ntries;
    uint32_t code;
    int has_code;
    uint32_t modifiers;
    int repeat;
    uint32_t event;
    uint32_t options;
    struct menu *menu;
    int index;
    uint32_t context;
    struct menu *top;
    struct {
        uint32_t menu, top, context;
        int index;
    } second;
};

static uint8_t upper_mac(uint8_t ch)
{
    if (ch < 0x80) return (uint8_t)toupper(ch);
    CFStringRef s = CFStringCreateWithBytes(NULL, &ch, 1, kCFStringEncodingMacRoman, false);
    if (!s) return ch;
    CFMutableStringRef u = CFStringCreateMutableCopy(NULL, 0, s);
    CFStringUppercase(u, NULL);
    uint8_t out = ch;
    CFIndex used = 0;
    if (CFStringGetLength(u) == 1) CFStringGetBytes(u, CFRangeMake(0, 1), kCFStringEncodingMacRoman, 0, false, &out, 1, &used);
    CFRelease(u);
    CFRelease(s);
    return used ? out : ch;
}

static uint8_t mac_from_unicode(uint16_t unicode)
{
    if (unicode < 0x80) return (uint8_t)unicode;
    CFStringRef s = CFStringCreateWithCharacters(NULL, &unicode, 1);
    uint8_t ch = 0;
    CFIndex used = 0;
    CFStringGetBytes(s, CFRangeMake(0, 1), kCFStringEncodingMacRoman, 0, false, &ch, 1, &used);
    CFRelease(s);
    return used ? ch : 0;
}

static void add_try(struct key_match *k, uint8_t ch, uint16_t unicode, uint32_t modifiers)
{
    if (!ch && !unicode) return;
    k->tries[k->ntries++] = (struct key_try){upper_mac(ch), unicode, modifiers & (cmdKey | shiftKey | optionKey | controlKey)};
}

static int is_capital(uint16_t unicode)
{
    return CFCharacterSetIsCharacterMember(CFCharacterSetGetPredefined(kCFCharacterSetUppercaseLetter), unicode);
}

/* A menu's key is the event's character or what the key types without some of the modifiers. A Shift or Option that made
   the character need not be a modifier of the item (Shift and = choose Command +), but an item that names it goes first. */
static void add_tries(struct key_match *k)
{
    k->ntries = 0;
    add_try(k, k->ch, k->unicode, k->modifiers);
    k->exact = k->ntries;
    if (!k->has_code) return;
    uint32_t held = k->modifiers & (shiftKey | optionKey), command = k->modifiers & cmdKey;
    uint32_t with[] = {0, command, held, held & ~shiftKey, held & shiftKey};
    uint16_t typed[5];
    if (!keyboard_layout_characters(k->code, with, 5, typed)) return;
    for (int n = 0; n < 4; ++n) add_try(k, mac_from_unicode(typed[n]), typed[n], k->modifiers);
    k->exact = k->ntries;
    uint8_t plain = upper_mac(mac_from_unicode(typed[0]));
    for (int n = 2; n < 5; ++n) {
        if (!with[n] || (n > 2 && with[n] == held) || ((with[n] & shiftKey) && is_capital(typed[n]))) continue;
        uint8_t ch = mac_from_unicode(typed[n]);
        if (upper_mac(ch) != plain) add_try(k, ch, typed[n], k->modifiers & ~with[n]);
    }
}

static int item_key_matches(struct mitem *it, struct key_match *k)
{
    int is_virtual = 0;
    uint32_t key = menu_matching_key(it, &is_virtual);
    uint32_t want = (it->modifiers & kMenuNoCommandModifier ? 0 : cmdKey) | (it->modifiers & kMenuShiftModifier ? shiftKey : 0) |
                    (it->modifiers & kMenuOptionModifier ? optionKey : 0) | (it->modifiers & kMenuControlModifier ? controlKey : 0);
    if (is_virtual)
        return k->has_code && key == k->code && (k->modifiers & (cmdKey | shiftKey | optionKey | controlKey)) == want;
    uint8_t upper = key && key < 0x100 ? upper_mac((uint8_t)key) : 0;
    for (int n = 0; key && n < k->ntries; ++n) {
        struct key_try *t = &k->tries[n];
        if (t->modifiers == want && (key < 0x100 ? upper == t->upper : key == t->unicode)) return n < k->exact ? 1 : 2;
    }
    return 0;
}

static int item_matchable(struct menu *m, int k, struct key_match *km)
{
    struct mitem *it = &m->items[k];
    if (menu_item_separator(it)) return 0;
    if ((it->attributes & kMenuItemAttrHidden) &&
        !(it->attributes & (kMenuItemAttrDynamic | kMenuItemAttrIncludeInCmdKeyMatching)))
        return 0;
    if (km->repeat && !(it->attributes & kMenuItemAttrAutoRepeat)) return 0;
    return item_key_matches(it, km);
}

struct visit_list {
    struct menu *seen[256];
    int n;
};

static int visited(struct visit_list *v, struct menu *m)
{
    for (int k = 0; k < v->n; ++k) {
        if (v->seen[k] == m) return 1;
    }
    if (v->n < 256) v->seen[v->n++] = m;
    return 0;
}

static int match_menu(struct visit_list *v, struct menu *m, struct key_match *km, uint32_t context, uint32_t sub_context,
                      struct menu *top)
{
    if (!m || visited(v, m)) return 0;
    uint32_t ref = m->ref;
    menu_send_populate(m, context, 0, 0);
    if (!menu_from_ref(ref)) return 0;
    int skip_default = 0;
    if (carbon_target_has_handler(m->obj->target, kEventClassMenu, kEventMenuMatchKey)) {
        uint32_t event = menu_event(kEventMenuMatchKey, m, context);
        carbon_event_set_param(event, kEventParamEventRef, typeEventRef, 4, &km->event);
        carbon_event_set_param(event, kEventParamMenuEventOptions, typeMenuEventOptions, 4, &km->options);
        int32_t status = menu_send(event, m, kEventTargetDontPropagate);
        uint16_t index = 0;
        int got = carbon_event_get_param(event, kEventParamMenuItemIndex, typeMenuItemIndex, 2, &index);
        carbon_event_release(event);
        if (status == noErr && got && menu_item(m, index)) {
            km->menu = m;
            km->index = index;
            km->context = context;
            km->top = top;
            return 1;
        }
        if (status == menuItemNotFoundErr) skip_default = 1;
    }
    int enabled_once = 0;
    for (int k = 0; !skip_default && menu_from_ref(ref) && k < m->nitems; ++k) {
        int fit = item_matchable(m, k, km);
        if (!fit || (fit == 2 && km->second.menu)) continue;
        struct mitem *it = &m->items[k];
        if (it->attributes & kMenuItemAttrUpdateSingleItem) {
            update_status(m, k + 1, context);
        } else if (!enabled_once) {
            enabled_once = 1;
            enable_menu(m, context, 1);
        }
        if (!menu_from_ref(ref) || k >= m->nitems) break;
        if ((km->options & kMenuEventIncludeDisabledItems) || menu_item_choosable(m, k)) {
            if (fit == 2) {
                km->second.menu = ref;
                km->second.index = k + 1;
                km->second.context = context;
                km->second.top = top ? top->ref : 0;
                continue;
            }
            km->menu = m;
            km->index = k + 1;
            km->context = context;
            km->top = top;
            return 1;
        }
    }
    if (!menu_from_ref(ref) || (km->options & kMenuEventDontCheckSubmenus)) return 0;
    for (int k = 0; k < m->nitems; ++k) {
        struct menu *sub = menu_submenu(&m->items[k]);
        if (sub && match_menu(v, sub, km, sub_context, sub_context, top)) return 1;
        if (!menu_from_ref(ref)) return 0;
    }
    return 0;
}

static int match_key(struct menu *start, struct key_match *km)
{
    struct visit_list *v = calloc(1, sizeof(*v));
    int found = 0;
    uint32_t key = kMenuContextKeyMatching;
    add_tries(km);
    if (start) {
        uint32_t context = key | (menu_is_top(start) ? kMenuContextMenuBar | kMenuContextPullDown : 0);
        found = match_menu(v, start, km, context, key | kMenuContextSubmenu | (menu_is_top(start) ? kMenuContextMenuBar : 0),
                           menu_is_top(start) ? start : NULL);
    } else {
        struct menu *root = menu_root();
        visited(v, root);
        for (int k = menu_top_count() - 1; !found && k >= 0; --k) {
            struct menu *t = menu_top(k);
            if (t) found = match_menu(v, t, km, key | kMenuContextMenuBar | kMenuContextPullDown,
                                      key | kMenuContextSubmenu | kMenuContextMenuBar, t);
        }
        for (int k = 0; !found && k < root->nhier; ++k)
            found = match_menu(v, root->hier[k], km, key | kMenuContextMenuBar | kMenuContextPullDown,
                               key | kMenuContextSubmenu | kMenuContextMenuBar, NULL);
        if (!found)
            found = match_menu(v, menu_application(), km, key | kMenuContextMenuBar | kMenuContextPullDown,
                               key | kMenuContextSubmenu | kMenuContextMenuBar, NULL);
    }
    free(v);
    struct menu *second = found ? NULL : menu_from_ref(km->second.menu);
    if (second && menu_item(second, (uint32_t)km->second.index)) {
        found = 1;
        km->menu = second;
        km->index = km->second.index;
        km->context = km->second.context;
        km->top = menu_from_ref(km->second.top);
    }
    if (found && !(km->options & kMenuEventQueryOnly)) hilite(km->top);
    return found;
}

static uint32_t raw_key(uint8_t ch, uint32_t code, uint32_t modifiers, int repeat)
{
    return carbon_key_event(repeat ? kEventRawKeyRepeat : kEventRawKeyDown, ch, code, modifiers, NULL, 0);
}

BRIDGE(b_MenuKey)
{
    uint8_t ch = (uint8_t)A(c, 0);
    if (ch >= 0x1B && ch <= 0x20) {
        R32(c, 0);
        return;
    }
    struct key_match km = {0};
    km.ch = ch;
    km.unicode = ch;
    km.modifiers = cmdKey;
    km.event = raw_key(ch, 0, cmdKey, 0);
    int found = match_key(NULL, &km);
    carbon_event_release(km.event);
    R32(c, found ? ((uint32_t)(uint16_t)km.menu->id << 16) | (uint16_t)km.index : 0);
}

BRIDGE(b_MenuEvent)
{
    const uint8_t *r = AP(c, 0);
    uint16_t what = 0, modifiers = 0;
    uint32_t message = 0;
    if (r) {
        memcpy(&what, r, 2);
        memcpy(&message, r + 2, 4);
        memcpy(&modifiers, r + 14, 2);
    }
    if (!r || (what != keyDown && what != autoKey)) {
        R32(c, 0);
        return;
    }
    struct key_match km = {0};
    km.ch = (uint8_t)(message & 0xFF);
    km.unicode = km.ch;
    km.code = (message >> 8) & 0xFF;
    km.has_code = 1;
    km.modifiers = modifiers;
    km.event = raw_key(km.ch, km.code, modifiers, what == autoKey);
    int found = match_key(NULL, &km);
    carbon_event_release(km.event);
    R32(c, found ? ((uint32_t)(uint16_t)km.menu->id << 16) | (uint16_t)km.index : 0);
}

static int key_from_event(uint32_t event, struct key_match *km)
{
    if (carbon_event_class(event) != kEventClassKeyboard) return 0;
    uint32_t kind = carbon_event_kind(event);
    if (kind != kEventRawKeyDown && kind != kEventRawKeyRepeat) return 0;
    memset(km, 0, sizeof(*km));
    carbon_event_get_param(event, kEventParamKeyMacCharCodes, typeChar, 1, &km->ch);
    km->has_code = carbon_event_get_param(event, kEventParamKeyCode, typeUInt32, 4, &km->code);
    carbon_event_get_param(event, kEventParamKeyModifiers, typeUInt32, 4, &km->modifiers);
    km->unicode = km->ch;
    uint16_t units[4] = {0};
    if (carbon_event_get_param(event, kEventParamKeyUnicodes, typeUnicodeText, 2, units)) km->unicode = units[0];
    km->repeat = kind == kEventRawKeyRepeat;
    km->event = event;
    return 1;
}

int menu_item_takes_key(struct menu *m, int index, NSEvent *native)
{
    struct mitem *it = menu_item(m, (uint32_t)index);
    struct key_match km;
    uint32_t event = carbon_event_create(kEventClassKeyboard, kEventRawKeyDown, native);
    int takes = it && key_from_event(event, &km);
    if (takes) {
        add_tries(&km);
        takes = item_key_matches(it, &km);
    }
    carbon_event_release(event);
    return takes != 0;
}

BRIDGE(b_IsMenuKeyEvent)
{
    struct key_match km;
    struct menu *start = A(c, 0) ? menu_from_ref(A(c, 0)) : NULL;
    if ((A(c, 0) && !start) || !key_from_event(A(c, 1), &km)) {
        R32(c, 0);
        return;
    }
    km.options = A(c, 2);
    int found = match_key(start, &km);
    if (found) {
        if (A(c, 3)) gw32(A(c, 3), km.menu->ref);
        if (A(c, 4)) gw16(A(c, 4), (uint16_t)km.index);
    }
    R32(c, (uint32_t)found);
}

static int no_command_walk(struct visit_list *v, struct menu *m)
{
    if (!m || visited(v, m)) return 0;
    for (int k = 0; k < m->nitems; ++k) {
        struct mitem *it = &m->items[k];
        if ((it->modifiers & kMenuNoCommandModifier) && menu_matching_key_present(it)) return 1;
    }
    for (int k = 0; k < m->nitems; ++k) {
        if (no_command_walk(v, menu_submenu(&m->items[k]))) return 1;
    }
    return 0;
}

static int any_no_command_item(void)
{
    struct visit_list *v = calloc(1, sizeof(*v));
    struct menu *root = menu_root();
    int found = no_command_walk(v, root);
    for (int k = 0; !found && k < root->nhier; ++k) found = no_command_walk(v, root->hier[k]);
    if (!found) found = no_command_walk(v, menu_application());
    free(v);
    return found;
}

int32_t carbon_menu_dispatch_key(uint32_t event)
{
    struct key_match km;
    if (!key_from_event(event, &km)) return eventNotHandledErr;
    if (!(km.modifiers & cmdKey) && (!menu_all() || !any_no_command_item())) return eventNotHandledErr;
    if (!match_key(NULL, &km)) return eventNotHandledErr;
    int32_t status = send_process(km.menu, km.index, kMenuContextKeyMatching | kMenuContextMenuBar);
    hilite(NULL);
    return status == eventNotHandledErr ? eventNotHandledErr : noErr;
}

void carbon_menu_note_dispatch(uint32_t event)
{
    uint32_t cls = carbon_event_class(event), kind = carbon_event_kind(event);
    int input = (cls == kEventClassMouse && (kind == kEventMouseDown || kind == kEventMouseUp)) ||
                (cls == kEventClassKeyboard && kind != kEventRawKeyModifiersChanged && carbon_is_input_event(event));
    if (!input || !menu_all()) return;
    for (int k = 0; k < menu_top_count(); ++k) {
        struct menu *t = menu_top(k);
        if (t) t->needs_enabling = 1;
    }
}

void carbon_help_note_input(uint32_t event);

void carbon_menu_note_input(uint32_t event)
{
    carbon_help_note_input(event);
    if (!pending.armed) return;
    if (!pending.taken) {
        if (event == pending.down) pending.taken = 1;
        return;
    }
    pending.armed = 0;
    pending.down = pending.up = 0;
}

void carbon_menu_command_unhandled(uint32_t event)
{
    uint32_t host = 0;
    if (!carbon_event_get_param(event, HOST_CHOICE_PARAM, typeUInt32, 4, &host) || !host) return;
    uint8_t bytes[14];
    if (!carbon_event_get_param(event, kEventParamDirectObject, typeHICommand, 14, bytes)) return;
    uint32_t ref;
    uint16_t index;
    memcpy(&ref, bytes + 8, 4);
    memcpy(&index, bytes + 12, 2);
    struct menu *m = menu_from_ref(ref);
    if (!m || m == menu_application()) return;
    struct menu *top = top_leading_to(m);
    int slot = top ? top_slot(top) : -1;
    if (slot < 0) return;
    pending.armed = 1;
    pending.taken = 0;
    pending.menu = ref;
    pending.index = index;
    double h = 100.0 * slot + 50, v = menu_bar_edge() - menu_bar_height() / 2.0;
    uint32_t modifiers = input_modifiers(), app = carbon_application_target(), one = 1;
    pending.down = carbon_mouse_event(kEventMouseDown, h, v, kEventMouseButtonPrimary, modifiers, 1);
    carbon_event_set_param(pending.down, kEventParamPostTarget, typeEventTargetRef, 4, &app);
    carbon_event_set_param(pending.down, REPLAY_PARAM, typeUInt32, 4, &one);
    pending.up = carbon_mouse_event(kEventMouseUp, h, v, kEventMouseButtonPrimary, modifiers, 1);
    carbon_event_set_param(pending.up, kEventParamPostTarget, typeEventTargetRef, 4, &app);
    carbon_event_set_param(pending.up, REPLAY_PARAM, typeUInt32, 4, &one);
    carbon_event_post(pending.down);
    carbon_event_post(pending.up);
    carbon_event_release(pending.down);
    carbon_event_release(pending.up);
}

int carbon_menu_choice_pending(void) { return pending.armed; }

void menu_post_choice(struct menu *m, int index)
{
    int level = 0;
    struct menu *top = top_leading_to(m);
    if (top && top != m) level = 1;
    uint32_t context = kMenuContextMenuBarTracking | kMenuContextMenuBar |
                       (m == menu_application() || level == 0 ? kMenuContextPullDown : kMenuContextSubmenu);
    uint32_t event = command_event(kEventCommandProcess, m, index, context);
    uint32_t modifiers = input_modifiers(), target = m->obj->target, one = 1;
    carbon_event_set_param(event, kEventParamKeyModifiers, typeUInt32, 4, &modifiers);
    carbon_event_set_param(event, kEventParamPostTarget, typeEventTargetRef, 4, &target);
    carbon_event_set_param(event, HOST_CHOICE_PARAM, typeUInt32, 4, &one);
    carbon_event_post(event);
    carbon_event_release(event);
}

static void invalidate_all_top(void)
{
    for (int k = 0; k < menu_top_count(); ++k) {
        struct menu *t = menu_top(k);
        if (t) t->needs_enabling = 1;
    }
}

void carbon_menu_idle(void)
{
    if (session) return;
    if (!menu_all()) {
        if (carbon_windows()) menu_host_idle();
        return;
    }
    uint32_t focus = carbon_focus_window(), active = carbon_active_window();
    if (!idle_ready || focus != last_focus || active != last_active) {
        if (idle_ready) invalidate_all_top();
        idle_ready = 1;
        last_focus = focus;
        last_active = active;
    }
    struct menu *todo[64];
    int n = 0;
    for (struct menu *m = menu_all(); m && n < 64; m = m->next) {
        if (m->needs_enabling) {
            menu_retain(m);
            todo[n++] = m;
        }
    }
    for (int k = 0; k < n; ++k) {
        struct menu *m = todo[k];
        if (menu_from_ref(m->ref) && m->needs_enabling)
            enable_menu(m, kMenuContextMenuEnabling | (menu_is_top(m) ? kMenuContextMenuBar | kMenuContextPullDown : 0), 0);
        menu_release(m);
    }
    struct menu *root = menu_root();
    if (root->bar_invalid) {
        root->bar_invalid = 0;
        menu_host_refresh_bar();
    }
    menu_host_idle();
}

void carbon_menu_draw_bar(void)
{
    struct menu *root = menu_root();
    root->bar_invalid = !pthread_main_np();
    if (root->bar_invalid) carbon_wake_main();
    else menu_host_refresh_bar();
}

BRIDGE(b_DrawMenuBar) { carbon_menu_draw_bar(); }

BRIDGE(b_InvalMenuBar) { menu_invalidate_bar(); }

BRIDGE(b_InvalidateMenuEnabling)
{
    if (!A(c, 0)) {
        invalidate_all_top();
        R32(c, noErr);
        return;
    }
    struct menu *m = menu_from_ref(A(c, 0));
    if (m) m->needs_enabling = 1;
    R32(c, m ? noErr : (uint32_t)menuInvalidErr);
}

BRIDGE(b_InvalidateMenuItems)
{
    struct menu *m = menu_from_ref(A(c, 0));
    uint16_t first = (uint16_t)A(c, 1);
    uint32_t n = A(c, 2);
    if (!m) {
        R32(c, (uint32_t)menuInvalidErr);
        return;
    }
    if (!first || n > (uint32_t)m->nitems || first + n - 1 > (uint32_t)m->nitems) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    for (uint32_t k = first; m->open && k < first + n; ++k) m->items[k - 1].invalid = 1;
    R32(c, noErr);
}

BRIDGE(b_IsMenuItemInvalid)
{
    struct menu *m = menu_from_ref(A(c, 0));
    struct mitem *it = m ? menu_item(m, A(c, 1)) : NULL;
    R32(c, it ? (uint32_t)(it->invalid != 0) : 0);
}

BRIDGE(b_UpdateInvalidMenuItems)
{
    struct menu *m = menu_from_ref(A(c, 0));
    if (!m) {
        R32(c, (uint32_t)menuInvalidErr);
        return;
    }
    if (m->open) {
        menu_def_draw_items(m);
        menu_host_refresh_menu(m);
    }
    for (int k = 0; k < m->nitems; ++k) m->items[k].invalid = 0;
    R32(c, noErr);
}

void menu_session_note_change(struct menu *m, struct mitem *it)
{
    if (m && it && m->open) it->invalid = 1;
}

void menu_track_dispose(struct menu *m)
{
    if (hilite_title == m) unhilite();
    menu_host_dispose(m);
}

BRIDGE(b_ShowMenuBar)
{
    (void)c;
    carbon_set_ui_mode(kUIModeNormal, 0);
}

BRIDGE(b_HideMenuBar)
{
    (void)c;
    carbon_set_ui_mode(kUIModeAllHidden, 0);
}

BRIDGE(b_IsMenuBarVisible) { R32(c, (uint32_t)menu_bar_visible()); }
BRIDGE(b_FlashMenuBar) { (void)c; }
BRIDGE(b_SetMenuFlashCount) { flash_count = (int16_t)A(c, 0); }

static NSString *plain(NSString *title)
{
    if ([title hasSuffix:@"…"]) title = [title substringToIndex:[title length] - 1];
    else if ([title hasSuffix:@"..."]) title = [title substringToIndex:[title length] - 3];
    return [title stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceCharacterSet]];
}

static NSString *item_title(struct menu *m, int index)
{
    CFStringRef text = menu_copy_item_text(m, menu_item(m, (uint32_t)index));
    return [(NSString *)text autorelease];
}

struct script_menu {
    struct menu *menus[2];
    int counts[2];
};

static void application_parts(struct script_menu *out)
{
    memset(out, 0, sizeof(*out));
    struct menu *first = menu_top(0);
    int n = 0;
    if (first && menu_guest_part(first)) out->menus[n++] = first;
    out->menus[n++] = menu_application();
    for (int k = 0; k < 2; ++k) out->counts[k] = out->menus[k] ? out->menus[k]->nitems : 0;
}

static int resolve_part(NSString *want, NSArray *titles)
{
    int found = -1, prefixed = -1, prefixes = 0;
    NSString *w = plain(want);
    for (NSUInteger k = 0; k < [titles count]; ++k) {
        NSString *t = plain([titles objectAtIndex:k]);
        if ([t caseInsensitiveCompare:w] == NSOrderedSame) {
            found = (int)k;
            break;
        }
        if ([w length] && [t rangeOfString:w options:NSCaseInsensitiveSearch | NSAnchoredSearch].location == 0) {
            prefixed = (int)k;
            prefixes++;
        }
    }
    if (found < 0 && prefixes == 1) found = prefixed;
    return found;
}

static void list_items(struct menu *m, NSString *prefix, int depth)
{
    if (!m || depth > 16) return;
    for (int k = 0; k < m->nitems; ++k) {
        struct mitem *it = &m->items[k];
        if (menu_item_separator(it) || (it->attributes & kMenuItemAttrHidden)) continue;
        NSString *path = [NSString stringWithFormat:@"%@/%@", prefix, item_title(m, k + 1)];
        struct menu *sub = menu_submenu(it);
        if (sub && sub != m) list_items(sub, path, depth + 1);
        else s32_debug("input script: menu item %s%s", [path UTF8String], menu_item_choosable_alternate(m, k) ? "" : " (disabled)");
    }
}

static void enable_for_listing(struct menu *m, int depth)
{
    if (!m || depth > 16) return;
    enable_menu(m, kMenuContextMenuEnabling | (menu_is_top(m) || m == menu_application() ? kMenuContextMenuBar | kMenuContextPullDown : 0), 0);
    for (int k = 0; menu_from_ref(m->ref) && k < m->nitems; ++k) {
        struct menu *sub = menu_submenu(&m->items[k]);
        if (sub && sub != m) enable_for_listing(sub, depth + 1);
    }
}

int carbon_menu_has_bar(void) { return menu_all() && (menu_top_count() > 0 || menu_host_installed()); }

void carbon_menu_script(const char *path)
{
    @autoreleasepool {
        struct script_menu app;
        application_parts(&app);
        NSString *app_name = [(NSString *)menu_application_name() copy];
        [app_name autorelease];
        NSMutableArray *titles = [NSMutableArray arrayWithObject:app_name];
        NSMutableArray *tops = [NSMutableArray array];
        for (int k = 0; k < menu_top_count(); ++k) {
            struct menu *t = menu_top(k);
            if (!t || (k == 0 && menu_guest_part(t))) continue;
            [titles addObject:[(NSString *)t->title copy]];
            [tops addObject:@(k)];
        }
        if (!strcmp(path, "?")) {
            for (int p = 0; p < 2; ++p) enable_for_listing(app.menus[p], 0);
            for (NSNumber *k in tops) enable_for_listing(menu_top([k intValue]), 0);
            for (int p = 0; p < 2; ++p) list_items(app.menus[p], app_name, 0);
            for (NSNumber *k in tops) {
                struct menu *t = menu_top([k intValue]);
                list_items(t, (NSString *)t->title, 0);
            }
            return;
        }
        NSArray *parts = [@(path) componentsSeparatedByString:@"/"];
        if (![parts count]) return;
        int first = [[parts objectAtIndex:0] caseInsensitiveCompare:@"Application"] == NSOrderedSame
                        ? 0
                        : resolve_part([parts objectAtIndex:0], titles);
        if (first < 0) {
            s32_warn("input script: no menu item %s", path);
            return;
        }
        struct menu *chain[16];
        int items[16], depth = 0;
        struct menu *m = NULL;
        if (first == 0) {
            if ([parts count] < 2) {
                s32_warn("input script: no menu item %s", path);
                return;
            }
            NSMutableArray *names = [NSMutableArray array];
            NSMutableArray *owners = [NSMutableArray array];
            for (int p = 0; p < 2; ++p) {
                for (int k = 0; app.menus[p] && k < app.menus[p]->nitems; ++k) {
                    if (menu_item_separator(&app.menus[p]->items[k])) continue;
                    [names addObject:item_title(app.menus[p], k + 1)];
                    [owners addObject:@[ @(p), @(k + 1) ]];
                }
            }
            int at = resolve_part([parts objectAtIndex:1], names);
            if (at < 0) {
                s32_warn("input script: no menu item %s", path);
                return;
            }
            NSArray *owner = [owners objectAtIndex:(NSUInteger)at];
            m = app.menus[[[owner objectAtIndex:0] intValue]];
            chain[0] = m;
            items[0] = [[owner objectAtIndex:1] intValue];
            depth = 1;
        } else {
            m = menu_top([[tops objectAtIndex:(NSUInteger)(first - 1)] intValue]);
            chain[0] = m;
            items[0] = 0;
        }
        for (NSUInteger p = first == 0 ? 2 : 1; p < [parts count] && m; ++p) {
            if (depth > 0) {
                struct menu *sub = menu_submenu(menu_item(chain[depth - 1], (uint32_t)items[depth - 1]));
                if (!sub || depth >= 15) {
                    m = NULL;
                    break;
                }
                chain[depth] = sub;
                m = sub;
            }
            NSMutableArray *names = [NSMutableArray array];
            for (int k = 0; k < m->nitems; ++k) [names addObject:menu_item_separator(&m->items[k]) ? @"" : item_title(m, k + 1)];
            int at = resolve_part([parts objectAtIndex:p], names);
            if (at < 0) {
                m = NULL;
                break;
            }
            items[depth++] = at + 1;
        }
        struct mitem *last = m && depth ? menu_item(chain[depth - 1], (uint32_t)items[depth - 1]) : NULL;
        if (!last || menu_submenu(last)) {
            s32_warn("input script: no menu item %s", path);
            return;
        }
        struct session *s = menu_session_begin(SESSION_BAR, menu_root(), 0);
        if (s) {
            for (int k = 0; k < depth && !s->cancelled; ++k) {
                if (!menu_session_open(s, chain[k], 0, 0, k)) break;
                menu_session_target(s, chain[k], items[k], k);
            }
            int cancelled = s->cancelled;
            uint32_t reason = cancelled ? s->reason : kHIMenuDismissedBySelection;
            int choosable = !cancelled && menu_item_choosable_alternate(chain[depth - 1], items[depth - 1] - 1);
            if (!choosable && !cancelled) reason = kHIMenuDismissedByMouseUp;
            session_end(s, reason);
            session = NULL;
            session_free(s);
            if (!choosable) {
                s32_warn("input script: menu item %s is disabled", path);
                return;
            }
        }
        s32_debug("input script: menu %s posts command %08x", path, last->command);
        menu_post_choice(chain[depth - 1], items[depth - 1]);
    }
}

int carbon_menu_script_command(uint32_t command)
{
    if (!menu_all()) return 0;
    struct menu *found = NULL;
    int index = menu_find_command(NULL, command, &found);
    if (!index) return 0;
    menu_post_choice(found, index);
    return 1;
}

void menu_prepare_for_display(struct menu *m)
{
    uint32_t ref = m->ref;
    menu_send_populate(m, 0, 0, 0);
    if (!menu_from_ref(ref)) return;
    uint32_t event = menu_event(kEventMenuOpening, m, 0);
    uint8_t first = 1;
    carbon_event_set_param(event, kEventParamMenuFirstOpen, typeBoolean, 1, &first);
    send_all(event, m, NULL);
    if (menu_from_ref(ref)) enable_menu(m, 0, 0);
}

static int item_with_command(struct menu *m, int from, uint32_t command)
{
    while (from <= m->nitems && m->items[from - 1].command != command) ++from;
    return from <= m->nitems ? from : 0;
}

static int window_list_end(struct menu *m, uint32_t command, int after)
{
    int at = item_with_command(m, after + 1, command);
    if (at) return at;
    struct mitem *it = menu_insert_text(m, after, CFSTR("-"));
    it->attributes = kMenuItemAttrSeparator | kMenuItemAttrHidden;
    it->command = command;
    return after + 1;
}

/* The windows between the two placeholders of CarbonEvents.h. A window keeps its item, with the command key and all else
   the program set on it, and the program's items outside the placeholders stay. */
static void window_menu_items(struct menu *m)
{
    int start = item_with_command(m, 1, kHICommandWindowListSeparator);
    if (!start) start = window_list_end(m, kHICommandWindowListSeparator, m->nitems);
    int end = window_list_end(m, kHICommandWindowListTerminator, start), next = start + 1, count = 0;
    for (struct cwindow *w = carbon_windows(); w; w = w->next) ++count;
    struct cwindow **made = calloc((size_t)count + 1, sizeof(*made));
    for (struct cwindow *w = carbon_windows(); w; w = w->next) made[--count] = w;
    for (int k = 0; made[k]; ++k) {
        struct cwindow *w = made[k];
        if (w->disposed || !w->visible || !(w->attributes & kWindowInWindowMenuAttribute)) continue;
        CFStringRef title = w->alternate_title ? w->alternate_title : w->title ? w->title : CFSTR("");
        int at = next;
        while (at < end && m->items[at - 1].refcon != w->ref) ++at;
        if (at < end) {
            menu_raise_item(m, at, next);
            menu_set_item_text(m, menu_item(m, (uint32_t)next), title);
        } else {
            struct mitem *it = menu_insert_text(m, next - 1, title);
            it->command = kHICommandSelectWindow;
            it->refcon = w->ref;
            ++end;
        }
        menu_item(m, (uint32_t)next)->mark = w->ref == carbon_active_window() ? 0x12 : 0;
        ++next;
    }
    free(made);
    while (end > next) menu_delete_item(m, --end);
    struct mitem *separator = menu_item(m, (uint32_t)start);
    uint32_t hidden = next == start + 1 ? kMenuItemAttrHidden : 0;
    if ((separator->attributes & kMenuItemAttrHidden) == hidden) return;
    separator->attributes ^= kMenuItemAttrHidden;
    menu_item_changed(m, separator);
}

int32_t menu_track_builtin(struct menu *m, uint32_t event)
{
    if (m->window_menu && carbon_event_class(event) == kEventClassMenu && carbon_event_kind(event) == kEventMenuPopulate)
        window_menu_items(m);
    return eventNotHandledErr;
}

uint32_t carbon_menu_item_window(uint32_t menu, uint16_t index)
{
    struct menu *m = menu_from_ref(menu);
    struct mitem *it = m && m->window_menu ? menu_item(m, index) : NULL;
    return it && carbon_window(it->refcon) ? it->refcon : 0;
}

void carbon_about_box(void)
{
    uint32_t fn = bridge_lookup("_HIAboutBox"), arg = 0;
    if (fn) cpu_call(fn, &arg, 1);
}

BRIDGE(b_CreateStandardWindowMenu)
{
    if (!A(c, 1)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    struct menu *m = menu_new(0, 0);
    menu_set_title(m, CFSTR("Window"));
    m->window_menu = 1;
    int rotate = (A(c, 0) & kWindowMenuIncludeRotate) != 0;
    const struct {
        CFStringRef text;
        uint32_t attributes, command;
        char key;
        uint8_t modifiers;
    } items[] = {{CFSTR("Minimize"), kMenuItemAttrDynamic, kHICommandMinimizeWindow, 'M', 0},
                 {CFSTR("Minimize All"), kMenuItemAttrDynamic, kHICommandMinimizeAll, 'M', kMenuOptionModifier},
                 {CFSTR("Zoom"), 0, kHICommandZoomWindow, 0, 0},
                 {CFSTR("Cycle Through Windows"), rotate ? 0 : kMenuItemAttrHidden, kHICommandRotateWindowsForward, rotate ? '`' : 0, 0},
                 {CFSTR("Cycle Backward"), kMenuItemAttrHidden | (rotate ? kMenuItemAttrIncludeInCmdKeyMatching : 0), kHICommandRotateWindowsBackward,
                  rotate ? '`' : 0, rotate ? kMenuShiftModifier : 0},
                 {CFSTR("-"), kMenuItemAttrSeparator, 0, 0, 0},
                 {CFSTR("Bring All to Front"), kMenuItemAttrDynamic, kHICommandBringAllToFront, 0, 0},
                 {CFSTR("Arrange in Front"), kMenuItemAttrDynamic, kHICommandArrangeInFront, 0, kMenuOptionModifier}};
    for (size_t k = 0; k < sizeof(items) / sizeof(items[0]); ++k) {
        struct mitem *it = menu_item(m, (uint32_t)menu_append(m, items[k].text, items[k].attributes, items[k].command));
        if (items[k].key) menu_set_key(it, (uint16_t)items[k].key);
        it->modifiers = items[k].modifiers;
    }
    window_menu_items(m);
    gw32(A(c, 1), m->ref);
    R32(c, noErr);
}

static const struct bridge_def defs[] = {
    BFN("_MenuSelect", b_MenuSelect),
    BFN("_PopUpMenuSelect", b_PopUpMenuSelect),
    BFN("_MenuChoice", b_MenuChoice),
    BFN("_LMGetTheMenu", b_LMGetTheMenu),
    BFN("_HiliteMenu", b_HiliteMenu),
    BFN("_CancelMenuTracking", b_CancelMenuTracking),
    BFN("_GetMenuTrackingData", b_GetMenuTrackingData),
    BFN("_GetMenuType", b_GetMenuType),
    BFN("_HIMenuSetSelection", b_HIMenuSetSelection),
    BFN("_MenuKey", b_MenuKey),
    BFN("_MenuEvent", b_MenuEvent),
    BFN("_IsMenuKeyEvent", b_IsMenuKeyEvent),
    BFN("_DrawMenuBar", b_DrawMenuBar),
    BFN("_InvalMenuBar", b_InvalMenuBar),
    BFN("_InvalidateMenuEnabling", b_InvalidateMenuEnabling),
    BFN("_InvalidateMenuItems", b_InvalidateMenuItems),
    BFN("_IsMenuItemInvalid", b_IsMenuItemInvalid),
    BFN("_UpdateInvalidMenuItems", b_UpdateInvalidMenuItems),
    BFN("_ShowMenuBar", b_ShowMenuBar),
    BFN("_HideMenuBar", b_HideMenuBar),
    BFN("_IsMenuBarVisible", b_IsMenuBarVisible),
    BFN("_FlashMenuBar", b_FlashMenuBar),
    BFN("_SetMenuFlashCount", b_SetMenuFlashCount),
    BFN("_CreateStandardWindowMenu", b_CreateStandardWindowMenu),
};

void menu_track_register(void) { bridge_register(defs, sizeof(defs) / sizeof(defs[0])); }
