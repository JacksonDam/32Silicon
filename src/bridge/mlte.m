#import "mlte.h"

#include "carbon_files.h"
#include "fonts.h"
#include "../log.h"

#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <sys/stat.h>
#include <unistd.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"



enum {
    TAG_LNDR = 'lndr', TAG_JUST = 'just', TAG_IOPV = 'iopv', TAG_SLST = 'slst', TAG_INST = 'inst', TAG_WWRS = 'wwrs',
    TAG_AUIN = 'auin', TAG_TABS = 'tabs', TAG_RFCN = 'rfcn', TAG_MARG = 'marg', TAG_FLAT = 'flat', TAG_FSUB = 'fSub',
    TAG_NUIO = 'nuio', TAG_CBCB = 'cbcb', TAG_DSLN = 'dsln', TAG_DRAG = 'drag', TAG_UNDO = 'undo', TAG_VISB = 'visb',
    TAG_SBEV = 'sbev', TAG_KBSY = 'kbsy', TAG_DCRT = 'dcrt',
    A_FONT = 'font', A_FNTN = 'fntn', A_SIZE = 'size', A_FACE = 'face', A_KLOR = 'klor', A_ENCD = 'encd', A_URLA = 'urla',
    A_ATFE = 'atfe', A_ATVA = 'atva', A_ASTL = 'astl',
    U_LINE_DIR = 3, U_JUST_FACTOR = 4, U_FLUSH_FACTOR = 5, U_BASELINES = 6, U_LAYOUT_OPTIONS = 7, U_ROTATION = 2,
    U_CGCONTEXT = 32767, U_BOLD = 256, U_ITALIC = 257, U_UNDERLINE = 258, U_CONDENSED = 259, U_EXTENDED = 260,
    U_FONT = 261, U_SIZE = 262, U_COLOR = 263,
};

struct txn *mlte_objects;
uint32_t mlte_init_flags;
static int initialized;
static struct tfontdef proc_fonts[8];
static int nproc_fonts;

static struct tstyle *styles;
static int nstyles, cstyles;

struct tstyle *style_at(int id) { return id >= 0 && id < nstyles ? &styles[id] : &styles[0]; }

static int extras_equal(const struct tstyle *a, const struct tstyle *b)
{
    if (a->nextras != b->nextras) return 0;
    for (int k = 0; k < a->nextras; ++k) {
        if (a->extras[k].tag != b->extras[k].tag || a->extras[k].size != b->extras[k].size ||
            memcmp(a->extras[k].bytes, b->extras[k].bytes, a->extras[k].size))
            return 0;
    }
    return 1;
}

static int style_equal(const struct tstyle *a, const struct tstyle *b)
{
    return a->family == b->family && a->face == b->face && a->size == b->size && !memcmp(a->color, b->color, 6) &&
           a->encoding == b->encoding && (a->url == b->url || (a->url && b->url && CFEqual(a->url, b->url))) &&
           extras_equal(a, b);
}

int style_intern(const struct tstyle *s)
{
    for (int k = 0; k < nstyles; ++k) {
        if (style_equal(&styles[k], s)) return k;
    }
    if (nstyles == cstyles) {
        cstyles = cstyles ? cstyles * 2 : 64;
        styles = realloc(styles, sizeof(*styles) * (size_t)cstyles);
    }
    struct tstyle *n = &styles[nstyles];
    *n = *s;
    if (n->url) CFRetain(n->url);
    n->extras = s->nextras ? calloc((size_t)s->nextras, sizeof(struct tattr)) : NULL;
    for (int k = 0; k < s->nextras; ++k) {
        n->extras[k] = s->extras[k];
        n->extras[k].bytes = malloc(s->extras[k].size ? s->extras[k].size : 1);
        memcpy(n->extras[k].bytes, s->extras[k].bytes, s->extras[k].size);
    }
    return nstyles++;
}

int default_style(struct txn *t)
{
    struct tstyle s;
    memset(&s, 0, sizeof(s));
    s.family = s32_font_sys_family();
    s.size = 0x000C0000;
    s.encoding = 0x100;
    for (int k = 0; k < t->nfonts; ++k) {
        if (t->fonts[k].script != 0) continue;
        if (t->fonts[k].family != -1) s.family = t->fonts[k].family;
        if (t->fonts[k].size != -1 && t->fonts[k].size > 0) s.size = t->fonts[k].size;
        if (t->fonts[k].face != 0xFF) s.face = t->fonts[k].face;
    }
    return style_intern(&s);
}

int style_for_insert(struct txn *t, uint32_t at)
{
    if (t->has_ins) return t->ins_style;
    for (uint32_t k = at; k > 0; --k) {
        if (!t->obj[k - 1]) return (int)t->sid[k - 1];
    }
    for (uint32_t k = at; k < t->len; ++k) {
        if (!t->obj[k]) return (int)t->sid[k];
    }
    return default_style(t);
}

int is_break(UniChar c) { return c == 0x0D || c == 0x0A || c == 0x2028 || c == 0x2029; }

static struct tobj *obj_copy(const struct tobj *o)
{
    if (!o) return NULL;
    struct tobj *c = malloc(sizeof(*c));
    *c = *o;
    c->data = malloc(o->size ? o->size : 1);
    memcpy(c->data, o->data, o->size);
    return c;
}

static void obj_free(struct tobj *o)
{
    if (!o) return;
    free(o->data);
    free(o);
}

void span_free(struct tspan *s)
{
    for (uint32_t k = 0; s->obj && k < s->len; ++k) obj_free(s->obj[k]);
    free(s->text);
    free(s->sid);
    free(s->obj);
    memset(s, 0, sizeof(*s));
}

static void span_alloc(struct tspan *s, uint32_t n)
{
    s->len = n;
    s->text = calloc(n ? n : 1, sizeof(UniChar));
    s->sid = calloc(n ? n : 1, sizeof(uint32_t));
    s->obj = calloc(n ? n : 1, sizeof(struct tobj *));
}

void span_copy(struct txn *t, uint32_t start, uint32_t end, struct tspan *out)
{
    if (end > t->len) end = t->len;
    if (start > end) start = end;
    span_alloc(out, end - start);
    memcpy(out->text, t->text + start, (end - start) * sizeof(UniChar));
    memcpy(out->sid, t->sid + start, (end - start) * sizeof(uint32_t));
    for (uint32_t k = start; k < end; ++k) out->obj[k - start] = obj_copy(t->obj[k]);
}

void span_from_text(struct tspan *out, const UniChar *text, uint32_t n, int sid)
{
    span_alloc(out, n);
    if (n) memcpy(out->text, text, n * sizeof(UniChar));
    for (uint32_t k = 0; k < n; ++k) out->sid[k] = (uint32_t)sid;
}

static void reserve(struct txn *t, uint32_t n)
{
    if (n <= t->cap) return;
    uint32_t cap = t->cap ? t->cap : 64;
    while (cap < n) cap *= 2;
    t->text = realloc(t->text, cap * sizeof(UniChar));
    t->sid = realloc(t->sid, cap * sizeof(uint32_t));
    t->obj = realloc(t->obj, cap * sizeof(struct tobj *));
    t->cap = cap;
}

void txn_replace(struct txn *t, uint32_t start, uint32_t end, const struct tspan *with)
{
    if (end > t->len) end = t->len;
    if (start > end) start = end;
    uint32_t n = with ? with->len : 0, old = end - start;
    for (uint32_t k = start; k < end; ++k) obj_free(t->obj[k]);
    reserve(t, t->len - old + n);
    uint32_t tail = t->len - end;
    memmove(t->text + start + n, t->text + end, tail * sizeof(UniChar));
    memmove(t->sid + start + n, t->sid + end, tail * sizeof(uint32_t));
    memmove(t->obj + start + n, t->obj + end, tail * sizeof(struct tobj *));
    for (uint32_t k = 0; k < n; ++k) {
        t->text[start + k] = with->text[k];
        t->sid[start + k] = with->sid[k];
        t->obj[start + k] = obj_copy(with->obj ? with->obj[k] : NULL);
    }
    t->len = t->len - old + n;
    layout_invalidate(t);
}

uint32_t txn_clamp(struct txn *t, uint32_t offset)
{
    if (offset > t->len) offset = t->len;
    if (offset > 0 && offset < t->len && (t->text[offset] & 0xFC00) == 0xDC00 && (t->text[offset - 1] & 0xFC00) == 0xD800)
        --offset;
    return offset;
}

static void range_of(struct txn *t, uint32_t a, uint32_t b, uint32_t *s, uint32_t *e)
{
    if (a == 0xFFFFFFFFu || b == 0xFFFFFFFFu) {
        a = t->sel[0];
        b = t->sel[1];
    }
    a = txn_clamp(t, a);
    b = txn_clamp(t, b);
    if (a > b) {
        uint32_t x = a;
        a = b;
        b = x;
    }
    *s = a;
    *e = b;
}

struct txn *txn_of(uint32_t ref)
{
    if (!ref) return NULL;
    for (struct txn *t = mlte_objects; t; t = t->next) {
        if (t->ref == ref) return t;
    }
    return NULL;
}

static void controls_default(struct txn *t)
{
    t->line_dir = 0;
    t->just = 0;
    t->readonly = 0;
    t->nuio = (t->options & O_READONLY) ? 1 : 0;
    t->sel_on = (t->options & O_NO_SELECTION) ? 0 : 1;
    t->inline_state = 0;
    t->nowrap = (t->options & O_SINGLE_LINE) ? 1 : 0;
    t->kbsync = (t->options & O_NO_KEYBOARD_SYNC) ? 1 : 0;
    t->autoindent = 0;
    t->tab_value = 30;
    t->tab_type = 0;
    memset(t->margins, 0, sizeof(t->margins));
    t->flatten = 0;
    t->subst = (t->options & (O_FONT_SUBST | O_MONOSTYLED)) ? 1 : 0;
    t->caret_inactive = 0;
    t->sel_inactive = (t->options & O_DONT_DRAW_SEL_INACTIVE) ? 0 : 1;
    t->drag_off = (t->options & O_DISABLE_DRAG) ? 1 : 0;
    t->single_undo = 0;
    t->visb = 1;
    t->sbev = 0;
    t->has_line_dir_atsu = t->has_just_atsu = t->has_flush_atsu = 0;
    t->atsu_layout_options = 0;
    if (t->cg) CGContextRelease(t->cg);
    t->cg = NULL;
}

static void free_action(struct taction *a);

static struct txn *txn_new(uint32_t options, const CGRect *frame)
{
    struct txn *t = calloc(1, sizeof(*t));
    t->options = options;
    controls_default(t);
    t->bg[0] = t->bg[1] = t->bg[2] = 0xFFFF;
    t->ref = handle_for_opaque(t);
    t->group_counts = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    if (frame) {
        t->view = *frame;
        t->framed = 1;
    } else {
        t->whole_window = 1;
    }
    t->wrap_view = (options & O_WRAP_AT_VIEW) != 0;
    t->dest = t->view;
    t->dest.size.width = fmax(0, t->view.size.width - ((options & O_VSCROLL) ? SB_WIDTH - 1 : 0));
    if (nproc_fonts) {
        memcpy(t->fonts, proc_fonts, sizeof(proc_fonts));
        t->nfonts = nproc_fonts;
    } else {
        t->fonts[0] = (struct tfontdef){0, -1, -1, 0xFF, 0};
        t->nfonts = 1;
    }
    t->next = mlte_objects;
    mlte_objects = t;
    return t;
}

static const char *const const_names[C_COUNT] = {
    "txnActionTyping", "txnActionCut", "txnActionPaste", "txnActionClear", "txnActionChangeFont",
    "txnActionChangeColor", "txnActionChangeSize", "txnActionChangeStyle", "txnActionAlignLeft",
    "txnActionAlignCenter", "txnActionAlignRight", "txnActionDrop", "txnActionMove", "txnActionChangeFontFeature",
    "txnActionChangeFontVariation", "txnActionChangeGlyphVariation", "txnActionChangeTextPosition",
    "txnActionUndoLast", "txnActionCountOfTextChanges", "txnActionCountOfStyleChanges",
    "txnActionCountOfAllChanges", "txnDocumentAttributeTitleKey", "txnDocumentAttributeCompanyNameKey",
    "txnDocumentAttributeSubjectKey", "txnDocumentAttributeAuthorKey", "txnDocumentAttributeKeywordsKey",
    "txnDocumentAttributeCommentKey", "txnDocumentAttributeEditorKey", "txnDocumentAttributeCreationTimeKey",
    "txnDocumentAttributeModificationTimeKey", "txnDocumentAttributeCopyrightKey", "txnDataOptionDocumentTypeKey",
    "txnDataOptionCharacterEncodingKey", "txnPlainTextDocumentType", "txnMLTEDocumentType", "txnRTFDocumentType",
    "txnQuickTimeDocumentType",
};
static CFStringRef consts[C_COUNT];

CFStringRef txn_const(int k)
{
    if (!consts[k]) consts[k] = CFStringCreateWithCString(NULL, const_names[k], kCFStringEncodingUTF8);
    return consts[k];
}

uint32_t txn_const_guest(int k) { return s32_cf_to_guest(txn_const(k)); }

static uint32_t action_name(int k)
{
    static const char *const names[] = {
        [C_TYPING] = "Typing", [C_CUT] = "Cut", [C_PASTE] = "Paste", [C_CLEAR] = "Clear", [C_FONT] = "ChangeFont",
        [C_COLOR] = "ChangeFontColor", [C_SIZE] = "ChangeFontSize", [C_STYLE] = "ChangeStyle", [C_ALIGN_LEFT] = "AlignLeft",
        [C_ALIGN_CENTER] = "AlignCenter", [C_ALIGN_RIGHT] = "AlignRight", [C_DROP] = "Drop", [C_MOVE] = "Move",
        [C_FEATURE] = "ChangeFontFeature", [C_VARIATION] = "ChangeFontVariation", [C_GLYPH] = "ChangeGlyphVariation",
        [C_POSITION] = "ChangeTextPosition",
    };
    static CFStringRef strings[C_UNDO_LAST + 1];
    if (!strings[k])
        strings[k] = k == C_UNDO_LAST ? CFSTR("kTXNUndoLastActionKey")
                                      : CFStringCreateWithFormat(NULL, NULL, CFSTR("kTXN%sAction"), names[k]);
    return s32_cf_to_guest(strings[k]);
}

static int const_index(CFTypeRef s)
{
    for (int k = 0; s && k < C_COUNT; ++k) {
        if (CFGetTypeID(s) == CFStringGetTypeID() && CFEqual(s, txn_const(k))) return k;
    }
    return -1;
}

static CFTypeRef guest_cf(uint32_t ref) { return ref ? s32_cf_from_guest(ref) : NULL; }

static void free_action(struct taction *a)
{
    if (!a) return;
    span_free(&a->old_span);
    span_free(&a->new_span);
    for (int k = 0; k < a->nchildren; ++k) free_action(a->children[k]);
    free(a->children);
    if (a->kind == ACT_GROUP && a->name) CFRelease(a->name);
    free(a);
}

static void end_typing(struct txn *t) { t->typing = NULL; }

static void clear_undo(struct txn *t)
{
    for (int k = 0; k < t->nundo; ++k) free_action(t->undo[k]);
    t->nundo = 0;
    end_typing(t);
}

static struct taction *new_action(struct txn *t, int name, int key, int kind)
{
    struct taction *a = calloc(1, sizeof(*a));
    a->name = txn_const(name);
    a->guest_name = action_name(name);
    a->key = key;
    a->kind = kind;
    a->sel_before[0] = t->sel[0];
    a->sel_before[1] = t->sel[1];
    return a;
}

static void count_kind(struct txn *t, int kind, CFStringRef group)
{
    if (kind == ACT_TEXT) ++t->text_count;
    else if (kind == ACT_STYLE) ++t->style_count;
    else if (group) {
        CFNumberRef old = CFDictionaryGetValue(t->group_counts, group);
        int n = 0;
        if (old) CFNumberGetValue(old, kCFNumberIntType, &n);
        ++n;
        CFNumberRef now = CFNumberCreate(NULL, kCFNumberIntType, &n);
        CFDictionarySetValue(t->group_counts, group, now);
        CFRelease(now);
    }
    ++t->all_count;
}

static void record(struct txn *t, struct taction *a)
{
    a->sel_after[0] = t->sel[0];
    a->sel_after[1] = t->sel[1];
    ++t->changes;
    count_kind(t, a->kind, a->kind == ACT_GROUP ? a->name : NULL);
    if (t->group) {
        t->group->children = realloc(t->group->children, sizeof(*t->group->children) * (size_t)(t->group->nchildren + 1));
        t->group->children[t->group->nchildren++] = a;
        return;
    }
    while (t->nundo && t->undo[t->nundo - 1]->undone) free_action(t->undo[--t->nundo]);
    while (t->nundo && t->undo[t->nundo - 1]->redone) free_action(t->undo[--t->nundo]);
    int depth = t->single_undo ? 1 : 32;
    while (t->nundo >= depth) {
        free_action(t->undo[0]);
        memmove(t->undo, t->undo + 1, sizeof(*t->undo) * (size_t)(t->nundo - 1));
        --t->nundo;
    }
    t->undo = realloc(t->undo, sizeof(*t->undo) * (size_t)(t->nundo + 1));
    t->undo[t->nundo++] = a;
}

static void apply_undo(struct txn *t, struct taction *a)
{
    if (a->kind == ACT_GROUP) {
        for (int k = a->nchildren - 1; k >= 0; --k) apply_undo(t, a->children[k]);
    } else {
        span_free(&a->new_span);
        span_copy(t, a->start, a->start + a->new_len, &a->new_span);
        txn_replace(t, a->start, a->start + a->new_len, &a->old_span);
    }
    t->sel[0] = txn_clamp(t, a->sel_before[0]);
    t->sel[1] = txn_clamp(t, a->sel_before[1]);
}

static void apply_redo(struct txn *t, struct taction *a)
{
    if (a->kind == ACT_GROUP) {
        for (int k = 0; k < a->nchildren; ++k) apply_redo(t, a->children[k]);
    } else {
        txn_replace(t, a->start, a->start + a->old_len, &a->new_span);
    }
    t->sel[0] = txn_clamp(t, a->sel_after[0]);
    t->sel[1] = txn_clamp(t, a->sel_after[1]);
}

static int top_done(struct txn *t)
{
    for (int k = t->nundo - 1; k >= 0; --k) {
        if (!t->undo[k]->undone) return k;
    }
    return -1;
}

static int next_redo(struct txn *t)
{
    for (int k = 0; k < t->nundo; ++k) {
        if (t->undo[k]->undone) return k;
    }
    return -1;
}

static void txn_undo(struct txn *t)
{
    end_typing(t);
    int k = top_done(t);
    struct taction *a;
    if (k < 0) {
        if (!t->single_undo || t->nundo != 1) return;
        a = t->undo[0];
        apply_redo(t, a);
        a->undone = 0;
        a->redone = 1;
        ++t->changes;
    } else {
        a = t->undo[k];
        apply_undo(t, a);
        a->undone = 1;
        a->redone = 0;
        if (t->changes) --t->changes;
    }
    count_kind(t, a->kind, a->kind == ACT_GROUP ? a->name : NULL);
    t->has_ins = 0;
    t->anchor = t->sel[0];
    txn_after_change(t);
}

static void txn_redo(struct txn *t)
{
    end_typing(t);
    int k = next_redo(t);
    if (k < 0) {
        if (t->single_undo) txn_undo(t);
        return;
    }
    struct taction *a = t->undo[k];
    apply_redo(t, a);
    a->undone = 0;
    a->redone = 1;
    ++t->changes;
    count_kind(t, a->kind, a->kind == ACT_GROUP ? a->name : NULL);
    t->has_ins = 0;
    t->anchor = t->sel[0];
    txn_after_change(t);
}

static void edit(struct txn *t, uint32_t start, uint32_t end, const struct tspan *with, int name, int key, int kind)
{
    end_typing(t);
    struct taction *a = new_action(t, name, key, kind);
    a->start = start;
    span_copy(t, start, end, &a->old_span);
    a->old_len = end - start;
    a->new_len = with ? with->len : 0;
    txn_replace(t, start, end, with);
    if (kind == ACT_TEXT) t->sel[0] = t->sel[1] = start + a->new_len;
    t->has_ins = 0;
    t->anchor = t->sel[0];
    record(t, a);
}

static void span_join(struct tspan *a, const struct tspan *b, int front)
{
    struct tspan out;
    span_alloc(&out, a->len + b->len);
    const struct tspan *first = front ? b : a, *second = front ? a : b;
    memcpy(out.text, first->text, first->len * sizeof(UniChar));
    memcpy(out.text + first->len, second->text, second->len * sizeof(UniChar));
    memcpy(out.sid, first->sid, first->len * sizeof(uint32_t));
    memcpy(out.sid + first->len, second->sid, second->len * sizeof(uint32_t));
    for (uint32_t k = 0; k < first->len; ++k) out.obj[k] = obj_copy(first->obj[k]);
    for (uint32_t k = 0; k < second->len; ++k) out.obj[first->len + k] = obj_copy(second->obj[k]);
    span_free(a);
    *a = out;
}

static void type_replace(struct txn *t, uint32_t a, uint32_t b, const struct tspan *m)
{
    struct taction *ty = t->typing;
    if (ty && a <= ty->start + ty->new_len && b >= ty->start) {
        uint32_t S = ty->start, R = S + ty->new_len;
        uint32_t S2 = a < S ? a : S, union_end = b > R ? b : R;
        if (a < S) {
            struct tspan pre;
            span_copy(t, a, S, &pre);
            span_join(&ty->old_span, &pre, 1);
            span_free(&pre);
        }
        if (b > R) {
            struct tspan post;
            span_copy(t, R, b, &post);
            span_join(&ty->old_span, &post, 0);
            span_free(&post);
        }
        ty->old_len = ty->old_span.len;
        ty->start = S2;
        txn_replace(t, a, b, m);
        ty->new_len = union_end + (m ? m->len : 0) - (b - a) - S2;
        t->sel[0] = t->sel[1] = a + (m ? m->len : 0);
        ty->sel_after[0] = ty->sel_after[1] = t->sel[0];
        t->anchor = t->sel[0];
        count_kind(t, ACT_TEXT, NULL);
        return;
    }
    end_typing(t);
    ty = new_action(t, C_TYPING, 0, ACT_TEXT);
    ty->start = a;
    span_copy(t, a, b, &ty->old_span);
    ty->old_len = b - a;
    ty->new_len = m ? m->len : 0;
    txn_replace(t, a, b, m);
    t->sel[0] = t->sel[1] = a + ty->new_len;
    t->anchor = t->sel[0];
    record(t, ty);
    t->typing = ty;
}

static void set_selection(struct txn *t, uint32_t a, uint32_t b, int scroll)
{
    uint32_t s, e;
    range_of(t, a, b, &s, &e);
    t->sel[0] = s;
    t->sel[1] = e;
    t->anchor = s;
    t->has_ins = 0;
    end_typing(t);
    if (scroll && t->sbev != 1) txn_show_offset(t, s);
    txn_redraw(t);
}

static int writable(struct txn *t) { return !t->readonly; }
static int user_writable(struct txn *t) { return !t->readonly && !t->nuio; }

static uint32_t new_data_handle(const void *bytes, uint32_t n)
{
    uint32_t h = s32_handle_new(n, 0);
    if (h && n) memcpy(g2h(gr32(h)), bytes, n);
    return h;
}

static uint8_t *one_byte_text(const UniChar *text, uint32_t n, uint32_t *out_len)
{
    CFStringRef s = CFStringCreateWithCharactersNoCopy(NULL, text, n, kCFAllocatorNull);
    uint8_t *bytes = malloc(2 * n + 1);
    uint32_t encoding;
    tsm_text_bytes(s, bytes, 2 * n, out_len, &encoding);
    CFRelease(s);
    return bytes;
}

static UniChar *from_roman(const uint8_t *bytes, uint32_t n)
{
    const UniChar *map = s32_mac_roman();
    UniChar *out = malloc((n ? n : 1) * sizeof(UniChar));
    for (uint32_t k = 0; k < n; ++k) out[k] = map[bytes[k]];
    return out;
}

static int mixed_range(struct txn *t, uint32_t s, uint32_t e)
{
    int objects = 0, text = 0;
    for (uint32_t k = s; k < e; ++k) {
        if (t->obj[k]) ++objects;
        else ++text;
    }
    return objects > 1 || (objects && text);
}

static int32_t get_data(struct txn *t, uint32_t a, uint32_t b, uint32_t out, uint32_t encoding)
{
    uint32_t s, e;
    range_of(t, a, b, &s, &e);
    if (out) gw32(out, s == e ? new_data_handle(NULL, 0) : 0);
    if (s == e) return noErr;
    if (mixed_range(t, s, e)) return TE_CROSS_BOUNDARIES;
    if (t->obj[s]) {
        if (out) gw32(out, new_data_handle(t->obj[s]->data, t->obj[s]->size));
        return noErr;
    }
    if (encoding == X_TEXT) {
        uint32_t n = 0;
        uint8_t *bytes = one_byte_text(t->text + s, e - s, &n);
        if (out) gw32(out, new_data_handle(bytes, n));
        free(bytes);
    } else if (out) {
        gw32(out, new_data_handle(t->text + s, (e - s) * 2));
    }
    return noErr;
}

static int allowed_object(uint32_t type)
{
    if (type == X_PICT) return (mlte_init_flags & 4) != 0;
    if (type == X_MOOV) return (mlte_init_flags & 1) != 0;
    if (type == X_SND) return (mlte_init_flags & 2) != 0;
    return 0;
}

static void object_span(struct tspan *out, uint32_t type, const void *bytes, uint32_t n, int sid)
{
    UniChar fffc = 0xFFFC;
    span_from_text(out, &fffc, 1, sid);
    struct tobj *o = calloc(1, sizeof(*o));
    o->type = type;
    o->data = malloc(n ? n : 1);
    memcpy(o->data, bytes, n);
    o->size = n;
    o->width = o->height = 32;
    if (type == X_PICT && n >= 10) {
        int16_t top = (int16_t)(bytes ? ((const uint8_t *)bytes)[2] << 8 | ((const uint8_t *)bytes)[3] : 0);
        int16_t left = (int16_t)(((const uint8_t *)bytes)[4] << 8 | ((const uint8_t *)bytes)[5]);
        int16_t bottom = (int16_t)(((const uint8_t *)bytes)[6] << 8 | ((const uint8_t *)bytes)[7]);
        int16_t right = (int16_t)(((const uint8_t *)bytes)[8] << 8 | ((const uint8_t *)bytes)[9]);
        if (bottom > top && right > left) {
            o->width = right - left;
            o->height = bottom - top;
        }
    }
    out->obj[0] = o;
}

static int32_t data_span(struct txn *t, uint32_t type, const void *bytes, uint32_t n, uint32_t at, struct tspan *out)
{
    memset(out, 0, sizeof(*out));
    int sid = style_for_insert(t, at);
    switch (type) {
    case X_TEXT: {
        UniChar *u = from_roman(bytes, n);
        span_from_text(out, u, n, sid);
        free(u);
        return noErr;
    }
    case X_UTXT:
        if (n & 1) return paramErr;
        span_from_text(out, bytes, n / 2, sid);
        return noErr;
    case X_RTF:
    case X_TXTN:
        if (!mlte_rtf_read(t, bytes, n, out, NULL)) return type == X_TXTN ? TE_BAD_DEFAULT_FILE : paramErr;
        return noErr;
    case X_PICT:
    case X_MOOV:
    case X_SND:
        if (type != X_PICT && !allowed_object(type)) return paramErr;
        object_span(out, type, bytes, n, sid);
        return noErr;
    }
    return paramErr;
}

static void replace_data(struct txn *t, uint32_t start, uint32_t end, const struct tspan *with, uint32_t undone_from)
{
    t->sel[0] = undone_from;
    t->sel[1] = end;
    edit(t, start, end, with, C_TYPING, 0, ACT_TEXT);
}

static int32_t set_data_bytes(struct txn *t, uint32_t type, const void *bytes, uint32_t n, uint32_t a, uint32_t b)
{
    if (!writable(t)) return errReadOnlyText;
    uint32_t s, e;
    range_of(t, a, b, &s, &e);
    struct tspan with;
    memset(&with, 0, sizeof(with));
    if (bytes) {
        int32_t err = data_span(t, type, bytes, n, s, &with);
        if (err) return err;
    }
    if ((t->options & O_MONOSTYLED) && with.len && !with.obj[0]) {
        int sid = t->len ? (int)t->sid[0] : style_for_insert(t, s);
        for (uint32_t k = 0; k < with.len; ++k) with.sid[k] = (uint32_t)sid;
    }
    if (with.len || s != e) replace_data(t, s, e, &with, e);
    span_free(&with);
    if (t->owner) clear_undo(t);
    txn_after_change(t);
    return noErr;
}

static void set_extra(struct tstyle *s, uint32_t tag, const void *bytes, uint32_t size, struct tattr *store, int cap)
{
    int k = 0;
    while (k < s->nextras && s->extras[k].tag < tag) ++k;
    if (k < s->nextras && s->extras[k].tag == tag) {
        if (!bytes) {
            memmove(&s->extras[k], &s->extras[k + 1], sizeof(struct tattr) * (size_t)(s->nextras - k - 1));
            --s->nextras;
            return;
        }
        s->extras[k].size = size;
        s->extras[k].bytes = (uint8_t *)bytes;
        return;
    }
    if (!bytes || s->nextras >= cap) return;
    if (s->extras != store) {
        memcpy(store, s->extras, sizeof(struct tattr) * (size_t)s->nextras);
        s->extras = store;
    }
    memmove(&s->extras[k + 1], &s->extras[k], sizeof(struct tattr) * (size_t)(s->nextras - k));
    s->extras[k] = (struct tattr){tag, size, (uint8_t *)bytes};
    ++s->nextras;
}

static const struct tattr *get_extra(const struct tstyle *s, uint32_t tag)
{
    for (int k = 0; k < s->nextras; ++k) {
        if (s->extras[k].tag == tag) return &s->extras[k];
    }
    return NULL;
}

static int16_t family_for_fmfont(uint32_t font)
{
    uint32_t out = gcalloc(1, 4);
    uint32_t args[3] = {font, out, out + 2};
    int ok = 0;
    int32_t e = (int32_t)ctl_guest_call("_FMGetFontFamilyInstanceFromFont", args, 3, &ok);
    int16_t family = ok && e == noErr ? (int16_t)gr16(out) : kInvalidFontFamily;
    gfree(out);
    return family;
}

static uint32_t fmfont_for(const struct tstyle *s)
{
    return s32_font_for_family(s->family, s->face & (FONT_BOLD | FONT_ITALIC), NULL);
}

struct atsu_read {
    uint32_t tag, size;
};

static void apply_atsu_style(struct tstyle *s, uint32_t atsu, struct tattr *store, int cap, uint8_t *scratch);

static uint8_t common_face;

static int apply_attr(struct tstyle *s, uint32_t tag, uint32_t size, uint32_t data, struct tattr *store, int cap,
                      uint8_t *scratch, int *bad)
{
    int byval = size <= 4;
    const uint8_t *ptr = byval ? (const uint8_t *)&data : (const uint8_t *)gp(data);
    switch (tag) {
    case A_FONT:
        if (size != 2 && size != 4) return paramErr;
        s->family = (int16_t)data;
        return noErr;
    case A_FNTN: {
        if (!data || byval) return paramErr;
        CFStringRef name = CFStringCreateWithPascalString(NULL, gp(data), kCFStringEncodingMacRoman);
        int16_t f = s32_font_family_named(name);
        if (name) CFRelease(name);
        if (f != kInvalidFontFamily) s->family = f;
        return noErr;
    }
    case A_SIZE:
    case U_SIZE: {
        int32_t v = (int32_t)data;
        if (size == 2) v = (int32_t)(int16_t)data << 16;
        else if (size != 4) return paramErr;
        if (tag == A_SIZE && (uint32_t)v == 1) v = s->size + 0x10000;
        else if (tag == A_SIZE && (uint32_t)v == 0x80000000u) v = s->size - 0x10000 < 0x10000 ? 0x10000 : s->size - 0x10000;
        else if (tag == A_SIZE && v == -1) v = s->size;
        if (v > 0) s->size = v;
        return noErr;
    }
    case A_FACE:
        if (size != 1 && size != 2 && size != 4) return paramErr;
        if ((uint8_t)data == 0 || (uint8_t)data == 0xFF) s->face = 0;
        else s->face = (uint8_t)((s->face | (uint8_t)data) & ~((uint8_t)data & common_face));
        return noErr;
    case A_KLOR:
    case U_COLOR:
        if (size != 6 || !data) return paramErr;
        memcpy(s->color, gp(data), 6);
        return noErr;
    case A_ENCD:
        if (size != 4) return paramErr;
        s->encoding = data;
        return noErr;
    case A_URLA: {
        CFTypeRef url = guest_cf(data);
        s->url = url && CFGetTypeID(url) == CFURLGetTypeID() ? url : NULL;
        return noErr;
    }
    case A_ATFE:
    case A_ATVA: {
        if (!data) return paramErr;
        uint32_t count = gr32(data), a = gr32(data + 4), b = gr32(data + 8);
        if (count & 0x80000000u) {
            set_extra(s, tag, NULL, 0, store, cap);
            return noErr;
        }
        uint32_t unit = tag == A_ATFE ? 2 : 4;
        uint32_t n = 4 + count * (unit + 4);
        if (count > 64) return paramErr;
        uint8_t *buf = scratch + (tag == A_ATFE ? 0 : 1024);
        memcpy(buf, &count, 4);
        if (count && a) memcpy(buf + 4, gp(a), count * unit);
        if (count && b) memcpy(buf + 4 + count * unit, gp(b), count * (tag == A_ATFE ? 2 : 4));
        set_extra(s, tag, buf, n, store, cap);
        return noErr;
    }
    case A_ASTL:
        if (size != 4) return paramErr;
        apply_atsu_style(s, data, store, cap, scratch);
        return noErr;
    case U_BOLD:
    case U_ITALIC:
    case U_UNDERLINE:
    case U_CONDENSED:
    case U_EXTENDED: {
        static const uint8_t bits[] = {FONT_BOLD, FONT_ITALIC, FONT_UNDERLINE, FONT_CONDENSE, FONT_EXTEND};
        uint8_t bit = bits[tag - U_BOLD];
        if ((uint8_t)data) s->face |= bit;
        else s->face &= (uint8_t)~bit;
        return noErr;
    }
    case U_FONT: {
        int16_t f = family_for_fmfont(data);
        if (f != kInvalidFontFamily) s->family = f;
        return noErr;
    }
    }
    if (tag < 65536 && tag >= 256) {
        uint8_t *buf = scratch + 2048;
        if (size > 512) return paramErr;
        memcpy(buf, ptr, size);
        set_extra(s, tag, buf, size, store, cap);
        return noErr;
    }
    *bad = 1;
    return noErr;
}

static void apply_atsu_style(struct tstyle *s, uint32_t atsu, struct tattr *store, int cap, uint8_t *scratch)
{
    static const struct atsu_read tags[] = {{U_FONT, 4}, {U_SIZE, 4}, {U_COLOR, 6}, {U_BOLD, 1}, {U_ITALIC, 1},
                                            {U_UNDERLINE, 1}, {U_CONDENSED, 1}, {U_EXTENDED, 1}};
    uint32_t buf = gcalloc(1, 16), actual = buf + 8;
    for (size_t k = 0; k < sizeof(tags) / sizeof(tags[0]); ++k) {
        uint32_t args[5] = {atsu, tags[k].tag, tags[k].size, buf, actual};
        int ok = 0;
        memset(g2h(buf), 0, 8);
        if ((int32_t)ctl_guest_call("_ATSUGetAttribute", args, 5, &ok) != noErr || !ok) continue;
        int bad = 0;
        uint32_t value = tags[k].size <= 4 ? (tags[k].size == 1 ? gr8(buf) : gr32(buf)) : buf;
        apply_attr(s, tags[k].tag, tags[k].size, value, store, cap, scratch, &bad);
    }
    gfree(buf);
}

int mlte_style_from_atsu(uint32_t atsu, int base)
{
    struct tstyle st = *style_at(base);
    uint8_t scratch[4096];
    struct tattr store[32];
    apply_atsu_style(&st, atsu, store, 32, scratch);
    return style_intern(&st);
}

static int32_t set_type_attributes(struct txn *t, uint32_t n, uint32_t attrs, uint32_t a, uint32_t b, int undoable)
{
    uint32_t s, e;
    if (t->options & O_MONOSTYLED) {
        s = 0;
        e = t->len;
    } else {
        range_of(t, a, b, &s, &e);
    }
    int bad = 0;
    int32_t err = noErr;
    uint8_t scratch[4096];
    struct tattr store[32];
    int first_name = C_STYLE;
    if (n) {
        uint32_t tag = gr32(attrs);
        first_name = tag == A_FONT || tag == A_FNTN || tag == U_FONT ? C_FONT : tag == A_SIZE || tag == U_SIZE ? C_SIZE
                     : tag == A_KLOR || tag == U_COLOR                ? C_COLOR
                     : tag == A_ATFE                                   ? C_FEATURE
                     : tag == A_ATVA                                   ? C_VARIATION
                                                                       : C_STYLE;
    }
    common_face = s == e ? style_at(style_for_insert(t, s))->face : 0xFF;
    for (uint32_t k = s; k < e; ++k) common_face &= style_at((int)t->sid[k])->face;
    if (s == e || (t->options & O_MONOSTYLED)) {
        struct tstyle st = *style_at(style_for_insert(t, s));
        for (uint32_t k = 0; k < n && !err; ++k)
            err = apply_attr(&st, gr32(attrs + 12 * k), gr32(attrs + 12 * k + 4), gr32(attrs + 12 * k + 8), store, 32,
                             scratch, &bad);
        if (err) return err;
        t->ins_style = style_intern(&st);
        t->has_ins = 1;
        if (!(t->options & O_MONOSTYLED) || s == e) return bad ? TE_SOME_TAGS_INVALID : noErr;
    }
    struct tspan with;
    span_copy(t, s, e, &with);
    int *map = calloc((size_t)nstyles + 1, sizeof(int)), mapped = nstyles;
    for (int k = 0; k < mapped; ++k) map[k] = -1;
    for (uint32_t k = 0; k < with.len && !err; ++k) {
        uint32_t old = with.sid[k];
        if ((int)old < mapped && map[old] >= 0) {
            with.sid[k] = (uint32_t)map[old];
            continue;
        }
        struct tstyle st = *style_at((int)old);
        for (uint32_t j = 0; j < n && !err; ++j)
            err = apply_attr(&st, gr32(attrs + 12 * j), gr32(attrs + 12 * j + 4), gr32(attrs + 12 * j + 8), store, 32,
                             scratch, &bad);
        int id = style_intern(&st);
        if ((int)old < mapped) map[old] = id;
        with.sid[k] = (uint32_t)id;
    }
    free(map);
    if (err) {
        span_free(&with);
        return err;
    }
    if (undoable && !(t->options & O_MONOSTYLED)) {
        uint32_t keep[2] = {t->sel[0], t->sel[1]};
        edit(t, s, e, &with, first_name, first_name == C_FONT ? 4 : first_name == C_SIZE ? 6 : first_name == C_COLOR ? 5 : 7,
             ACT_STYLE);
        t->sel[0] = keep[0];
        t->sel[1] = keep[1];
    } else {
        txn_replace(t, s, e, &with);
        if (t->options & O_MONOSTYLED) {
            t->ins_style = t->len ? (int)t->sid[0] : t->ins_style;
            t->has_ins = 1;
        }
    }
    span_free(&with);
    txn_after_change(t);
    return bad ? TE_SOME_TAGS_INVALID : noErr;
}

static int32_t read_attr(const struct tstyle *s, uint32_t entry)
{
    uint32_t tag = gr32(entry), size = gr32(entry + 4), ptr = gr32(entry + 8);
    switch (tag) {
    case A_FONT: gw32(entry + 8, (uint32_t)(uint16_t)s->family); return noErr;
    case A_FNTN: {
        if (!ptr) return noErr;
        CFStringRef name = s32_font_family_copy_name(s->family);
        uint8_t p[256] = {0};
        if (name) {
            ctl_pstring(name, p);
            CFRelease(name);
        }
        memcpy(g2h(ptr), p, (size_t)p[0] + 1);
        return noErr;
    }
    case A_SIZE:
    case U_SIZE: gw32(entry + 8, (uint32_t)s->size); return noErr;
    case A_FACE: gw32(entry + 8, s->face); return noErr;
    case A_KLOR:
    case U_COLOR:
        if (ptr) memcpy(g2h(ptr), s->color, 6);
        return noErr;
    case A_ENCD: gw32(entry + 8, s->encoding); return noErr;
    case A_URLA: gw32(entry + 8, s->url ? s32_cf_to_guest(s->url) : 0); return noErr;
    case A_ATFE:
    case A_ATVA: {
        const struct tattr *x = get_extra(s, tag);
        if (!ptr) return noErr;
        uint32_t count = x ? *(uint32_t *)x->bytes : 0, unit = tag == A_ATFE ? 2 : 4;
        uint32_t room = gr32(ptr);
        gw32(ptr, count);
        uint32_t copy = count < room ? count : room;
        if (x && gr32(ptr + 4)) memcpy(g2h(gr32(ptr + 4)), x->bytes + 4, copy * unit);
        if (x && gr32(ptr + 8)) memcpy(g2h(gr32(ptr + 8)), x->bytes + 4 + count * unit, copy * (tag == A_ATFE ? 2 : 4));
        return noErr;
    }
    case A_ASTL: {
        uint32_t slot = gcalloc(1, 4);
        int ok = 0;
        ctl_guest_call("_ATSUCreateStyle", &slot, 1, &ok);
        uint32_t style = gr32(slot);
        gfree(slot);
        if (style) {
            uint32_t tags = gcalloc(1, 64), sizes = gcalloc(1, 64), values = gcalloc(1, 64), data = gcalloc(1, 64);
            uint32_t font = fmfont_for(s);
            uint32_t list[][2] = {{U_FONT, 4}, {U_SIZE, 4}, {U_COLOR, 6}, {U_UNDERLINE, 1}};
            gw32(data, font);
            gw32(data + 4, (uint32_t)s->size);
            memcpy(g2h(data + 8), s->color, 6);
            gw8(data + 16, (s->face & FONT_UNDERLINE) != 0);
            uint32_t at[] = {data, data + 4, data + 8, data + 16};
            for (int k = 0; k < 4; ++k) {
                gw32(tags + 4 * (uint32_t)k, list[k][0]);
                gw32(sizes + 4 * (uint32_t)k, list[k][1]);
                gw32(values + 4 * (uint32_t)k, at[k]);
            }
            uint32_t args[5] = {style, 4, tags, sizes, values};
            ctl_guest_call("_ATSUSetAttributes", args, 5, &ok);
            gfree(tags);
            gfree(sizes);
            gfree(values);
            gfree(data);
        }
        gw32(entry + 8, style);
        return noErr;
    }
    case U_BOLD:
    case U_ITALIC:
    case U_UNDERLINE:
    case U_CONDENSED:
    case U_EXTENDED: {
        static const uint8_t bits[] = {FONT_BOLD, FONT_ITALIC, FONT_UNDERLINE, FONT_CONDENSE, FONT_EXTEND};
        gw32(entry + 8, (s->face & bits[tag - U_BOLD]) ? 1 : 0);
        return noErr;
    }
    case U_FONT: gw32(entry + 8, fmfont_for(s)); return noErr;
    }
    const struct tattr *x = tag >= 256 && tag < 65536 ? get_extra(s, tag) : NULL;
    if (x) {
        if (size <= 4) {
            uint32_t v = 0;
            memcpy(&v, x->bytes, x->size < 4 ? x->size : 4);
            gw32(entry + 8, v);
        } else if (ptr) {
            memcpy(g2h(ptr), x->bytes, x->size < size ? x->size : size);
        }
        return noErr;
    }
    if (tag >= 256 && tag < 65536) return noErr;
    gw32(entry + 8, (uint32_t)TE_TAG_INVALID);
    return TE_SOME_TAGS_INVALID;
}

static int run_break(struct txn *t, uint32_t k)
{
    return t->obj[k] || t->obj[k - 1] || t->sid[k] != t->sid[k - 1];
}

static uint32_t count_runs(struct txn *t, uint32_t s, uint32_t e)
{
    if (s >= e) return 0;
    uint32_t n = 1;
    for (uint32_t k = s + 1; k < e; ++k) n += run_break(t, k);
    return n;
}

static int nth_run(struct txn *t, uint32_t s, uint32_t e, uint32_t index, uint32_t *rs, uint32_t *re)
{
    if (s >= e) return 0;
    uint32_t n = 0, start = s;
    for (uint32_t k = s + 1; k <= e; ++k) {
        if (k == e || run_break(t, k)) {
            if (n == index) {
                while (start && !run_break(t, start)) --start;
                while (k < t->len && !run_break(t, k)) ++k;
                *rs = start;
                *re = k;
                return 1;
            }
            ++n;
            start = k;
        }
    }
    return 0;
}

static int32_t set_control(struct txn *t, uint32_t tag, uint32_t value, int reset)
{
    struct txn d;
    memset(&d, 0, sizeof(d));
    d.options = t->options;
    controls_default(&d);
    switch (tag) {
    case TAG_LNDR: t->line_dir = reset ? d.line_dir : value; break;
    case TAG_JUST: t->just = reset ? d.just : value; break;
    case TAG_IOPV: t->readonly = reset ? d.readonly : value != 0; break;
    case TAG_NUIO: t->nuio = reset ? d.nuio : value != 0; break;
    case TAG_SLST: t->sel_on = reset ? d.sel_on : value != 0; break;
    case TAG_INST: t->inline_state = reset ? d.inline_state : value; break;
    case TAG_WWRS: t->nowrap = reset ? d.nowrap : value != 0; break;
    case TAG_KBSY: t->kbsync = reset ? d.kbsync : value != 0; break;
    case TAG_AUIN:
        t->autoindent = reset ? d.autoindent : value != 0;
        break;
    case TAG_TABS:
        if (reset) {
            t->tab_value = d.tab_value;
            t->tab_type = d.tab_type;
        } else {
            t->tab_value = (int16_t)(value & 0xFFFF);
            t->tab_type = (int8_t)(value >> 16);
        }
        break;
    case TAG_RFCN: t->refcon = reset ? 0 : value; break;
    case TAG_MARG:
        if (reset || !value) {
            memset(t->margins, 0, sizeof(t->margins));
        } else {
            t->margins[0] = (int16_t)gr16(value);
            t->margins[1] = (int16_t)gr16(value + 2);
            t->margins[2] = (int16_t)gr16(value + 6);
            t->margins[3] = (int16_t)gr16(value + 4);
        }
        break;
    case TAG_FLAT: t->flatten = reset ? 0 : value != 0; break;
    case TAG_FSUB: t->subst = reset ? d.subst : value != 0; break;
    case TAG_DCRT: t->caret_inactive = reset ? 0 : value != 0; break;
    case TAG_DSLN: t->sel_inactive = reset ? d.sel_inactive : value != 0; break;
    case TAG_DRAG: t->drag_off = reset ? d.drag_off : value != 0; break;
    case TAG_UNDO:
        t->single_undo = reset ? 0 : value != 0;
        if (t->single_undo) {
            while (t->nundo > 1) {
                free_action(t->undo[0]);
                memmove(t->undo, t->undo + 1, sizeof(*t->undo) * (size_t)(t->nundo - 1));
                --t->nundo;
            }
        }
        break;
    case TAG_VISB: t->visb = reset ? 1 : value != 0; break;
    case TAG_SBEV: t->sbev = reset ? 0 : value; break;
    case U_LINE_DIR:
        t->has_line_dir_atsu = !reset;
        t->atsu_line_dir = value;
        break;
    case U_JUST_FACTOR:
        t->has_just_atsu = !reset;
        t->atsu_just = value;
        break;
    case U_FLUSH_FACTOR:
        t->has_flush_atsu = !reset;
        t->atsu_flush = value;
        break;
    case U_BASELINES: break;
    case U_LAYOUT_OPTIONS: t->atsu_layout_options = reset ? 0 : value; break;
    case U_CGCONTEXT: {
        if (t->cg) CGContextRelease(t->cg);
        t->cg = NULL;
        CFTypeRef cg = reset ? NULL : guest_cf(value);
        if (cg && CFGetTypeID(cg) == CGContextGetTypeID()) t->cg = (CGContextRef)CFRetain(cg);
        break;
    }
    default: return paramErr;
    }
    return noErr;
}

static int32_t get_control(struct txn *t, uint32_t tag, uint32_t out)
{
    uint32_t v = 0;
    switch (tag) {
    case TAG_LNDR: v = t->line_dir; break;
    case TAG_JUST: v = t->just; break;
    case TAG_IOPV: v = t->readonly; break;
    case TAG_NUIO: v = t->nuio; break;
    case TAG_SLST: v = t->sel_on; break;
    case TAG_INST: v = t->inline_state; break;
    case TAG_WWRS: v = t->nowrap; break;
    case TAG_KBSY: v = t->kbsync; break;
    case TAG_AUIN: v = t->autoindent; break;
    case TAG_TABS: v = (uint32_t)(uint16_t)t->tab_value | (uint32_t)(uint8_t)t->tab_type << 16; break;
    case TAG_RFCN: v = t->refcon; break;
    case TAG_MARG: {
        uint32_t p = gr32(out);
        if (p) {
            gw16(p, (uint16_t)t->margins[0]);
            gw16(p + 2, (uint16_t)t->margins[1]);
            gw16(p + 4, (uint16_t)t->margins[3]);
            gw16(p + 6, (uint16_t)t->margins[2]);
        }
        return noErr;
    }
    case TAG_FLAT: v = t->flatten; break;
    case TAG_FSUB: v = t->subst; break;
    case TAG_CBCB: v = t->ntarget_handlers > 0; break;
    case TAG_DCRT: v = t->caret_inactive; break;
    case TAG_DSLN: v = t->sel_inactive; break;
    case TAG_DRAG: v = t->drag_off; break;
    case TAG_UNDO: v = t->single_undo; break;
    case TAG_VISB: v = t->visb; break;
    case TAG_SBEV: v = t->sbev; break;
    case U_LINE_DIR: v = t->atsu_line_dir; break;
    case U_JUST_FACTOR: v = t->atsu_just; break;
    case U_FLUSH_FACTOR: v = t->atsu_flush; break;
    case U_BASELINES: v = 0; break;
    case U_LAYOUT_OPTIONS: v = t->atsu_layout_options; break;
    case U_CGCONTEXT: v = t->cg ? s32_cf_to_guest(t->cg) : 0; break;
    default: return paramErr;
    }
    gw32(out, v);
    return noErr;
}

static CFStringRef text_string(struct txn *t)
{
    return CFStringCreateWithCharactersNoCopy(NULL, t->text, t->len, kCFAllocatorNull);
}

static int word_char(UniChar c)
{
    return CFCharacterSetIsCharacterMember(CFCharacterSetGetPredefined(kCFCharacterSetAlphaNumeric), c) || c == '_';
}

uint32_t txn_word_start(struct txn *t, uint32_t at)
{
    if (at > t->len) at = t->len;
    uint32_t k = at;
    while (k > 0 && !word_char(t->text[k - 1])) --k;
    while (k > 0 && word_char(t->text[k - 1])) --k;
    return k;
}

uint32_t txn_word_end(struct txn *t, uint32_t at)
{
    uint32_t k = at;
    while (k < t->len && !word_char(t->text[k])) ++k;
    while (k < t->len && word_char(t->text[k])) ++k;
    return k;
}

static uint32_t prev_char(struct txn *t, uint32_t at)
{
    if (!at) return 0;
    uint32_t k = at - 1;
    if (k > 0 && (t->text[k] & 0xFC00) == 0xDC00 && (t->text[k - 1] & 0xFC00) == 0xD800) --k;
    if (k > 0 && t->text[k] == 0x0A && t->text[k - 1] == 0x0D) --k;
    return k;
}

static uint32_t next_char(struct txn *t, uint32_t at)
{
    if (at >= t->len) return t->len;
    uint32_t k = at + 1;
    if (k < t->len && (t->text[at] & 0xFC00) == 0xD800 && (t->text[k] & 0xFC00) == 0xDC00) ++k;
    if (k < t->len && t->text[at] == 0x0D && t->text[k] == 0x0A) ++k;
    return k;
}

static uint32_t line_start(struct txn *t, uint32_t at)
{
    layout_ensure(t);
    int l = txn_line_of(t, at);
    return l >= 0 ? t->lines[l].start : 0;
}

static uint32_t line_end(struct txn *t, uint32_t at)
{
    layout_ensure(t);
    int l = txn_line_of(t, at);
    return l >= 0 ? t->lines[l].text_end : t->len;
}

static uint32_t vertical(struct txn *t, uint32_t at, int down)
{
    layout_ensure(t);
    int l = txn_line_of(t, at);
    if (l < 0) return at;
    if (!down && l == 0) return 0;
    if (down && l >= t->nlines - 1) return t->len;
    CGPoint p;
    txn_offset_point(t, at, &p);
    const struct tline *target = &t->lines[l + (down ? 1 : -1)];
    p.y = t->dest.origin.y + t->margins[0] + target->top + target->height / 2 - t->scroll_v;
    return txn_point_offset(t, p);
}

static void move_selection(struct txn *t, uint32_t to, int extend)
{
    to = txn_clamp(t, to);
    if (extend) {
        uint32_t a = t->anchor;
        t->sel[0] = a < to ? a : to;
        t->sel[1] = a < to ? to : a;
    } else {
        t->sel[0] = t->sel[1] = to;
        t->anchor = to;
    }
    t->has_ins = 0;
    end_typing(t);
    if (t->sbev != 1) txn_show_offset(t, to);
    txn_redraw(t);
}

static uint32_t moving_end(struct txn *t) { return t->sel[0] == t->anchor ? t->sel[1] : t->sel[0]; }

static void insert_chars(struct txn *t, const UniChar *chars, uint32_t n)
{
    uint32_t s = t->sel[0], e = t->sel[1];
    struct tspan m;
    span_from_text(&m, chars, n, style_for_insert(t, s));
    if (t->options & O_MONOSTYLED) {
        int sid = t->len ? (int)t->sid[0] : style_for_insert(t, s);
        for (uint32_t k = 0; k < n; ++k) m.sid[k] = (uint32_t)sid;
    }
    type_replace(t, s, e, &m);
    span_free(&m);
    if (t->sbev != 1) txn_show_offset(t, t->sel[0]);
    txn_after_change(t);
}

static void delete_range(struct txn *t, uint32_t s, uint32_t e)
{
    if (s >= e) return;
    type_replace(t, s, e, NULL);
    t->sel[0] = t->sel[1] = s;
    t->anchor = s;
    txn_after_change(t);
}

static int handle_char(struct txn *t, UniChar ch, uint32_t mods)
{
    int shift = (mods & 0x200) != 0, opt = (mods & 0x800) != 0, cmd = (mods & 0x100) != 0, ctrl = (mods & 0x1000) != 0;
    if (ctrl && !cmd) {
        switch (ch) {
        case 0x02: ch = 0x1C, mods = 0; break;
        case 0x06: ch = 0x1D, mods = 0; break;
        case 0x10: ch = 0x1E, mods = 0; break;
        case 0x0E: ch = 0x1F, mods = 0; break;
        case 0x01:
            if (t->sel_on) move_selection(t, line_start(t, moving_end(t)), 0);
            return 1;
        case 0x05:
            if (t->sel_on) move_selection(t, line_end(t, moving_end(t)), 0);
            return 1;
        case 0x08: ch = 0x08; break;
        case 0x04: ch = 0x7F; break;
        default: return 0;
        }
        shift = opt = cmd = 0;
    }
    if (ch >= 0x1C && ch <= 0x1F) {
        if (!t->sel_on) return 1;
        uint32_t from = moving_end(t), to = from;
        int empty = t->sel[0] == t->sel[1];
        if (ch == 0x1C) {
            if (!shift && !empty && !opt && !cmd) to = t->sel[0];
            else to = cmd ? line_start(t, from) : opt ? txn_word_start(t, from) : prev_char(t, from);
        } else if (ch == 0x1D) {
            if (!shift && !empty && !opt && !cmd) to = t->sel[1];
            else to = cmd ? line_end(t, from) : opt ? txn_word_end(t, from) : next_char(t, from);
        } else if (ch == 0x1E) {
            to = cmd ? 0 : vertical(t, shift ? from : t->sel[0], 0);
        } else {
            to = cmd ? t->len : vertical(t, shift ? from : t->sel[1], 1);
        }
        move_selection(t, to, shift);
        return 1;
    }
    if (cmd) return 0;
    if (ch == 0x01 || ch == 0x04 || ch == 0x0B || ch == 0x0C) {
        layout_ensure(t);
        CGRect area = text_area(t);
        double dv = ch == 0x01 ? t->scroll_v : ch == 0x04 ? -(t->text_height) : ch == 0x0B ? area.size.height : -area.size.height;
        txn_scroll_by(t, dv, 0, NULL, NULL);
        return 1;
    }
    if (ch == 0x08 || ch == 0x7F) {
        if (!user_writable(t)) return 1;
        if (t->sel[0] != t->sel[1]) delete_range(t, t->sel[0], t->sel[1]);
        else if (ch == 0x08) delete_range(t, prev_char(t, t->sel[0]), t->sel[0]);
        else delete_range(t, t->sel[0], next_char(t, t->sel[0]));
        return 1;
    }
    if (ch == 0x0D || ch == 0x09 || (ch >= 0x20 && ch != 0x7F)) {
        if (!user_writable(t)) return 1;
        if (ch == 0x0D && (t->options & O_SINGLE_LINE)) return 1;
        UniChar buf[256];
        uint32_t n = 0;
        buf[n++] = ch;
        if (ch == 0x0D && t->autoindent) {
            uint32_t ls = line_start(t, t->sel[0]);
            for (uint32_t k = ls; k < t->len && n < 255 && (t->text[k] == ' ' || t->text[k] == '\t'); ++k) buf[n++] = t->text[k];
        }
        insert_chars(t, buf, n);
        return 1;
    }
    return 0;
}

static void key_down(struct txn *t, uint32_t event)
{
    uint8_t code = (uint8_t)gr32(event + 2);
    uint32_t mods = gr16(event + 14);
    handle_char(t, s32_mac_roman()[code], mods);
}

static uint32_t scrap_ref(int clear)
{
    int ok = 0;
    if (clear) ctl_guest_call("_ClearCurrentScrap", NULL, 0, &ok);
    uint32_t slot = gcalloc(1, 4);
    ctl_guest_call("_GetCurrentScrap", &slot, 1, &ok);
    uint32_t ref = gr32(slot);
    gfree(slot);
    return ok ? ref : 0;
}

static int32_t scrap_put(uint32_t scrap, uint32_t type, const void *bytes, uint32_t n)
{
    uint32_t data = gmemdup(bytes, n ? n : 1);
    uint32_t args[5] = {scrap, type, 0, n, data};
    int ok = 0;
    int32_t e = (int32_t)ctl_guest_call("_PutScrapFlavor", args, 5, &ok);
    gfree(data);
    return ok ? e : noErr;
}

static uint8_t *scrap_get(uint32_t scrap, uint32_t type, uint32_t *n)
{
    uint32_t size = gcalloc(1, 4);
    uint32_t args[3] = {scrap, type, size};
    int ok = 0;
    uint8_t *out = NULL;
    *n = 0;
    if ((int32_t)ctl_guest_call("_GetScrapFlavorSize", args, 3, &ok) == noErr && ok) {
        uint32_t want = gr32(size), buf = gcalloc(1, want ? want : 1);
        uint32_t dargs[4] = {scrap, type, size, buf};
        if ((int32_t)ctl_guest_call("_GetScrapFlavorData", dargs, 4, &ok) == noErr) {
            *n = gr32(size);
            out = malloc(*n ? *n : 1);
            memcpy(out, g2h(buf), *n);
        }
        gfree(buf);
    }
    gfree(size);
    return out;
}

static uint8_t *styl_bytes(struct txn *t, uint32_t s, uint32_t e, uint32_t *n)
{
    uint32_t runs = count_runs(t, s, e);
    uint8_t *out = calloc(1, 2 + 20 * runs);
    uint16_t count = (uint16_t)runs;
    memcpy(out, &count, 2);
    for (uint32_t k = 0; k < runs; ++k) {
        uint32_t rs = 0, re = 0;
        nth_run(t, s, e, k, &rs, &re);
        const struct tstyle *st = style_at((int)t->sid[rs]);
        uint8_t *p = out + 2 + 20 * k;
        uint32_t start = rs - s;
        int16_t size = (int16_t)(st->size >> 16), height = (int16_t)(size * 1.2 + 0.5), ascent = size;
        memcpy(p, &start, 4);
        memcpy(p + 4, &height, 2);
        memcpy(p + 6, &ascent, 2);
        memcpy(p + 8, &st->family, 2);
        p[10] = st->face;
        memcpy(p + 12, &size, 2);
        memcpy(p + 14, st->color, 6);
    }
    *n = 2 + 20 * runs;
    return out;
}

static int32_t copy_selection(struct txn *t)
{
    uint32_t s = t->sel[0], e = t->sel[1];
    if (s == e) return noErr;
    if (t->echo) return TE_ECHO_COPY;
    uint32_t scrap = scrap_ref(1);
    if (!scrap) return noErr;
    int32_t err = scrap_put(scrap, 'utxt', t->text + s, (e - s) * 2);
    uint32_t n = 0;
    uint8_t *roman = one_byte_text(t->text + s, e - s, &n);
    if (!err) err = scrap_put(scrap, 'TEXT', roman, n);
    free(roman);
    if (!err && count_runs(t, s, e) > 1) {
        uint8_t *styl = styl_bytes(t, s, e, &n);
        err = scrap_put(scrap, 'styl', styl, n);
        free(styl);
    }
    return err;
}

static int32_t txn_copy(struct txn *t)
{
    if (t->sel[0] == t->sel[1]) return noErr;
    if (t->echo) return TE_ECHO_COPY;
    return copy_selection(t);
}

static int32_t txn_cut(struct txn *t)
{
    if (t->echo) return TE_ECHO_COPY;
    if (t->sel[0] == t->sel[1]) return noErr;
    if (!user_writable(t)) return errReadOnlyText;
    int32_t err = copy_selection(t);
    if (err) return err;
    edit(t, t->sel[0], t->sel[1], NULL, C_CUT, 1, ACT_TEXT);
    txn_after_change(t);
    return noErr;
}

static int32_t txn_clear(struct txn *t)
{
    if (t->sel[0] == t->sel[1]) return noErr;
    if (!user_writable(t)) return errReadOnlyText;
    edit(t, t->sel[0], t->sel[1], NULL, C_CLEAR, 3, ACT_TEXT);
    txn_after_change(t);
    return noErr;
}

static void apply_styl(struct tspan *span, const uint8_t *styl, uint32_t n)
{
    if (n < 2) return;
    uint16_t runs;
    memcpy(&runs, styl, 2);
    if (2 + 20u * runs > n) return;
    for (uint32_t k = 0; k < runs; ++k) {
        const uint8_t *p = styl + 2 + 20 * k;
        uint32_t start;
        int16_t family, size;
        memcpy(&start, p, 4);
        memcpy(&family, p + 8, 2);
        memcpy(&size, p + 12, 2);
        uint32_t end = span->len;
        if (k + 1 < runs) memcpy(&end, p + 20, 4);
        struct tstyle st = *style_at((int)(start < span->len ? span->sid[start] : 0));
        st.family = family;
        st.face = p[10];
        if (size > 0) st.size = (int32_t)size << 16;
        memcpy(st.color, p + 14, 6);
        int id = style_intern(&st);
        for (uint32_t j = start; j < end && j < span->len; ++j) span->sid[j] = (uint32_t)id;
    }
}

static int32_t txn_paste(struct txn *t)
{
    if (!user_writable(t)) return errReadOnlyText;
    uint32_t scrap = scrap_ref(0);
    if (!scrap) return noErr;
    uint32_t n = 0;
    struct tspan with;
    memset(&with, 0, sizeof(with));
    int sid = style_for_insert(t, t->sel[0]);
    uint8_t *bytes = scrap_get(scrap, 'utxt', &n);
    if (bytes) {
        span_from_text(&with, (const UniChar *)bytes, n / 2, sid);
    } else if ((bytes = scrap_get(scrap, 'TEXT', &n))) {
        UniChar *u = from_roman(bytes, n);
        span_from_text(&with, u, n, sid);
        free(u);
        uint32_t sn = 0;
        uint8_t *styl = scrap_get(scrap, 'styl', &sn);
        if (styl) {
            apply_styl(&with, styl, sn);
            free(styl);
        }
    } else if ((bytes = scrap_get(scrap, 'PICT', &n))) {
        object_span(&with, X_PICT, bytes, n, sid);
    }
    free(bytes);
    if (!with.len) {
        span_free(&with);
        return paramErr;
    }
    edit(t, t->sel[0], t->sel[1], &with, C_PASTE, 2, ACT_TEXT);
    span_free(&with);
    if (t->sbev != 1) txn_show_offset(t, t->sel[0]);
    txn_after_change(t);
    return noErr;
}

static int scrap_pastable(void)
{
    uint32_t scrap = scrap_ref(0);
    if (!scrap) return 0;
    uint32_t types[3] = {'utxt', 'TEXT', 'PICT'};
    for (int k = 0; k < 3; ++k) {
        uint32_t size = gcalloc(1, 4);
        uint32_t args[3] = {scrap, types[k], size};
        int ok = 0;
        int32_t e = (int32_t)ctl_guest_call("_GetScrapFlavorSize", args, 3, &ok);
        gfree(size);
        if (ok && e == noErr) return 1;
    }
    return 0;
}

static int white(UniChar c) { return c == ' ' || c == '\t' || is_break(c) || c == 0xA0; }

static int whole_word(struct txn *t, CFStringRef s, uint32_t ms, uint32_t me, int rules)
{
    if (!rules) return (ms == 0 || white(t->text[ms - 1])) && (me >= t->len || white(t->text[me]));
    CFStringTokenizerRef tok =
        CFStringTokenizerCreate(NULL, s, CFRangeMake(0, t->len), kCFStringTokenizerUnitWordBoundary, NULL);
    int ok = 0;
    if (tok) {
        CFStringTokenizerGoToTokenAtIndex(tok, ms);
        CFRange r = CFStringTokenizerGetCurrentTokenRange(tok);
        int start_ok = r.location == (CFIndex)ms;
        CFStringTokenizerGoToTokenAtIndex(tok, me ? me - 1 : 0);
        r = CFStringTokenizerGetCurrentTokenRange(tok);
        ok = start_ok && r.location + r.length == (CFIndex)me;
        CFRelease(tok);
    }
    return ok;
}

static int32_t txn_find(struct txn *t, uint32_t match, uint32_t type, uint32_t options, uint32_t a, uint32_t b,
                        uint32_t proc, uint32_t refcon, uint32_t *ms, uint32_t *me)
{
    uint32_t s = a == 0xFFFFFFFFu ? t->sel[0] : txn_clamp(t, a), e = b == 0xFFFFFFFFu ? t->sel[1] : txn_clamp(t, b);
    *ms = *me = 0xFFFFFFFFu;
    if (proc) {
        uint32_t bytes = (e > s ? e - s : 0) * 2;
        uint32_t text = gmemdup(t->text + s, bytes ? bytes : 2);
        uint32_t out = gcalloc(1, 12);
        uint32_t args[11] = {match, type, options, text, 0x100, s, bytes, out, out + 4, out + 8, refcon};
        int32_t err = (int32_t)cpu_call(proc, args, 11);
        int found = gr8(out + 8) != 0;
        if (!err && found) {
            *ms = gr32(out);
            *me = gr32(out + 4);
        }
        gfree(out);
        gfree(text);
        if (err) return err;
        return found ? noErr : TE_NO_MATCH;
    }
    if (type == X_PICT || type == X_MOOV || type == X_SND) {
        for (uint32_t k = s; k < e; ++k) {
            if (t->obj[k]) {
                *ms = k;
                *me = k + 1;
                return noErr;
            }
        }
        return TE_NO_MATCH;
    }
    if (!match || !gr32(match)) return paramErr;
    uint32_t ptr = gr32(match), length = gr32(match + 4), encoding = gr32(match + 8);
    CFStringRef want;
    if (encoding == 0x100 || type == X_UTXT)
        want = CFStringCreateWithCharacters(NULL, gp(ptr), (CFIndex)(length / 2));
    else if (encoding == 0)
        want = CFStringCreateWithBytes(NULL, gp(ptr), (CFIndex)length, kCFStringEncodingMacRoman, false);
    else
        want = CFStringCreateWithBytes(NULL, gp(ptr), (CFIndex)length, (CFStringEncoding)encoding, false);
    if (!want) return paramErr;
    CFIndex n = CFStringGetLength(want);
    CFStringRef hay = text_string(t);
    int32_t result = TE_NO_MATCH;
    UniChar *w = malloc(sizeof(UniChar) * (size_t)(n ? n : 1));
    CFStringGetCharacters(want, CFRangeMake(0, n), w);
    for (uint32_t p = s; n && p + (uint32_t)n <= e; ++p) {
        int hit;
        if (options & 1)
            hit = CFStringCompareWithOptions(hay, want, CFRangeMake(p, n), kCFCompareCaseInsensitive) == kCFCompareEqualTo;
        else
            hit = !memcmp(t->text + p, w, sizeof(UniChar) * (size_t)n);
        if (hit && (options & 2) && !whole_word(t, hay, p, p + (uint32_t)n, (options & 0x80000000u) != 0)) hit = 0;
        if (hit) {
            *ms = p;
            *me = p + (uint32_t)n;
            result = noErr;
            break;
        }
    }
    free(w);
    CFRelease(hay);
    CFRelease(want);
    return result;
}

enum { DOC_PLAIN, DOC_MLTE, DOC_RTF, DOC_QT };

static int doc_type(CFDictionaryRef options, CFStringEncoding *encoding, int *has_encoding)
{
    *has_encoding = 0;
    int type = DOC_MLTE;
    if (!options || CFGetTypeID(options) != CFDictionaryGetTypeID()) return type;
    CFTypeRef t = CFDictionaryGetValue(options, txn_const(C_OPT_TYPE));
    int k = const_index(t);
    if (k == C_TYPE_PLAIN) type = DOC_PLAIN;
    else if (k == C_TYPE_RTF) type = DOC_RTF;
    else if (k == C_TYPE_QT) type = DOC_QT;
    CFTypeRef e = CFDictionaryGetValue(options, txn_const(C_OPT_ENCODING));
    if (e && CFGetTypeID(e) == CFNumberGetTypeID()) {
        int32_t v = 0;
        CFNumberGetValue(e, kCFNumberSInt32Type, &v);
        *encoding = (CFStringEncoding)v;
        *has_encoding = 1;
    }
    return type;
}

static int url_path(uint32_t ref, char *out, size_t size)
{
    CFTypeRef url = guest_cf(ref);
    return url && CFGetTypeID(url) == CFURLGetTypeID() && CFURLGetFileSystemRepresentation(url, true, (UInt8 *)out, (CFIndex)size);
}

static uint8_t *read_file(const char *path, size_t *n, int32_t *err)
{
    int fd = open(path, O_RDONLY);
    *n = 0;
    if (fd < 0) {
        *err = s32_errno_oserr(errno);
        return NULL;
    }
    struct stat st;
    fstat(fd, &st);
    uint8_t *buf = malloc(st.st_size > 0 ? (size_t)st.st_size : 1);
    ssize_t got = st.st_size > 0 ? read(fd, buf, (size_t)st.st_size) : 0;
    close(fd);
    if (got < 0) {
        free(buf);
        *err = ioErr;
        return NULL;
    }
    *n = (size_t)got;
    *err = noErr;
    return buf;
}

static int32_t write_file(const char *path, const void *bytes, size_t n)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0) return s32_errno_oserr(errno);
    ssize_t put = n ? write(fd, bytes, n) : 0;
    close(fd);
    return put == (ssize_t)n ? noErr : ioErr;
}

static int valid_utf8(const uint8_t *p, size_t n)
{
    CFStringRef s = CFStringCreateWithBytes(NULL, p, (CFIndex)n, kCFStringEncodingUTF8, false);
    if (s) CFRelease(s);
    return s != NULL;
}

static int32_t plain_span(struct txn *t, const uint8_t *bytes, size_t n, int has_encoding, CFStringEncoding encoding,
                          uint32_t at, struct tspan *out)
{
    CFStringRef s = NULL;
    if (has_encoding) s = CFStringCreateWithBytes(NULL, bytes, (CFIndex)n, encoding, true);
    else if (n >= 2 && ((bytes[0] == 0xFE && bytes[1] == 0xFF) || (bytes[0] == 0xFF && bytes[1] == 0xFE)))
        s = CFStringCreateWithBytes(NULL, bytes, (CFIndex)n, kCFStringEncodingUnicode, true);
    else if (valid_utf8(bytes, n))
        s = CFStringCreateWithBytes(NULL, bytes, (CFIndex)n, kCFStringEncodingUTF8, false);
    else
        s = CFStringCreateWithBytes(NULL, bytes, (CFIndex)n, kCFStringEncodingMacRoman, false);
    if (!s) return paramErr;
    CFIndex len = CFStringGetLength(s);
    UniChar *u = malloc(sizeof(UniChar) * (size_t)(len ? len : 1));
    CFStringGetCharacters(s, CFRangeMake(0, len), u);
    CFRelease(s);
    span_from_text(out, u, (uint32_t)len, style_for_insert(t, at));
    free(u);
    return noErr;
}

static int32_t replace_with(struct txn *t, uint32_t a, uint32_t b, struct tspan *with)
{
    if (!writable(t)) {
        span_free(with);
        return errReadOnlyText;
    }
    uint32_t s, e;
    range_of(t, a, b, &s, &e);
    int was_empty = !t->len;
    if (with->len || s != e) replace_data(t, s, e, with, s);
    if (was_empty) t->sel[0] = t->sel[1] = t->anchor = 0;
    span_free(with);
    txn_after_change(t);
    return noErr;
}

static int32_t read_url(struct txn *t, uint32_t a, uint32_t b, CFDictionaryRef options, const char *path,
                        CFDictionaryRef *attrs, int forced)
{
    if (attrs) *attrs = NULL;
    CFStringEncoding encoding = 0;
    int has_encoding = 0;
    int type = forced >= 0 ? forced : doc_type(options, &encoding, &has_encoding);
    if (forced >= 0 && options) doc_type(options, &encoding, &has_encoding);
    size_t n = 0;
    int32_t err;
    uint8_t *bytes = read_file(path, &n, &err);
    if (!bytes) return err == fnfErr ? paramErr : err;
    struct tspan with;
    memset(&with, 0, sizeof(with));
    uint32_t s, e;
    range_of(t, a, b, &s, &e);
    if (forced < 0 && type == DOC_MLTE && (n < 5 || memcmp(bytes, "{\\rtf", 5))) type = DOC_PLAIN;
    if (type == DOC_PLAIN) {
        err = plain_span(t, bytes, n, has_encoding, encoding, s, &with);
    } else if (type == DOC_QT) {
        err = allowed_object(X_MOOV) ? noErr : paramErr;
        if (!err) object_span(&with, X_MOOV, bytes, (uint32_t)n, style_for_insert(t, s));
    } else if (!mlte_rtf_read(t, bytes, n, &with, attrs)) {
        err = type == DOC_MLTE ? TE_BAD_DEFAULT_FILE : paramErr;
    }
    free(bytes);
    if (err) {
        span_free(&with);
        return err;
    }
    return replace_with(t, s, e, &with);
}

static CFDataRef range_data(struct txn *t, uint32_t s, uint32_t e, int type, CFStringEncoding encoding,
                            int marked, CFDictionaryRef attributes)
{
    if (type == DOC_PLAIN) {
        CFStringRef str = CFStringCreateWithCharacters(NULL, t->text + s, (CFIndex)(e - s));
        CFDataRef d = CFStringCreateExternalRepresentation(NULL, str, encoding, '?');
        CFRelease(str);
        if (d && encoding == kCFStringEncodingUTF8 && marked) {
            CFMutableDataRef m = CFDataCreateMutable(NULL, 0);
            CFDataAppendBytes(m, (const UInt8 *)"\xEF\xBB\xBF", 3);
            CFDataAppendBytes(m, CFDataGetBytePtr(d), CFDataGetLength(d));
            CFRelease(d);
            d = m;
        }
        return d;
    }
    return mlte_rtf_write(t, s, e, attributes);
}

static void remember(struct txn *t, const char *path, int kind)
{
    free(t->revert_path);
    t->revert_path = path ? strdup(path) : NULL;
    t->revert_kind = kind;
}

static int kind_for_extension(const char *path)
{
    const char *dot = strrchr(path, '.');
    if (dot && (!strcasecmp(dot, ".rtf") || !strcasecmp(dot, ".rtfd"))) return DOC_RTF;
    if (dot && !strcasecmp(dot, ".txtn")) return DOC_MLTE;
    return DOC_PLAIN;
}

static int32_t file_type_span(struct txn *t, uint32_t type, const uint8_t *bytes, size_t n, uint32_t at,
                              struct tspan *out)
{
    memset(out, 0, sizeof(*out));
    switch (type) {
    case 'utxt':
        if (n >= 2 && ((bytes[0] == 0xFE && bytes[1] == 0xFF) || (bytes[0] == 0xFF && bytes[1] == 0xFE)))
            return plain_span(t, bytes, n, 1, kCFStringEncodingUnicode, at, out);
        return plain_span(t, bytes, n & ~(size_t)1, 1, kCFStringEncodingUTF16BE, at, out);
    case 'txtn':
        return mlte_rtf_read(t, bytes, n, out, NULL) ? noErr : TE_BAD_DEFAULT_FILE;
    case 'PICT':
        return data_span(t, X_PICT, n > 512 ? bytes + 512 : bytes, (uint32_t)(n > 512 ? n - 512 : n), at, out);
    case 'MooV':
        return data_span(t, X_MOOV, bytes, (uint32_t)n, at, out);
    case 'sfil':
        return data_span(t, X_SND, bytes, (uint32_t)n, at, out);
    default:
        if (n >= 2 && ((bytes[0] == 0xFE && bytes[1] == 0xFF) || (bytes[0] == 0xFF && bytes[1] == 0xFE)))
            return plain_span(t, bytes, n, 1, kCFStringEncodingUnicode, at, out);
        return data_span(t, X_TEXT, bytes, (uint32_t)n, at, out);
    }
}

static void apply_styl_resource(struct txn *t, const char *path, struct tspan *span)
{
    uint8_t *bytes = NULL;
    uint32_t n = 0;
    if (!s32_resource_read(path, 1, 'styl', 128, &bytes, &n) || !bytes) return;
    if (n >= 2) {
        uint16_t count = (uint16_t)(bytes[0] << 8 | bytes[1]);
        if (2 + 20u * count <= n) {
            uint8_t *native = malloc(n);
            memcpy(native, bytes, n);
            memcpy(native, &count, 2);
            for (uint32_t k = 0; k < count; ++k) {
                uint8_t *p = native + 2 + 20 * k, *q = bytes + 2 + 20 * k;
                uint32_t start = (uint32_t)q[0] << 24 | (uint32_t)q[1] << 16 | (uint32_t)q[2] << 8 | q[3];
                memcpy(p, &start, 4);
                for (int w = 4; w < 20; w += 2) {
                    if (w == 10) continue;
                    uint16_t v = (uint16_t)(q[w] << 8 | q[w + 1]);
                    memcpy(p + w, &v, 2);
                }
            }
            apply_styl(span, native, n);
            free(native);
        }
    }
    free(bytes);
}

static int32_t read_spec_file(struct txn *t, const char *path)
{
    uint8_t finder[32] = {0};
    s32_finder_info_read(path, finder);
    uint32_t type = (uint32_t)finder[0] << 24 | (uint32_t)finder[1] << 16 | (uint32_t)finder[2] << 8 | finder[3];
    size_t n = 0;
    int32_t err;
    uint8_t *bytes = read_file(path, &n, &err);
    if (!bytes) return err;
    struct tspan with;
    err = file_type_span(t, type, bytes, n, 0, &with);
    free(bytes);
    if (err) return err;
    if (type == 'TEXT' || !type) apply_styl_resource(t, path, &with);
    return replace_with(t, 0, t->len, &with);
}

static int32_t revert(struct txn *t)
{
    int32_t err = noErr;
    if (!t->revert_path) {
        struct tspan none;
        memset(&none, 0, sizeof(none));
        if (writable(t)) replace_with(t, 0, t->len, &none);
        clear_undo(t);
    } else if (t->revert_kind == -1) {
        err = read_spec_file(t, t->revert_path);
    } else {
        err = read_url(t, 0, t->len, NULL, t->revert_path, NULL, t->revert_kind);
    }
    t->changes = 0;
    t->sel[0] = t->sel[1] = t->anchor = 0;
    return err;
}

static void put_be16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static int32_t save(struct txn *t, uint32_t type, uint32_t res_type, uint32_t encoding, uint32_t spec, int16_t data_ref,
                    int16_t res_ref)
{
    int fd = s32_fork_fd(data_ref);
    if (fd < 0) return rfNumErr;
    uint8_t *bytes = NULL;
    size_t n = 0;
    if (type == 'txtn') {
        CFDataRef d = mlte_rtf_write(t, 0, t->len, NULL);
        n = (size_t)CFDataGetLength(d);
        bytes = malloc(n ? n : 1);
        memcpy(bytes, CFDataGetBytePtr(d), n);
        CFRelease(d);
    } else if (type == 'utxt' || (type == 'TEXT' && encoding == 2)) {
        n = 2 + 2 * (size_t)t->len;
        bytes = malloc(n);
        put_be16(bytes, 0xFEFF);
        for (uint32_t k = 0; k < t->len; ++k) put_be16(bytes + 2 + 2 * k, t->text[k]);
    } else {
        uint32_t m = 0;
        bytes = one_byte_text(t->text, t->len, &m);
        n = m;
    }
    ssize_t put = n ? write(fd, bytes, n) : 0;
    free(bytes);
    if (put != (ssize_t)n) return ioErr;
    if (type == 'TEXT' && res_type == 'styl' && res_ref > 0) {
        uint32_t sn = 0;
        uint8_t *styl = styl_bytes(t, 0, t->len, &sn);
        int ok = 0;
        uint32_t saved = ctl_guest_call("_CurResFile", NULL, 0, &ok);
        uint32_t ref = (uint32_t)(int32_t)res_ref;
        ctl_guest_call("_UseResFile", &ref, 1, &ok);
        uint32_t args[2] = {'styl', 128};
        uint32_t old = ctl_guest_call("_Get1Resource", args, 2, &ok);
        if (old) ctl_guest_call("_RemoveResource", &old, 1, &ok);
        uint32_t h = new_data_handle(styl, sn);
        uint32_t name = gcalloc(1, 2);
        uint32_t add[4] = {h, 'styl', 128, name};
        ctl_guest_call("_AddResource", add, 4, &ok);
        ctl_guest_call("_WriteResource", &h, 1, &ok);
        ctl_guest_call("_UpdateResFile", &ref, 1, &ok);
        gfree(name);
        ctl_guest_call("_UseResFile", &saved, 1, &ok);
        free(styl);
    }
    char path[PATH_MAX];
    if (spec && s32_spec_path(spec, path, sizeof(path)) == noErr) remember(t, path, -1);
    t->changes = 0;
    return noErr;
}

static CFArrayRef type_identifiers(struct txn *t, uint32_t s, uint32_t e)
{
    int objects = 0;
    for (uint32_t k = s; k < e; ++k) objects |= t->obj[k] != NULL;
    CFStringRef ids[2];
    int n = 0;
    if (objects) {
        ids[n++] = CFSTR("com.apple.rtfd");
    } else if (count_runs(t, s, e) <= 1) {
        ids[n++] = CFSTR("public.plain-text");
        ids[n++] = CFSTR("public.rtf");
    } else {
        ids[n++] = CFSTR("public.rtf");
    }
    return CFArrayCreate(NULL, (const void **)ids, n, &kCFTypeArrayCallBacks);
}

enum { H_TEXT = 1, H_WINDOW = 2, H_WINDOW_FRAMED = 4, H_COMMAND = 8, H_FONT = 16, H_WHEEL = 32 };

static uint32_t event_bytes(uint32_t event, uint32_t name, uint32_t type, void *out, uint32_t room)
{
    uint32_t actual = gcalloc(1, 4), buf = gcalloc(1, room ? room : 1);
    uint32_t args[7] = {event, name, type, 0, room, actual, buf};
    int ok = 0;
    int32_t e = (int32_t)ctl_guest_call("_GetEventParameter", args, 7, &ok);
    uint32_t n = ok && e == noErr ? gr32(actual) : 0;
    if (n > room) n = room;
    if (n) memcpy(out, g2h(buf), n);
    gfree(actual);
    gfree(buf);
    return ok && e == noErr ? (n ? n : 1) : 0;
}

static void txn_click(struct txn *t, CGPoint local, uint32_t mods, double when);
void txn_focus(struct txn *t, int focused);

static int32_t command_process(struct txn *t, uint32_t command)
{
    if (!(t->command_support & 1) || !t->focused) return eventNotHandledErr;
    switch (command) {
    case 'undo': txn_undo(t); return noErr;
    case 'redo': txn_redo(t); return noErr;
    case 'cut ': txn_cut(t); return noErr;
    case 'copy': txn_copy(t); return noErr;
    case 'past': txn_paste(t); return noErr;
    case 'clea': txn_clear(t); return noErr;
    case 'sall':
        set_selection(t, 0, t->len, 0);
        return noErr;
    }
    return eventNotHandledErr;
}

static uint32_t mapped_name(struct txn *t, uint32_t name, uint32_t command, uint32_t key)
{
    if (t->name_mapper) {
        uint32_t args[3] = {name, command, t->name_mapper_data};
        return (uint32_t)cpu_call(t->name_mapper, args, 3);
    }
    if (t->key_mapper) {
        uint32_t args[2] = {key, command};
        return (uint32_t)cpu_call(t->key_mapper, args, 2);
    }
    return 0;
}

static int command_enabled(struct txn *t, uint32_t command, uint32_t *text)
{
    *text = 0;
    int k;
    switch (command) {
    case 'undo':
        k = top_done(t);
        if (k < 0 || t->group) return 0;
        *text = mapped_name(t, t->undo[k]->kind == ACT_GROUP ? s32_cf_to_guest(t->undo[k]->name) : t->undo[k]->guest_name,
                            command, (uint32_t)t->undo[k]->key);
        if (!*text) *text = s32_cf_to_guest(CFSTR("Undo"));
        return 1;
    case 'redo':
        k = next_redo(t);
        if (k < 0 || t->group) return 0;
        *text = mapped_name(t, t->undo[k]->kind == ACT_GROUP ? s32_cf_to_guest(t->undo[k]->name) : t->undo[k]->guest_name,
                            command, (uint32_t)t->undo[k]->key);
        if (!*text) *text = s32_cf_to_guest(CFSTR("Redo"));
        return 1;
    case 'cut ':
    case 'clea': return t->sel[0] != t->sel[1] && writable(t);
    case 'copy': return t->sel[0] != t->sel[1];
    case 'past': return writable(t) && scrap_pastable();
    case 'sall': return 1;
    }
    return -1;
}

static int32_t command_update(struct txn *t, uint32_t event)
{
    if (!(t->command_support & 2) || !t->focused) return eventNotHandledErr;
    uint8_t cmd[16] = {0};
    if (!event_bytes(event, '----', 'hcmd', cmd, 16)) return eventNotHandledErr;
    uint32_t command, menu;
    uint16_t item;
    memcpy(&command, cmd + 4, 4);
    memcpy(&menu, cmd + 8, 4);
    memcpy(&item, cmd + 12, 2);
    uint32_t text = 0;
    int on = command_enabled(t, command, &text);
    if (on < 0) return eventNotHandledErr;
    if (menu && item) {
        int ok = 0;
        uint32_t args[2] = {menu, item};
        ctl_guest_call(on ? "_EnableMenuItem" : "_DisableMenuItem", args, 2, &ok);
        if (text) {
            uint32_t targs[3] = {menu, item, text};
            ctl_guest_call("_SetMenuItemTextWithCFString", targs, 3, &ok);
        }
    }
    return noErr;
}

static int32_t text_event(struct txn *t, uint32_t event, uint32_t kind)
{
    if (!t->focused) return eventNotHandledErr;
    if (kind != 2) return eventNotHandledErr;
    UniChar chars[256];
    uint32_t n = event_bytes(event, 'tstx', 'utxt', chars, sizeof(chars));
    if (!n) return eventNotHandledErr;
    uint32_t mods = 0, raw = 0;
    if (event_bytes(event, 'tske', 'evnt', &raw, 4) && raw) event_bytes(raw, 'kmod', 'magn', &mods, 4);
    for (uint32_t k = 0; k < n / 2; ++k) handle_char(t, chars[k], mods);
    return noErr;
}

static int32_t font_event(struct txn *t, uint32_t event, uint32_t kind)
{
    if (!t->focused || kind != 2) return eventNotHandledErr;
    static const uint8_t bits[] = {FONT_BOLD, FONT_ITALIC, FONT_UNDERLINE, FONT_CONDENSE, FONT_EXTEND};
    uint8_t attrs[12 * 7];
    uint32_t n = 0;
    int16_t family = 0, style = 0;
    int32_t size = 0;
    if (event_bytes(event, 'fmfm', 'fmfm', &family, 2)) {
        memcpy(attrs + 12 * n, &(uint32_t){A_FONT}, 4);
        memcpy(attrs + 12 * n + 4, &(uint32_t){2}, 4);
        memcpy(attrs + 12 * n + 8, &(uint32_t){(uint16_t)family}, 4);
        ++n;
    }
    if (event_bytes(event, 'fmst', 'fmst', &style, 2)) {
        for (uint32_t k = 0; k < 5; ++k) {
            memcpy(attrs + 12 * n, &(uint32_t){U_BOLD + k}, 4);
            memcpy(attrs + 12 * n + 4, &(uint32_t){1}, 4);
            memcpy(attrs + 12 * n + 8, &(uint32_t){(style & bits[k]) != 0}, 4);
            ++n;
        }
    }
    if (event_bytes(event, 'ausz', 'fixd', &size, 4)) {
        memcpy(attrs + 12 * n, &(uint32_t){A_SIZE}, 4);
        memcpy(attrs + 12 * n + 4, &(uint32_t){4}, 4);
        memcpy(attrs + 12 * n + 8, &size, 4);
        ++n;
    }
    if (!n) return eventNotHandledErr;
    uint32_t g = gmemdup(attrs, 12 * n);
    set_type_attributes(t, n, g, 0xFFFFFFFFu, 0xFFFFFFFFu, 1);
    gfree(g);
    return noErr;
}

static void handler_entry(struct gcall *c)
{
    struct txn *t = txn_of(A(c, 2));
    uint32_t event = A(c, 1);
    if (!t) {
        R32(c, (uint32_t)eventNotHandledErr);
        return;
    }
    uint32_t cls = carbon_event_class(event), kind = carbon_event_kind(event);
    int32_t r = eventNotHandledErr;
    switch (cls) {
    case 'text': r = text_event(t, event, kind); break;
    case 'font': r = font_event(t, event, kind); break;
    case 'cmds':
        if (kind == 1) {
            uint8_t cmd[16] = {0};
            if (event_bytes(event, '----', 'hcmd', cmd, 16)) {
                uint32_t command;
                memcpy(&command, cmd + 4, 4);
                r = command_process(t, command);
            }
        } else if (kind == 2) {
            r = command_update(t, event);
        }
        break;
    case 'wind': {
        if (kind == 2) {
            txn_draw(t, 0, 1, 1, NULL);
            if (t->whole_window && !t->framed) r = noErr; /* beside text in a frame the program draws the rest */
        } else if (kind == 37) {
            double h = 0, v = 0;
            struct cwindow *w = carbon_window(t->window);
            if (w && carbon_event_get_point(event, 'mloc', &h, &v)) {
                CGPoint p = ctl_window_to_port(w, ctl_global_to_window(w, h, v));
                if (CGRectContainsPoint(t->view, p)) {
                    uint32_t mods = 0;
                    carbon_event_get_param(event, 'kmod', 'magn', 4, &mods);
                    txn_click(t, p, mods, carbon_event_time(event));
                    r = noErr;
                }
            }
        } else if (kind == 5 && t->whole_window && !t->framed) {
            txn_focus(t, 1);
        } else if (kind == 6 && t->whole_window && !t->framed) {
            txn_focus(t, 0);
        } else if (kind == 29 && t->whole_window && !t->framed) {
            struct cwindow *w = carbon_window(t->window);
            if (w) {
                int16_t r16[4];
                wm_port_rect(w->port, r16);
                t->view = ctl_rect_from_qd(r16);
                if (t->wrap_view) {
                    t->dest = t->view;
                    t->dest.size.width = fmax(0, t->view.size.width - ((t->options & O_VSCROLL) ? SB_WIDTH - 1 : 0));
                }
                txn_after_change(t);
            }
        }
        break;
    }
    }
    R32(c, (uint32_t)r);
}

static uint32_t handler_proc(void)
{
    static uint32_t proc;
    if (!proc) proc = bridge_callback(handler_entry, "MLTE event handler");
    return proc;
}

static uint32_t install(uint32_t target, int what, uint32_t ref)
{
    uint32_t specs[32];
    uint32_t n = 0;
    if (what & H_TEXT) {
        static const uint32_t kinds[] = {1, 2, 3, 4, 6, 7};
        for (int k = 0; k < 6; ++k) specs[2 * n] = 'text', specs[2 * n + 1] = kinds[k], ++n;
    }
    if (what & H_FONT) {
        specs[2 * n] = 'font', specs[2 * n + 1] = 1, ++n;
        specs[2 * n] = 'font', specs[2 * n + 1] = 2, ++n;
    }
    if (what & H_COMMAND) {
        specs[2 * n] = 'cmds', specs[2 * n + 1] = 1, ++n;
        specs[2 * n] = 'cmds', specs[2 * n + 1] = 2, ++n;
    }
    if (what & (H_WINDOW | H_WINDOW_FRAMED)) {
        specs[2 * n] = 'wind', specs[2 * n + 1] = 2, ++n;
        specs[2 * n] = 'wind', specs[2 * n + 1] = 37, ++n;
        if (what & H_WINDOW) {
            specs[2 * n] = 'wind', specs[2 * n + 1] = 5, ++n;
            specs[2 * n] = 'wind', specs[2 * n + 1] = 6, ++n;
            specs[2 * n] = 'wind', specs[2 * n + 1] = 29, ++n;
        }
    }
    if (what & H_WHEEL) specs[2 * n] = 'mous', specs[2 * n + 1] = 10, ++n;
    uint32_t out = 0;
    if (carbon_install_handler(target, handler_proc(), n, specs, ref, 0, &out) != noErr) return 0;
    return out;
}

static void remove_handler(uint32_t h)
{
    if (!h) return;
    int ok = 0;
    ctl_guest_call("_RemoveEventHandler", &h, 1, &ok);
}

static void remove_window_handlers(struct txn *t)
{
    for (int k = 0; k < t->nhandlers; ++k) remove_handler(t->handlers[k]);
    t->nhandlers = 0;
}

static void remove_target_handlers(struct txn *t)
{
    for (int k = 0; k < t->ntarget_handlers; ++k) remove_handler(t->target_handlers[k]);
    t->ntarget_handlers = 0;
}

static uint32_t target_of_object(uint32_t object)
{
    if (!object) return 0;
    struct cwindow *w = carbon_window(object);
    if (w) return w->target;
    struct hiobject *o = hiobject_live(object);
    return o ? o->target : 0;
}

static void install_target(struct txn *t, uint32_t object)
{
    remove_target_handlers(t);
    t->target = object;
    uint32_t target = target_of_object(object);
    if (!target) return;
    uint32_t h = install(target, H_TEXT | H_FONT | H_COMMAND, t->ref);
    if (h) t->target_handlers[t->ntarget_handlers++] = h;
}

static void attach(struct txn *t, uint32_t window, uint32_t gworld)
{
    if (t->window) {
        remove_window_handlers(t);
        remove_target_handlers(t);
        txn_drop_scrollbars(t);
        t->target = 0;
    }
    t->window = window;
    t->gworld = window ? 0 : gworld;
    if (t->cg && window) {
        CGContextRelease(t->cg);
        t->cg = NULL;
    }
    struct cwindow *w = carbon_window(window);
    if (w) {
        if (t->whole_window && !t->framed) {
            int16_t r[4];
            wm_port_rect(w->port, r);
            t->view = ctl_rect_from_qd(r);
            t->dest = t->view;
            t->dest.size.width = fmax(0, t->view.size.width - ((t->options & O_VSCROLL) ? SB_WIDTH - 1 : 0));
        }
        uint32_t h = install(w->target, t->whole_window && !t->framed ? H_WINDOW : H_WINDOW_FRAMED, t->ref);
        if (h) t->handlers[t->nhandlers++] = h;
        install_target(t, window);
        txn_make_scrollbars(t);
    }
    txn_after_change(t);
}

static uint32_t window_for_port(uint32_t port)
{
    for (struct cwindow *w = carbon_windows(); w; w = w->next) {
        if (!w->disposed && (w->port == port || w->ref == port)) return w->ref;
    }
    return 0;
}

void txn_focus(struct txn *t, int focused)
{
    focused = focused != 0;
    if (t->focused == focused) return;
    t->focused = focused;
    if (!focused) end_typing(t);
    txn_sync_scrollbars(t);
    txn_redraw(t);
}

static void contextual_menu(struct txn *t, CGPoint p, uint32_t at)
{
    if (t->sel[0] == t->sel[1] || at < t->sel[0] || at > t->sel[1]) {
        uint32_t s = txn_word_start(t, at < t->len && txn_word_end(t, at) > at ? at + 1 : at);
        t->sel[0] = s;
        t->sel[1] = txn_word_end(t, s);
        t->anchor = s;
        t->has_ins = 0;
        end_typing(t);
        txn_redraw(t);
    }
    int ok = 0;
    uint32_t slot = gcalloc(1, 4);
    uint32_t cargs[3] = {0, 0, slot};
    ctl_guest_call("_CreateNewMenu", cargs, 3, &ok);
    uint32_t menu = gr32(slot);
    if (!ok || !menu) {
        gfree(slot);
        return;
    }
    static const struct {
        const char *title;
        uint32_t command;
    } items[] = {{"Cut", 'cut '}, {"Copy", 'copy'}, {"Paste", 'past'}, {"Select All", 'sall'}};
    for (int k = 0; k < 4; ++k) {
        CFStringRef title = CFStringCreateWithCString(NULL, items[k].title, kCFStringEncodingUTF8);
        uint32_t aargs[5] = {menu, s32_cf_to_guest(title), 0, items[k].command, 0};
        ctl_guest_call("_AppendMenuItemTextWithCFString", aargs, 5, &ok);
        uint32_t text = 0;
        int on = command_enabled(t, items[k].command, &text);
        uint32_t eargs[2] = {menu, (uint32_t)k + 1};
        ctl_guest_call(on ? "_EnableMenuItem" : "_DisableMenuItem", eargs, 2, &ok);
    }
    if (t->menu_setup) {
        uint32_t args[3] = {menu, t->ref, t->menu_setup_data};
        cpu_call(t->menu_setup, args, 3);
    }
    struct cwindow *w = carbon_window(t->window);
    double gh = p.x, gv = p.y, left = 0, top = 0;
    if (w) {
        carbon_window_content_origin(w, &left, &top);
        gh += left;
        gv += top;
    }
    uint32_t out = gcalloc(1, 16);
    uint32_t where = (uint32_t)(uint16_t)(int16_t)lround(gv) | (uint32_t)(uint16_t)(int16_t)lround(gh) << 16;
    uint32_t margs[9] = {menu, where, 0, 0, 0, 0, out, out + 4, out + 8};
    ctl_guest_call("_ContextualMenuSelect", margs, 9, &ok);
    uint16_t item = gr16(out + 8);
    if (ok && item >= 1 && item <= 4 && gr32(out) == 1) {
        int keep = t->command_support;
        t->command_support |= 1;
        int focused = t->focused;
        t->focused = 1;
        command_process(t, items[item - 1].command);
        t->focused = focused;
        t->command_support = (uint32_t)keep;
    }
    gfree(out);
    ctl_guest_call("_DisposeMenu", &menu, 1, &ok);
    gfree(slot);
}

static void txn_click(struct txn *t, CGPoint p, uint32_t mods, double when)
{
    if (!t->sel_on) return;
    CGRect vb = vbar_rect(t), hb = hbar_rect(t);
    if (CGRectContainsPoint(vb, p) || CGRectContainsPoint(hb, p)) return;
    uint32_t at = txn_point_offset(t, p);
    if (mods & 0x1000) {
        contextual_menu(t, p, at);
        return;
    }
    int ok = 0;
    uint32_t ticks = ctl_guest_call("_GetDblTime", NULL, 0, &ok);
    double dbl = ok && ticks ? ticks / 60.0 : 0.5;
    int clicks = 1;
    if (when - t->last_click_time < dbl && fabs(p.x - t->last_click_h) <= 4 && fabs(p.y - t->last_click_v) <= 4)
        clicks = t->last_click_count % 4 + 1;
    t->last_click_count = clicks;
    t->last_click_time = when;
    t->last_click_h = p.x;
    t->last_click_v = p.y;
    uint32_t s = at, e = at;
    if (clicks == 2) {
        s = txn_word_start(t, at < t->len && txn_word_end(t, at) > at ? at + 1 : at);
        e = txn_word_end(t, s);
    } else if (clicks == 3) {
        layout_ensure(t);
        int l = txn_line_of(t, at);
        if (l >= 0) {
            s = t->lines[l].start;
            e = t->lines[l].end;
        }
    } else if (clicks == 4) {
        s = at;
        while (s > 0 && !is_break(t->text[s - 1])) --s;
        e = at;
        while (e < t->len && !is_break(t->text[e])) ++e;
        if (e < t->len) ++e;
    }
    if ((mods & 0x200) && clicks == 1) {
        move_selection(t, at, 1);
        return;
    }
    t->sel[0] = s;
    t->sel[1] = e;
    t->anchor = s;
    t->has_ins = 0;
    end_typing(t);
    for (;;) {
        struct track_event te;
        if (!carbon_track_next(1, 0.05, 0, 0, &te)) break;
        if (te.kind == TRACK_UP || te.kind == TRACK_RELEASED || te.kind == TRACK_CANCEL) break;
        if (te.kind != TRACK_DRAGGED && te.kind != TRACK_MOVED) continue;
        struct cwindow *w = carbon_window(t->window);
        if (!w) break;
        CGPoint q = ctl_window_to_port(w, ctl_global_to_window(w, te.h, te.v));
        uint32_t to = txn_point_offset(t, q);
        t->sel[0] = s < to ? s : to;
        t->sel[1] = e > to ? e : to;
        txn_redraw(t);
    }
    txn_redraw(t);
}

static void delete_object(struct txn *t)
{
    remove_window_handlers(t);
    remove_target_handlers(t);
    txn_drop_scrollbars(t);
    for (struct txn **p = &mlte_objects; *p; p = &(*p)->next) {
        if (*p == t) {
            *p = t->next;
            break;
        }
    }
    clear_undo(t);
    for (uint32_t k = 0; k < t->len; ++k) obj_free(t->obj[k]);
    free(t->text);
    free(t->sid);
    free(t->obj);
    free(t->undo);
    for (int k = 0; k < t->nlines; ++k)
        if (t->lines[k].ct) CFRelease(t->lines[k].ct);
    free(t->lines);
    if (t->group) free_action(t->group);
    if (t->group_counts) CFRelease(t->group_counts);
    if (t->cg) CGContextRelease(t->cg);
    if (t->ax) hiobject_release(t->ax);
    free(t->revert_path);
    handle_drop(t->ref);
    free(t);
}

#define OBJ(var)                                                                                                       \
    struct txn *var = txn_of(A(c, 0));                                                                                 \
    if (!var) {                                                                                                        \
        R32(c, (uint32_t)paramErr);                                                                                    \
        return;                                                                                                        \
    }

#define OBJ_VOID(var)                                                                                                  \
    struct txn *var = txn_of(A(c, 0));                                                                                 \
    if (!var) return;

#define NOT_VIEW(var)                                                                                                  \
    if (var->owner) {                                                                                                  \
        R32(c, (uint32_t)TE_DISABLED);                                                                                 \
        return;                                                                                                        \
    }

static CGRect guest_hirect(uint32_t p)
{
    float f[4];
    memcpy(f, g2h(p), 16);
    return CGRectMake(f[0], f[1], f[2], f[3]);
}

BRIDGE(b_TXNCreateObject)
{
    if (A(c, 2)) gw32(A(c, 2), 0);
    if (!A(c, 2)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    CGRect frame = A(c, 0) ? guest_hirect(A(c, 0)) : CGRectZero;
    struct txn *t = txn_new(A(c, 1), A(c, 0) ? &frame : NULL);
    gw32(A(c, 2), t->ref);
    R32(c, noErr);
}

BRIDGE(b_TXNDeleteObject)
{
    OBJ_VOID(t);
    if (t->owner) return;
    delete_object(t);
}

struct ctl_txn_backend {
    uint32_t (*create)(struct hiobject *v, uint32_t frame_options);
    void (*dispose)(struct hiobject *v, uint32_t txn);
    void (*draw)(struct hiobject *v, uint32_t txn, CGContextRef cg);
    int32_t (*handle)(struct hiobject *v, uint32_t txn, uint32_t event, uint32_t kind);
    void (*focus)(struct hiobject *v, uint32_t txn, int focused);
    CFStringRef (*copy_text)(uint32_t txn, int selected);
    int32_t (*put_text)(uint32_t txn, CFStringRef text, int selected);
    int (*selection)(uint32_t txn, int32_t sel[2], int set);
};

void ctl_set_txn_backend(const struct ctl_txn_backend *backend);

static uint32_t view_create(struct hiobject *v, uint32_t options)
{
    CGRect b = ctl_bounds(v);
    struct txn *t = txn_new(options, &b);
    t->owner = v;
    t->target = v->ref;
    t->wrap_view = 1;
    return t->ref;
}

static void view_dispose(struct hiobject *v, uint32_t ref)
{
    struct txn *t = txn_of(ref);
    if (t) delete_object(t);
}

static void view_draw(struct hiobject *v, uint32_t ref, CGContextRef cg) { mlte_view_draw(ref, cg); }

static int32_t view_handle(struct hiobject *v, uint32_t ref, uint32_t event, uint32_t kind)
{
    struct txn *t = txn_of(ref);
    if (!t) return eventNotHandledErr;
    mlte_follow_owner(t);
    uint32_t cls = carbon_event_class(event);
    if (cls == 'text' || cls == 'font') return cls == 'text' ? text_event(t, event, kind) : font_event(t, event, kind);
    if (cls == 'cmds' && kind == 1) {
        uint8_t cmd[16] = {0};
        if (!event_bytes(event, '----', 'hcmd', cmd, 16)) return eventNotHandledErr;
        uint32_t command;
        memcpy(&command, cmd + 4, 4);
        return command_process(t, command);
    }
    if (cls == 'cmds' && kind == 2) return command_update(t, event);
    if (cls == 'cntl' && kind == 51) {
        float f[2];
        if (!carbon_event_get_param(event, 'mloc', 'hipt', 8, f)) return eventNotHandledErr;
        uint32_t mods = 0;
        carbon_event_get_param(event, 'kmod', 'magn', 4, &mods);
        txn_click(t, ctl_event_to_local(v, CGPointMake(f[0], f[1])), mods, carbon_event_time(event));
        int16_t part = 2;
        carbon_event_set_param(event, 'cprt', 'cprt', 2, &part);
        return noErr;
    }
    return eventNotHandledErr;
}

static void view_focus(struct hiobject *v, uint32_t ref, int focused)
{
    struct txn *t = txn_of(ref);
    if (t) txn_focus(t, focused);
}

static CFStringRef view_copy_text(uint32_t ref, int selected)
{
    struct txn *t = txn_of(ref);
    if (!t) return NULL;
    uint32_t from = selected ? t->sel[0] : 0, to = selected ? t->sel[1] : t->len;
    return CFStringCreateWithCharacters(NULL, t->text + from, (CFIndex)(to - from));
}

static int32_t view_put_text(uint32_t ref, CFStringRef text, int selected)
{
    struct txn *t = txn_of(ref);
    if (!t) return paramErr;
    CFIndex n = CFStringGetLength(text);
    UniChar *chars = malloc((size_t)(n + 1) * sizeof(*chars));
    if (!chars) return memFullErr;
    CFStringGetCharacters(text, CFRangeMake(0, n), chars);
    int32_t status = set_data_bytes(t, X_UTXT, chars, (uint32_t)n * 2, selected ? t->sel[0] : 0, selected ? t->sel[1] : t->len);
    free(chars);
    return status;
}

static int view_selection(uint32_t ref, int32_t sel[2], int set)
{
    struct txn *t = txn_of(ref);
    if (!t) return 0;
    if (set) set_selection(t, (uint32_t)(sel[0] < 0 ? 0 : sel[0]), (uint32_t)(sel[1] < 0 ? 0 : sel[1]), 1);
    sel[0] = (int32_t)t->sel[0];
    sel[1] = (int32_t)t->sel[1];
    return 1;
}

static const struct ctl_txn_backend view_backend = {view_create, view_dispose,   view_draw,     view_handle,
                                                    view_focus,  view_copy_text, view_put_text, view_selection};

BRIDGE(b_TXNInitTextension)
{
    if (initialized) {
        R32(c, noErr);
        return;
    }
    initialized = 1;
    mlte_init_flags = A(c, 2);
    nproc_fonts = 0;
    uint32_t n = A(c, 1) > 8 ? 8 : A(c, 1);
    for (uint32_t k = 0; A(c, 0) && k < n; ++k) {
        uint32_t p = A(c, 0) + 14 * k;
        uint32_t encoding = gr32(p + 8);
        proc_fonts[nproc_fonts++] = (struct tfontdef){(int16_t)(encoding & 0xFF), (int16_t)(int32_t)gr32(p),
                                                       (int32_t)gr32(p + 4), gr8(p + 12), encoding};
    }
    R32(c, noErr);
}

BRIDGE(b_TXNTerminateTextension)
{
    initialized = 0;
    mlte_init_flags = 0;
    nproc_fonts = 0;
}

BRIDGE(b_TXNVersionInformation)
{
    if (A(c, 0)) gw32(A(c, 0), 3);
    R32(c, 0x01608000);
}

BRIDGE(b_TXNSetFontDefaults)
{
    OBJ(t);
    uint32_t n = A(c, 1) > 8 ? 8 : A(c, 1);
    if (n && !A(c, 2)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    t->nfonts = 0;
    for (uint32_t k = 0; k < n; ++k) {
        uint32_t p = A(c, 2) + 14 * k, encoding = gr32(p + 8);
        t->fonts[t->nfonts++] = (struct tfontdef){(int16_t)(encoding & 0xFF), (int16_t)(int32_t)gr32(p),
                                                  (int32_t)gr32(p + 4), gr8(p + 12), encoding};
    }
    R32(c, noErr);
}

BRIDGE(b_TXNGetFontDefaults)
{
    OBJ(t);
    if (!A(c, 1)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (A(c, 2)) {
        uint32_t room = gr32(A(c, 1)), n = room < (uint32_t)t->nfonts ? room : (uint32_t)t->nfonts;
        for (uint32_t k = 0; k < n; ++k) {
            uint32_t p = A(c, 2) + 14 * k;
            gw32(p, (uint32_t)(int32_t)t->fonts[k].family);
            gw32(p + 4, (uint32_t)t->fonts[k].size);
            gw32(p + 8, t->fonts[k].encoding);
            gw8(p + 12, t->fonts[k].face);
        }
    }
    gw32(A(c, 1), (uint32_t)t->nfonts);
    R32(c, noErr);
}

BRIDGE(b_TXNGetSelection)
{
    OBJ_VOID(t);
    if (A(c, 1)) gw32(A(c, 1), t->sel[0]);
    if (A(c, 2)) gw32(A(c, 2), t->sel[1]);
}

BRIDGE(b_TXNSetSelection)
{
    OBJ(t);
    set_selection(t, A(c, 1), A(c, 2), 1);
    R32(c, noErr);
}

BRIDGE(b_TXNSelectAll)
{
    OBJ_VOID(t);
    set_selection(t, 0, t->len, 0);
}

BRIDGE(b_TXNIsSelectionEmpty)
{
    struct txn *t = txn_of(A(c, 0));
    R32(c, t ? t->sel[0] == t->sel[1] : 0);
}

BRIDGE(b_TXNShowSelection)
{
    OBJ_VOID(t);
    txn_show_offset(t, (uint8_t)A(c, 1) ? t->sel[1] : t->sel[0]);
}

BRIDGE(b_TXNShowOffset)
{
    OBJ_VOID(t);
    txn_show_offset(t, A(c, 1) == 0xFFFFFFFFu ? t->sel[0] : txn_clamp(t, A(c, 1)));
}

BRIDGE(b_TXNDataSize)
{
    struct txn *t = txn_of(A(c, 0));
    R32(c, t ? t->len * 2 : 0);
}

BRIDGE(b_TXNGetData)
{
    OBJ(t);
    R32(c, (uint32_t)get_data(t, A(c, 1), A(c, 2), A(c, 3), t->encoding_option == 1 ? X_TEXT : X_UTXT));
}

BRIDGE(b_TXNGetDataEncoded)
{
    OBJ(t);
    R32(c, (uint32_t)get_data(t, A(c, 1), A(c, 2), A(c, 3), A(c, 4) == X_TEXT ? X_TEXT : X_UTXT));
}

BRIDGE(b_TXNSetData)
{
    OBJ(t);
    uint32_t before = t->changes;
    int32_t err = set_data_bytes(t, A(c, 1), A(c, 2) ? AP(c, 2) : NULL, A(c, 3), A(c, 4), A(c, 5));
    if (t->changes != before) ++t->changes;
    R32(c, (uint32_t)err);
}

BRIDGE(b_TXNFlattenObjectToCFDataRef)
{
    OBJ(t);
    if (A(c, 2)) gw32(A(c, 2), 0);
    if (!A(c, 2)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    CFDataRef d = NULL;
    if (!t->len && (A(c, 1) == X_TEXT || A(c, 1) == X_UTXT)) {
        R32(c, noErr);
        return;
    }
    switch (A(c, 1)) {
    case X_TEXT: {
        uint32_t n = 0;
        uint8_t *b = one_byte_text(t->text, t->len, &n);
        d = CFDataCreate(NULL, b, n);
        free(b);
        break;
    }
    case X_UTXT: {
        CFMutableDataRef m = CFDataCreateMutable(NULL, 0);
        CFDataAppendBytes(m, (const UInt8 *)"\xFF\xFE", 2);
        CFDataAppendBytes(m, (const UInt8 *)t->text, (CFIndex)t->len * 2);
        d = m;
        break;
    }
    case X_RTF:
    case X_TXTN: d = mlte_rtf_write(t, 0, t->len, NULL); break;
    default: R32(c, (uint32_t)paramErr); return;
    }
    gw32(A(c, 2), s32_cf_to_guest(d));
    R32(c, noErr);
}

BRIDGE(b_TXNCopyTypeIdentifiersForRange)
{
    OBJ(t);
    if (!A(c, 3)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    uint32_t s, e;
    range_of(t, A(c, 1), A(c, 2), &s, &e);
    gw32(A(c, 3), s32_cf_to_guest(type_identifiers(t, s, e)));
    R32(c, noErr);
}

BRIDGE(b_TXNCountRunsInRange)
{
    OBJ(t);
    uint32_t s, e;
    range_of(t, A(c, 1), A(c, 2), &s, &e);
    if (A(c, 3)) gw32(A(c, 3), count_runs(t, s, e));
    R32(c, noErr);
}

BRIDGE(b_TXNGetIndexedRunInfoFromRange)
{
    OBJ(t);
    uint32_t s, e, rs = 0, re = 0;
    range_of(t, A(c, 2), A(c, 3), &s, &e);
    if (!nth_run(t, s, e, A(c, 1), &rs, &re)) {
        R32(c, (uint32_t)TE_INVALID_RUN);
        return;
    }
    if (A(c, 4)) gw32(A(c, 4), rs);
    if (A(c, 5)) gw32(A(c, 5), re);
    if (A(c, 6)) gw32(A(c, 6), t->obj[rs] ? t->obj[rs]->type : X_UTXT);
    int32_t result = noErr;
    const struct tstyle *st = style_at((int)t->sid[rs]);
    for (uint32_t k = 0; A(c, 8) && k < A(c, 7); ++k) {
        if (read_attr(st, A(c, 8) + 12 * k) != noErr) result = TE_SOME_TAGS_INVALID;
    }
    R32(c, (uint32_t)result);
}

BRIDGE(b_TXNSetTypeAttributes)
{
    OBJ(t);
    if (A(c, 1) && !A(c, 2)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    R32(c, (uint32_t)set_type_attributes(t, A(c, 1), A(c, 2), A(c, 3), A(c, 4), 1));
}

BRIDGE(b_TXNGetContinuousTypeAttributes)
{
    OBJ(t);
    uint32_t s = t->sel[0], e = t->sel[1];
    int first = s < e ? (int)t->sid[s] : style_for_insert(t, s);
    const struct tstyle *f = style_at(first);
    uint32_t flags = 0x1F;
    for (uint32_t k = s; k < e; ++k) {
        const struct tstyle *x = style_at((int)t->sid[k]);
        if (x->family != f->family) flags &= ~1u;
        if (x->size != f->size) flags &= ~2u;
        if (x->face != f->face) flags &= ~4u;
        if (memcmp(x->color, f->color, 6)) flags &= ~8u;
        if (x->nextras != f->nextras || (int)t->sid[k] != first) flags &= ~16u;
    }
    uint32_t asked = 0;
    for (uint32_t k = 0; A(c, 3) && k < A(c, 2); ++k) {
        uint32_t tag = gr32(A(c, 3) + 12 * k);
        asked |= tag == A_FONT || tag == A_FNTN || tag == U_FONT ? 1
                 : tag == A_SIZE || tag == U_SIZE                ? 2
                 : tag == A_FACE                                 ? 4
                 : tag == A_KLOR || tag == U_COLOR               ? 8
                                                                 : 16;
    }
    if (A(c, 1)) gw32(A(c, 1), flags & asked);
    int32_t result = noErr;
    for (uint32_t k = 0; A(c, 3) && k < A(c, 2); ++k) {
        if (read_attr(f, A(c, 3) + 12 * k) != noErr) result = TE_SOME_TAGS_INVALID;
    }
    R32(c, (uint32_t)result);
}

/* The dictionary has plain targets and functions as its values, without callbacks. */
static uint32_t event_info_value(CFDictionaryRef dict, CFStringRef key)
{
    const void *v = CFDictionaryGetValue(dict, key);
    uint32_t value = 0;
    if (!((uintptr_t)v >> 32)) return (uint32_t)(uintptr_t)v;
    if (CFGetTypeID(v) == CFNumberGetTypeID()) CFNumberGetValue(v, kCFNumberSInt32Type, &value);
    return value;
}

static int32_t carbon_events_control(struct txn *t, uint32_t info)
{
    remove_target_handlers(t);
    if (!info || !gr8(info)) return noErr;
    CFTypeRef dict = guest_cf(gr32(info + 4));
    if (!dict || CFGetTypeID(dict) != CFDictionaryGetTypeID()) return noErr;
    static const struct {
        const char *key;
        int what;
    } keys[] = {{"TextInput", H_TEXT}, {"WindowEvent", H_WINDOW_FRAMED}, {"WindowResize", H_WINDOW},
                {"CommandTarget", H_COMMAND}, {"CommandUpdate", H_COMMAND}, {"FontPanel", H_FONT},
                {"WheelMouseEvent", H_WHEEL}, {"TSMDocumentAccess", H_TEXT}};
    for (size_t k = 0; k < sizeof(keys) / sizeof(keys[0]) && t->ntarget_handlers < 4; ++k) {
        CFStringRef key = CFStringCreateWithCString(NULL, keys[k].key, kCFStringEncodingUTF8);
        uint32_t target = event_info_value(dict, key);
        CFRelease(key);
        if (!target || !carbon_target_valid(target)) continue;
        uint32_t h = install(target, keys[k].what, t->ref);
        if (h) t->target_handlers[t->ntarget_handlers++] = h;
    }
    uint32_t mapper = event_info_value(dict, CFSTR("ActionNameMapper"));
    if (mapper) t->name_mapper = mapper;
    mapper = event_info_value(dict, CFSTR("ActionKeyMapper"));
    if (mapper) t->key_mapper = mapper;
    return noErr;
}

BRIDGE(b_TXNSetTXNObjectControls)
{
    OBJ(t);
    if ((uint8_t)A(c, 1)) controls_default(t);
    for (uint32_t k = 0; k < A(c, 2); ++k) {
        uint32_t value = gr32(A(c, 4) + 4 * k);
        if (gr32(A(c, 3) + 4 * k) != TAG_AUIN || !value || value == 0xFFFFFFFFu || t->nowrap) continue;
        R32(c, (uint32_t)TE_CANNOT_AUTOINDENT);
        return;
    }
    for (uint32_t k = 0; k < A(c, 2); ++k) {
        uint32_t tag = gr32(A(c, 3) + 4 * k), value = gr32(A(c, 4) + 4 * k);
        int32_t err;
        if (tag == U_ROTATION) err = paramErr;
        else if (tag == TAG_CBCB) err = carbon_events_control(t, value == 0xFFFFFFFFu ? 0 : value);
        else err = set_control(t, tag, value, value == 0xFFFFFFFFu && tag != TAG_MARG);
        if (err) {
            R32(c, (uint32_t)err);
            return;
        }
    }
    layout_invalidate(t);
    txn_after_change(t);
    R32(c, noErr);
}

BRIDGE(b_TXNGetTXNObjectControls)
{
    struct txn *t = txn_of(A(c, 0)), d;
    if (!t && A(c, 0)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (!t) {
        memset(&d, 0, sizeof(d));
        controls_default(&d);
        t = &d;
    }
    for (uint32_t k = 0; k < A(c, 1); ++k) {
        if (t == &d && gr32(A(c, 2) + 4 * k) == TAG_TABS) continue;
        int32_t err = get_control(t, gr32(A(c, 2) + 4 * k), A(c, 3) + 4 * k);
        if (err) {
            R32(c, (uint32_t)err);
            return;
        }
    }
    R32(c, noErr);
}

BRIDGE(b_TXNSetBackground)
{
    OBJ(t);
    if (!A(c, 1) || gr32(A(c, 1)) != 1) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    memcpy(t->bg, g2h(A(c, 1) + 4), 6);
    txn_redraw(t);
    R32(c, noErr);
}

BRIDGE(b_TXNEchoMode)
{
    OBJ(t);
    UniChar ch = (UniChar)A(c, 1);
    if (A(c, 2) == 0 && ch < 256) ch = s32_mac_roman()[ch];
    t->echo = (uint8_t)A(c, 3) != 0;
    t->echo_char = ch;
    layout_invalidate(t);
    txn_after_change(t);
    R32(c, noErr);
}

BRIDGE(b_TXNKeyDown)
{
    OBJ_VOID(t);
    if (A(c, 1) && t->focused) key_down(t, A(c, 1));
}

BRIDGE(b_TXNClick)
{
    OBJ_VOID(t);
    if (!A(c, 1)) return;
    struct cwindow *w = carbon_window(t->window);
    if (!w) return;
    int16_t v = (int16_t)gr16(A(c, 1) + 10), h = (int16_t)gr16(A(c, 1) + 12);
    CGPoint p = ctl_window_to_port(w, ctl_global_to_window(w, h, v));
    if (!CGRectContainsPoint(text_area(t), p)) {
        if (!CGRectContainsPoint(t->view, p)) return;
    }
    txn_click(t, p, gr16(A(c, 1) + 14), gr32(A(c, 1) + 6) / 60.0);
}

BRIDGE(b_TXNFocus)
{
    OBJ_VOID(t);
    if (t->owner) return;
    txn_focus(t, (uint8_t)A(c, 1));
}

BRIDGE(b_TXNBeginActionGroup)
{
    OBJ(t);
    if (t->group) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    end_typing(t);
    CFTypeRef name = guest_cf(A(c, 1));
    struct taction *g = calloc(1, sizeof(*g));
    g->kind = ACT_GROUP;
    g->key = 1024;
    g->name = name && CFGetTypeID(name) == CFStringGetTypeID() ? CFStringCreateCopy(NULL, name) : CFSTR("");
    g->sel_before[0] = t->sel[0];
    g->sel_before[1] = t->sel[1];
    t->group = g;
    R32(c, noErr);
}

BRIDGE(b_TXNEndActionGroup)
{
    OBJ(t);
    struct taction *g = t->group;
    if (!g) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    end_typing(t);
    t->group = NULL;
    if (!g->nchildren) {
        free_action(g);
    } else {
        uint32_t keep = t->changes;
        record(t, g);
        t->changes = keep;
    }
    R32(c, noErr);
}

static int can_undo(struct txn *t, int redo, uint32_t *name, uint32_t *key)
{
    if (name) *name = action_name(C_UNDO_LAST);
    if (t->group) return 0;
    if (t->single_undo) {
        if (key) *key = 1024;
        return t->nundo > 0;
    }
    int k = redo ? next_redo(t) : top_done(t);
    if (k < 0) return 0;
    struct taction *a = t->undo[k];
    if (name) *name = a->kind == ACT_GROUP ? s32_cf_to_guest(a->name) : a->guest_name;
    if (key) *key = (uint32_t)a->key;
    return 1;
}

BRIDGE(b_TXNCanUndoAction)
{
    struct txn *t = txn_of(A(c, 0));
    uint32_t name = 0;
    int ok = t && can_undo(t, 0, &name, NULL);
    if (t && A(c, 1)) gw32(A(c, 1), name);
    R32(c, (uint32_t)ok);
}

BRIDGE(b_TXNCanRedoAction)
{
    struct txn *t = txn_of(A(c, 0));
    uint32_t name = 0;
    int ok = t && can_undo(t, 1, &name, NULL);
    if (t && A(c, 1)) gw32(A(c, 1), name);
    R32(c, (uint32_t)ok);
}

BRIDGE(b_TXNCanUndo)
{
    struct txn *t = txn_of(A(c, 0));
    uint32_t key = 0;
    int ok = t && can_undo(t, 0, NULL, &key);
    if (ok && A(c, 1)) gw32(A(c, 1), key);
    R32(c, (uint32_t)ok);
}

BRIDGE(b_TXNCanRedo)
{
    struct txn *t = txn_of(A(c, 0));
    uint32_t key = 0;
    int ok = t && can_undo(t, 1, NULL, &key);
    if (ok && A(c, 1)) gw32(A(c, 1), key);
    R32(c, (uint32_t)ok);
}

BRIDGE(b_TXNUndo)
{
    OBJ_VOID(t);
    if (!t->group) txn_undo(t);
}

BRIDGE(b_TXNRedo)
{
    OBJ_VOID(t);
    if (!t->group) txn_redo(t);
}

BRIDGE(b_TXNClearUndo)
{
    OBJ(t);
    clear_undo(t);
    R32(c, noErr);
}

BRIDGE(b_TXNSetActionNameMapper)
{
    OBJ(t);
    t->name_mapper = A(c, 1);
    t->name_mapper_data = A(c, 2);
    R32(c, noErr);
}

BRIDGE(b_TXNCut)
{
    OBJ(t);
    R32(c, (uint32_t)txn_cut(t));
}

BRIDGE(b_TXNCopy)
{
    OBJ(t);
    R32(c, (uint32_t)txn_copy(t));
}

BRIDGE(b_TXNPaste)
{
    OBJ(t);
    R32(c, (uint32_t)txn_paste(t));
}

BRIDGE(b_TXNClear)
{
    OBJ(t);
    R32(c, (uint32_t)txn_clear(t));
}

BRIDGE(b_TXNIsScrapPastable) { R32(c, (uint32_t)scrap_pastable()); }

BRIDGE(b_TXNConvertFromPublicScrap) { R32(c, scrap_pastable() ? noErr : (uint32_t)paramErr); }

BRIDGE(b_TXNGetChangeCount)
{
    struct txn *t = txn_of(A(c, 0));
    R32(c, t ? t->changes : 0);
}

static uint32_t named_count(struct txn *t, CFTypeRef name)
{
    int k = const_index(name);
    if (k == C_COUNT_TEXT) return t->text_count;
    if (k == C_COUNT_STYLE) return t->style_count;
    if (k == C_COUNT_ALL) return t->all_count;
    CFNumberRef n = name ? CFDictionaryGetValue(t->group_counts, name) : NULL;
    int v = 0;
    if (n) CFNumberGetValue(n, kCFNumberIntType, &v);
    return (uint32_t)v;
}

BRIDGE(b_TXNGetCountForActionType)
{
    OBJ(t);
    CFTypeRef name = guest_cf(A(c, 1));
    if (!name || !A(c, 2)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    gw32(A(c, 2), named_count(t, name));
    R32(c, noErr);
}

BRIDGE(b_TXNClearCountForActionType)
{
    OBJ(t);
    CFTypeRef name = guest_cf(A(c, 1));
    if (!name) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    int k = const_index(name);
    if (k == C_COUNT_TEXT) t->text_count = 0;
    else if (k == C_COUNT_STYLE) t->style_count = 0;
    else if (k == C_COUNT_ALL) {
        t->text_count = t->style_count = t->all_count = 0;
        CFDictionaryRemoveAllValues(t->group_counts);
    } else {
        CFDictionaryRemoveValue(t->group_counts, name);
    }
    R32(c, noErr);
}

BRIDGE(b_TXNGetActionChangeCount)
{
    OBJ(t);
    uint32_t n = 0;
    if (A(c, 1) & 1) n += t->text_count;
    if (A(c, 1) & 2) n += t->style_count;
    if (A(c, 2)) gw32(A(c, 2), n);
    R32(c, noErr);
}

BRIDGE(b_TXNClearActionChangeCount)
{
    OBJ(t);
    if (A(c, 1) & 1) t->text_count = 0;
    if (A(c, 1) & 2) t->style_count = 0;
    R32(c, noErr);
}

BRIDGE(b_TXNFind)
{
    OBJ(t);
    uint32_t ms = 0, me = 0;
    int32_t e = txn_find(t, A(c, 1), A(c, 2), A(c, 3), A(c, 4), A(c, 5), A(c, 6), A(c, 7), &ms, &me);
    if (A(c, 8)) gw32(A(c, 8), ms);
    if (A(c, 9)) gw32(A(c, 9), me);
    R32(c, (uint32_t)e);
}

BRIDGE(b_InvokeTXNFindUPP)
{
    uint32_t proc = A(c, 11);
    R32(c, proc ? (uint32_t)cpu_call(proc, c->args, 11) : 0);
}

BRIDGE(b_TXNWriteRangeToCFURL)
{
    OBJ(t);
    char path[PATH_MAX];
    if (!url_path(A(c, 5), path, sizeof(path))) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    uint32_t s, e;
    range_of(t, A(c, 1), A(c, 2), &s, &e);
    CFStringEncoding encoding = kCFStringEncodingUTF8;
    int has = 0;
    CFTypeRef options = guest_cf(A(c, 3)), attributes = guest_cf(A(c, 4));
    int type = doc_type(options, &encoding, &has);
    if (!has) encoding = kCFStringEncodingUTF8;
    if (type == DOC_QT) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (access(path, F_OK)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    CFDataRef d = range_data(t, s, e, type, encoding, has,
                             attributes && CFGetTypeID(attributes) == CFDictionaryGetTypeID() ? attributes : NULL);
    int32_t err = d ? write_file(path, CFDataGetBytePtr(d), (size_t)CFDataGetLength(d)) : paramErr;
    if (d) CFRelease(d);
    R32(c, (uint32_t)err);
}

BRIDGE(b_TXNReadFromCFURL)
{
    OBJ(t);
    char path[PATH_MAX];
    if (A(c, 5)) gw32(A(c, 5), 0);
    if (!url_path(A(c, 4), path, sizeof(path))) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    CFDictionaryRef attrs = NULL;
    uint32_t s, e, length = t->len;
    range_of(t, A(c, 1), A(c, 2), &s, &e);
    int32_t err = read_url(t, A(c, 1), A(c, 2), guest_cf(A(c, 3)), path, A(c, 5) ? &attrs : NULL, -1);
    if (!err && s == 0 && e == length && !t->revert_path) remember(t, path, kind_for_extension(path));
    if (attrs && A(c, 5)) gw32(A(c, 5), s32_cf_to_guest(attrs));
    else if (attrs) CFRelease(attrs);
    R32(c, (uint32_t)err);
}

BRIDGE(b_TXNSetDataFromCFURLRef)
{
    OBJ(t);
    char path[PATH_MAX];
    if (!url_path(A(c, 1), path, sizeof(path))) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    int kind = kind_for_extension(path);
    uint32_t s, e;
    range_of(t, A(c, 2), A(c, 3), &s, &e);
    int whole = s == 0 && e == t->len;
    int32_t err = read_url(t, A(c, 2), A(c, 3), NULL, path, NULL, kind);
    if (!err && whole && !t->revert_path) remember(t, path, kind);
    R32(c, (uint32_t)err);
}

BRIDGE(b_TXNSetDataFromFile)
{
    OBJ(t);
    int fd = s32_fork_fd((int16_t)A(c, 1));
    if (fd < 0) {
        R32(c, (uint32_t)fnOpnErr);
        return;
    }
    uint32_t type = A(c, 2), length = A(c, 3);
    off_t at = lseek(fd, 0, SEEK_CUR);
    struct stat st;
    fstat(fd, &st);
    int whole = length == 0x7FFFFFFFu || type == 'txtn';
    if (!whole && (!length || at + (off_t)length > st.st_size)) {
        R32(c, (uint32_t)eofErr);
        return;
    }
    size_t n = !whole ? length : st.st_size > at ? (size_t)(st.st_size - at) : 0;
    uint8_t *bytes = malloc(n ? n : 1);
    ssize_t got = n ? read(fd, bytes, n) : 0;
    if (got < 0) {
        free(bytes);
        R32(c, (uint32_t)ioErr);
        return;
    }
    uint32_t s, e;
    range_of(t, A(c, 4), A(c, 5), &s, &e);
    struct tspan with;
    int32_t err = file_type_span(t, type, bytes, (size_t)got, s, &with);
    free(bytes);
    if (!err) err = replace_with(t, s, e, &with);
    R32(c, (uint32_t)err);
}

BRIDGE(b_TXNNewObject)
{
    uint32_t out = A(c, 7);
    if (!out || A(c, 4) != 1) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    gw32(out, 0);
    CGRect frame = CGRectZero;
    if (A(c, 2)) {
        int16_t r[4];
        memcpy(r, g2h(A(c, 2)), 8);
        frame = ctl_rect_from_qd(r);
    }
    struct txn *t = txn_new(A(c, 3), A(c, 2) ? &frame : NULL);
    t->refcon = A(c, 9);
    t->file_type = A(c, 5);
    t->encoding_option = A(c, 6);
    if (A(c, 8)) gw32(A(c, 8), 0);
    int32_t err = noErr;
    if (A(c, 1)) attach(t, A(c, 1), 0);
    if (A(c, 0)) {
        char path[PATH_MAX];
        err = s32_spec_path(A(c, 0), path, sizeof(path));
        if (!err) err = read_spec_file(t, path);
        if (!err) {
            remember(t, path, -1);
            clear_undo(t);
            t->changes = t->text_count = t->all_count = 0;
            t->sel[0] = t->sel[1] = 0;
            if (A(c, 1)) {
                CFStringRef name = CFStringCreateWithFileSystemRepresentation(NULL, s32_base_name(path));
                uint32_t args[2] = {A(c, 1), s32_cf_to_guest(name)};
                int ok = 0;
                ctl_guest_call("_SetWindowTitleWithCFString", args, 2, &ok);
                if (name) CFRelease(name);
            }
        }
    }
    if (err) {
        delete_object(t);
        R32(c, (uint32_t)err);
        return;
    }
    if (A(c, 1) && (A(c, 3) & O_SHOW_WINDOW)) {
        uint32_t w = A(c, 1);
        int ok = 0;
        ctl_guest_call("_ShowWindow", &w, 1, &ok);
    }
    gw32(out, t->ref);
    R32(c, noErr);
}

BRIDGE(b_TXNSave)
{
    OBJ(t);
    R32(c, (uint32_t)save(t, A(c, 1), A(c, 2), A(c, 3), A(c, 4), (int16_t)A(c, 5), (int16_t)A(c, 6)));
}

BRIDGE(b_TXNRevert)
{
    OBJ(t);
    R32(c, (uint32_t)revert(t));
}

BRIDGE(b_TXNAttachObjectToWindowRef)
{
    OBJ(t);
    NOT_VIEW(t);
    attach(t, carbon_window(A(c, 1)) ? A(c, 1) : 0, 0);
    R32(c, noErr);
}

BRIDGE(b_TXNAttachObjectToWindow)
{
    OBJ(t);
    NOT_VIEW(t);
    uint32_t port = A(c, 1);
    if ((uint8_t)A(c, 2)) attach(t, window_for_port(port), 0);
    else attach(t, 0, port);
    R32(c, noErr);
}

BRIDGE(b_TXNGetWindowRef)
{
    struct txn *t = txn_of(A(c, 0));
    R32(c, t && !t->owner ? t->window : 0);
}

BRIDGE(b_TXNIsObjectAttachedToWindow)
{
    struct txn *t = txn_of(A(c, 0));
    R32(c, t && t->window ? 1 : 0);
}

BRIDGE(b_TXNIsObjectAttachedToSpecificWindow)
{
    OBJ(t);
    if (!A(c, 2)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    gw8(A(c, 2), t->window && t->window == A(c, 1));
    R32(c, noErr);
}

BRIDGE(b_TXNSetEventTarget)
{
    OBJ(t);
    if (A(c, 1) && !target_of_object(A(c, 1))) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    install_target(t, A(c, 1));
    R32(c, noErr);
}

BRIDGE(b_TXNGetEventTarget)
{
    OBJ(t);
    if (!A(c, 1)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    gw32(A(c, 1), t->target);
    R32(c, noErr);
}

BRIDGE(b_TXNSetCommandEventSupport)
{
    OBJ(t);
    uint32_t o = A(c, 1);
    t->command_support = o;
    R32(c, noErr);
}

BRIDGE(b_TXNGetCommandEventSupport)
{
    OBJ(t);
    if (A(c, 1)) gw32(A(c, 1), t->command_support);
    R32(c, noErr);
}

BRIDGE(b_TXNSetSpellCheckAsYouType)
{
    OBJ(t);
    t->spell = (uint8_t)A(c, 1) != 0;
    R32(c, noErr);
}

BRIDGE(b_TXNGetSpellCheckAsYouType)
{
    struct txn *t = txn_of(A(c, 0));
    R32(c, t && t->spell);
}

BRIDGE(b_TXNSetContextualMenuSetup)
{
    OBJ(t);
    t->menu_setup = A(c, 1);
    t->menu_setup_data = A(c, 2);
    R32(c, noErr);
}

BRIDGE(b_TXNGetAccessibilityHIObject)
{
    OBJ(t);
    if (!A(c, 1)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (!t->ax) hiobject_create(CFSTR("com.apple.hiobject"), 0, &t->ax);
    gw32(A(c, 1), t->ax ? t->ax->ref : 0);
    R32(c, t->ax ? noErr : (uint32_t)paramErr);
}

static int drag_text(uint32_t drag, UniChar **out, uint32_t *n)
{
    int ok = 0;
    uint32_t count = gcalloc(1, 4), item = gcalloc(1, 4), size = gcalloc(1, 4);
    uint32_t args[2] = {drag, count};
    int found = 0;
    *out = NULL;
    *n = 0;
    if ((int32_t)ctl_guest_call("_CountDragItems", args, 2, &ok) == noErr && ok && gr16(count)) {
        uint32_t iargs[3] = {drag, 1, item};
        ctl_guest_call("_GetDragItemReferenceNumber", iargs, 3, &ok);
        uint32_t types[2] = {'utxt', 'TEXT'};
        for (int k = 0; k < 2 && !found; ++k) {
            uint32_t sargs[4] = {drag, gr32(item), types[k], size};
            if ((int32_t)ctl_guest_call("_GetFlavorDataSize", sargs, 4, &ok) != noErr) continue;
            uint32_t want = gr32(size), buf = gcalloc(1, want ? want : 1);
            uint32_t dargs[6] = {drag, gr32(item), types[k], buf, size, 0};
            if ((int32_t)ctl_guest_call("_GetFlavorData", dargs, 6, &ok) == noErr) {
                if (k == 0) {
                    *n = gr32(size) / 2;
                    *out = malloc(sizeof(UniChar) * (*n ? *n : 1));
                    memcpy(*out, g2h(buf), *n * 2);
                } else {
                    *n = gr32(size);
                    *out = from_roman(g2h(buf), *n);
                }
                found = 1;
            }
            gfree(buf);
        }
    }
    gfree(count);
    gfree(item);
    gfree(size);
    return found;
}

BRIDGE(b_TXNDragTracker)
{
    OBJ(t);
    (void)t;
    R32(c, noErr);
}

BRIDGE(b_TXNDragReceiver)
{
    OBJ(t);
    UniChar *text = NULL;
    uint32_t n = 0;
    if (t->drag_off || !user_writable(t) || !drag_text(A(c, 3), &text, &n)) {
        free(text);
        R32(c, (uint32_t)dragNotAcceptedErr);
        return;
    }
    uint32_t mouse = gcalloc(1, 8);
    uint32_t args[3] = {A(c, 3), mouse, 0};
    int ok = 0;
    ctl_guest_call("_GetDragMouse", args, 3, &ok);
    struct cwindow *w = carbon_window(t->window);
    uint32_t at = t->sel[0];
    if (w) {
        int16_t v = (int16_t)gr16(mouse), h = (int16_t)gr16(mouse + 2);
        at = txn_point_offset(t, ctl_window_to_port(w, ctl_global_to_window(w, h, v)));
    }
    gfree(mouse);
    struct tspan with;
    span_from_text(&with, text, n, style_for_insert(t, at));
    free(text);
    edit(t, at, at, &with, C_DROP, 11, ACT_TEXT);
    t->sel[0] = at;
    t->sel[1] = at + with.len;
    span_free(&with);
    txn_after_change(t);
    R32(c, noErr);
}

BRIDGE(b_TXNPrintSetup)
{
    OBJ(t);
    R32(c, t->owner ? (uint32_t)TE_DISABLED : (uint32_t)userCanceledErr);
}

BRIDGE(b_TXNNoErr) { R32(c, noErr); }

struct fontmenu {
    uint32_t ref, menu;
    int16_t id, hier;
    int16_t *families;
    int nfamilies;
    struct fontmenu *next;
};

static struct fontmenu *fontmenus;

static struct fontmenu *fontmenu_of(uint32_t ref)
{
    for (struct fontmenu *f = fontmenus; f; f = f->next) {
        if (f->ref == ref) return f;
    }
    return NULL;
}

static CFComparisonResult compare_names(const void *a, const void *b, void *ctx)
{
    return CFStringCompare(*(CFStringRef *)a, *(CFStringRef *)b, kCFCompareCaseInsensitive);
}

BRIDGE(b_TXNNewFontMenuObject)
{
    if (A(c, 3)) gw32(A(c, 3), 0);
    if (!A(c, 0) || !A(c, 3) || !ctl_menu_valid(A(c, 0))) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    int ok = 0;
    uint32_t iter = gcalloc(1, 16), fam = gcalloc(1, 4);
    uint32_t args[4] = {0, 0, 0, iter};
    ctl_guest_call("_FMCreateFontFamilyIterator", args, 4, &ok);
    int16_t families[1024];
    CFStringRef names[1024];
    int n = 0;
    for (;;) {
        uint32_t nargs[2] = {iter, fam};
        if (!ok || (int32_t)ctl_guest_call("_FMGetNextFontFamily", nargs, 2, &ok) != noErr || n >= 1024) break;
        int16_t id = (int16_t)gr16(fam);
        CFStringRef name = s32_font_family_copy_name(id);
        if (!name || !CFStringGetLength(name) || CFStringHasPrefix(name, CFSTR("."))) {
            if (name) CFRelease(name);
            continue;
        }
        int dup = 0;
        for (int k = 0; k < n && !dup; ++k) dup = CFEqual(names[k], name);
        if (dup) {
            CFRelease(name);
            continue;
        }
        families[n] = id;
        names[n++] = name;
    }
    ctl_guest_call("_FMDisposeFontFamilyIterator", &iter, 1, &ok);
    gfree(iter);
    gfree(fam);
    int order[1024];
    for (int k = 0; k < n; ++k) order[k] = k;
    for (int k = 1; k < n; ++k) {
        int j = k, v = order[k];
        while (j > 0 && compare_names(&names[order[j - 1]], &names[v], NULL) == kCFCompareGreaterThan) {
            order[j] = order[j - 1];
            --j;
        }
        order[j] = v;
    }
    struct fontmenu *f = calloc(1, sizeof(*f));
    f->menu = A(c, 0);
    f->id = (int16_t)A(c, 1);
    f->hier = (int16_t)A(c, 2);
    f->families = calloc((size_t)(n ? n : 1), sizeof(int16_t));
    for (int k = 0; k < n; ++k) {
        f->families[k] = families[order[k]];
        uint32_t aargs[5] = {A(c, 0), s32_cf_to_guest(names[order[k]]), 0, 0, 0};
        ctl_guest_call("_AppendMenuItemTextWithCFString", aargs, 5, &ok);
    }
    f->nfamilies = n;
    for (int k = 0; k < n; ++k) CFRelease(names[k]);
    f->ref = handle_for_opaque(f);
    f->next = fontmenus;
    fontmenus = f;
    gw32(A(c, 3), f->ref);
    R32(c, noErr);
}

BRIDGE(b_TXNGetFontMenuHandle)
{
    struct fontmenu *f = fontmenu_of(A(c, 0));
    if (!f || !A(c, 1)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    gw32(A(c, 1), f->menu);
    R32(c, noErr);
}

BRIDGE(b_TXNDisposeFontMenuObject)
{
    struct fontmenu *f = fontmenu_of(A(c, 0));
    if (!f) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    for (struct fontmenu **p = &fontmenus; *p; p = &(*p)->next) {
        if (*p == f) {
            *p = f->next;
            break;
        }
    }
    int ok = 0;
    ctl_guest_call("_DisposeMenu", &f->menu, 1, &ok);
    handle_drop(f->ref);
    free(f->families);
    free(f);
    R32(c, noErr);
}

BRIDGE(b_TXNDoFontMenuSelection)
{
    struct txn *t = txn_of(A(c, 0));
    struct fontmenu *f = fontmenu_of(A(c, 1));
    int item = (int16_t)A(c, 3);
    if (!t || !f || !t->focused || (int16_t)A(c, 2) != f->id || item < 1 || item > f->nfamilies) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    uint32_t attr = gcalloc(1, 12);
    gw32(attr, A_FONT);
    gw32(attr + 4, 2);
    gw32(attr + 8, (uint16_t)f->families[item - 1]);
    int32_t e = set_type_attributes(t, 1, attr, 0xFFFFFFFFu, 0xFFFFFFFFu, 1);
    gfree(attr);
    R32(c, (uint32_t)e);
}

BRIDGE(b_TXNPrepareFontMenu)
{
    struct fontmenu *f = fontmenu_of(A(c, 1));
    if (!f) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    struct txn *t = txn_of(A(c, 0));
    int ok = 0;
    if (!t) {
        uint32_t args[2] = {f->menu, 0};
        ctl_guest_call("_DisableMenuItem", args, 2, &ok);
        R32(c, noErr);
        return;
    }
    uint32_t args[2] = {f->menu, 0};
    ctl_guest_call("_EnableMenuItem", args, 2, &ok);
    uint32_t s = t->sel[0], e = t->sel[1];
    int16_t family = style_at(s < e ? (int)t->sid[s] : style_for_insert(t, s))->family;
    for (uint32_t k = s; k < e; ++k) {
        if (style_at((int)t->sid[k])->family != family) family = kInvalidFontFamily;
    }
    for (int k = 0; k < f->nfamilies; ++k) ctl_menu_check(f->menu, k + 1, f->families[k] == family);
    R32(c, noErr);
}

BRIDGE(b_TXNAdjustCursor)
{
    OBJ_VOID(t);
    struct cwindow *w = carbon_window(t->window);
    if (!w) return;
    struct carbon_input *in = carbon_input_state();
    CGPoint p = ctl_window_to_port(w, ctl_global_to_window(w, in->h, in->v));
    if (!CGRectContainsPoint(t->view, p)) return;
    uint32_t cursor = 0;
    if (CGRectContainsPoint(vbar_rect(t), p) || CGRectContainsPoint(hbar_rect(t), p)) cursor = 0;
    else {
        uint32_t at = txn_point_offset(t, p);
        cursor = t->sel[0] != t->sel[1] && at >= t->sel[0] && at < t->sel[1] ? 0 : 4;
    }
    int ok = 0;
    ctl_guest_call("_SetThemeCursor", &cursor, 1, &ok);
    if (A(c, 1)) {
        int16_t r[4] = {(int16_t)(in->v - 1), (int16_t)(in->h - 1), (int16_t)(in->v + 1), (int16_t)(in->h + 1)};
        uint32_t rect = gmemdup(r, 8);
        uint32_t args[2] = {A(c, 1), rect};
        ctl_guest_call("_RectRgn", args, 2, &ok);
        gfree(rect);
    }
}

BRIDGE(b_TXNGetSleepTicks)
{
    struct txn *t = txn_of(A(c, 0));
    struct cwindow *w = t ? carbon_window(t->window) : NULL;
    if (t && w && t->focused && t->sel[0] == t->sel[1] && w->hilited) {
        int ok = 0;
        uint32_t ticks = ctl_guest_call("_GetCaretTime", NULL, 0, &ok);
        R32(c, ok ? ticks : 30);
        return;
    }
    R32(c, 0xFFFFFFFFu);
}

BRIDGE(b_TXNIdle) { (void)c; }

static void resize_to_content(struct txn *t)
{
    struct cwindow *w = carbon_window(t->window);
    if (!w || !t->whole_window || t->framed) return;
    int16_t r[4];
    wm_port_rect(w->port, r);
    t->view = ctl_rect_from_qd(r);
    if (t->wrap_view) {
        t->dest = t->view;
        t->dest.size.width = fmax(0, t->view.size.width - ((t->options & O_VSCROLL) ? SB_WIDTH - 1 : 0));
    }
    txn_after_change(t);
}

BRIDGE(b_TXNGrowWindow)
{
    OBJ_VOID(t);
    if (t->owner || !t->window || !t->whole_window || t->framed || !A(c, 1)) return;
    uint32_t args[4] = {t->window, gr32(A(c, 1) + 10), 0, 0};
    int ok = 0;
    ctl_guest_call("_ResizeWindow", args, 4, &ok);
    resize_to_content(t);
}

BRIDGE(b_TXNZoomWindow)
{
    OBJ_VOID(t);
    if (t->owner || !t->window || !t->whole_window || t->framed) return;
    uint32_t args[3] = {t->window, (uint32_t)(int32_t)(int16_t)A(c, 1), 0};
    int ok = 0;
    ctl_guest_call("_ZoomWindow", args, 3, &ok);
    resize_to_content(t);
}

#define TXN_CONSTANT_DEF(index, sym)                                                                                   \
    static void init_##sym(uint32_t a) { gw32(a, txn_const_guest(index)); }
#define TXN_CONSTANTS(X)                                                                                               \
    X(C_TYPING, kTXNActionTyping) X(C_CUT, kTXNActionCut) X(C_PASTE, kTXNActionPaste) X(C_CLEAR, kTXNActionClear)      \
    X(C_FONT, kTXNActionChangeFont) X(C_COLOR, kTXNActionChangeColor) X(C_SIZE, kTXNActionChangeSize)                  \
    X(C_STYLE, kTXNActionChangeStyle) X(C_ALIGN_LEFT, kTXNActionAlignLeft) X(C_ALIGN_CENTER, kTXNActionAlignCenter)     \
    X(C_ALIGN_RIGHT, kTXNActionAlignRight) X(C_DROP, kTXNActionDrop) X(C_MOVE, kTXNActionMove)                         \
    X(C_FEATURE, kTXNActionChangeFontFeature) X(C_VARIATION, kTXNActionChangeFontVariation)                            \
    X(C_GLYPH, kTXNActionChangeGlyphVariation) X(C_POSITION, kTXNActionChangeTextPosition)                             \
    X(C_UNDO_LAST, kTXNActionUndoLast) X(C_COUNT_TEXT, kTXNActionCountOfTextChanges)                                   \
    X(C_COUNT_STYLE, kTXNActionCountOfStyleChanges) X(C_COUNT_ALL, kTXNActionCountOfAllChanges)                        \
    X(C_DOC_TITLE, kTXNDocumentAttributeTitleKey) X(C_DOC_COMPANY, kTXNDocumentAttributeCompanyNameKey)                \
    X(C_DOC_SUBJECT, kTXNDocumentAttributeSubjectKey) X(C_DOC_AUTHOR, kTXNDocumentAttributeAuthorKey)                  \
    X(C_DOC_KEYWORDS, kTXNDocumentAttributeKeywordsKey) X(C_DOC_COMMENT, kTXNDocumentAttributeCommentKey)              \
    X(C_DOC_EDITOR, kTXNDocumentAttributeEditorKey) X(C_DOC_CREATION, kTXNDocumentAttributeCreationTimeKey)            \
    X(C_DOC_MODIFICATION, kTXNDocumentAttributeModificationTimeKey)                                                    \
    X(C_DOC_COPYRIGHT, kTXNDocumentAttributeCopyrightKey) X(C_OPT_TYPE, kTXNDataOptionDocumentTypeKey)                 \
    X(C_OPT_ENCODING, kTXNDataOptionCharacterEncodingKey) X(C_TYPE_PLAIN, kTXNPlainTextDocumentType)                   \
    X(C_TYPE_MLTE, kTXNMLTEDocumentType) X(C_TYPE_RTF, kTXNRTFDocumentType) X(C_TYPE_QT, kTXNQuickTimeDocumentType)
TXN_CONSTANTS(TXN_CONSTANT_DEF)
#define TXN_CONSTANT_ENTRY(index, sym) BDATA("_" #sym, 4, init_##sym),

void mlte_layout_bridges(const struct bridge_def **defs, size_t *count);

static const struct bridge_def defs[] = {
    TXN_CONSTANTS(TXN_CONSTANT_ENTRY)
    BFN("_NewTXNFindUPP", bridge_upp_new),
    BFN("_NewTXNActionNameMapperUPP", bridge_upp_new),
    BFN("_NewTXNContextualMenuSetupUPP", bridge_upp_new),
    BFN("_NewTXNScrollInfoUPP", bridge_upp_new),
    BFN("_NewTXNActionKeyMapperUPP", bridge_upp_new),
    BFN("_DisposeTXNFindUPP", bridge_upp_dispose),
    BFN("_DisposeTXNActionNameMapperUPP", bridge_upp_dispose),
    BFN("_DisposeTXNContextualMenuSetupUPP", bridge_upp_dispose),
    BFN("_DisposeTXNScrollInfoUPP", bridge_upp_dispose),
    BFN("_DisposeTXNActionKeyMapperUPP", bridge_upp_dispose),
    BFN("_InvokeTXNFindUPP", b_InvokeTXNFindUPP),
    BFN("_InvokeTXNActionNameMapperUPP", bridge_upp_invoke3),
    BFN("_InvokeTXNContextualMenuSetupUPP", bridge_upp_invoke3),
    BFN("_InvokeTXNScrollInfoUPP", bridge_upp_invoke4),
    BFN("_InvokeTXNActionKeyMapperUPP", bridge_upp_invoke2),
    BFN("_TXNVersionInformation", b_TXNVersionInformation),
    BFN("_TXNConvertToPublicScrap", b_TXNNoErr),
    BFN("_TXNConvertFromPublicScrap", b_TXNConvertFromPublicScrap),
    BFN("_TXNPageSetup", b_TXNPrintSetup),
    BFN("_TXNPrint", b_TXNPrintSetup),
    BFN("_TXNCreateObject", b_TXNCreateObject),
    BFN("_TXNDeleteObject", b_TXNDeleteObject),
    BFN("_TXNInitTextension", b_TXNInitTextension),
    BFN("_TXNTerminateTextension", b_TXNTerminateTextension),
    BFN("_TXNSetFontDefaults", b_TXNSetFontDefaults),
    BFN("_TXNGetFontDefaults", b_TXNGetFontDefaults),
    BFN("_TXNGetSelection", b_TXNGetSelection),
    BFN("_TXNSetSelection", b_TXNSetSelection),
    BFN("_TXNSelectAll", b_TXNSelectAll),
    BFN("_TXNIsSelectionEmpty", b_TXNIsSelectionEmpty),
    BFN("_TXNShowSelection", b_TXNShowSelection),
    BFN("_TXNShowOffset", b_TXNShowOffset),
    BFN("_TXNDataSize", b_TXNDataSize),
    BFN("_TXNGetData", b_TXNGetData),
    BFN("_TXNGetDataEncoded", b_TXNGetDataEncoded),
    BFN("_TXNSetData", b_TXNSetData),
    BFN("_TXNFlattenObjectToCFDataRef", b_TXNFlattenObjectToCFDataRef),
    BFN("_TXNCopyTypeIdentifiersForRange", b_TXNCopyTypeIdentifiersForRange),
    BFN("_TXNCountRunsInRange", b_TXNCountRunsInRange),
    BFN("_TXNGetIndexedRunInfoFromRange", b_TXNGetIndexedRunInfoFromRange),
    BFN("_TXNSetTypeAttributes", b_TXNSetTypeAttributes),
    BFN("_TXNGetContinuousTypeAttributes", b_TXNGetContinuousTypeAttributes),
    BFN("_TXNSetTXNObjectControls", b_TXNSetTXNObjectControls),
    BFN("_TXNGetTXNObjectControls", b_TXNGetTXNObjectControls),
    BFN("_TXNSetBackground", b_TXNSetBackground),
    BFN("_TXNEchoMode", b_TXNEchoMode),
    BFN("_TXNKeyDown", b_TXNKeyDown),
    BFN("_TXNClick", b_TXNClick),
    BFN("_TXNFocus", b_TXNFocus),
    BFN("_TXNBeginActionGroup", b_TXNBeginActionGroup),
    BFN("_TXNEndActionGroup", b_TXNEndActionGroup),
    BFN("_TXNCanUndoAction", b_TXNCanUndoAction),
    BFN("_TXNCanRedoAction", b_TXNCanRedoAction),
    BFN("_TXNCanUndo", b_TXNCanUndo),
    BFN("_TXNCanRedo", b_TXNCanRedo),
    BFN("_TXNUndo", b_TXNUndo),
    BFN("_TXNRedo", b_TXNRedo),
    BFN("_TXNClearUndo", b_TXNClearUndo),
    BFN("_TXNSetActionNameMapper", b_TXNSetActionNameMapper),
    BFN("_TXNCut", b_TXNCut),
    BFN("_TXNCopy", b_TXNCopy),
    BFN("_TXNPaste", b_TXNPaste),
    BFN("_TXNClear", b_TXNClear),
    BFN("_TXNIsScrapPastable", b_TXNIsScrapPastable),
    BFN("_TXNGetChangeCount", b_TXNGetChangeCount),
    BFN("_TXNGetCountForActionType", b_TXNGetCountForActionType),
    BFN("_TXNClearCountForActionType", b_TXNClearCountForActionType),
    BFN("_TXNGetActionChangeCount", b_TXNGetActionChangeCount),
    BFN("_TXNClearActionChangeCount", b_TXNClearActionChangeCount),
    BFN("_TXNFind", b_TXNFind),
    BFN("_TXNWriteRangeToCFURL", b_TXNWriteRangeToCFURL),
    BFN("_TXNReadFromCFURL", b_TXNReadFromCFURL),
    BFN("_TXNSetDataFromCFURLRef", b_TXNSetDataFromCFURLRef),
    BFN("_TXNSetDataFromFile", b_TXNSetDataFromFile),
    BFN("_TXNNewObject", b_TXNNewObject),
    BFN("_TXNSave", b_TXNSave),
    BFN("_TXNRevert", b_TXNRevert),
    BFN("_TXNAttachObjectToWindowRef", b_TXNAttachObjectToWindowRef),
    BFN("_TXNAttachObjectToWindow", b_TXNAttachObjectToWindow),
    BFN("_TXNGetWindowRef", b_TXNGetWindowRef),
    BFN("_TXNIsObjectAttachedToWindow", b_TXNIsObjectAttachedToWindow),
    BFN("_TXNIsObjectAttachedToSpecificWindow", b_TXNIsObjectAttachedToSpecificWindow),
    BFN("_TXNSetEventTarget", b_TXNSetEventTarget),
    BFN("_TXNGetEventTarget", b_TXNGetEventTarget),
    BFN("_TXNSetCommandEventSupport", b_TXNSetCommandEventSupport),
    BFN("_TXNGetCommandEventSupport", b_TXNGetCommandEventSupport),
    BFN("_TXNSetSpellCheckAsYouType", b_TXNSetSpellCheckAsYouType),
    BFN("_TXNGetSpellCheckAsYouType", b_TXNGetSpellCheckAsYouType),
    BFN("_TXNSetContextualMenuSetup", b_TXNSetContextualMenuSetup),
    BFN("_TXNGetAccessibilityHIObject", b_TXNGetAccessibilityHIObject),
    BFN("_TXNDragTracker", b_TXNDragTracker),
    BFN("_TXNDragReceiver", b_TXNDragReceiver),
    BFN("_TXNNewFontMenuObject", b_TXNNewFontMenuObject),
    BFN("_TXNGetFontMenuHandle", b_TXNGetFontMenuHandle),
    BFN("_TXNDisposeFontMenuObject", b_TXNDisposeFontMenuObject),
    BFN("_TXNDoFontMenuSelection", b_TXNDoFontMenuSelection),
    BFN("_TXNPrepareFontMenu", b_TXNPrepareFontMenu),
    BFN("_TXNAdjustCursor", b_TXNAdjustCursor),
    BFN("_TXNGetSleepTicks", b_TXNGetSleepTicks),
    BFN("_TXNIdle", b_TXNIdle),
    BFN("_TXNGrowWindow", b_TXNGrowWindow),
    BFN("_TXNZoomWindow", b_TXNZoomWindow),
};

void bridge_mlte_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
    mlte_layout_register();
    ctl_set_txn_backend(&view_backend);
}
