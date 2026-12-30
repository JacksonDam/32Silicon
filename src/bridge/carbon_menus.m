#import "carbon_menus.h"
#include "cf.h"
#include "fonts.h"

#include "../loader/loader.h"
#include "../log.h"

int32_t hiobject_default_handler(struct hiobject *o, uint32_t event);
void s32_res_error_set(int16_t err);
CFBundleRef cf_main_bundle(void);

#define CURRENT_SCRIPT ((uint32_t)-2)

enum { APPLICATION_MENU_ID = -20213, ROOT_MENU_ID = -20484 };

static struct menu *menus_head, *menus_tail;
static struct menu *root;
static struct menu *app_menu;
static uint32_t reference_seq;
static struct hiclass *menu_class;

static void ensure_menus(void);
static int32_t menu_target_builtin(uint32_t target, uint32_t event, void *data);

static uint32_t guest_call(const char *name, const uint32_t *args, int n)
{
    uint32_t fn = bridge_lookup(name);
    return fn ? (uint32_t)cpu_call(fn, args, (unsigned)n) : 0;
}

static int16_t rd16(const uint8_t *p)
{
    int16_t v;
    memcpy(&v, p, 2);
    return v;
}

static uint32_t rd32(const uint8_t *p)
{
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

static uint32_t text_encoding(uint32_t encoding)
{
    return encoding >= CURRENT_SCRIPT ? kTextEncodingMacRoman : encoding;
}

static CFStringRef from_pascal(const uint8_t *p, uint32_t encoding)
{
    if (!p) return CFStringCreateCopy(NULL, CFSTR(""));
    encoding = text_encoding(encoding);
    CFStringRef s = CFStringCreateWithBytes(NULL, p + 1, p[0], (CFStringEncoding)encoding, false);
    if (!s) s = CFStringCreateWithBytes(NULL, p + 1, p[0], kCFStringEncodingMacRoman, false);
    return s ? s : CFStringCreateCopy(NULL, CFSTR(""));
}

static CFStringRef from_bytes(const uint8_t *p, size_t n, uint32_t encoding)
{
    encoding = text_encoding(encoding);
    CFStringRef s = CFStringCreateWithBytes(NULL, p, (CFIndex)n, (CFStringEncoding)encoding, false);
    if (!s) s = CFStringCreateWithBytes(NULL, p, (CFIndex)n, kCFStringEncodingMacRoman, false);
    return s ? s : CFStringCreateCopy(NULL, CFSTR(""));
}

static uint32_t best_encoding(CFStringRef s)
{
    static const uint8_t order[] = {kTextEncodingMacRoman, kTextEncodingMacCentralEurRoman, kTextEncodingMacCyrillic,
                                    kTextEncodingMacGreek, kTextEncodingMacTurkish, kTextEncodingMacHebrew,
                                    kTextEncodingMacArabic, kTextEncodingMacThai, kTextEncodingMacJapanese,
                                    kTextEncodingMacChineseTrad, kTextEncodingMacKorean, kTextEncodingMacChineseSimp};
    CFRange range = CFRangeMake(0, CFStringGetLength(s));
    uint32_t best = kTextEncodingMacRoman;
    CFIndex most = 0;
    for (size_t k = 0; k < sizeof(order); ++k) {
        CFIndex n = CFStringGetBytes(s, range, order[k], 0, false, NULL, 0, NULL);
        if (n == range.length) return order[k];
        if (n > most) {
            most = n;
            best = order[k];
        }
    }
    return best;
}

static void to_pascal(CFStringRef s, uint32_t encoding, uint8_t *out)
{
    out[0] = 0;
    if (!s) return;
    CFIndex used = 0;
    CFRange range = CFRangeMake(0, CFStringGetLength(s));
    int any = encoding >= CURRENT_SCRIPT;
    if (any) encoding = best_encoding(s);
    else if (CFStringGetBytes(s, range, (CFStringEncoding)encoding, 0, false, NULL, 0, NULL) < range.length) return;
    CFStringGetBytes(s, range, (CFStringEncoding)encoding, '?', false, out + 1, 255, &used);
    out[0] = (uint8_t)used;
}

static void replace_cf(CFTypeRef *slot, CFTypeRef value)
{
    if (value) CFRetain(value);
    if (*slot) CFRelease(*slot);
    *slot = value;
}

struct menu *menu_from_ref(uint32_t ref)
{
    struct hiobject *o = hiobject_live(ref);
    if (!o || o->kind != HI_MENU || !o->family) return NULL;
    struct menu *m = o->family;
    return m->ref == ref ? m : NULL;
}

struct mitem *menu_item(struct menu *m, uint32_t index)
{
    index &= 0xFFFF;
    if (!m || !index || (int)index > m->nitems) return NULL;
    return &m->items[index - 1];
}

struct menu *menu_all(void) { return menus_head; }

void menu_retain(struct menu *m)
{
    if (m) hiobject_retain(m->obj);
}

void menu_release(struct menu *m)
{
    if (m) hiobject_release(m->obj);
}

static void props_free(struct property **list, int *n)
{
    for (int k = 0; k < *n; ++k) free((*list)[k].bytes);
    free(*list);
    *list = NULL;
    *n = 0;
}

static void props_copy(struct property **dst, int *nd, const struct property *src, int ns)
{
    *dst = ns ? calloc((size_t)ns, sizeof(**dst)) : NULL;
    *nd = ns;
    for (int k = 0; k < ns; ++k) {
        (*dst)[k] = src[k];
        (*dst)[k].bytes = malloc(src[k].size ? src[k].size : 1);
        memcpy((*dst)[k].bytes, src[k].bytes, src[k].size);
    }
}

static struct property *prop_find(struct property *list, int n, uint32_t creator, uint32_t tag)
{
    for (int k = 0; k < n; ++k) {
        if (list[k].creator == creator && list[k].tag == tag) return &list[k];
    }
    return NULL;
}

static void prop_set(struct property **list, int *n, uint32_t creator, uint32_t tag, uint32_t size, const void *bytes)
{
    struct property *p = prop_find(*list, *n, creator, tag);
    if (!p) {
        *list = realloc(*list, (size_t)(*n + 1) * sizeof(**list));
        p = &(*list)[(*n)++];
        memset(p, 0, sizeof(*p));
        p->creator = creator;
        p->tag = tag;
    } else {
        free(p->bytes);
    }
    p->attributes = kMenuPropertyPersistent;
    p->size = size;
    p->bytes = malloc(size ? size : 1);
    if (size && bytes) memcpy(p->bytes, bytes, size);
}

static int prop_remove(struct property **list, int *n, uint32_t creator, uint32_t tag)
{
    struct property *p = prop_find(*list, *n, creator, tag);
    if (!p) return 0;
    free(p->bytes);
    *p = (*list)[--(*n)];
    return 1;
}

static void icon_retain(uint8_t type, uint32_t h)
{
    if (!h) return;
    if (type == kMenuIconRefType) {
        guest_call("_AcquireIconRef", &h, 1);
    } else if (type == kMenuCGImageRefType || type == kMenuIconResourceType) {
        CFTypeRef o = s32_cf_from_guest(h);
        if (o) CFRetain(o);
    }
}

static void icon_release(uint8_t type, uint32_t h)
{
    if (!h) return;
    if (type == kMenuIconRefType) {
        guest_call("_ReleaseIconRef", &h, 1);
    } else if (type == kMenuCGImageRefType || type == kMenuIconResourceType) {
        CFTypeRef o = s32_cf_from_guest(h);
        if (o) CFRelease(o);
    }
}

static void title_icon_clear(struct menu *m)
{
    uint32_t icon = m->title_icon, type = m->title_icon_type;
    m->title_icon = 0;
    m->title_icon_type = kMenuNoIcon;
    if (!icon) return;
    if (type == kMenuIconSuiteType) {
        uint32_t args[2] = {icon, 1};
        guest_call("_DisposeIconSuite", args, 2);
    } else {
        icon_release((uint8_t)type, icon);
    }
}

void menu_help_dispose(struct help_content *h)
{
    for (int k = 0; k < 2; ++k) {
        if (h->strings[k]) CFRelease(h->strings[k]);
        h->strings[k] = NULL;
    }
    h->set = 0;
}

static void help_copy(struct help_content *dst, const struct help_content *src)
{
    *dst = *src;
    for (int k = 0; k < 2; ++k) {
        if (dst->strings[k]) CFRetain(dst->strings[k]);
    }
}

static void item_init(struct mitem *it)
{
    memset(it, 0, sizeof(*it));
    it->text = CFStringCreateCopy(NULL, CFSTR(""));
    it->encoding = CURRENT_SCRIPT;
}

static void item_clear(struct mitem *it)
{
    struct menu *sub = it->sub;
    it->sub = NULL;
    if (it->text) CFRelease(it->text);
    if (it->attributed) CFRelease(it->attributed);
    if (it->font) CFRelease(it->font);
    icon_release(it->icon_type, it->icon_handle);
    props_free(&it->props, &it->nprops);
    menu_help_dispose(&it->help);
    if (it->view_class) CFRelease(it->view_class);
    if (it->view_init) carbon_event_release(it->view_init);
    menu_item_views_dispose(it);
    memset(it, 0, sizeof(*it));
    menu_release(sub);
}

static void item_copy(struct mitem *dst, const struct mitem *src)
{
    *dst = *src;
    if (dst->text) CFRetain(dst->text);
    if (dst->attributed) CFRetain(dst->attributed);
    if (dst->font) CFRetain(dst->font);
    icon_retain(dst->icon_type, dst->icon_handle);
    props_copy(&dst->props, &dst->nprops, src->props, src->nprops);
    help_copy(&dst->help, &src->help);
    if (dst->view_class) CFRetain(dst->view_class);
    if (dst->view_init) dst->view_init = 0;
    memset(dst->views, 0, sizeof(dst->views));
    dst->invalid = 0;
    if (dst->sub) {
        menu_retain(dst->sub);
        dst->sub_seq = ++reference_seq;
    }
}

static void note_text(struct mitem *it)
{
    it->dash = !(it->attributes & kMenuItemAttrIgnoreMeta) && it->text && CFStringGetLength(it->text) > 0 &&
               CFStringGetCharacterAtIndex(it->text, 0) == '-';
}

static void take_text(struct mitem *it, CFStringRef text)
{
    if (it->text) CFRelease(it->text);
    it->text = text;
    note_text(it);
}

int menu_item_separator(struct mitem *it) { return it->dash || (it->attributes & kMenuItemAttrSeparator); }

uint32_t menu_item_attributes(struct mitem *it)
{
    return it->attributes | (menu_item_separator(it) ? kMenuItemAttrSeparator | kMenuItemAttrDisabled : 0);
}

static int has_submenu(struct mitem *it) { return it->sub || it->has_sub_id || it->special == hMenuCmd; }

static int16_t item_sub_id(struct mitem *it)
{
    if (it->special == hMenuCmd) return it->mark;
    return it->has_sub_id ? it->sub_id : it->sub ? it->sub->id : 0;
}

static void remove_submenu(struct mitem *it)
{
    struct menu *sub = it->sub;
    if (it->special == hMenuCmd) {
        it->special = 0;
        it->mark = 0;
    }
    it->sub = NULL;
    it->has_sub_id = 0;
    it->sub_id = 0;
    menu_release(sub);
}

void menu_set_sub_id(struct mitem *it, int16_t id)
{
    remove_submenu(it);
    it->has_sub_id = id != 0;
    it->sub_id = id;
}

void menu_set_submenu(struct menu *m, struct mitem *it, struct menu *sub)
{
    menu_retain(sub);
    remove_submenu(it);
    it->sub = sub;
    it->sub_seq = sub ? ++reference_seq : 0;
    menu_item_changed(m, it);
}

struct menu *menu_submenu(struct mitem *it)
{
    if (it->sub) return it->sub;
    return has_submenu(it) ? menu_handle(item_sub_id(it)) : NULL;
}

static const struct {
    uint16_t key;
    uint8_t glyph;
    uint8_t vkey;
    uint8_t keep;
} keys[] = {
    {0xF729, kMenuNorthwestArrowGlyph, 115, 0},  {0xF72B, kMenuSoutheastArrowGlyph, 119, 0},
    {kEndCharCode, kMenuSoutheastArrowGlyph, 119, 0}, {kEnterCharCode, kMenuEnterGlyph, 76, 0},
    {0xF746, kMenuHelpGlyph, 0, kHelpCharCode},  {kHelpCharCode, kMenuHelpGlyph, 0, kHelpCharCode},
    {kBackspaceCharCode, kMenuDeleteLeftGlyph, 51, 0}, {kTabCharCode, kMenuTabRightGlyph, 48, 0},
    {0x19, kMenuTabLeftGlyph, 48, 0},            {kReturnCharCode, kMenuReturnGlyph, 36, 0},
    {kLineFeedCharCode, kMenuReturnGlyph, 36, 0}, {0xF72C, kMenuPageUpGlyph, 116, 0},
    {kPageUpCharCode, kMenuPageUpGlyph, 116, 0}, {0xF72D, kMenuPageDownGlyph, 121, 0},
    {kPageDownCharCode, kMenuPageDownGlyph, 121, 0}, {kEscapeCharCode, kMenuEscapeGlyph, 53, 0},
    {0xF73A, kMenuClearGlyph, 53, 0},            {0xF702, kMenuLeftArrowGlyph, 123, 0},
    {kLeftArrowCharCode, kMenuLeftArrowGlyph, 123, 0}, {0x2190, kMenuLeftArrowGlyph, 123, 0},
    {0xF703, kMenuRightArrowGlyph, 124, 0},      {kRightArrowCharCode, kMenuRightArrowGlyph, 124, 0},
    {0x2192, kMenuRightArrowGlyph, 124, 0},      {0xF700, kMenuUpArrowGlyph, 126, 0},
    {kUpArrowCharCode, kMenuUpArrowGlyph, 126, 0}, {0x2191, kMenuUpArrowGlyph, 126, 0},
    {0xF701, kMenuDownArrowGlyph, 125, 0},       {kDownArrowCharCode, kMenuDownArrowGlyph, 125, 0},
    {0x2193, kMenuDownArrowGlyph, 125, 0},       {kSpaceCharCode, kMenuSpaceGlyph, 49, 0},
    {0xF728, kMenuDeleteRightGlyph, 0, kDeleteCharCode}, {kDeleteCharCode, kMenuDeleteRightGlyph, 0, kDeleteCharCode},
    {0xF704, kMenuF1Glyph, 122, 0},  {0xF705, kMenuF2Glyph, 120, 0},  {0xF706, kMenuF3Glyph, 99, 0},
    {0xF707, kMenuF4Glyph, 118, 0},  {0xF708, kMenuF5Glyph, 96, 0},   {0xF709, kMenuF6Glyph, 97, 0},
    {0xF70A, kMenuF7Glyph, 98, 0},   {0xF70B, kMenuF8Glyph, 100, 0},  {0xF70C, kMenuF9Glyph, 101, 0},
    {0xF70D, kMenuF10Glyph, 109, 0}, {0xF70E, kMenuF11Glyph, 103, 0}, {0xF70F, kMenuF12Glyph, 111, 0},
    {0xF710, kMenuF13Glyph, 105, 0}, {0xF711, kMenuF14Glyph, 107, 0}, {0xF712, kMenuF15Glyph, 113, 0},
    {0xF713, kMenuF16Glyph, 106, 0}, {0xF714, kMenuF17Glyph, 64, 0},  {0xF715, kMenuF18Glyph, 79, 0},
    {0xF716, kMenuF19Glyph, 80, 0},  {0xF717, 0x93, 90, 0},
};

static uint16_t key_for_glyph(int16_t glyph, int typed)
{
    uint16_t found = 0;
    for (size_t k = 0; k < sizeof(keys) / sizeof(keys[0]); ++k) {
        if (keys[k].glyph != glyph) continue;
        if (!typed || keys[k].key < 0x100) return keys[k].key;
        if (!found) found = keys[k].key;
    }
    return found;
}

static int reserved_key(uint16_t key) { return key >= 0x1A && key <= 0x21; }

void menu_set_key(struct mitem *it, uint16_t key)
{
    if (it->special != hMenuCmd) it->special = 0;
    if (it->key_vkey) {
        it->key_vkey = 0;
        it->vkey = 0;
        it->attributes &= ~(uint32_t)kMenuItemAttrUseVirtualKey;
    }
    for (size_t k = 0; k < sizeof(keys) / sizeof(keys[0]); ++k) {
        if (keys[k].key != key) continue;
        it->glyph = keys[k].glyph;
        it->key = keys[k].keep;
        if (keys[k].vkey && !(it->attributes & kMenuItemAttrUseVirtualKey)) {
            it->key_vkey = 1;
            it->vkey = keys[k].vkey;
            it->attributes |= kMenuItemAttrUseVirtualKey;
        }
        return;
    }
    it->key = key & 0xFF;
}

uint16_t menu_shown_key(struct mitem *it)
{
    if (it->attributes & kMenuItemAttrUseVirtualKey) return it->key_vkey ? key_for_glyph(it->glyph, 0) : 0;
    return it->key ? it->key : it->glyph ? key_for_glyph(it->glyph, 0) : 0;
}

uint32_t menu_matching_key(struct mitem *it, int *is_virtual)
{
    *is_virtual = 0;
    if (it->attributes & kMenuItemAttrUseVirtualKey) {
        *is_virtual = 1;
        return it->vkey;
    }
    if (it->key) return it->key;
    if (it->glyph) return key_for_glyph(it->glyph, 1);
    return 0;
}

static void set_item_cmd(struct menu *m, struct mitem *it, uint8_t c)
{
    if (c == hMenuCmd) {
        struct menu *sub = it->sub;
        it->sub = NULL;
        it->has_sub_id = 0;
        it->sub_id = 0;
        menu_release(sub);
    }
    it->special = reserved_key(c) ? c : 0;
    it->key = reserved_key(c) ? 0 : c;
    if (c == 0x1C) it->encoding = (uint32_t)(uint16_t)it->icon;
    menu_item_changed(m, it);
}

static int16_t item_icon(struct mitem *it) { return it->special == 0x1C ? (int16_t)it->encoding : it->icon; }

static void set_item_icon(struct menu *m, struct mitem *it, int16_t icon)
{
    if (it->special == 0x1C) {
        it->encoding = (uint32_t)(uint16_t)icon;
        return;
    }
    it->icon = icon;
    menu_item_changed(m, it);
}

static void link_menu(struct menu *m)
{
    if (menus_tail) menus_tail->next = m;
    else menus_head = m;
    menus_tail = m;
}

static void unlink_menu(struct menu *m)
{
    struct menu *prev = NULL;
    for (struct menu *k = menus_head; k; prev = k, k = k->next) {
        if (k != m) continue;
        if (prev) prev->next = k->next;
        else menus_head = k->next;
        if (menus_tail == k) menus_tail = prev;
        return;
    }
}

uint32_t menu_event(uint32_t kind, struct menu *m, uint32_t context)
{
    uint32_t event = carbon_event_create(kEventClassMenu, kind, nil);
    if (m) carbon_event_set_param(event, kEventParamDirectObject, typeMenuRef, 4, &m->ref);
    carbon_event_set_param(event, kEventParamMenuContext, typeUInt32, 4, &context);
    return event;
}

int32_t menu_send(uint32_t event, struct menu *m, uint32_t options)
{
    if (!m || !m->obj || m->obj->destroyed || !m->obj->target) return eventNotHandledErr;
    return carbon_send(event, m->obj->target, options);
}

int32_t menu_send_populate(struct menu *m, uint32_t context, uint32_t command, int has_command)
{
    uint32_t event = menu_event(kEventMenuPopulate, m, context);
    if (has_command) carbon_event_set_param(event, kEventParamMenuCommand, typeMenuCommand, 4, &command);
    int32_t status = menu_send(event, m, kEventTargetSendToAllHandlers);
    carbon_event_release(event);
    return status;
}

static void menu_teardown(struct hiobject *o)
{
    struct menu *m = o->family;
    if (!m) return;
    if (m->cocoa) menu_cocoa_disposed(m);
    menu_def_dispose(m);
    uint32_t event = menu_event(kEventMenuDispose, m, 0);
    menu_send(event, m, kEventTargetSendToAllHandlers);
    carbon_event_release(event);
    menu_track_dispose(m);
    menu_views_dispose(m);
    for (int k = 0; k < m->nitems; ++k) item_clear(&m->items[k]);
    free(m->items);
    m->items = NULL;
    m->nitems = 0;
    title_icon_clear(m);
    props_free(&m->props, &m->nprops);
    menu_help_dispose(&m->title_help);
    for (int k = 0; k < m->nhier; ++k) menu_release(m->hier[k]);
    free(m->hier);
    if (m->title) CFRelease(m->title);
    if (m->font) CFRelease(m->font);
    if (m->def_class) CFRelease(m->def_class);
    if (m->def_init) carbon_event_release(m->def_init);
    unlink_menu(m);
    o->family = NULL;
    free(m);
}

uint32_t carbon_user_focus_target(void);

static uint32_t menu_parent_target(void) { return carbon_user_focus_target(); }

struct menu *menu_new(int16_t id, uint32_t attributes)
{
    if (!menu_class) menu_class = hiclass_find(CFSTR("com.apple.HIMenu"));
    struct menu *m = calloc(1, sizeof(*m));
    m->id = id;
    m->attributes = attributes;
    m->enabled = 1;
    m->size_invalid = 1;
    m->title = CFStringCreateCopy(NULL, CFSTR(""));
    struct hiobject *o = hiobject_new(menu_class, HI_MENU, m, menu_parent_target());
    m->obj = o;
    m->ref = o->ref;
    o->teardown = menu_teardown;
    carbon_target_set_builtin(o->target, menu_target_builtin, m);
    link_menu(m);
    return m;
}

static void structure_changed(struct menu *m)
{
    m->commands_known = 0;
    if (m == root) menu_invalidate_bar();
    else menu_mirror_note_change(m);
}

static struct mitem *insert_item(struct menu *m, int after)
{
    if (after < 0) after = 0;
    if (after > m->nitems) after = m->nitems;
    if (m->nitems == m->capacity) {
        m->capacity = m->capacity ? m->capacity * 2 : 8;
        m->items = realloc(m->items, (size_t)m->capacity * sizeof(*m->items));
    }
    memmove(m->items + after + 1, m->items + after, (size_t)(m->nitems - after) * sizeof(*m->items));
    m->nitems++;
    struct mitem *it = &m->items[after];
    item_init(it);
    m->size_invalid = 1;
    menu_session_note_change(m, NULL);
    structure_changed(m);
    return it;
}

static void remove_item(struct menu *m, int index0)
{
    if (index0 < 0 || index0 >= m->nitems) return;
    struct mitem gone = m->items[index0];
    memmove(m->items + index0, m->items + index0 + 1, (size_t)(m->nitems - index0 - 1) * sizeof(*m->items));
    m->nitems--;
    m->size_invalid = 1;
    item_clear(&gone);
    menu_session_note_change(m, NULL);
    structure_changed(m);
}

int menu_append(struct menu *m, CFStringRef text, uint32_t attributes, uint32_t command)
{
    struct mitem *it = insert_item(m, m->nitems);
    it->attributes = attributes;
    it->command = command;
    if (text) take_text(it, CFStringCreateCopy(NULL, text));
    return m->nitems;
}

void menu_item_changed(struct menu *m, struct mitem *it)
{
    m->size_invalid = 1;
    menu_session_note_change(m, it);
    if (m->cocoa) menu_cocoa_changed(m);
}

void menu_set_title(struct menu *m, CFStringRef title)
{
    CFStringRef copy = CFStringCreateCopy(NULL, title ? title : CFSTR(""));
    if (m->title) CFRelease(m->title);
    m->title = copy;
    title_icon_clear(m);
    menu_top_changed(m);
}

CFStringRef menu_copy_item_text(struct menu *m, struct mitem *it)
{
    if (m == root && it->sub && it->text && !CFStringGetLength(it->text))
        return CFStringCreateCopy(NULL, it->sub->title ? it->sub->title : CFSTR(""));
    return CFStringCreateCopy(NULL, it->text ? it->text : CFSTR(""));
}

uint32_t menu_display_modifiers(void)
{
    uint32_t mods = carbon_input_state()->modifiers, out = 0;
    if (mods & shiftKey) out |= kMenuShiftModifier;
    if (mods & optionKey) out |= kMenuOptionModifier;
    if (mods & controlKey) out |= kMenuControlModifier;
    return out;
}

static CTFontRef menu_own_or_parent_font(struct menu *m)
{
    for (int depth = 0; m && depth < 16; ++depth) {
        if (m->font) return m->font;
        struct menu *parent = NULL;
        uint32_t latest = 0;
        for (struct menu *p = menus_head; p; p = p->next) {
            for (int k = 0; k < p->nitems; ++k) {
                if (p->items[k].sub == m && (!parent || p->items[k].sub_seq > latest)) {
                    parent = p;
                    latest = p->items[k].sub_seq;
                }
            }
        }
        m = parent;
    }
    return NULL;
}

static NSFont *family_font(int16_t family, double size)
{
    int intrinsic = 0;
    uint32_t ref = family ? s32_font_for_family(family, 0, &intrinsic) : 0;
    return ref ? [(NSFont *)s32_font_create(ref, size, 0) autorelease] : nil;
}

static NSFont *menu_model_font(struct menu *m)
{
    double size = m->font_size < 9 ? m->font_id ? 13 : 14 : m->font_size > 24 ? 24 : m->font_size;
    NSFont *font = family_font(m->font_id, size);
    if (!font) font = [NSFont fontWithName:@"LucidaGrande" size:size];
    return font ? font : [NSFont menuFontOfSize:size];
}

static int menu_row_height(struct menu *m)
{
    CTFontRef custom = menu_own_or_parent_font(m);
    if (!m->font_id && !m->font_size && !custom) return 19;
    @autoreleasepool {
        CTFontRef ct = custom ? custom : (CTFontRef)menu_model_font(m);
        return (int)(ceil(CTFontGetAscent(ct)) + ceil(CTFontGetDescent(ct) + CTFontGetLeading(ct) - 0.01)) + 2;
    }
}

static NSFont *item_own_font(struct menu *m, struct mitem *it)
{
    if (it->font) return (NSFont *)it->font;
    return family_font(it->font_id, m->font_size < 9 ? 14 : m->font_size > 24 ? 24 : m->font_size);
}

static int item_row_height(struct menu *m, struct mitem *it)
{
    int row = menu_row_height(m);
    if (!it->font && !it->font_id) return row;
    @autoreleasepool {
        CTFontRef ct = (CTFontRef)item_own_font(m, it);
        int own = ct ? (int)ceil(CTFontGetAscent(ct) + CTFontGetDescent(ct) - 0.01) + 2 : 0;
        return own > row ? own : row;
    }
}

static int dynamic_peer(struct mitem *a, struct mitem *b)
{
    return (a->attributes & kMenuItemAttrDynamic) && (b->attributes & kMenuItemAttrDynamic) &&
           !(b->attributes & kMenuItemAttrNotPreviousAlternate) && a->key == b->key && a->vkey == b->vkey;
}

int menu_item_height(struct menu *m, int index0)
{
    struct mitem *it = &m->items[index0];
    if (menu_item_separator(it)) return 12;
    int icon = 0;
    if (it->icon_type == kMenuCGImageRefType && it->icon_handle) {
        CFTypeRef image = s32_cf_from_guest(it->icon_handle);
        if (image && CFGetTypeID(image) == CGImageGetTypeID()) icon = (int)CGImageGetHeight((CGImageRef)image);
    } else if (it->icon_type == kMenuSystemIconSelectorType || it->icon_type == kMenuIconRefType) {
        icon = 16;
    }
    int height = icon == 16 ? 21 : icon ? icon + 4 : 0, row = item_row_height(m, it);
    return height > row ? height : row;
}

int menu_item_shown(struct menu *m, int index0, uint32_t modifiers)
{
    struct mitem *it = &m->items[index0];
    if (it->attributes & kMenuItemAttrHidden) return 0;
    if (!(it->attributes & kMenuItemAttrDynamic)) return 1;
    int first = index0, last = index0;
    while (first > 0 && dynamic_peer(&m->items[first - 1], &m->items[first])) --first;
    while (last + 1 < m->nitems && dynamic_peer(&m->items[last], &m->items[last + 1])) ++last;
    if (first == last) return 1;
    int chosen = first;
    for (int k = first; k <= last; ++k) {
        if ((m->items[k].modifiers & (kMenuShiftModifier | kMenuOptionModifier | kMenuControlModifier)) == modifiers) {
            chosen = k;
            break;
        }
    }
    return chosen == index0;
}

static int choosable(struct menu *m, int index0, int any_modifiers)
{
    struct mitem *it = &m->items[index0];
    if (!m->enabled || (it->attributes & (kMenuItemAttrDisabled | kMenuItemAttrSectionHeader))) return 0;
    if (menu_item_separator(it)) return 0;
    if (any_modifiers ? (it->attributes & kMenuItemAttrHidden) != 0 : !menu_item_shown(m, index0, menu_display_modifiers()))
        return 0;
    if (has_submenu(it) && !(it->attributes & kMenuItemAttrSubmenuParentChoosable)) return 0;
    return 1;
}

int menu_item_choosable(struct menu *m, int index0) { return choosable(m, index0, 0); }

int menu_item_choosable_alternate(struct menu *m, int index0) { return choosable(m, index0, 1); }

double menu_item_text_width(struct menu *m, struct mitem *it)
{
    @autoreleasepool {
        NSFont *font = item_own_font(m, it);
        if (!font) font = (NSFont *)menu_own_or_parent_font(m);
        if (!font) font = menu_model_font(m);
        if (it->style & bold) font = [[NSFontManager sharedFontManager] convertFont:font toHaveTrait:NSBoldFontMask];
        CFStringRef text = menu_copy_item_text(m, it);
        double w = font ? [(NSString *)text sizeWithAttributes:@{NSFontAttributeName : font}].width : 7.0 * CFStringGetLength(text);
        CFRelease(text);
        return w;
    }
}

CFDictionaryRef menu_copy_item_look(struct menu *m, struct mitem *it)
{
    @autoreleasepool {
        NSFont *font = item_own_font(m, it);
        if (!font) font = (NSFont *)menu_own_or_parent_font(m);
        if (!font && (m->font_id || m->font_size)) font = menu_model_font(m);
        if (!font && !(it->style & (bold | italic | underline))) return NULL;
        if (!font) font = [NSFont menuFontOfSize:0];
        NSFontTraitMask traits = (it->style & bold ? NSBoldFontMask : 0) | (it->style & italic ? NSItalicFontMask : 0);
        if (traits) font = [[NSFontManager sharedFontManager] convertFont:font toHaveTrait:traits];
        return (CFDictionaryRef)[@{NSFontAttributeName : font, NSUnderlineStyleAttributeName : @(it->style & underline ? 1 : 0)} copy];
    }
}

double menu_item_key_width(struct mitem *it)
{
    if (has_submenu(it)) return 39;
    uint16_t key = it->glyph ? (uint16_t)it->glyph : it->attributes & kMenuItemAttrUseVirtualKey ? it->vkey : it->key;
    if (!key) return 0;
    int held = !!(it->modifiers & kMenuShiftModifier) + !!(it->modifiers & kMenuOptionModifier) +
               !!(it->modifiers & kMenuControlModifier) + !(it->modifiers & kMenuNoCommandModifier);
    return 23 + 14 * held;
}

static double icon_width(struct mitem *it)
{
    if (it->icon_type == kMenuCGImageRefType && it->icon_handle) {
        CFTypeRef image = s32_cf_from_guest(it->icon_handle);
        return image && CFGetTypeID(image) == CGImageGetTypeID() ? CGImageGetWidth((CGImageRef)image) + 4 : 0;
    }
    return it->icon_type == kMenuSystemIconSelectorType || it->icon_type == kMenuIconRefType ? 20 : 0;
}

double menu_item_width(struct menu *m, struct mitem *it)
{
    return menu_item_separator(it) ? 0 : menu_item_text_width(m, it) + menu_item_key_width(it) + icon_width(it) + 12.0 * it->indent;
}

int16_t menu_item_custom_size(struct menu *m, int index0, int height)
{
    uint32_t kind = height ? kEventMenuMeasureItemHeight : kEventMenuMeasureItemWidth;
    uint32_t param = height ? kEventParamMenuItemHeight : kEventParamMenuItemWidth;
    int16_t standard = (int16_t)(height ? menu_item_height(m, index0) : lround(menu_item_width(m, &m->items[index0])));
    uint32_t event = menu_event(kind, m, 0);
    uint16_t index = (uint16_t)(index0 + 1);
    carbon_event_set_param(event, kEventParamMenuItemIndex, typeMenuItemIndex, 2, &index);
    int16_t value = standard;
    if (menu_send(event, m, kEventTargetDontPropagate) == noErr) carbon_event_get_param(event, param, typeSInt16, 2, &value);
    carbon_event_release(event);
    return value;
}

static void standard_size(struct menu *m, float *width, float *height)
{
    uint32_t mods = menu_display_modifiers();
    double widest = 0, h = 0, margin = m->attributes & kMenuAttrExcludesMarkColumn ? 24 : 40;
    for (int k = 0; k < m->nitems; ++k) {
        if (!menu_item_shown(m, k, mods)) continue;
        struct mitem *it = &m->items[k];
        double w = menu_item_width(m, it);
        int16_t row = (int16_t)menu_item_height(m, k);
        if (it->attributes & kMenuItemAttrCustomDraw) {
            w = menu_item_custom_size(m, k, 0);
            row = menu_item_custom_size(m, k, 1);
        }
        if (w > widest) widest = w;
        h += row;
    }
    *width = (float)(m->nitems ? ceil(margin + widest) : 0);
    *height = (float)h;
}

void menu_calc_size(struct menu *m)
{
    uint32_t event = menu_event(kEventMenuCalculateSize, m, 0);
    menu_send(event, m, kEventTargetDontPropagate);
    float size[2] = {0, 0};
    if (!carbon_event_get_param(event, kEventParamDimensions, typeHISize, 8, size)) standard_size(m, &size[0], &size[1]);
    carbon_event_release(event);
    if (!menu_from_ref(m->ref)) return;
    m->width = (int16_t)lroundf(size[0]);
    m->height = (int16_t)lroundf(size[1]);
    m->size_invalid = 0;
    m->pop_up_sized = 0;
}

static int32_t menu_target_builtin(uint32_t target, uint32_t event, void *data)
{
    (void)target;
    struct menu *m = data;
    if (!m || !menu_from_ref(m->ref)) return eventNotHandledErr;
    uint32_t cls = carbon_event_class(event), kind = carbon_event_kind(event);
    if (cls == kEventClassHIObject) return hiobject_default_handler(m->obj, event);
    if (cls == kEventClassMenu && kind == kEventMenuCalculateSize) {
        float size[2];
        if (menu_custom(m) && menu_def_size(m, event) == noErr) return noErr;
        standard_size(m, &size[0], &size[1]);
        carbon_event_set_param(event, kEventParamDimensions, typeHISize, 8, size);
        return noErr;
    }
    if (cls == kEventClassMenu && menu_drawn_builtin(m, event) == noErr) return noErr;
    return menu_builtin_event(m, event);
}

void menu_invalidate_bar(void)
{
    if (root) root->bar_invalid = 1;
    menu_mirror_note_change(NULL);
}

int menu_top_index(struct menu *m)
{
    if (!root || !m) return -1;
    for (int k = 0; k < root->nitems; ++k) {
        if (root->items[k].sub == m) return k;
    }
    return -1;
}

int menu_is_top(struct menu *m) { return menu_top_index(m) >= 0; }

void menu_top_changed(struct menu *m)
{
    if (menu_is_top(m)) menu_invalidate_bar();
    else menu_mirror_note_change(m);
}

int menu_top_count(void)
{
    ensure_menus();
    return root->nitems;
}

struct menu *menu_top(int index0)
{
    ensure_menus();
    if (index0 < 0 || index0 >= root->nitems) return NULL;
    return root->items[index0].sub;
}

struct menu *menu_root(void)
{
    ensure_menus();
    return root;
}

struct menu *menu_application(void)
{
    ensure_menus();
    return app_menu;
}

struct menu *menu_handle(int16_t id)
{
    ensure_menus();
    for (int k = 0; k < root->nhier; ++k) {
        if (root->hier[k]->id == id) return root->hier[k];
    }
    for (int k = 0; k < root->nitems; ++k) {
        struct menu *sub = root->items[k].sub;
        if (sub && sub->id == id) return sub;
    }
    return NULL;
}

CFStringRef menu_application_name(void)
{
    static CFStringRef name;
    if (name) return name;
    CFBundleRef b = cf_main_bundle();
    CFTypeRef v = b ? CFBundleGetValueForInfoDictionaryKey(b, kCFBundleNameKey) : NULL;
    if (v && CFGetTypeID(v) == CFStringGetTypeID() && CFStringGetLength(v)) {
        name = CFStringCreateCopy(NULL, v);
    } else {
        const char *exe = loader_process.executable_path;
        const char *slash = exe ? strrchr(exe, '/') : NULL;
        const char *base = slash ? slash + 1 : exe ? exe : "Application";
        name = CFStringCreateWithCString(NULL, base, kCFStringEncodingUTF8);
        if (!name) name = CFStringCreateCopy(NULL, CFSTR("Application"));
    }
    return name;
}

static struct mitem *append_item(struct menu *m, CFStringRef text, uint32_t attributes, uint32_t command)
{
    int index = menu_append(m, text, attributes, command);
    return &m->items[index - 1];
}

static struct menu *make_application_menu(void)
{
    struct menu *m = menu_new(APPLICATION_MENU_ID, 0);
    CFStringRef name = menu_application_name();
    CFStringRef hide = CFStringCreateWithFormat(NULL, NULL, CFSTR("Hide %@"), name);
    CFStringRef quit = CFStringCreateWithFormat(NULL, NULL, CFSTR("Quit %@"), name);
    menu_set_key(append_item(m, CFSTR("Preferences\u2026"), 
                             kMenuItemAttrDisabled | kMenuItemAttrUpdateSingleItem, kHICommandPreferences), ',');
    append_item(m, NULL, kMenuItemAttrSeparator, 0);
    append_item(m, CFSTR("Services"), 0, 'serv');
    append_item(m, NULL, kMenuItemAttrSeparator, 0);
    menu_set_key(append_item(m, hide, 0, kHICommandHide), 'H');
    struct mitem *it = append_item(m, CFSTR("Hide Others"), 0, kHICommandHideOthers);
    menu_set_key(it, 'H');
    it->modifiers = kMenuOptionModifier;
    append_item(m, CFSTR("Show All"), kMenuItemAttrUpdateSingleItem, kHICommandShowAll);
    append_item(m, NULL, kMenuItemAttrSeparator, 0);
    menu_set_key(append_item(m, quit, kMenuItemAttrUpdateSingleItem, kHICommandQuit), 'Q');
    CFRelease(hide);
    CFRelease(quit);
    return m;
}

static void ensure_menus(void)
{
    if (root) return;
    root = menu_new(ROOT_MENU_ID, 0);
    app_menu = make_application_menu();
}

int menu_bar_height(void)
{
    if (s32_headless()) return 22;
    double h = [[NSApp mainMenu] menuBarHeight];
    return h > 0 ? (int)lround(h) : 22;
}

void menu_insert(struct menu *m, int16_t before)
{
    ensure_menus();
    if (before == kInsertHierarchicalMenu) {
        for (int k = 0; k < root->nhier; ++k) {
            if (root->hier[k] == m) return;
        }
        root->hier = realloc(root->hier, (size_t)(root->nhier + 1) * sizeof(*root->hier));
        root->hier[root->nhier++] = m;
        menu_retain(m);
        return;
    }
    if (menu_is_top(m)) return;
    int at = -1;
    if (before) {
        for (int k = 0; k < root->nitems && at < 0; ++k) {
            if (root->items[k].sub && root->items[k].sub->id == before) at = k;
        }
    }
    if (at < 0) {
        at = root->nitems;
        while (at > 0 && root->items[at - 1].sub && root->items[at - 1].sub->id == kHMHelpMenuID) --at;
    }
    struct mitem *it = insert_item(root, at);
    menu_set_submenu(root, it, m);
    m->needs_enabling = 1;
    menu_invalidate_bar();
}

static void delete_menu(int16_t id)
{
    ensure_menus();
    for (int k = 0; k < root->nhier; ++k) {
        if (root->hier[k]->id != id) continue;
        struct menu *m = root->hier[k];
        memmove(root->hier + k, root->hier + k + 1, (size_t)(root->nhier - k - 1) * sizeof(*root->hier));
        root->nhier--;
        menu_release(m);
        return;
    }
    for (int k = 0; k < root->nitems; ++k) {
        if (root->items[k].sub && root->items[k].sub->id == id) {
            remove_item(root, k);
            menu_invalidate_bar();
            return;
        }
    }
}

static void clear_menu_bar(void)
{
    ensure_menus();
    while (root->nitems) remove_item(root, root->nitems - 1);
    struct menu **hier = root->hier;
    int n = root->nhier;
    root->hier = NULL;
    root->nhier = 0;
    for (int k = 0; k < n; ++k) menu_release(hier[k]);
    free(hier);
    menu_invalidate_bar();
}

uint32_t menu_bar_handle(struct menu **menus, int n)
{
    uint32_t h = s32_handle_new((uint32_t)(12 + 6 * n), 1);
    if (!h) return 0;
    uint8_t *p = gp(gr32(h));
    int16_t last = (int16_t)(6 * n);
    memcpy(p, &last, 2);
    for (int k = 0; k < n; ++k) memcpy(p + 6 + 6 * k, &menus[k]->ref, 4);
    return h;
}

static uint32_t current_bar_handle(void)
{
    ensure_menus();
    int n = 0, nh = root->nhier;
    for (int k = 0; k < root->nitems; ++k) n += root->items[k].sub != NULL;
    uint32_t h = s32_handle_new((uint32_t)(12 + 6 * n + 6 * nh), 1);
    if (!h) return 0;
    uint8_t *p = gp(gr32(h));
    int16_t last = (int16_t)(6 * n), hlast = (int16_t)(6 * nh);
    memcpy(p, &last, 2);
    int at = 6;
    for (int k = 0; k < root->nitems; ++k) {
        if (!root->items[k].sub) continue;
        memcpy(p + at, &root->items[k].sub->ref, 4);
        menu_retain(root->items[k].sub);
        at += 6;
    }
    memcpy(p + at, &hlast, 2);
    at += 6;
    for (int k = 0; k < nh; ++k) {
        memcpy(p + at, &root->hier[k]->ref, 4);
        menu_retain(root->hier[k]);
        at += 6;
    }
    return h;
}

static int parse_bar(uint32_t h, uint32_t **regular, int *n, uint32_t **hier, int *nh)
{
    *regular = *hier = NULL;
    *n = *nh = 0;
    if (!h || !gr32(h)) return 0;
    uint32_t size = s32_handle_size(h);
    const uint8_t *p = gp(gr32(h));
    if (size < 6) return 0;
    int16_t last = rd16(p);
    if (last < 0 || last % 6 || (uint32_t)(6 + last) > size) return 0;
    *n = last / 6;
    *regular = calloc((size_t)*n + 1, sizeof(uint32_t));
    for (int k = 0; k < *n; ++k) (*regular)[k] = rd32(p + 6 + 6 * k);
    uint32_t at = (uint32_t)(6 + last);
    if (at + 6 <= size) {
        int16_t hlast = rd16(p + at);
        if (hlast > 0 && hlast % 6 == 0 && at + 6 + (uint32_t)hlast <= size) {
            *nh = hlast / 6;
            *hier = calloc((size_t)*nh + 1, sizeof(uint32_t));
            for (int k = 0; k < *nh; ++k) (*hier)[k] = rd32(p + at + 6 + 6 * k);
        }
    }
    return 1;
}

void menu_set_bar(uint32_t h)
{
    ensure_menus();
    uint32_t *regular, *hier;
    int n, nh;
    if (!parse_bar(h, &regular, &n, &hier, &nh)) return;
    struct menu **keep = calloc((size_t)(n + nh) + 1, sizeof(*keep));
    int nkeep = 0;
    for (int k = 0; k < n + nh; ++k) {
        struct menu *m = menu_from_ref(k < n ? regular[k] : hier[k - n]);
        if (m) menu_retain(m);
        keep[nkeep++] = m;
    }
    while (root->nitems) remove_item(root, root->nitems - 1);
    struct menu **old = root->hier;
    int nold = root->nhier;
    root->hier = NULL;
    root->nhier = 0;
    for (int k = 0; k < n; ++k) {
        struct menu *m = keep[k];
        if (!m || menu_is_top(m)) continue;
        struct mitem *it = insert_item(root, root->nitems);
        menu_set_submenu(root, it, m);
        m->needs_enabling = 1;
    }
    for (int k = n; k < n + nh; ++k) {
        if (keep[k]) menu_insert(keep[k], kInsertHierarchicalMenu);
    }
    for (int k = 0; k < n + nh; ++k) menu_release(keep[k]);
    for (int k = 0; k < nold; ++k) menu_release(old[k]);
    free(old);
    free(keep);
    free(regular);
    free(hier);
    menu_invalidate_bar();
}

static int32_t bar_retain_all(uint32_t h, int retain)
{
    uint32_t *regular, *hier;
    int n, nh;
    if (!parse_bar(h, &regular, &n, &hier, &nh)) return paramErr;
    for (int k = 0; k < n + nh; ++k) {
        struct menu *m = menu_from_ref(k < n ? regular[k] : hier[k - n]);
        if (retain) menu_retain(m);
        else menu_release(m);
    }
    free(regular);
    free(hier);
    return noErr;
}

struct visit {
    struct menu **seen;
    int n, capacity;
};

static int visit_once(struct visit *v, struct menu *m)
{
    for (int k = 0; k < v->n; ++k) {
        if (v->seen[k] == m) return 0;
    }
    if (v->n == v->capacity) {
        v->capacity = v->capacity ? v->capacity * 2 : 16;
        v->seen = realloc(v->seen, (size_t)v->capacity * sizeof(*v->seen));
    }
    v->seen[v->n++] = m;
    return 1;
}

struct command_search {
    uint32_t command;
    uint32_t nth;
    uint32_t count;
    struct menu *menu;
    int index;
    int populate;
};

static int search_submenu(struct visit *v, struct mitem *it, struct command_search *s, uint32_t context);

static int search_menu(struct visit *v, struct menu *m, struct command_search *s, uint32_t context, int send)
{
    if (!m || !visit_once(v, m)) return 0;
    uint32_t ref = m->ref;
    if (send && s->populate) menu_send_populate(m, context, s->command, 1);
    if (!menu_from_ref(ref)) return 0;
    int known = m->commands_known;
    for (int k = 0; k < m->nitems; ++k) {
        if (m->items[k].command == s->command && ++s->count == s->nth) {
            s->menu = m;
            s->index = k + 1;
            return 1;
        }
        if (!known && search_submenu(v, &m->items[k], s, context)) return 1;
    }
    for (int k = 0; known && k < m->nitems; ++k) {
        if (search_submenu(v, &m->items[k], s, context)) return 1;
    }
    if (s->nth) m->commands_known = 1;
    return 0;
}

static int search_submenu(struct visit *v, struct mitem *it, struct command_search *s, uint32_t context)
{
    struct menu *sub = menu_submenu(it);
    return sub && search_menu(v, sub, s, context & ~(uint32_t)kMenuContextPullDown, 1);
}

static int search_command(struct menu *start, struct command_search *s)
{
    ensure_menus();
    struct visit v = {0};
    int found;
    if (start) {
        found = search_menu(&v, start, s, kMenuContextCommandIDSearch, 1);
    } else {
        found = search_menu(&v, app_menu, s, kMenuContextCommandIDSearch | kMenuContextMenuBar | kMenuContextPullDown, 1);
        if (!found) found = search_menu(&v, root, s, kMenuContextCommandIDSearch | kMenuContextMenuBar, 0);
        for (int k = 0; !found && k < root->nhier; ++k)
            found = search_menu(&v, root->hier[k], s, kMenuContextCommandIDSearch | kMenuContextMenuBar | kMenuContextPullDown, 1);
    }
    free(v.seen);
    return found;
}

static struct mitem *first_with_command(struct menu *start, uint32_t command, struct menu **out)
{
    struct command_search s = {command, 1, 0, NULL, 0, 0};
    if (!search_command(start, &s)) return NULL;
    *out = s.menu;
    return &s.menu->items[s.index - 1];
}

int menu_find_command(struct menu *start, uint32_t command, struct menu **out)
{
    struct mitem *it = first_with_command(start, command, out);
    return it ? (int)(it - (*out)->items) + 1 : 0;
}

int menu_guest_part(struct menu *m)
{
    if (!m || menu_top(0) != m) return 0;
    if (m->from_nib == 2) return 1;
    if (!m->title || CFStringGetLength(m->title) != 1) return 0;
    UniChar ch = CFStringGetCharacterAtIndex(m->title, 0);
    return ch == 0x14 || ch == 0xF8FF;
}

int menu_matching_key_present(struct mitem *it)
{
    int is_virtual = 0;
    return menu_matching_key(it, &is_virtual) != 0 || is_virtual;
}

static void parse_items(struct menu *m, const uint8_t *data, int after, int insert)
{
    if (!data) return;
    int len = data[0];
    const uint8_t *b = data + 1;
    uint8_t text[256], mark = 0, style = 0;
    int n = 0, disabled = 0, cmd = -1;
    int16_t icon = 0;
    for (int i = 0; i <= len; ++i) {
        uint8_t ch = i < len ? b[i] : ';';
        if (ch != ';' && ch != 0x0D) {
            int more = i + 1 < len;
            if (ch == '(') disabled = 1;
            else if (ch != '^' && ch != '!' && ch != '<' && ch != '/') text[n++] = ch;
            else if (more) {
                uint8_t v = b[++i];
                if (ch == '^') icon = (int16_t)(uint8_t)(v - '0');
                else if (ch == '!') mark = v;
                else if (ch == '/') cmd = v;
                else style |= v == 'B' ? bold : v == 'I' ? italic : v == 'U' ? underline : v == 'O' ? outline : v == 'S' ? shadow : 0;
            }
            continue;
        }
        if (!n) continue;
        struct mitem *it = insert_item(m, insert ? after : m->nitems);
        take_text(it, from_bytes(text, (size_t)n, it->encoding));
        it->pstring = 1;
        it->icon = icon;
        it->mark = mark;
        it->style = style;
        if (disabled) it->attributes |= kMenuItemAttrDisabled;
        if (cmd >= 0) {
            set_item_cmd(m, it, (uint8_t)cmd);
            it->dash = 0;
        }
        n = disabled = 0;
        mark = style = 0;
        icon = 0;
        cmd = -1;
    }
}

static void apply_xmnu(struct menu *m, int16_t id)
{
    uint32_t h = carbon_get_resource('xmnu', id);
    if (!h || !gr32(h)) return;
    uint32_t size = s32_handle_size(h);
    const uint8_t *p = gp(gr32(h));
    if (size < 4) return;
    int16_t version = rd16(p), count = rd16(p + 2);
    if (version != 0 && version != 1) return;
    uint32_t at = 4;
    for (int k = 0; k < count && at + 2 <= size; ++k) {
        int16_t key = rd16(p + at);
        at += 2;
        if (key != 1) continue;
        if (at + 28 > size) break;
        const uint8_t *e = p + at;
        at += 28;
        struct mitem *it = menu_item(m, (uint32_t)(k + 1));
        if (!it) continue;
        it->command = rd32(e);
        it->modifiers = e[4];
        int32_t encoding;
        if (version == 1) {
            it->vkey = e[5];
            it->attributes |= rd32(e + 6);
            note_text(it);
            encoding = (int32_t)rd32(e + 10);
            it->refcon = rd32(e + 14);
            it->indent = rd32(e + 18);
        } else {
            encoding = (int32_t)rd32(e + 10);
            it->refcon = rd32(e + 14);
        }
        it->encoding = (uint32_t)encoding;
        int16_t sub = rd16(e + 22), font = rd16(e + 24), glyph = rd16(e + 26);
        if (sub) menu_set_sub_id(it, sub);
        it->font_id = font;
        if (glyph) it->glyph = glyph;
    }
}

static struct menu *menu_from_resource(int16_t id)
{
    uint32_t h = carbon_get_resource('MENU', id);
    s32_res_error_set(noErr);
    if (!h || !gr32(h)) return NULL;
    uint32_t size = s32_handle_size(h);
    const uint8_t *p = gp(gr32(h));
    if (size < 15 || 15u + p[14] > size) return NULL;
    int16_t proc = rd16(p + 6);
    uint32_t spec[3] = {0, 0, 0};
    int registered = proc != textMenuProc && proc != kMenuStdMenuProc;
    if (registered) registered = menu_registered_definition(proc, spec);
    uint32_t flags = rd32(p + 10);
    struct menu *m = menu_new(rd16(p), 0);
    CFStringRef title = from_pascal(p + 14, kTextEncodingMacRoman);
    menu_set_title(m, title);
    CFRelease(title);
    m->enabled = (flags & 1) != 0;
    uint32_t at = 15u + p[14];
    for (int k = 1; at < size && p[at]; ++k) {
        uint32_t len = p[at];
        if (at + 1 + len + 4 > size) break;
        struct mitem *it = insert_item(m, m->nitems);
        take_text(it, from_pascal(p + at, kTextEncodingMacRoman));
        it->pstring = 1;
        const uint8_t *f = p + at + 1 + len;
        it->icon = f[0];
        it->mark = f[2];
        it->style = f[3];
        if (f[1]) set_item_cmd(m, it, f[1]);
        if (k <= 31 && !(flags & (1u << k))) it->attributes |= kMenuItemAttrDisabled;
        at += 1 + len + 4;
    }
    apply_xmnu(m, rd16(p));
    s32_res_error_set(noErr);
    if (registered && menu_apply_definition(m, spec) != noErr) {
        menu_release(m);
        return NULL;
    }
    return m;
}

#define MENU(i) struct menu *m = menu_from_ref(A(c, i))
#define ITEM(i) struct mitem *it = m ? menu_item(m, A(c, i)) : NULL

static int32_t item_status(struct menu *m, struct mitem *it)
{
    if (!m) return menuInvalidErr;
    return it ? noErr : paramErr;
}

BRIDGE(b_CreateNewMenu)
{
    if (!A(c, 2)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    ensure_menus();
    struct menu *m = menu_new((int16_t)A(c, 0), A(c, 1));
    gw32(A(c, 2), m->ref);
    R32(c, noErr);
}

BRIDGE(b_NewMenu)
{
    ensure_menus();
    struct menu *m = menu_new((int16_t)A(c, 0), 0);
    CFStringRef title = from_pascal(AP(c, 1), kTextEncodingMacRoman);
    menu_set_title(m, title);
    CFRelease(title);
    R32(c, m->ref);
}

BRIDGE(b_ReleaseMenu)
{
    MENU(0);
    menu_release(m);
    R32(c, m ? noErr : (uint32_t)menuInvalidErr);
}

BRIDGE(b_RetainMenu)
{
    MENU(0);
    menu_retain(m);
    R32(c, m ? noErr : (uint32_t)menuInvalidErr);
}

BRIDGE(b_GetMenuRetainCount)
{
    MENU(0);
    R32(c, m ? (uint32_t)hiobject_retain_count(m->obj) : 0);
}

BRIDGE(b_IsValidMenu) { R32(c, menu_from_ref(A(c, 0)) != NULL); }

BRIDGE(b_GetMenuEventTarget)
{
    MENU(0);
    R32(c, m ? m->obj->target : 0);
}

static struct menu *duplicate_menu(struct menu *src)
{
    struct menu *m = menu_new(src->id, src->attributes);
    menu_set_title(m, src->title);
    if (src->title_icon && src->title_icon_type != kMenuIconSuiteType) {
        m->title_icon_type = src->title_icon_type;
        m->title_icon = src->title_icon;
        icon_retain((uint8_t)m->title_icon_type, m->title_icon);
    }
    m->enabled = src->enabled;
    m->font_id = src->font_id;
    m->font_size = src->font_size;
    replace_cf((CFTypeRef *)&m->font, src->font);
    m->refcon = src->refcon;
    props_copy(&m->props, &m->nprops, src->props, src->nprops);
    help_copy(&m->title_help, &src->title_help);
    m->title_help_proc = src->title_help_proc;
    m->item_help_proc = src->item_help_proc;
    m->items = src->nitems ? calloc((size_t)src->nitems, sizeof(*m->items)) : NULL;
    m->capacity = src->nitems;
    for (int k = 0; k < src->nitems; ++k) item_copy(&m->items[k], &src->items[k]);
    m->nitems = src->nitems;
    m->width = src->width;
    m->height = src->height;
    if (menu_custom(src)) {
        uint32_t spec[3] = {src->def_type, src->def_type == kMenuDefProcPtr ? src->def_proc : s32_cf_to_guest(src->def_class),
                            src->def_init};
        if (menu_apply_definition(m, spec) != noErr) {
            menu_release(m);
            return NULL;
        }
    }
    return m;
}

BRIDGE(b_DuplicateMenu)
{
    MENU(0);
    if (!A(c, 1)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (!m) {
        R32(c, (uint32_t)menuInvalidErr);
        return;
    }
    struct menu *d = duplicate_menu(m);
    gw32(A(c, 1), d ? d->ref : 0);
    R32(c, d ? noErr : (uint32_t)paramErr);
}

BRIDGE(b_GetMenuID)
{
    MENU(0);
    R32(c, m ? (uint32_t)(int32_t)m->id : 0);
}

BRIDGE(b_SetMenuID)
{
    MENU(0);
    if (!m) return;
    m->id = (int16_t)A(c, 1);
    menu_top_changed(m);
}

BRIDGE(b_GetMenuWidth)
{
    MENU(0);
    R32(c, m ? (uint32_t)(int32_t)m->width : 0);
}

BRIDGE(b_GetMenuHeight)
{
    MENU(0);
    R32(c, m ? (uint32_t)(int32_t)m->height : 0);
}

BRIDGE(b_SetMenuWidth)
{
    MENU(0);
    if (!m) return;
    m->width = (int16_t)A(c, 1);
}

BRIDGE(b_SetMenuHeight)
{
    MENU(0);
    if (!m) return;
    m->height = (int16_t)A(c, 1);
}

BRIDGE(b_CalcMenuSize)
{
    MENU(0);
    if (m) menu_calc_size(m);
}

BRIDGE(b_InvalidateMenuSize)
{
    MENU(0);
    if (m) m->size_invalid = 1;
    R32(c, m ? noErr : (uint32_t)menuInvalidErr);
}

BRIDGE(b_IsMenuSizeInvalid)
{
    MENU(0);
    R32(c, m ? (uint32_t)(m->size_invalid != 0) : 0);
}

BRIDGE(b_CountMenuItems)
{
    MENU(0);
    int n = m ? m->nitems : 0;
    if (m && m == root && n && m->items[n - 1].sub && m->items[n - 1].sub->id == kHMHelpMenuID) --n;
    R32(c, (uint32_t)n);
}

BRIDGE(b_GetMenuFont)
{
    MENU(0);
    if (!m) {
        R32(c, (uint32_t)menuInvalidErr);
        return;
    }
    if (A(c, 1)) gw16(A(c, 1), (uint16_t)m->font_id);
    if (A(c, 2)) gw16(A(c, 2), m->font_size);
    R32(c, noErr);
}

BRIDGE(b_SetMenuFont)
{
    MENU(0);
    if (m) {
        m->font_id = (int16_t)A(c, 1);
        m->font_size = (uint16_t)A(c, 2);
        m->size_invalid = 1;
    }
    R32(c, m ? noErr : (uint32_t)menuInvalidErr);
}

BRIDGE(b_GetMenuExcludesMarkColumn)
{
    MENU(0);
    R32(c, m ? (uint32_t)((m->attributes & kMenuAttrExcludesMarkColumn) != 0) : 0);
}

BRIDGE(b_SetMenuExcludesMarkColumn)
{
    MENU(0);
    if (m) {
        if ((uint8_t)A(c, 1)) m->attributes |= kMenuAttrExcludesMarkColumn;
        else m->attributes &= ~(uint32_t)kMenuAttrExcludesMarkColumn;
        m->size_invalid = 1;
    }
    R32(c, m ? noErr : (uint32_t)menuInvalidErr);
}

BRIDGE(b_GetMenuAttributes)
{
    MENU(0);
    if (m && A(c, 1)) gw32(A(c, 1), m->attributes);
    R32(c, m ? noErr : (uint32_t)menuInvalidErr);
}

BRIDGE(b_ChangeMenuAttributes)
{
    MENU(0);
    if (m) {
        uint32_t before = m->attributes;
        m->attributes |= A(c, 1);
        m->attributes &= ~A(c, 2);
        if ((before ^ m->attributes) & kMenuAttrHidden) menu_top_changed(m);
        m->size_invalid = 1;
    }
    R32(c, m ? noErr : (uint32_t)menuInvalidErr);
}

BRIDGE(b_CopyMenuTitleAsCFString)
{
    MENU(0);
    if (!m) {
        R32(c, (uint32_t)menuInvalidErr);
        return;
    }
    if (!A(c, 1)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    gw32(A(c, 1), s32_cf_to_guest(CFStringCreateCopy(NULL, m->title)));
    R32(c, noErr);
}

BRIDGE(b_SetMenuTitleWithCFString)
{
    MENU(0);
    CFStringRef s = (CFStringRef)s32_cf_from_guest(A(c, 1));
    if (!m) {
        R32(c, (uint32_t)menuInvalidErr);
        return;
    }
    if (!s || CFGetTypeID(s) != CFStringGetTypeID()) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    menu_set_title(m, s);
    R32(c, noErr);
}

BRIDGE(b_SetMenuTitle)
{
    MENU(0);
    if (!m) {
        R32(c, (uint32_t)menuInvalidErr);
        return;
    }
    CFStringRef title = from_pascal(AP(c, 1), kTextEncodingMacRoman);
    menu_set_title(m, title);
    CFRelease(title);
    R32(c, noErr);
}

BRIDGE(b_GetMenuTitle)
{
    MENU(0);
    uint8_t *out = AP(c, 1);
    if (out) {
        out[0] = 0;
        if (m) to_pascal(m->title, CURRENT_SCRIPT, out);
    }
    R32(c, A(c, 1));
}

BRIDGE(b_SetMenuTitleIcon)
{
    MENU(0);
    uint32_t type = A(c, 1), icon = A(c, 2);
    if (!m) {
        R32(c, (uint32_t)menuInvalidErr);
        return;
    }
    if ((type == kMenuNoIcon && icon) ||
        (type != kMenuNoIcon && type != kMenuIconSuiteType && type != kMenuIconRefType && type != kMenuCGImageRefType)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (type != kMenuIconSuiteType) icon_retain((uint8_t)type, icon);
    title_icon_clear(m);
    m->title_icon_type = type;
    m->title_icon = icon;
    menu_top_changed(m);
    R32(c, noErr);
}

BRIDGE(b_GetMenuTitleIcon)
{
    MENU(0);
    if (!m) {
        R32(c, (uint32_t)menuInvalidErr);
        return;
    }
    if (A(c, 1)) gw32(A(c, 1), m->title_icon_type);
    if (A(c, 2)) gw32(A(c, 2), m->title_icon);
    R32(c, noErr);
}

BRIDGE(b_HIMenuSetFont)
{
    MENU(0);
    CTFontRef font = (CTFontRef)s32_cf_from_guest(A(c, 2));
    if (!m) {
        R32(c, (uint32_t)menuInvalidErr);
        return;
    }
    if (!(A(c, 1) & 0xFFFF)) {
        replace_cf((CFTypeRef *)&m->font, font);
        m->size_invalid = 1;
        R32(c, noErr);
        return;
    }
    ITEM(1);
    if (it) {
        replace_cf((CFTypeRef *)&it->font, font);
        menu_item_changed(m, it);
    }
    R32(c, (uint32_t)item_status(m, it));
}

BRIDGE(b_HIMenuCopyFont)
{
    MENU(0);
    CTFontRef font = NULL;
    int32_t status = noErr;
    if (!m) status = menuInvalidErr;
    else if (!(A(c, 1) & 0xFFFF)) font = m->font;
    else {
        ITEM(1);
        status = item_status(m, it);
        if (it) font = it->font;
    }
    if (status == noErr && A(c, 2)) gw32(A(c, 2), font ? s32_cf_to_guest(CFRetain(font)) : 0);
    R32(c, (uint32_t)status);
}

static void collect_parents(struct menu *sub, struct menu ***out, int *n)
{
    struct {
        struct menu *m;
        uint32_t seq;
    } found[256];
    int nf = 0;
    for (struct menu *m = menus_head; m && nf < 256; m = m->next) {
        uint32_t best = 0;
        for (int k = 0; k < m->nitems; ++k) {
            if (m->items[k].sub == sub && (!best || m->items[k].sub_seq < best)) best = m->items[k].sub_seq;
        }
        if (best) {
            found[nf].m = m;
            found[nf].seq = best;
            ++nf;
        }
    }
    for (int a = 1; a < nf; ++a) {
        for (int b = a; b > 0 && found[b].seq < found[b - 1].seq; --b) {
            __typeof__(found[0]) t = found[b];
            found[b] = found[b - 1];
            found[b - 1] = t;
        }
    }
    *out = calloc((size_t)nf + 1, sizeof(**out));
    for (int k = 0; k < nf; ++k) (*out)[k] = found[k].m;
    *n = nf;
}

BRIDGE(b_HIMenuCopyParents)
{
    MENU(0);
    if (!m) {
        R32(c, (uint32_t)menuInvalidErr);
        return;
    }
    if (!A(c, 1)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    struct menu **parents;
    int n;
    collect_parents(m, &parents, &n);
    CFArrayRef array = NULL;
    if (n) {
        const void **objects = calloc((size_t)n, sizeof(*objects));
        for (int k = 0; k < n; ++k) objects[k] = parents[k]->obj->ns;
        array = CFArrayCreate(NULL, objects, n, &kCFTypeArrayCallBacks);
        free(objects);
    }
    free(parents);
    gw32(A(c, 1), array ? s32_cf_to_guest(array) : 0);
    R32(c, noErr);
}

BRIDGE(b_AppendMenuItemTextWithCFString)
{
    MENU(0);
    CFStringRef s = (CFStringRef)s32_cf_from_guest(A(c, 1));
    if (!m) {
        R32(c, (uint32_t)menuInvalidErr);
        return;
    }
    if (s && CFGetTypeID(s) != CFStringGetTypeID()) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    int index = menu_append(m, s, A(c, 2), A(c, 3));
    if (A(c, 4)) gw16(A(c, 4), (uint16_t)index);
    R32(c, noErr);
}

BRIDGE(b_InsertMenuItemTextWithCFString)
{
    MENU(0);
    CFStringRef s = (CFStringRef)s32_cf_from_guest(A(c, 1));
    if (!m) {
        R32(c, (uint32_t)menuInvalidErr);
        return;
    }
    if (s && CFGetTypeID(s) != CFStringGetTypeID()) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    struct mitem *it = insert_item(m, (uint16_t)A(c, 2));
    it->attributes = A(c, 3);
    it->command = A(c, 4);
    if (s) take_text(it, CFStringCreateCopy(NULL, s));
    R32(c, noErr);
}

BRIDGE(b_AppendMenuItemText)
{
    MENU(0);
    if (!m) {
        R32(c, (uint32_t)menuInvalidErr);
        return;
    }
    struct mitem *it = insert_item(m, m->nitems);
    take_text(it, from_pascal(AP(c, 1), it->encoding));
    it->pstring = 1;
    R32(c, noErr);
}

BRIDGE(b_InsertMenuItemText)
{
    MENU(0);
    if (!m) {
        R32(c, (uint32_t)menuInvalidErr);
        return;
    }
    uint16_t after = (uint16_t)A(c, 2);
    struct mitem *it = insert_item(m, after > m->nitems ? m->nitems : after);
    take_text(it, from_pascal(AP(c, 1), it->encoding));
    it->pstring = 1;
    R32(c, noErr);
}

BRIDGE(b_AppendMenu)
{
    MENU(0);
    if (m) parse_items(m, AP(c, 1), 0, 0);
}

BRIDGE(b_InsertMenuItem)
{
    MENU(0);
    if (m) parse_items(m, AP(c, 1), (uint16_t)A(c, 2), 1);
}

struct mitem *menu_insert_text(struct menu *m, int after, CFStringRef text)
{
    struct mitem *it = insert_item(m, after);
    take_text(it, CFStringCreateCopy(NULL, text));
    return it;
}

void menu_delete_id(int16_t id) { delete_menu(id); }

void menu_delete_item(struct menu *m, int index)
{
    if (m && index >= 1 && index <= m->nitems) remove_item(m, index - 1);
}

BRIDGE(b_DeleteMenuItem)
{
    MENU(0);
    uint16_t i = (uint16_t)A(c, 1);
    if (m && i >= 1 && i <= m->nitems) remove_item(m, i - 1);
}

static int item_range(struct menu *m, uint32_t first, uint32_t n)
{
    return first && n <= (uint32_t)m->nitems && (!n || first + n - 1 <= (uint32_t)m->nitems);
}

BRIDGE(b_DeleteMenuItems)
{
    MENU(0);
    uint16_t first = (uint16_t)A(c, 1);
    uint32_t n = A(c, 2);
    if (!m) {
        R32(c, (uint32_t)menuInvalidErr);
        return;
    }
    if (!item_range(m, first, n)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    for (uint32_t k = first + n - 1; n && k >= first; --k) remove_item(m, (int)k - 1);
    R32(c, noErr);
}

BRIDGE(b_CopyMenuItems)
{
    struct menu *src = menu_from_ref(A(c, 0)), *dst = menu_from_ref(A(c, 3));
    uint16_t first = (uint16_t)A(c, 1), after = (uint16_t)A(c, 4);
    uint32_t n = A(c, 2);
    if (!src || !dst) {
        R32(c, (uint32_t)menuInvalidErr);
        return;
    }
    if (after > dst->nitems) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (!item_range(src, first, n)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    struct mitem *copies = calloc(n ? n : 1, sizeof(*copies));
    for (uint32_t k = 0; k < n; ++k) item_copy(&copies[k], &src->items[first - 1 + k]);
    for (uint32_t k = 0; k < n; ++k) {
        struct mitem *it = insert_item(dst, after + (int)k);
        item_clear(it);
        *it = copies[k];
    }
    free(copies);
    R32(c, noErr);
}

BRIDGE(b_SetMenuItemText)
{
    MENU(0);
    ITEM(1);
    if (!it) return;
    take_text(it, from_pascal(AP(c, 2), it->encoding));
    it->pstring = 1;
    menu_item_changed(m, it);
}

BRIDGE(b_GetMenuItemText)
{
    MENU(0);
    ITEM(1);
    uint8_t *out = AP(c, 2);
    if (!out) return;
    if (!it) {
        out[0] = 0;
        return;
    }
    CFStringRef text = menu_copy_item_text(m, it);
    to_pascal(text, it->encoding, out);
    CFRelease(text);
}

BRIDGE(b_SetMenuItemTextWithCFString)
{
    MENU(0);
    ITEM(1);
    CFStringRef s = (CFStringRef)s32_cf_from_guest(A(c, 2));
    int32_t status = item_status(m, it);
    if (status == noErr && (!s || CFGetTypeID(s) != CFStringGetTypeID())) status = paramErr;
    if (status == noErr) {
        take_text(it, CFStringCreateCopy(NULL, s));
        it->pstring = 0;
        menu_item_changed(m, it);
    }
    R32(c, (uint32_t)status);
}

BRIDGE(b_CopyMenuItemTextAsCFString)
{
    MENU(0);
    ITEM(1);
    int32_t status = item_status(m, it);
    if (status == noErr && A(c, 2)) gw32(A(c, 2), s32_cf_to_guest(menu_copy_item_text(m, it)));
    R32(c, (uint32_t)status);
}

BRIDGE(b_HIMenuSetAttributedItemText)
{
    MENU(0);
    ITEM(1);
    CFAttributedStringRef s = (CFAttributedStringRef)s32_cf_from_guest(A(c, 2));
    int32_t status = item_status(m, it);
    if (status == noErr) {
        CFAttributedStringRef copy = s ? CFAttributedStringCreateCopy(NULL, s) : NULL;
        if (it->attributed) CFRelease(it->attributed);
        it->attributed = copy;
        menu_item_changed(m, it);
    }
    R32(c, (uint32_t)status);
}

BRIDGE(b_HIMenuCopyAttributedItemText)
{
    MENU(0);
    ITEM(1);
    int32_t status = item_status(m, it);
    if (status == noErr && A(c, 2))
        gw32(A(c, 2), it->attributed ? s32_cf_to_guest(CFAttributedStringCreateCopy(NULL, it->attributed)) : 0);
    R32(c, (uint32_t)status);
}

BRIDGE(b_SetMenuItemTextEncoding)
{
    MENU(0);
    ITEM(1);
    if (it) {
        it->encoding = A(c, 2);
        if (it->special == 0x1C) {
            it->special = 0;
            it->icon = 0;
            it->key = 0;
        }
    }
    R32(c, (uint32_t)item_status(m, it));
}

BRIDGE(b_GetMenuItemTextEncoding)
{
    MENU(0);
    ITEM(1);
    if (it && A(c, 2)) gw32(A(c, 2), it->encoding);
    R32(c, (uint32_t)item_status(m, it));
}

BRIDGE(b_GetMenuItemAttributes)
{
    MENU(0);
    ITEM(1);
    if (it && A(c, 2)) gw32(A(c, 2), menu_item_attributes(it));
    R32(c, (uint32_t)item_status(m, it));
}

BRIDGE(b_ChangeMenuItemAttributes)
{
    MENU(0);
    ITEM(1);
    if (it) {
        it->attributes |= A(c, 2);
        it->attributes &= ~A(c, 3);
        if (A(c, 2) & kMenuItemAttrUseVirtualKey) it->key_vkey = 0;
        if ((A(c, 2) | A(c, 3)) & kMenuItemAttrIgnoreMeta) note_text(it);
        if (A(c, 3) & kMenuItemAttrSeparator) it->dash = 0;
        menu_item_changed(m, it);
        if (m == root || menu_is_top(m)) menu_invalidate_bar();
    }
    R32(c, (uint32_t)item_status(m, it));
}

static void set_enabled(struct menu *m, uint32_t index, int on)
{
    if (!m) return;
    index &= 0xFFFF;
    if (!index) {
        m->enabled = on;
        menu_top_changed(m);
        return;
    }
    struct mitem *it = menu_item(m, index);
    if (!it) return;
    if (on) it->attributes &= ~(uint32_t)kMenuItemAttrDisabled;
    else it->attributes |= kMenuItemAttrDisabled;
    menu_session_note_change(m, it);
    if (menu_is_top(m)) menu_invalidate_bar();
    else menu_mirror_note_change(m);
}

BRIDGE(b_EnableMenuItem) { set_enabled(menu_from_ref(A(c, 0)), A(c, 1), 1); }
BRIDGE(b_DisableMenuItem) { set_enabled(menu_from_ref(A(c, 0)), A(c, 1), 0); }

BRIDGE(b_IsMenuItemEnabled)
{
    MENU(0);
    if (!m) {
        R32(c, 0);
        return;
    }
    if (!(A(c, 1) & 0xFFFF)) {
        R32(c, (uint32_t)(m->enabled != 0));
        return;
    }
    ITEM(1);
    R32(c, it ? (uint32_t)!(menu_item_attributes(it) & kMenuItemAttrDisabled) : 0);
}

static void set_all(struct menu *m, int on)
{
    if (!m) return;
    for (int k = 0; k < m->nitems; ++k) {
        if (on) m->items[k].attributes &= ~(uint32_t)kMenuItemAttrDisabled;
        else m->items[k].attributes |= kMenuItemAttrDisabled;
        menu_session_note_change(m, &m->items[k]);
    }
    if (menu_is_top(m)) menu_invalidate_bar();
    else menu_mirror_note_change(m);
}

BRIDGE(b_EnableAllMenuItems) { set_all(menu_from_ref(A(c, 0)), 1); }
BRIDGE(b_DisableAllMenuItems) { set_all(menu_from_ref(A(c, 0)), 0); }

BRIDGE(b_MenuHasEnabledItems)
{
    MENU(0);
    int any = 0;
    for (int k = 0; m && k < m->nitems && !any; ++k) {
        if (!(m->items[k].attributes & kMenuItemAttrDisabled) && !menu_item_separator(&m->items[k])) any = 1;
    }
    R32(c, (uint32_t)any);
}

static void set_icon_enabled(struct menu *m, uint32_t index, int on)
{
    struct mitem *it = m ? menu_item(m, index) : NULL;
    if (!it) return;
    if (on) it->attributes &= ~(uint32_t)kMenuItemAttrIconDisabled;
    else it->attributes |= kMenuItemAttrIconDisabled;
    menu_session_note_change(m, it);
}

BRIDGE(b_EnableMenuItemIcon) { set_icon_enabled(menu_from_ref(A(c, 0)), A(c, 1), 1); }
BRIDGE(b_DisableMenuItemIcon) { set_icon_enabled(menu_from_ref(A(c, 0)), A(c, 1), 0); }

BRIDGE(b_IsMenuItemIconEnabled)
{
    MENU(0);
    ITEM(1);
    R32(c, it ? (uint32_t)!(it->attributes & kMenuItemAttrIconDisabled) : 0);
}

BRIDGE(b_CheckMenuItem)
{
    MENU(0);
    ITEM(1);
    if (!it) return;
    it->mark = (uint8_t)A(c, 2) ? 0x12 : 0;
    menu_item_changed(m, it);
}

BRIDGE(b_SetItemMark)
{
    MENU(0);
    ITEM(1);
    if (!it) return;
    it->mark = (uint8_t)A(c, 2);
    menu_item_changed(m, it);
}

BRIDGE(b_GetItemMark)
{
    MENU(0);
    ITEM(1);
    if (A(c, 2)) gw16(A(c, 2), it ? it->mark : 0);
}

BRIDGE(b_SetItemStyle)
{
    MENU(0);
    ITEM(1);
    if (!it) return;
    it->style = (uint8_t)A(c, 2);
    menu_item_changed(m, it);
}

BRIDGE(b_GetItemStyle)
{
    MENU(0);
    ITEM(1);
    if (A(c, 2)) gw8(A(c, 2), it ? it->style : 0);
}

BRIDGE(b_SetItemCmd)
{
    MENU(0);
    ITEM(1);
    if (it) set_item_cmd(m, it, (uint8_t)A(c, 2));
}

BRIDGE(b_GetItemCmd)
{
    MENU(0);
    ITEM(1);
    if (A(c, 2)) gw16(A(c, 2), !it ? 0 : it->special ? it->special : it->key);
}

BRIDGE(b_SetItemIcon)
{
    MENU(0);
    ITEM(1);
    if (it) set_item_icon(m, it, (int16_t)A(c, 2));
}

BRIDGE(b_GetItemIcon)
{
    MENU(0);
    ITEM(1);
    if (A(c, 2)) gw16(A(c, 2), it ? (uint16_t)item_icon(it) : 0);
}

BRIDGE(b_SetMenuItemIconHandle)
{
    MENU(0);
    ITEM(1);
    uint8_t type = (uint8_t)A(c, 2);
    int32_t status = item_status(m, it);
    if (status == noErr && type > kMenuIconResourceType) status = paramErr;
    if (status == noErr) {
        icon_retain(type, A(c, 3));
        icon_release(it->icon_type, it->icon_handle);
        it->icon_type = type;
        it->icon_handle = type == kMenuNoIcon ? 0 : A(c, 3);
        menu_item_changed(m, it);
    }
    R32(c, (uint32_t)status);
}

BRIDGE(b_GetMenuItemIconHandle)
{
    MENU(0);
    ITEM(1);
    if (it) {
        if (A(c, 2)) gw8(A(c, 2), it->icon_type);
        if (A(c, 3)) gw32(A(c, 3), it->icon_handle);
    }
    R32(c, (uint32_t)item_status(m, it));
}

BRIDGE(b_SetMenuItemCommandKey)
{
    MENU(0);
    ITEM(1);
    if (it) {
        if ((uint8_t)A(c, 2)) {
            it->vkey = (uint16_t)A(c, 3);
            it->key_vkey = 0;
            it->attributes |= kMenuItemAttrUseVirtualKey;
        } else {
            menu_set_key(it, (uint16_t)A(c, 3));
        }
        menu_item_changed(m, it);
    }
    R32(c, (uint32_t)item_status(m, it));
}

BRIDGE(b_GetMenuItemCommandKey)
{
    MENU(0);
    ITEM(1);
    if (it && A(c, 3)) gw16(A(c, 3), (uint8_t)A(c, 2) ? it->vkey : it->key);
    R32(c, (uint32_t)item_status(m, it));
}

BRIDGE(b_SetMenuItemCommandID)
{
    MENU(0);
    ITEM(1);
    if (it) {
        it->command = A(c, 2);
        m->commands_known = 0;
    }
    R32(c, (uint32_t)item_status(m, it));
}

BRIDGE(b_GetMenuItemCommandID)
{
    MENU(0);
    ITEM(1);
    if (it && A(c, 2)) gw32(A(c, 2), it->command);
    R32(c, (uint32_t)item_status(m, it));
}

BRIDGE(b_SetMenuItemModifiers)
{
    MENU(0);
    ITEM(1);
    if (it) {
        it->modifiers = (uint8_t)A(c, 2);
        menu_item_changed(m, it);
    }
    R32(c, (uint32_t)item_status(m, it));
}

BRIDGE(b_GetMenuItemModifiers)
{
    MENU(0);
    ITEM(1);
    if (it && A(c, 2)) gw8(A(c, 2), it->modifiers);
    R32(c, (uint32_t)item_status(m, it));
}

BRIDGE(b_SetMenuItemKeyGlyph)
{
    MENU(0);
    ITEM(1);
    if (it) {
        it->glyph = (int16_t)A(c, 2);
        menu_item_changed(m, it);
    }
    R32(c, (uint32_t)item_status(m, it));
}

BRIDGE(b_GetMenuItemKeyGlyph)
{
    MENU(0);
    ITEM(1);
    if (it && A(c, 2)) gw16(A(c, 2), (uint16_t)it->glyph);
    R32(c, (uint32_t)item_status(m, it));
}

BRIDGE(b_SetMenuItemIndent)
{
    MENU(0);
    ITEM(1);
    if (it) {
        it->indent = A(c, 2);
        menu_item_changed(m, it);
    }
    R32(c, (uint32_t)item_status(m, it));
}

BRIDGE(b_GetMenuItemIndent)
{
    MENU(0);
    ITEM(1);
    if (it && A(c, 2)) gw32(A(c, 2), it->indent);
    R32(c, (uint32_t)item_status(m, it));
}

BRIDGE(b_SetMenuItemFontID)
{
    MENU(0);
    ITEM(1);
    if (it) {
        it->font_id = (int16_t)A(c, 2);
        menu_item_changed(m, it);
    }
    R32(c, (uint32_t)item_status(m, it));
}

BRIDGE(b_GetMenuItemFontID)
{
    MENU(0);
    ITEM(1);
    if (it && A(c, 2)) gw16(A(c, 2), (uint16_t)it->font_id);
    R32(c, (uint32_t)item_status(m, it));
}

BRIDGE(b_SetMenuItemRefCon)
{
    MENU(0);
    if (m && !(A(c, 1) & 0xFFFF)) {
        m->refcon = A(c, 2);
        R32(c, noErr);
        return;
    }
    ITEM(1);
    if (it) it->refcon = A(c, 2);
    R32(c, (uint32_t)item_status(m, it));
}

BRIDGE(b_GetMenuItemRefCon)
{
    MENU(0);
    if (m && !(A(c, 1) & 0xFFFF)) {
        if (A(c, 2)) gw32(A(c, 2), m->refcon);
        R32(c, noErr);
        return;
    }
    ITEM(1);
    if (it && A(c, 2)) gw32(A(c, 2), it->refcon);
    R32(c, (uint32_t)item_status(m, it));
}

BRIDGE(b_SetMenuItemHierarchicalMenu)
{
    MENU(0);
    ITEM(1);
    int32_t status = item_status(m, it);
    struct menu *sub = A(c, 2) ? menu_from_ref(A(c, 2)) : NULL;
    if (status == noErr && A(c, 2) && !sub) status = menuInvalidErr;
    if (status == noErr) {
        menu_set_submenu(m, it, sub);
        if (m == root) menu_invalidate_bar();
    }
    R32(c, (uint32_t)status);
}

BRIDGE(b_GetMenuItemHierarchicalMenu)
{
    MENU(0);
    ITEM(1);
    int32_t status = item_status(m, it);
    if (status == noErr && A(c, 2)) {
        struct menu *sub = menu_submenu(it);
        gw32(A(c, 2), sub ? sub->ref : 0);
    }
    R32(c, (uint32_t)status);
}

BRIDGE(b_SetMenuItemHierarchicalID)
{
    MENU(0);
    ITEM(1);
    if (it) {
        menu_set_sub_id(it, (int16_t)A(c, 2));
        menu_item_changed(m, it);
    }
    R32(c, (uint32_t)item_status(m, it));
}

BRIDGE(b_GetMenuItemHierarchicalID)
{
    MENU(0);
    ITEM(1);
    if (A(c, 2)) gw16(A(c, 2), it ? (uint16_t)item_sub_id(it) : 0);
    R32(c, (uint32_t)item_status(m, it));
}

BRIDGE(b_CountMenuItemsWithCommandID)
{
    struct menu *start = A(c, 0) ? menu_from_ref(A(c, 0)) : NULL;
    if (A(c, 0) && !start) {
        R32(c, 0);
        return;
    }
    struct command_search s = {A(c, 1), 0, 0, NULL, 0, 1};
    search_command(start, &s);
    R32(c, s.count);
}

BRIDGE(b_GetIndMenuItemWithCommandID)
{
    struct menu *start = A(c, 0) ? menu_from_ref(A(c, 0)) : NULL;
    if (A(c, 0) && !start) {
        R32(c, (uint32_t)menuInvalidErr);
        return;
    }
    struct command_search s = {A(c, 1), A(c, 2), 0, NULL, 0, 1};
    if (!s.nth || !search_command(start, &s)) {
        R32(c, (uint32_t)(s.nth ? menuItemNotFoundErr : paramErr));
        return;
    }
    if (A(c, 3)) gw32(A(c, 3), s.menu->ref);
    if (A(c, 4)) gw16(A(c, 4), (uint16_t)s.index);
    R32(c, noErr);
}

static struct mitem *command_item(struct gcall *c, struct menu **out)
{
    struct menu *start = A(c, 0) ? menu_from_ref(A(c, 0)) : NULL;
    if (A(c, 0) && !start) return NULL;
    return first_with_command(start, A(c, 1), out);
}

BRIDGE(b_EnableMenuCommand)
{
    struct menu *m = NULL;
    struct mitem *it = command_item(c, &m);
    if (it) set_enabled(m, (uint32_t)(it - m->items) + 1, 1);
}

BRIDGE(b_DisableMenuCommand)
{
    struct menu *m = NULL;
    struct mitem *it = command_item(c, &m);
    if (it) set_enabled(m, (uint32_t)(it - m->items) + 1, 0);
}

BRIDGE(b_IsMenuCommandEnabled)
{
    struct menu *m = NULL;
    struct mitem *it = command_item(c, &m);
    R32(c, it ? (uint32_t)!(menu_item_attributes(it) & kMenuItemAttrDisabled) : 0);
}

BRIDGE(b_SetMenuCommandMark)
{
    struct menu *m = NULL;
    struct mitem *it = command_item(c, &m);
    if (it) {
        it->mark = (uint8_t)A(c, 2);
        menu_item_changed(m, it);
    }
    R32(c, noErr);
}

BRIDGE(b_GetMenuCommandMark)
{
    struct menu *m = NULL;
    struct mitem *it = command_item(c, &m);
    if (it && A(c, 2)) gw16(A(c, 2), it->mark);
    R32(c, noErr);
}

static int prop_list(struct menu *m, uint32_t index, struct property ***list, int **n)
{
    if (!m) return menuInvalidErr;
    if (!(index & 0xFFFF)) {
        *list = &m->props;
        *n = &m->nprops;
        return noErr;
    }
    struct mitem *it = menu_item(m, index);
    if (!it) return paramErr;
    *list = &it->props;
    *n = &it->nprops;
    return noErr;
}

static int32_t get_property(struct menu *m, uint32_t index, uint32_t creator, uint32_t tag, uint32_t size, uint32_t actual,
                            uint32_t buffer)
{
    struct property **list;
    int *n;
    int32_t status = prop_list(m, index, &list, &n);
    if (status != noErr) return status;
    struct property *p = prop_find(*list, *n, creator, tag);
    if (!p) return menuPropertyNotFoundErr;
    if (actual) gw32(actual, p->size);
    if (buffer) memcpy(gp(buffer), p->bytes, size < p->size ? size : p->size);
    return noErr;
}

static int32_t get_property_size(struct menu *m, uint32_t index, uint32_t creator, uint32_t tag, uint32_t out)
{
    struct property **list;
    int *n;
    int32_t status = prop_list(m, index, &list, &n);
    if (status != noErr) return status;
    struct property *p = prop_find(*list, *n, creator, tag);
    if (!p) return menuPropertyNotFoundErr;
    if (out) gw32(out, p->size);
    return noErr;
}

static int32_t set_property(struct menu *m, uint32_t index, uint32_t creator, uint32_t tag, uint32_t size, uint32_t data)
{
    struct property **list;
    int *n;
    int32_t status = prop_list(m, index, &list, &n);
    if (status != noErr) return status;
    prop_set(list, n, creator, tag, size, data ? gp(data) : NULL);
    return noErr;
}

static int32_t remove_property(struct menu *m, uint32_t index, uint32_t creator, uint32_t tag)
{
    struct property **list;
    int *n;
    int32_t status = prop_list(m, index, &list, &n);
    if (status != noErr) return status;
    return prop_remove(list, n, creator, tag) ? noErr : menuPropertyNotFoundErr;
}

BRIDGE(b_GetMenuItemProperty)
{
    R32(c, (uint32_t)get_property(menu_from_ref(A(c, 0)), A(c, 1), A(c, 2), A(c, 3), A(c, 4), A(c, 5), A(c, 6)));
}

BRIDGE(b_GetMenuItemPropertySize)
{
    R32(c, (uint32_t)get_property_size(menu_from_ref(A(c, 0)), A(c, 1), A(c, 2), A(c, 3), A(c, 4)));
}

BRIDGE(b_SetMenuItemProperty)
{
    R32(c, (uint32_t)set_property(menu_from_ref(A(c, 0)), A(c, 1), A(c, 2), A(c, 3), A(c, 4), A(c, 5)));
}

BRIDGE(b_RemoveMenuItemProperty)
{
    R32(c, (uint32_t)remove_property(menu_from_ref(A(c, 0)), A(c, 1), A(c, 2), A(c, 3)));
}

BRIDGE(b_GetMenuItemPropertyAttributes)
{
    struct property **list;
    int *n;
    int32_t status = prop_list(menu_from_ref(A(c, 0)), A(c, 1), &list, &n);
    struct property *p = status == noErr ? prop_find(*list, *n, A(c, 2), A(c, 3)) : NULL;
    if (status == noErr && !p) status = menuPropertyNotFoundErr;
    if (p && A(c, 4)) gw32(A(c, 4), p->attributes);
    R32(c, (uint32_t)status);
}

BRIDGE(b_ChangeMenuItemPropertyAttributes)
{
    struct property **list;
    int *n;
    int32_t status = prop_list(menu_from_ref(A(c, 0)), A(c, 1), &list, &n);
    struct property *p = status == noErr ? prop_find(*list, *n, A(c, 2), A(c, 3)) : NULL;
    if (status == noErr && !p) status = menuPropertyNotFoundErr;
    if (p) {
        p->attributes |= A(c, 4);
        p->attributes &= ~A(c, 5);
    }
    R32(c, (uint32_t)status);
}

static int32_t command_target(struct gcall *c, struct menu **m, uint32_t *index)
{
    struct menu *found = NULL;
    struct mitem *it = command_item(c, &found);
    if (!it) return menuItemNotFoundErr;
    *m = found;
    *index = (uint32_t)(it - found->items) + 1;
    return noErr;
}

BRIDGE(b_GetMenuCommandProperty)
{
    struct menu *m;
    uint32_t index;
    int32_t status = command_target(c, &m, &index);
    if (status == noErr) status = get_property(m, index, A(c, 2), A(c, 3), A(c, 4), A(c, 5), A(c, 6));
    R32(c, (uint32_t)status);
}

BRIDGE(b_GetMenuCommandPropertySize)
{
    struct menu *m;
    uint32_t index;
    int32_t status = command_target(c, &m, &index);
    if (status == noErr) status = get_property_size(m, index, A(c, 2), A(c, 3), A(c, 4));
    R32(c, (uint32_t)status);
}

BRIDGE(b_SetMenuCommandProperty)
{
    struct menu *m;
    uint32_t index;
    int32_t status = command_target(c, &m, &index);
    if (status == noErr) status = set_property(m, index, A(c, 2), A(c, 3), A(c, 4), A(c, 5));
    R32(c, (uint32_t)status);
}

BRIDGE(b_RemoveMenuCommandProperty)
{
    struct menu *m;
    uint32_t index;
    int32_t status = command_target(c, &m, &index);
    if (status == noErr) status = remove_property(m, index, A(c, 2), A(c, 3));
    R32(c, (uint32_t)status);
}

enum {
    D_TEXT = 1 << 0, D_MARK = 1 << 1, D_CMDKEY = 1 << 2, D_GLYPH = 1 << 3, D_MODIFIERS = 1 << 4, D_STYLE = 1 << 5,
    D_ENABLED = 1 << 6, D_ICONENABLED = 1 << 7, D_ICONID = 1 << 8, D_ICONHANDLE = 1 << 9, D_COMMAND = 1 << 10,
    D_ENCODING = 1 << 11, D_SUBID = 1 << 12, D_SUBHANDLE = 1 << 13, D_FONTID = 1 << 14, D_REFCON = 1 << 15,
    D_ATTRIBUTES = 1 << 16, D_CFSTRING = 1 << 17, D_PROPERTIES = 1 << 18, D_INDENT = 1 << 19, D_VKEY = 1 << 20,
    D_ATTRIBUTED = 1 << 21, D_FONT = 1 << 22, D_ALL = (1 << 23) - 1,
    D_MENU_FLAGS = D_TEXT | D_CFSTRING | D_ENABLED | D_REFCON | D_ATTRIBUTES | D_PROPERTIES | D_FONT,
};

static int32_t data_target(struct gcall *c, struct menu **m, uint32_t *index)
{
    struct menu *start = menu_from_ref(A(c, 0));
    if ((uint8_t)A(c, 2)) {
        if (A(c, 0) && !start) return menuInvalidErr;
        struct menu *found = NULL;
        struct mitem *it = first_with_command(start, A(c, 1), &found);
        if (!it) return menuItemNotFoundErr;
        *m = found;
        *index = (uint32_t)(it - found->items) + 1;
        return noErr;
    }
    if (!start) return menuInvalidErr;
    *m = start;
    *index = A(c, 1);
    if (*index && !menu_item(start, *index)) return menuItemNotFoundErr;
    return noErr;
}

static void properties_to_collection(struct property *list, int n, uint32_t collection)
{
    for (int k = 0; k < n; ++k) {
        uint32_t data = gmalloc(list[k].size ? list[k].size : 1);
        memcpy(gp(data), list[k].bytes, list[k].size);
        uint32_t args[5] = {collection, list[k].creator, list[k].tag, list[k].size, data};
        guest_call("_AddCollectionItem", args, 5);
        gfree(data);
    }
}

static void properties_from_collection(struct property **list, int *n, uint32_t collection)
{
    uint32_t count = guest_call("_CountCollectionItems", &collection, 1);
    uint32_t info = gcalloc(1, 16);
    for (uint32_t k = 1; k <= count; ++k) {
        uint32_t args[6] = {collection, k, info, info + 4, info + 8, 0};
        if (guest_call("_GetIndexedCollectionItemInfo", args, 6) != noErr) continue;
        uint32_t size = gr32(info + 8);
        uint32_t data = gmalloc(size ? size : 1);
        gw32(info + 12, size);
        uint32_t get[4] = {collection, k, info + 12, data};
        if (guest_call("_GetIndexedCollectionItem", get, 4) == noErr)
            prop_set(list, n, gr32(info), gr32(info + 4), size, gp(data));
        gfree(data);
    }
    gfree(info);
}

static uint64_t data_flags(uint32_t index) { return index ? D_ALL : D_MENU_FLAGS; }

static void copy_field(uint64_t *which, uint32_t flag, uint32_t at, int size, uint32_t value)
{
    if (!(*which & flag)) return;
    if (!value) *which &= ~(uint64_t)flag;
    if (size == 1) gw8(at, (uint8_t)value);
    else if (size == 2) gw16(at, (uint16_t)value);
    else gw32(at, value);
}

BRIDGE(b_CopyMenuItemData)
{
    struct menu *m = NULL;
    uint32_t index = 0;
    uint32_t d = A(c, 3);
    int32_t status = data_target(c, &m, &index);
    if (status != noErr || !d) {
        R32(c, (uint32_t)(status != noErr ? status : paramErr));
        return;
    }
    uint64_t which = gr64(d) & (data_flags(index) | D_VKEY);
    struct mitem *it = index ? menu_item(m, index) : NULL;
    CFStringRef text = it ? menu_copy_item_text(m, it) : CFStringCreateCopy(NULL, m->title);
    if (which & D_CFSTRING) which &= ~(uint64_t)D_TEXT;
    if ((which & D_TEXT) && gr32(d + 8)) to_pascal(text, it ? it->encoding : CURRENT_SCRIPT, gp(gr32(d + 8)));
    if (which & D_CFSTRING) gw32(d + 66, s32_cf_to_guest(CFStringCreateCopy(NULL, text)));
    CFRelease(text);
    if (which & D_ENABLED) gw8(d + 25, it ? !(menu_item_attributes(it) & kMenuItemAttrDisabled) : (uint8_t)(m->enabled != 0));
    if (which & D_ATTRIBUTES) gw32(d + 62, it ? menu_item_attributes(it) : m->attributes);
    if (which & D_VKEY) gw16(d + 78, it && (it->attributes & kMenuItemAttrUseVirtualKey) ? it->vkey : 0);
    int nprops = it ? it->nprops : m->nprops;
    if (!nprops) which &= ~(uint64_t)D_PROPERTIES;
    if (which & D_PROPERTIES) {
        uint32_t collection = gr32(d + 70);
        if (!collection) {
            collection = guest_call("_NewCollection", NULL, 0);
            gw32(d + 70, collection);
        }
        if (collection) properties_to_collection(it ? it->props : m->props, nprops, collection);
    }
    CTFontRef font = it ? it->font : m->font;
    copy_field(&which, D_FONT, d + 84, 4, font && (which & D_FONT) ? s32_cf_to_guest(CFRetain(font)) : 0);
    copy_field(&which, D_REFCON, d + 58, 4, it ? it->refcon : m->refcon);
    if (it) {
        struct menu *sub = menu_submenu(it);
        copy_field(&which, D_MARK, d + 12, 2, it->special == hMenuCmd ? 0 : it->mark);
        copy_field(&which, D_CMDKEY, d + 14, 2, it->key);
        copy_field(&which, D_GLYPH, d + 16, 4, (uint16_t)it->glyph);
        copy_field(&which, D_MODIFIERS, d + 20, 4, it->modifiers);
        copy_field(&which, D_STYLE, d + 24, 1, it->style);
        if (which & D_ICONENABLED) gw8(d + 26, !(it->attributes & kMenuItemAttrIconDisabled));
        copy_field(&which, D_ICONID, d + 28, 4, (uint32_t)(int32_t)item_icon(it));
        if (which & D_ICONHANDLE) gw32(d + 32, it->icon_type);
        copy_field(&which, D_ICONHANDLE, d + 36, 4, it->icon_type ? it->icon_handle : 0);
        copy_field(&which, D_COMMAND, d + 40, 4, it->command);
        if (which & D_ENCODING) gw32(d + 44, it->encoding);
        copy_field(&which, D_SUBID, d + 48, 2, (uint16_t)item_sub_id(it));
        copy_field(&which, D_SUBHANDLE, d + 50, 4, sub ? sub->ref : 0);
        copy_field(&which, D_FONTID, d + 54, 4, (uint32_t)(int32_t)it->font_id);
        copy_field(&which, D_INDENT, d + 74, 4, it->indent);
        copy_field(&which, D_ATTRIBUTED, d + 80, 4,
                   it->attributed && (which & D_ATTRIBUTED) ? s32_cf_to_guest(CFAttributedStringCreateCopy(NULL, it->attributed)) : 0);
    }
    gw64(d, which);
    R32(c, noErr);
}

BRIDGE(b_SetMenuItemData)
{
    struct menu *m = NULL;
    uint32_t index = 0;
    uint32_t d = A(c, 3);
    int32_t status = data_target(c, &m, &index);
    if (status != noErr || !d) {
        R32(c, (uint32_t)(status != noErr ? status : paramErr));
        return;
    }
    uint64_t which = gr64(d);
    struct mitem *it = index ? menu_item(m, index) : NULL;
    if (which & D_TEXT) {
        CFStringRef s = from_pascal(gr32(d + 8) ? gp(gr32(d + 8)) : NULL, it ? it->encoding : kTextEncodingMacRoman);
        if (it) {
            take_text(it, s);
            it->pstring = 1;
        } else {
            menu_set_title(m, s);
            CFRelease(s);
        }
    }
    if (which & D_CFSTRING) {
        CFStringRef s = (CFStringRef)s32_cf_from_guest(gr32(d + 66));
        if (s && CFGetTypeID(s) == CFStringGetTypeID()) {
            if (it) {
                take_text(it, CFStringCreateCopy(NULL, s));
                it->pstring = 0;
            } else {
                menu_set_title(m, s);
            }
        }
    }
    if (which & D_ENABLED) set_enabled(m, index, gr8(d + 25) != 0);
    if (which & D_REFCON) {
        if (it) it->refcon = gr32(d + 58);
        else m->refcon = gr32(d + 58);
    }
    if (which & D_ATTRIBUTES) {
        if (it) {
            it->attributes = gr32(d + 62);
            note_text(it);
        } else m->attributes = gr32(d + 62);
    }
    if (which & D_PROPERTIES) {
        uint32_t collection = gr32(d + 70);
        if (collection) {
            if (it) properties_from_collection(&it->props, &it->nprops, collection);
            else properties_from_collection(&m->props, &m->nprops, collection);
        }
    }
    if (which & D_FONT) {
        CTFontRef font = (CTFontRef)s32_cf_from_guest(gr32(d + 84));
        if (it) replace_cf((CFTypeRef *)&it->font, font);
        else replace_cf((CFTypeRef *)&m->font, font);
    }
    if (it) {
        if (which & D_MARK) it->mark = (uint8_t)gr16(d + 12);
        if (which & D_CMDKEY) {
            it->key = gr16(d + 14);
            it->special = 0;
        }
        if (which & D_GLYPH) it->glyph = (int16_t)gr32(d + 16);
        if (which & D_MODIFIERS) it->modifiers = (uint8_t)gr32(d + 20);
        if (which & D_STYLE) it->style = gr8(d + 24);
        if (which & D_ICONENABLED) {
            if (gr8(d + 26)) it->attributes &= ~(uint32_t)kMenuItemAttrIconDisabled;
            else it->attributes |= kMenuItemAttrIconDisabled;
        }
        if (which & D_ICONID) set_item_icon(m, it, (int16_t)gr32(d + 28));
        if (which & D_ICONHANDLE) {
            uint8_t type = (uint8_t)gr32(d + 32);
            if (type <= kMenuIconResourceType) {
                icon_retain(type, gr32(d + 36));
                icon_release(it->icon_type, it->icon_handle);
                it->icon_type = type;
                it->icon_handle = gr32(d + 36);
            }
        }
        if (which & D_COMMAND) {
            it->command = gr32(d + 40);
            m->commands_known = 0;
        }
        if (which & D_ENCODING) it->encoding = gr32(d + 44);
        if (which & D_SUBID) {
            menu_set_sub_id(it, (int16_t)gr16(d + 48));
        }
        if (which & D_SUBHANDLE) menu_set_submenu(m, it, menu_from_ref(gr32(d + 50)));
        if (which & D_FONTID) it->font_id = (int16_t)gr32(d + 54);
        if (which & D_INDENT) it->indent = gr32(d + 74);
        if (which & D_VKEY) {
            it->vkey = gr16(d + 78);
            it->key_vkey = 0;
            it->attributes |= kMenuItemAttrUseVirtualKey;
        }
        if (which & D_ATTRIBUTED) {
            CFAttributedStringRef s = (CFAttributedStringRef)s32_cf_from_guest(gr32(d + 80));
            CFAttributedStringRef copy = s ? CFAttributedStringCreateCopy(NULL, s) : NULL;
            if (it->attributed) CFRelease(it->attributed);
            it->attributed = copy;
        }
        menu_item_changed(m, it);
    } else {
        menu_top_changed(m);
    }
    R32(c, noErr);
}

BRIDGE(b_GetMenu)
{
    ensure_menus();
    struct menu *m = menu_from_resource((int16_t)A(c, 0));
    R32(c, m ? m->ref : 0);
}

BRIDGE(b_GetNewMBar)
{
    ensure_menus();
    uint32_t h = carbon_get_resource('MBAR', (int16_t)A(c, 0));
    if (!h || !gr32(h) || s32_handle_size(h) < 2) {
        R32(c, 0);
        return;
    }
    const uint8_t *p = gp(gr32(h));
    int16_t count = rd16(p);
    if (count < 0 || (uint32_t)(2 + 2 * count) > s32_handle_size(h)) {
        R32(c, 0);
        return;
    }
    int16_t *ids = calloc((size_t)count + 1, sizeof(*ids));
    for (int k = 0; k < count; ++k) ids[k] = rd16(p + 2 + 2 * k);
    struct menu **made = calloc((size_t)count + 1, sizeof(*made));
    int n = 0;
    for (int k = 0; k < count; ++k) {
        struct menu *m = menu_from_resource(ids[k]);
        if (m) made[n++] = m;
    }
    R32(c, menu_bar_handle(made, n));
    free(made);
    free(ids);
}

BRIDGE(b_GetMenuBar) { R32(c, current_bar_handle()); }
BRIDGE(b_SetMenuBar) { menu_set_bar(A(c, 0)); }

void menu_dispose_bar_handle(uint32_t h)
{
    if (bar_retain_all(h, 0) == noErr) s32_handle_dispose(h);
}

BRIDGE(b_DuplicateMenuBar)
{
    uint32_t h = A(c, 0);
    if (!A(c, 1) || bar_retain_all(h, 1) != noErr) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    uint32_t size = s32_handle_size(h);
    uint32_t copy = s32_handle_new(size, 0);
    memcpy(gp(gr32(copy)), gp(gr32(h)), size);
    gw32(A(c, 1), copy);
    R32(c, noErr);
}

BRIDGE(b_DisposeMenuBar)
{
    uint32_t h = A(c, 0);
    if (bar_retain_all(h, 0) != noErr) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    s32_handle_dispose(h);
    R32(c, noErr);
}

BRIDGE(b_InsertMenu)
{
    MENU(0);
    if (m) menu_insert(m, (int16_t)A(c, 1));
}

BRIDGE(b_DeleteMenu) { delete_menu((int16_t)A(c, 0)); }

uint32_t s32_handle_from_bytes(const void *bytes, uint32_t size);

enum { COLOR_ENTRY = 30, LAST_COLOR_ENTRY = -99 };

static uint32_t menu_colors;

static uint8_t *color_entries(int *count)
{
    if (!menu_colors) {
        int16_t last[COLOR_ENTRY / 2] = {LAST_COLOR_ENTRY};
        menu_colors = s32_handle_from_bytes(last, sizeof(last));
    }
    *count = menu_colors ? (int)(s32_handle_size(menu_colors) / COLOR_ENTRY) - 1 : 0;
    return menu_colors ? g2h(gr32(menu_colors)) : NULL;
}

static int color_index(int16_t menu, int16_t item)
{
    int count;
    const uint8_t *entries = color_entries(&count);
    for (int k = 0; k < count; ++k) {
        int16_t id[2];
        memcpy(id, entries + k * COLOR_ENTRY, 4);
        if (id[0] == menu && id[1] == item) return k;
    }
    return -1;
}

BRIDGE(b_GetMCInfo)
{
    int count;
    const uint8_t *entries = color_entries(&count);
    R32(c, entries ? s32_handle_from_bytes(entries, (uint32_t)(count + 1) * COLOR_ENTRY) : 0);
}

BRIDGE(b_GetMCEntry)
{
    int k = color_index((int16_t)A(c, 0), (int16_t)A(c, 1));
    R32(c, k < 0 ? 0 : gr32(menu_colors) + (uint32_t)k * COLOR_ENTRY);
}

static void set_color_entry(const uint8_t *entry)
{
    int16_t id[2];
    memcpy(id, entry, 4);
    int k = color_index(id[0], id[1]), count;
    if (k < 0) {
        color_entries(&k);
        if (!menu_colors || s32_handle_resize(menu_colors, (uint32_t)(k + 2) * COLOR_ENTRY) != noErr) return;
        uint8_t *entries = color_entries(&count);
        memmove(entries + (k + 1) * COLOR_ENTRY, entries + k * COLOR_ENTRY, COLOR_ENTRY);
    }
    memcpy((uint8_t *)g2h(gr32(menu_colors)) + k * COLOR_ENTRY, entry, COLOR_ENTRY);
}

BRIDGE(b_SetMCEntries)
{
    for (int k = 0; A(c, 1) && k < (int16_t)A(c, 0); ++k) {
        uint8_t entry[COLOR_ENTRY];
        memcpy(entry, g2h(A(c, 1) + (uint32_t)k * COLOR_ENTRY), sizeof(entry));
        set_color_entry(entry);
    }
}

BRIDGE(b_DeleteMCEntries)
{
    int k = color_index((int16_t)A(c, 0), (int16_t)A(c, 1)), count;
    if (k < 0) return;
    uint8_t *entries = color_entries(&count);
    memmove(entries + k * COLOR_ENTRY, entries + (k + 1) * COLOR_ENTRY, (size_t)(count - k) * COLOR_ENTRY);
    s32_handle_resize(menu_colors, (uint32_t)count * COLOR_ENTRY);
}

BRIDGE(b_SetMCInfo)
{
    uint32_t h = A(c, 0);
    if (!h || !gr32(h) || s32_handle_size(h) < COLOR_ENTRY) return;
    if (menu_colors) s32_handle_dispose(menu_colors);
    menu_colors = s32_handle_from_bytes(g2h(gr32(h)), s32_handle_size(h) / COLOR_ENTRY * COLOR_ENTRY);
}

BRIDGE(b_DisposeMCInfo)
{
    if (A(c, 0) && A(c, 0) != menu_colors) s32_handle_dispose(A(c, 0));
}
BRIDGE(b_ClearMenuBar) { clear_menu_bar(); }

BRIDGE(b_GetMenuHandle)
{
    struct menu *m = menu_handle((int16_t)A(c, 0));
    R32(c, m ? m->ref : 0);
}

BRIDGE(b_AcquireRootMenu)
{
    ensure_menus();
    menu_retain(root);
    R32(c, root->ref);
}

BRIDGE(b_SetRootMenu)
{
    ensure_menus();
    MENU(0);
    if (!m) {
        R32(c, (uint32_t)menuInvalidErr);
        return;
    }
    menu_retain(m);
    struct menu *old = root;
    root = m;
    menu_release(old);
    menu_invalidate_bar();
    R32(c, noErr);
}

int carbon_menu_bar_height(void) { return menu_bar_visible() ? menu_bar_height() : 0; }

BRIDGE(b_GetMBarHeight) { R32(c, (uint32_t)(int32_t)carbon_menu_bar_height()); }

BRIDGE(b_IsMenuBarInvalid)
{
    ensure_menus();
    struct menu *m = A(c, 0) ? menu_from_ref(A(c, 0)) : root;
    R32(c, m ? (uint32_t)(m->bar_invalid != 0) : 0);
}

int32_t menu_track_builtin(struct menu *m, uint32_t event);

int32_t menu_help_builtin(struct menu *m, uint32_t event);
void menu_help_register(void);
void menu_extra_register(void);
void menu_defs_register(void);

int32_t menu_builtin_event(struct menu *m, uint32_t event)
{
    int32_t status = menu_track_builtin(m, event);
    return status != eventNotHandledErr ? status : menu_help_builtin(m, event);
}

static const struct bridge_def defs[] = {
    BFN("_CreateNewMenu", b_CreateNewMenu),
    BFN("_NewMenu", b_NewMenu),
    BFN("_DisposeMenu", b_ReleaseMenu),
    BFN("_ReleaseMenu", b_ReleaseMenu),
    BFN("_RetainMenu", b_RetainMenu),
    BFN("_GetMenuRetainCount", b_GetMenuRetainCount),
    BFN("_IsValidMenu", b_IsValidMenu),
    BFN("_GetMenuEventTarget", b_GetMenuEventTarget),
    BFN("_DuplicateMenu", b_DuplicateMenu),
    BFN("_GetMenuID", b_GetMenuID),
    BFN("_SetMenuID", b_SetMenuID),
    BFN("_GetMenuWidth", b_GetMenuWidth),
    BFN("_GetMenuHeight", b_GetMenuHeight),
    BFN("_SetMenuWidth", b_SetMenuWidth),
    BFN("_SetMenuHeight", b_SetMenuHeight),
    BFN("_CalcMenuSize", b_CalcMenuSize),
    BFN("_InvalidateMenuSize", b_InvalidateMenuSize),
    BFN("_IsMenuSizeInvalid", b_IsMenuSizeInvalid),
    BFN("_CountMenuItems", b_CountMenuItems),
    BFN("_GetMenuFont", b_GetMenuFont),
    BFN("_SetMenuFont", b_SetMenuFont),
    BFN("_GetMenuExcludesMarkColumn", b_GetMenuExcludesMarkColumn),
    BFN("_SetMenuExcludesMarkColumn", b_SetMenuExcludesMarkColumn),
    BFN("_GetMenuAttributes", b_GetMenuAttributes),
    BFN("_ChangeMenuAttributes", b_ChangeMenuAttributes),
    BFN("_CopyMenuTitleAsCFString", b_CopyMenuTitleAsCFString),
    BFN("_SetMenuTitleWithCFString", b_SetMenuTitleWithCFString),
    BFN("_SetMenuTitle", b_SetMenuTitle),
    BFN("_GetMenuTitle", b_GetMenuTitle),
    BFN("_SetMenuTitleIcon", b_SetMenuTitleIcon),
    BFN("_GetMenuTitleIcon", b_GetMenuTitleIcon),
    BFN("_HIMenuSetFont", b_HIMenuSetFont),
    BFN("_HIMenuCopyFont", b_HIMenuCopyFont),
    BFN("_HIMenuCopyParents", b_HIMenuCopyParents),
    BFN("_AppendMenuItemTextWithCFString", b_AppendMenuItemTextWithCFString),
    BFN("_InsertMenuItemTextWithCFString", b_InsertMenuItemTextWithCFString),
    BFN("_AppendMenuItemText", b_AppendMenuItemText),
    BFN("_InsertMenuItemText", b_InsertMenuItemText),
    BFN("_AppendMenu", b_AppendMenu),
    BFN("_InsertMenuItem", b_InsertMenuItem),
    BFN("_DeleteMenuItem", b_DeleteMenuItem),
    BFN("_DeleteMenuItems", b_DeleteMenuItems),
    BFN("_CopyMenuItems", b_CopyMenuItems),
    BFN("_SetMenuItemText", b_SetMenuItemText),
    BFN("_GetMenuItemText", b_GetMenuItemText),
    BFN("_SetMenuItemTextWithCFString", b_SetMenuItemTextWithCFString),
    BFN("_CopyMenuItemTextAsCFString", b_CopyMenuItemTextAsCFString),
    BFN("_HIMenuSetAttributedItemText", b_HIMenuSetAttributedItemText),
    BFN("_HIMenuCopyAttributedItemText", b_HIMenuCopyAttributedItemText),
    BFN("_SetMenuItemTextEncoding", b_SetMenuItemTextEncoding),
    BFN("_GetMenuItemTextEncoding", b_GetMenuItemTextEncoding),
    BFN("_GetMenuItemAttributes", b_GetMenuItemAttributes),
    BFN("_ChangeMenuItemAttributes", b_ChangeMenuItemAttributes),
    BFN("_EnableMenuItem", b_EnableMenuItem),
    BFN("_DisableMenuItem", b_DisableMenuItem),
    BFN("_IsMenuItemEnabled", b_IsMenuItemEnabled),
    BFN("_EnableAllMenuItems", b_EnableAllMenuItems),
    BFN("_DisableAllMenuItems", b_DisableAllMenuItems),
    BFN("_MenuHasEnabledItems", b_MenuHasEnabledItems),
    BFN("_EnableMenuItemIcon", b_EnableMenuItemIcon),
    BFN("_DisableMenuItemIcon", b_DisableMenuItemIcon),
    BFN("_IsMenuItemIconEnabled", b_IsMenuItemIconEnabled),
    BFN("_CheckMenuItem", b_CheckMenuItem),
    BFN("_SetItemMark", b_SetItemMark),
    BFN("_GetItemMark", b_GetItemMark),
    BFN("_SetItemStyle", b_SetItemStyle),
    BFN("_GetItemStyle", b_GetItemStyle),
    BFN("_SetItemCmd", b_SetItemCmd),
    BFN("_GetItemCmd", b_GetItemCmd),
    BFN("_SetItemIcon", b_SetItemIcon),
    BFN("_GetItemIcon", b_GetItemIcon),
    BFN("_SetMenuItemIconHandle", b_SetMenuItemIconHandle),
    BFN("_GetMenuItemIconHandle", b_GetMenuItemIconHandle),
    BFN("_SetMenuItemCommandKey", b_SetMenuItemCommandKey),
    BFN("_GetMenuItemCommandKey", b_GetMenuItemCommandKey),
    BFN("_SetMenuItemCommandID", b_SetMenuItemCommandID),
    BFN("_GetMenuItemCommandID", b_GetMenuItemCommandID),
    BFN("_SetMenuItemModifiers", b_SetMenuItemModifiers),
    BFN("_GetMenuItemModifiers", b_GetMenuItemModifiers),
    BFN("_SetMenuItemKeyGlyph", b_SetMenuItemKeyGlyph),
    BFN("_GetMenuItemKeyGlyph", b_GetMenuItemKeyGlyph),
    BFN("_SetMenuItemIndent", b_SetMenuItemIndent),
    BFN("_GetMenuItemIndent", b_GetMenuItemIndent),
    BFN("_SetMenuItemFontID", b_SetMenuItemFontID),
    BFN("_GetMenuItemFontID", b_GetMenuItemFontID),
    BFN("_SetMenuItemRefCon", b_SetMenuItemRefCon),
    BFN("_GetMenuItemRefCon", b_GetMenuItemRefCon),
    BFN("_SetMenuItemHierarchicalMenu", b_SetMenuItemHierarchicalMenu),
    BFN("_GetMenuItemHierarchicalMenu", b_GetMenuItemHierarchicalMenu),
    BFN("_SetMenuItemHierarchicalID", b_SetMenuItemHierarchicalID),
    BFN("_GetMenuItemHierarchicalID", b_GetMenuItemHierarchicalID),
    BFN("_CountMenuItemsWithCommandID", b_CountMenuItemsWithCommandID),
    BFN("_GetIndMenuItemWithCommandID", b_GetIndMenuItemWithCommandID),
    BFN("_EnableMenuCommand", b_EnableMenuCommand),
    BFN("_DisableMenuCommand", b_DisableMenuCommand),
    BFN("_IsMenuCommandEnabled", b_IsMenuCommandEnabled),
    BFN("_SetMenuCommandMark", b_SetMenuCommandMark),
    BFN("_GetMenuCommandMark", b_GetMenuCommandMark),
    BFN("_GetMenuCommandProperty", b_GetMenuCommandProperty),
    BFN("_GetMenuCommandPropertySize", b_GetMenuCommandPropertySize),
    BFN("_SetMenuCommandProperty", b_SetMenuCommandProperty),
    BFN("_RemoveMenuCommandProperty", b_RemoveMenuCommandProperty),
    BFN("_GetMenuItemProperty", b_GetMenuItemProperty),
    BFN("_GetMenuItemPropertySize", b_GetMenuItemPropertySize),
    BFN("_SetMenuItemProperty", b_SetMenuItemProperty),
    BFN("_RemoveMenuItemProperty", b_RemoveMenuItemProperty),
    BFN("_GetMenuItemPropertyAttributes", b_GetMenuItemPropertyAttributes),
    BFN("_ChangeMenuItemPropertyAttributes", b_ChangeMenuItemPropertyAttributes),
    BFN("_CopyMenuItemData", b_CopyMenuItemData),
    BFN("_SetMenuItemData", b_SetMenuItemData),
    BFN("_GetMenu", b_GetMenu),
    BFN("_GetNewMBar", b_GetNewMBar),
    BFN("_GetMenuBar", b_GetMenuBar),
    BFN("_SetMenuBar", b_SetMenuBar),
    BFN("_DuplicateMenuBar", b_DuplicateMenuBar),
    BFN("_DisposeMenuBar", b_DisposeMenuBar),
    BFN("_InsertMenu", b_InsertMenu),
    BFN("_DeleteMenu", b_DeleteMenu),
    BFN("_ClearMenuBar", b_ClearMenuBar),
    BFN("_GetMenuHandle", b_GetMenuHandle),
    BFN("_AcquireRootMenu", b_AcquireRootMenu),
    BFN("_SetRootMenu", b_SetRootMenu),
    BFN("_GetMBarHeight", b_GetMBarHeight),
    BFN("_IsMenuBarInvalid", b_IsMenuBarInvalid),
    BFN("_GetMCInfo", b_GetMCInfo),
    BFN("_GetMCEntry", b_GetMCEntry),
    BFN("_SetMCInfo", b_SetMCInfo),
    BFN("_SetMCEntries", b_SetMCEntries),
    BFN("_DeleteMCEntries", b_DeleteMCEntries),
    BFN("_DisposeMCInfo", b_DisposeMCInfo),
};

void bridge_carbon_menus_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
    menu_track_register();
    menu_help_register();
    menu_extra_register();
    menu_cocoa_register();
    menu_defs_register();
}
