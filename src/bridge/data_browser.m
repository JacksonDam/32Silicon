#import "data_browser.h"

#include "../log.h"

#include <math.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

static struct dbreq *requests;
static struct dbrowser *browsers;

static const struct ctl_kind browser_kind;
static const double default_metrics[6] = {0, 12, 6, 8, 8, 24};

const struct ctl_kind *ctl_browser_kind(void) { return &browser_kind; }

struct dbrowser *db_of(uint32_t ref)
{
    struct hiobject *v = ctl_live(ref);
    struct cview *cv = v ? ctl_view(v) : NULL;
    return cv && cv->kind == &browser_kind ? cv->kd : NULL;
}

static uint32_t hash_id(uint32_t id, int size) { return (id * 2654435761u) & (uint32_t)(size - 1); }

struct dbitem *db_find(struct dbrowser *b, uint32_t id)
{
    if (!id || !b->hash) return NULL;
    for (struct dbitem *it = b->hash[hash_id(id, b->hash_size)]; it; it = it->hash_next) {
        if (it->id == id) return it;
    }
    return NULL;
}

static void hash_put(struct dbrowser *b, struct dbitem *it)
{
    if (b->count + 1 > b->hash_size) {
        int size = b->hash_size ? b->hash_size * 2 : 64;
        struct dbitem **table = calloc((size_t)size, sizeof(*table));
        for (int k = 0; k < b->hash_size; ++k) {
            for (struct dbitem *x = b->hash[k], *n; x; x = n) {
                n = x->hash_next;
                uint32_t h = hash_id(x->id, size);
                x->hash_next = table[h];
                table[h] = x;
            }
        }
        free(b->hash);
        b->hash = table;
        b->hash_size = size;
    }
    uint32_t h = hash_id(it->id, b->hash_size);
    it->hash_next = b->hash[h];
    b->hash[h] = it;
    ++b->count;
}

static void hash_remove(struct dbrowser *b, struct dbitem *it)
{
    if (!b->hash) return;
    for (struct dbitem **p = &b->hash[hash_id(it->id, b->hash_size)]; *p; p = &(*p)->hash_next) {
        if (*p == it) {
            *p = it->hash_next;
            --b->count;
            return;
        }
    }
}

static int call_ok(const char *name, uint32_t *args, int n)
{
    int ok = 0;
    ctl_guest_call(name, args, n, &ok);
    return ok;
}

static void icon_retain(uint32_t icon)
{
    if (icon) call_ok("_AcquireIconRef", &icon, 1);
}

static void icon_release(uint32_t icon)
{
    if (icon) call_ok("_ReleaseIconRef", &icon, 1);
}

void db_value_clear(struct dbvalue *v)
{
    if (v->text) CFRelease(v->text);
    if (v->mask & V_ICON) icon_release(v->icon);
    if ((v->mask & V_MENU) && v->menu) ctl_menu_release(v->menu);
    memset(v, 0, sizeof(*v));
}

void db_value_copy(struct dbvalue *to, const struct dbvalue *from)
{
    *to = *from;
    if (to->text) CFRetain(to->text);
    if (to->mask & V_ICON) icon_retain(to->icon);
    if ((to->mask & V_MENU) && to->menu) ctl_menu_retain(to->menu);
}

static struct dbreq *req_of(uint32_t ref)
{
    for (struct dbreq *r = requests; ref && r; r = r->outer) {
        if (r->guest == ref) return r;
    }
    return NULL;
}

static uint32_t accepted(struct dbrowser *b, uint32_t property)
{
    struct dbcolumn *column = db_column(b, property, NULL);
    uint32_t type = column ? column->type : property == P_SELF ? T_ICON_TEXT : 0;
    if (!column && property >= P_ACTIVE && property <= P_SORTABLE) return V_BOOL | V_ITEM;
    switch (type) {
    case T_CUSTOM: return V_ITEM;
    case T_ICON: return V_ITEM | V_ICON | V_TRANSFORM;
    case T_TEXT: return V_ITEM | V_TEXT;
    case T_ICON_TEXT: return V_ITEM | V_ICON | V_TRANSFORM | V_TEXT;
    case T_DATE: return V_ITEM | V_DATE;
    case T_SLIDER:
    case T_PROGRESS:
    case T_RANK: return V_ITEM | V_VALUE | V_MIN | V_MAX;
    case T_CHECKBOX: return V_ITEM | V_BOOL | V_BUTTON | V_DRAW_STATE;
    case T_POPUP: return V_ITEM | V_VALUE | V_MENU;
    }
    return ~0u;
}

static void set_defaults(struct dbreq *r)
{
    r->v.maximum = 100;
    r->v.draw_state = 1;
    r->v.boolean = r->property != P_EDITABLE && r->property != P_CONTAINER && r->property <= P_SORTABLE;
}

int32_t db_request(struct dbrowser *b, struct dbitem *it, uint32_t id, uint32_t property, uint32_t column,
                   struct dbvalue *out)
{
    memset(out, 0, sizeof(*out));
    struct dbcolumn *shown = db_column(b, property, NULL);
    if (!b->cb[0] || (shown && shown->type == T_CUSTOM)) return DB_NOT_SUPPORTED;
    struct dbreq r;
    memset(&r, 0, sizeof(r));
    r.guest = gcalloc(1, 16);
    r.property = property;
    r.column = column;
    r.accepts = accepted(b, property);
    set_defaults(&r);
    r.outer = requests;
    requests = &r;
    uint32_t args[5] = {b->v->ref, it ? it->id : id, property, r.guest, 0};
    int32_t e = (int32_t)cpu_call(b->cb[0], args, 5);
    requests = r.outer;
    gfree(r.guest);
    *out = r.v;
    return e;
}

static int32_t set_request(struct dbrowser *b, uint32_t id, uint32_t property, struct dbvalue *value)
{
    if (!b->cb[0]) return DB_NOT_SUPPORTED;
    struct dbreq r;
    memset(&r, 0, sizeof(r));
    r.guest = gcalloc(1, 16);
    r.property = property;
    r.accepts = accepted(b, property);
    r.set = 1;
    db_value_copy(&r.v, value);
    r.outer = requests;
    requests = &r;
    uint32_t args[5] = {b->v->ref, id, property, r.guest, 1};
    int32_t e = (int32_t)cpu_call(b->cb[0], args, 5);
    requests = r.outer;
    gfree(r.guest);
    db_value_clear(&r.v);
    return e;
}

int32_t db_set_request(struct dbrowser *b, uint32_t id, uint32_t property, struct dbvalue *value)
{
    return set_request(b, id, property, value);
}

static int ask_bool(struct dbrowser *b, uint32_t id, uint32_t property, uint32_t column, int fallback)
{
    struct dbvalue v;
    int32_t e = db_request(b, NULL, id, property, column, &v);
    int result = fallback;
    if (e == noErr && (v.mask & V_BOOL)) result = v.boolean != 0;
    db_value_clear(&v);
    return result;
}

void db_notify(struct dbrowser *b, uint32_t item, uint32_t message)
{
    if (!b->cb[2]) return;
    for (int k = 0; k < b->nnotifying; ++k) {
        if (b->notifying[k][0] == item && b->notifying[k][1] == message) return;
    }
    if (b->nnotifying < 16) {
        b->notifying[b->nnotifying][0] = item;
        b->notifying[b->nnotifying][1] = message;
    }
    ++b->nnotifying;
    struct dbreq r;
    memset(&r, 0, sizeof(r));
    r.guest = gcalloc(1, 16);
    r.accepts = ~0u;
    r.outer = requests;
    requests = &r;
    uint32_t args[4] = {b->v->ref, item, message, r.guest};
    cpu_call(b->cb[2], args, 4);
    requests = r.outer;
    gfree(r.guest);
    --b->nnotifying;
}

struct dbcell *db_cell(struct dbitem *it, uint32_t property, int make)
{
    for (int k = 0; k < it->ncells; ++k) {
        if (it->cells[k].property == property) return &it->cells[k];
    }
    if (!make) return NULL;
    it->cells = realloc(it->cells, sizeof(*it->cells) * (size_t)(it->ncells + 1));
    struct dbcell *c = &it->cells[it->ncells++];
    memset(c, 0, sizeof(*c));
    c->property = property;
    return c;
}

struct dbcolumn *db_column(struct dbrowser *b, uint32_t property, int *index)
{
    for (int k = 0; k < b->ncols; ++k) {
        if (b->cols[k].property == property) {
            if (index) *index = k;
            return &b->cols[k];
        }
    }
    return NULL;
}

void db_fetch(struct dbrowser *b, struct dbitem *it, uint32_t property)
{
    struct dbcell *c = db_cell(it, property, 0);
    if (c && c->known) return;
    uint32_t id = it->id;
    struct dbvalue v;
    int32_t e = db_request(b, it, 0, property, 0, &v);
    if (db_find(b, id) != it) {
        db_value_clear(&v);
        return;
    }
    c = db_cell(it, property, 1);
    c->known = 1;
    db_value_clear(&c->v);
    if (e == noErr) c->v = v;
    else db_value_clear(&v);
}

int db_ask(struct dbrowser *b, uint32_t id, uint32_t property, int fallback)
{
    return ask_bool(b, id, property, 0, fallback);
}

static int ask_container(struct dbrowser *b, uint32_t id) { return ask_bool(b, id, P_CONTAINER, 0, 0); }

static void prepare_row(struct dbrowser *b, uint32_t id)
{
    struct dbitem *it = db_find(b, id);
    int yes = ask_bool(b, id, P_ACTIVE, 0, 1);
    if (!(it = db_find(b, id))) return;
    it->active = yes;
    if (b->style == DB_COLUMN) {
        db_fetch(b, it, P_SELF);
        yes = ask_container(b, id);
        if ((it = db_find(b, id))) it->is_container = yes;
        return;
    }
    for (int k = 0; k < b->ncols; ++k) {
        uint32_t property = b->cols[k].property;
        if (property >= 1024) db_fetch(b, it, property);
        if (!(it = db_find(b, id))) return;
        if (property != b->disclosure) continue;
        yes = ask_container(b, id);
        if (!(it = db_find(b, id))) return;
        it->is_container = yes;
    }
}

void db_prepare(struct dbrowser *b, CGRect clip)
{
    uint32_t *ids = NULL;
    int n = 0;
    db_rows(b);
    if (b->style == DB_COLUMN) {
        ids = calloc((size_t)(b->count ? b->count : 1), sizeof(*ids));
        for (int k = 0; k < b->npath; ++k) {
            struct dbitem *c = k == 0 ? &b->root : db_find(b, b->path[k]);
            for (int j = 0; c && c->open && j < c->nkids && n < b->count; ++j) ids[n++] = c->kids[j]->id;
        }
    } else {
        CGRect area = db_row_area(b);
        ids = calloc((size_t)(b->nrows ? b->nrows : 1), sizeof(*ids));
        double top = area.origin.y - (double)b->scroll_top;
        for (int r = 0; r < b->nrows && top < CGRectGetMaxY(area); ++r) {
            double h = db_row_height(b, b->rows[r]);
            if (top + h > area.origin.y && top + h > CGRectGetMinY(clip) && top < CGRectGetMaxY(clip)) ids[n++] = b->rows[r]->id;
            top += h;
        }
    }
    for (int k = 0; k < n; ++k) {
        if (db_find(b, ids[k])) prepare_row(b, ids[k]);
    }
    free(ids);
}

void db_rows_invalidate(struct dbrowser *b) { b->rows_valid = 0; }

static int sort_order(struct dbrowser *b)
{
    struct dbcolumn *col = b->style == DB_LIST ? db_column(b, b->sort_property, NULL) : NULL;
    return col ? col->order : 1;
}

static void flatten(struct dbrowser *b, struct dbitem *c, int depth, int *n, int *cap)
{
    int backward = sort_order(b) == 2;
    if (c->nkids && depth > b->depth) b->depth = depth;
    for (int k = 0; k < c->nkids; ++k) {
        struct dbitem *it = c->kids[backward ? c->nkids - 1 - k : k];
        if (*n == *cap) {
            *cap = *cap ? *cap * 2 : 64;
            b->rows = realloc(b->rows, sizeof(*b->rows) * (size_t)*cap);
        }
        it->depth = depth;
        b->rows[(*n)++] = it;
        if (it->open) flatten(b, it, depth + 1, n, cap);
    }
}

void db_rows(struct dbrowser *b)
{
    if (b->rows_valid) return;
    int n = 0, cap = 0;
    free(b->rows);
    b->rows = NULL;
    b->depth = 0;
    flatten(b, &b->root, 0, &n, &cap);
    b->nrows = n;
    b->rows_valid = 1;
}

int db_row_of(struct dbrowser *b, struct dbitem *it)
{
    db_rows(b);
    for (int k = 0; k < b->nrows; ++k) {
        if (b->rows[k] == it) return k;
    }
    return -1;
}

int db_row_height(struct dbrowser *b, struct dbitem *it)
{
    if (b->var_height && it->has_row_height && (!b->expandable || it->open)) return it->row_height;
    return b->row_height;
}

static int compositing(struct dbrowser *b) { return ctl_compositing(b->v); }

CGRect db_content(struct dbrowser *b)
{
    CGRect r = ctl_bounds(b->v);
    return b->brdr ? CGRectInset(r, 3, 3) : r;
}

static int header_height(struct dbrowser *b) { return b->style == DB_LIST ? b->header_height : 0; }

static int show_v(struct dbrowser *b)
{
    if (!b->has_v) return 0;
    if ((b->attributes & 8) && compositing(b)) {
        CGRect c = db_content(b);
        return db_total_height(b) > c.size.height - header_height(b) - (b->has_h ? 15 : 0);
    }
    return 1;
}

static int show_h(struct dbrowser *b)
{
    if (!b->has_h) return 0;
    if ((b->attributes & 8) && compositing(b)) return db_total_width(b) > db_content(b).size.width - (b->has_v ? 15 : 0);
    return 1;
}

CGRect db_vbar(struct dbrowser *b)
{
    if (!show_v(b)) return CGRectZero;
    CGRect c = db_content(b);
    double bottom = CGRectGetMaxY(c) - ((show_h(b) || (b->attributes & 16)) ? 15 : 0) - b->inset[2];
    double top = c.origin.y + b->inset[0];
    return CGRectMake(CGRectGetMaxX(c) - 15, top, 15, fmax(0, bottom - top));
}

CGRect db_hbar(struct dbrowser *b)
{
    if (!show_h(b)) return CGRectZero;
    CGRect c = db_content(b);
    double left = c.origin.x + b->inset[1];
    double right = CGRectGetMaxX(c) - ((show_v(b) || (b->attributes & 16)) ? 15 : 0) - b->inset[3];
    return CGRectMake(left, CGRectGetMaxY(c) - 15, fmax(0, right - left), 15);
}

CGRect db_row_area(struct dbrowser *b)
{
    CGRect c = db_content(b);
    double top = c.origin.y + header_height(b);
    double right = CGRectGetMaxX(c) - (show_v(b) ? 15 : 0);
    double bottom = CGRectGetMaxY(c) - (show_h(b) ? 15 : 0);
    return CGRectMake(c.origin.x, top, fmax(0, right - c.origin.x), fmax(0, bottom - top));
}

int db_total_height(struct dbrowser *b)
{
    db_rows(b);
    int h = 0;
    for (int k = 0; k < b->nrows; ++k) h += db_row_height(b, b->rows[k]);
    return h;
}

int db_total_width(struct dbrowser *b)
{
    if (b->style == DB_COLUMN) return b->npath * b->column_view_width;
    int w = 0;
    for (int k = 0; k < b->ncols; ++k) w += db_column_width(b, k);
    return w;
}

int db_column_width(struct dbrowser *b, int index)
{
    struct dbcolumn *col = &b->cols[index];
    if (!b->disclosure || col->property != b->disclosure) return col->width;
    db_rows(b);
    return col->width + (int)(default_metrics[3] + 13 + default_metrics[4] + b->depth * default_metrics[5]);
}

int db_column_left(struct dbrowser *b, int index)
{
    int x = (int)db_row_area(b).origin.x - (int)b->scroll_left;
    for (int k = 0; k < index && k < b->ncols; ++k) x += db_column_width(b, k);
    return x;
}

int db_row_top(struct dbrowser *b, int row)
{
    db_rows(b);
    int y = (int)db_row_area(b).origin.y - (int)b->scroll_top;
    for (int k = 0; k < row && k < b->nrows; ++k) y += db_row_height(b, b->rows[k]);
    return y;
}

void db_clamp_scroll(struct dbrowser *b)
{
    CGRect area = db_row_area(b);
    int mv = db_total_height(b) - (int)area.size.height, mh = db_total_width(b) - (int)area.size.width;
    if (mv < 0) mv = 0;
    if (mh < 0) mh = 0;
    if (b->scroll_top > (uint32_t)mv) b->scroll_top = (uint32_t)mv;
    if (b->scroll_left > (uint32_t)mh) b->scroll_left = (uint32_t)mh;
}

static double metric(struct dbrowser *b, int k) { return b->metrics[k]; }

int32_t db_part_rect(struct dbrowser *b, struct dbitem *it, uint32_t property, uint32_t part, CGRect *out)
{
    int row = db_row_of(b, it);
    if (row < 0) return DB_ITEM_NOT_FOUND;
    CGRect area = db_row_area(b);
    double top = db_row_top(b, row), height = db_row_height(b, it) - 1;
    if (top >= CGRectGetMaxY(area) || (top + height < area.origin.y && row + 1 < b->nrows)) return DB_ITEM_NOT_FOUND;
    if (!property) return paramErr;
    int index = 0;
    struct dbcolumn *col = db_column(b, property, &index);
    if (!col) return DB_PROPERTY_NOT_FOUND;
    double left = db_column_left(b, index), width = db_column_width(b, index);
    if (left >= CGRectGetMaxX(area) || left + width <= area.origin.x) return DB_PROPERTY_NOT_FOUND;
    if (part == 0) {
        *out = CGRectMake(left, top, width, height);
        return noErr;
    }
    int disclosure = b->disclosure && b->disclosure == property;
    double indent = disclosure ? metric(b, 3) + 13 + metric(b, 4) + it->depth * metric(b, 5) : metric(b, 1);
    CGRect content = CGRectMake(left + indent, top, width - indent - metric(b, 1), height);
    if (part == 'disc' && disclosure) {
        double x = left + metric(b, 3) + it->depth * metric(b, 5);
        *out = CGRectMake(x, b->expandable ? top : top + ceil((height - 13) / 2),
                          content.origin.x + metric(b, 3) - metric(b, 1) - x, 13);
        return noErr;
    }
    CGRect icon = CGRectMake(content.origin.x, top + floor((height - 16) / 2), 16, 16);
    if (part == T_CHECKBOX && col->type == T_CHECKBOX) {
        content = CGRectMake(floor(CGRectGetMidX(content) - 9), top + floor((height - 18) / 2), 18, 18);
    } else if (part == T_ICON && col->type == T_ICON) {
        content = icon;
    } else if (part != '----' && col->type == T_ICON_TEXT) {
        if (part == T_TEXT) {
            double shift = 16 + metric(b, 2);
            content.origin.x += shift;
            content.size.width -= shift;
        } else {
            content = icon;
        }
    }
    *out = content;
    return noErr;
}

uint32_t db_item_state(struct dbrowser *b, struct dbitem *it)
{
    return (it->selected ? S_SELECTED : 0) | (it->open ? S_OPEN : 0) | (it->drag_target ? S_DRAG_TARGET : 0);
}

void db_changed(struct dbrowser *b)
{
    db_rows_invalidate(b);
    if (!b->v) return;
    if (b->tracking && !b->drawing) ctl_changed(b->v, 0);
    else ctl_changed_later(b->v, NULL);
}

static void free_item(struct dbitem *it)
{
    for (int k = 0; k < it->ncells; ++k) db_value_clear(&it->cells[k].v);
    free(it->cells);
    free(it->kids);
    free(it);
}

static void detach_kid(struct dbitem *c, struct dbitem *it)
{
    for (int k = 0; k < c->nkids; ++k) {
        if (c->kids[k] == it) {
            memmove(&c->kids[k], &c->kids[k + 1], sizeof(*c->kids) * (size_t)(c->nkids - k - 1));
            --c->nkids;
            return;
        }
    }
}

static void add_kid(struct dbitem *c, struct dbitem *it)
{
    if (c->nkids == c->ckids) {
        c->ckids = c->ckids ? c->ckids * 2 : 16;
        c->kids = realloc(c->kids, sizeof(*c->kids) * (size_t)c->ckids);
    }
    c->kids[c->nkids++] = it;
    it->parent = c;
}

struct dbitem *db_new_item(struct dbrowser *b, struct dbitem *parent, uint32_t id)
{
    struct dbitem *it = calloc(1, sizeof(*it));
    it->id = id;
    it->seq = ++b->seq;
    it->active = 1;
    add_kid(parent, it);
    hash_put(b, it);
    db_rows_invalidate(b);
    return it;
}

static void remove_kids(struct dbrowser *b, struct dbitem *c, int notify, int *any_selected);

static void remove_tree(struct dbrowser *b, struct dbitem *it, int notify, int *any_selected)
{
    uint32_t id = it->id;
    if (b->edit.item == id) db_end_edit(b, 0);
    if (it->open) {
        if (notify) db_notify(b, id, N_CLOSING);
        if (db_find(b, id) != it) return;
        remove_kids(b, it, notify, any_selected);
        it->open = 0;
        if (notify) db_notify(b, id, N_CLOSED);
        if (db_find(b, id) != it) return;
    }
    if (it->selected) {
        it->selected = 0;
        if (any_selected) *any_selected = 1;
        if (notify) db_notify(b, id, N_DESELECTED);
    }
    if (notify) db_notify(b, id, N_REMOVED);
    if (db_find(b, id) != it) return;
    remove_kids(b, it, 0, NULL);
    if (it->parent) detach_kid(it->parent, it);
    hash_remove(b, it);
    db_rows_invalidate(b);
    free_item(it);
}

struct dborder {
    uint32_t id, seq;
};

static int newest_first(const void *x, const void *y)
{
    uint32_t a = ((const struct dborder *)x)->seq, b = ((const struct dborder *)y)->seq;
    return a < b ? 1 : a > b ? -1 : 0;
}

static void newest_ids(struct dbitem *c, int selected, struct dborder **out, int *n, int *cap)
{
    for (int k = 0; k < c->nkids; ++k) {
        struct dbitem *it = c->kids[k];
        if (!selected || it->selected) {
            if (*n == *cap) {
                *cap = *cap ? *cap * 2 : 64;
                *out = realloc(*out, sizeof(**out) * (size_t)*cap);
            }
            (*out)[(*n)++] = (struct dborder){it->id, it->seq};
        }
        if (selected) newest_ids(it, 1, out, n, cap);
    }
}

static struct dborder *newest(struct dbitem *c, int selected, int *n)
{
    struct dborder *out = NULL;
    int cap = 0;
    *n = 0;
    newest_ids(c, selected, &out, n, &cap);
    if (*n) qsort(out, (size_t)*n, sizeof(*out), newest_first);
    return out;
}

static void remove_kids(struct dbrowser *b, struct dbitem *c, int notify, int *any_selected)
{
    int n = 0;
    struct dborder *list = newest(c, 0, &n);
    for (int k = 0; k < n; ++k) {
        struct dbitem *it = db_find(b, list[k].id);
        if (it && it->parent == c) remove_tree(b, it, notify, any_selected);
    }
    free(list);
}

static int32_t container_for(struct dbrowser *b, uint32_t id, struct dbitem **out)
{
    *out = &b->root;
    if (!id || id == b->root.id) return noErr;
    *out = NULL;
    if (!ask_container(b, id)) return DB_NOT_SUPPORTED;
    struct dbitem *it = db_find(b, id);
    if (!it) return DB_ITEM_NOT_FOUND;
    it->is_container = 1;
    *out = it;
    return noErr;
}

static int32_t add_items(struct dbrowser *b, uint32_t container, uint32_t n, uint32_t items, uint32_t presorted)
{
    struct dbitem *c;
    int32_t e = container_for(b, container, &c);
    if (e) return e;
    uint32_t id = c->id;
    if (!c->open) {
        e = db_open(b, c);
        if (e) return e;
        if (c != &b->root && db_find(b, id) != c) return DB_ITEM_NOT_FOUND;
        if (!c->open) return DB_NOT_ADDED;
    }
    int added = 0;
    for (uint32_t k = 0; k < n; ++k) {
        uint32_t one = items ? gr32(items + 4 * k) : k + 1;
        if (!one || db_find(b, one)) continue;
        db_new_item(b, c, one);
        added = 1;
        db_notify(b, one, N_ADDED);
        if (c != &b->root && db_find(b, id) != c) return noErr;
    }
    if (added && (!presorted || presorted != b->sort_property)) db_sort(b, c);
    db_changed(b);
    return noErr;
}

static int32_t remove_items(struct dbrowser *b, uint32_t container, uint32_t n, uint32_t items)
{
    struct dbitem *c;
    int32_t e = container_for(b, container, &c);
    if (e) return e;
    int any = 0;
    if (!items) {
        remove_kids(b, c, 1, &any);
    } else {
        struct dbitem **list = calloc(n ? n : 1, sizeof(*list));
        int m = 0;
        for (uint32_t k = 0; k < n; ++k) {
            struct dbitem *it = db_find(b, gr32(items + 4 * k));
            if (it && it->parent == c) list[m++] = it;
            else e = DB_ITEM_NOT_FOUND;
        }
        for (int i = 1; i < m; ++i) {
            struct dbitem *x = list[i];
            int rx = db_row_of(b, x), j = i;
            while (j > 0 && db_row_of(b, list[j - 1]) > rx) {
                list[j] = list[j - 1];
                --j;
            }
            list[j] = x;
        }
        uint32_t *ids = calloc((size_t)(m ? m : 1), sizeof(*ids));
        for (int k = 0; k < m; ++k) ids[k] = list[k]->id;
        for (int k = 0; k < m; ++k) {
            struct dbitem *it = db_find(b, ids[k]);
            if (it) remove_tree(b, it, 1, &any);
        }
        free(ids);
        free(list);
    }
    if (any) db_notify(b, 0, N_SELECTION_SET);
    db_changed(b);
    return e;
}

static int less(struct dbrowser *b, struct dbitem *x, struct dbitem *y)
{
    uint32_t args[4] = {b->v->ref, x->id, y->id, b->sort_property};
    return (uint8_t)cpu_call(b->cb[1], args, 4) != 0;
}

static void merge_sort(struct dbrowser *b, struct dbitem **a, struct dbitem **tmp, int n)
{
    if (n < 2) return;
    int h = n / 2;
    merge_sort(b, a, tmp, h);
    merge_sort(b, a + h, tmp, n - h);
    if (!less(b, a[h], a[h - 1])) return;
    int i = 0, j = h, k = 0;
    while (i < h && j < n) tmp[k++] = less(b, a[j], a[i]) ? a[j++] : a[i++];
    while (i < h) tmp[k++] = a[i++];
    while (j < n) tmp[k++] = a[j++];
    memcpy(a, tmp, sizeof(*a) * (size_t)n);
}

void db_sort(struct dbrowser *b, struct dbitem *c)
{
    if (!b->cb[1] || c->nkids < 2) return;
    uint32_t id = c->id;
    if (!ask_bool(b, id, P_SORTABLE, 0, 1)) return;
    db_notify(b, id, N_SORTING);
    if (c != &b->root && db_find(b, id) != c) return;
    int n = c->nkids;
    struct dbitem **list = malloc(sizeof(*list) * (size_t)n), **tmp = malloc(sizeof(*tmp) * (size_t)n);
    memcpy(list, c->kids, sizeof(*list) * (size_t)n);
    merge_sort(b, list, tmp, n);
    if (n == c->nkids) memcpy(c->kids, list, sizeof(*list) * (size_t)n);
    free(tmp);
    free(list);
    db_rows_invalidate(b);
    db_notify(b, id, N_SORTED);
}

static void sort_tree(struct dbrowser *b, struct dbitem *c, int children)
{
    db_sort(b, c);
    if (!children) return;
    for (int k = 0; k < c->nkids; ++k) {
        if (c->kids[k]->open) sort_tree(b, c->kids[k], 1);
    }
}

int32_t db_open(struct dbrowser *b, struct dbitem *c)
{
    uint32_t id = c->id;
    if (!ask_container(b, id)) return DB_NOT_SUPPORTED;
    if (db_find(b, id) != c) return DB_ITEM_NOT_FOUND;
    c->is_container = 1;
    if (c->open) return noErr;
    if (!ask_bool(b, id, P_OPENABLE, 0, 1) || db_find(b, id) != c) return noErr;
    c->open = 1;
    db_rows_invalidate(b);
    db_notify(b, id, N_OPENED);
    db_changed(b);
    return noErr;
}

int32_t db_close(struct dbrowser *b, struct dbitem *c, int user)
{
    if (!c->open) return noErr;
    uint32_t id = c->id;
    if (user && !ask_bool(b, id, P_CLOSABLE, 0, 1)) return noErr;
    if (db_find(b, id) != c) return noErr;
    db_notify(b, id, N_CLOSING);
    if (db_find(b, id) != c) return noErr;
    int any = 0;
    remove_kids(b, c, 1, &any);
    c->open = 0;
    db_rows_invalidate(b);
    db_notify(b, id, N_CLOSED);
    if (any) db_notify(b, 0, N_SELECTION_SET);
    db_changed(b);
    return noErr;
}

static int pick(struct dbrowser *b, uint32_t id)
{
    struct dbitem *it = db_find(b, id);
    if (!it || it->selected) return 0;
    if (!ask_bool(b, id, P_ACTIVE, 0, 1) || !ask_bool(b, id, P_SELECTABLE, 0, 1)) return 0;
    if (!(it = db_find(b, id))) return 0;
    it->selected = 1;
    b->anchor = id;
    db_notify(b, id, N_SELECTED);
    return 1;
}

static int unpick(struct dbrowser *b, uint32_t id, int keep_one)
{
    struct dbitem *it = db_find(b, id);
    if (!it || !it->selected) return 0;
    ask_bool(b, id, P_ACTIVE, 0, 1);
    if (!(it = db_find(b, id))) return 0;
    if (keep_one) {
        int n = 0;
        free(newest(&b->root, 1, &n));
        if (n < 2) return 0;
    }
    it->selected = 0;
    db_notify(b, id, N_DESELECTED);
    return 1;
}

int32_t db_select(struct dbrowser *b, uint32_t n, const uint32_t *ids, uint32_t op)
{
    int changed = 0, m = 0, one = (b->sel_flags & 2) != 0;
    for (uint32_t j = one && n > 1 ? n - 1 : 0; j < n; ++j) {
        struct dbitem *it = db_find(b, ids[j]);
        if (it && (op == 3 || (op == 2 && it->selected))) changed |= unpick(b, ids[j], 0);
        else changed |= pick(b, ids[j]);
    }
    struct dborder *old = op == 1 || one ? newest(&b->root, 1, &m) : NULL;
    for (int k = 0; k < m; ++k) {
        int keep = one && n && old[k].id == b->anchor;
        for (uint32_t j = 0; j < n && !one && !keep; ++j) keep = ids[j] == old[k].id;
        if (!keep) changed |= unpick(b, old[k].id, 0);
    }
    free(old);
    if (changed) db_notify(b, 0, N_SELECTION_SET);
    db_changed(b);
    return noErr;
}

static uint32_t *listed_ids(struct dbrowser *b, struct dbitem *c, int recurse, uint32_t state, int *n);

static int32_t select_items(struct dbrowser *b, uint32_t count, uint32_t items, uint32_t op)
{
    if (op > 3) return DB_BAD_OPERATION;
    int n = (int)count, changed = 0, m = 0;
    struct dborder *old = (op == 1 && items) || (op == 3 && !items) ? newest(&b->root, 1, &m) : NULL;
    uint32_t *ids;
    if (items) {
        ids = calloc(count ? count : 1, sizeof(*ids));
        memcpy(ids, g2h(items), 4u * count);
    } else if (op == 2) {
        ids = listed_ids(b, &b->root, 1, 0, &n);
    } else {
        db_rows(b);
        n = b->nrows;
        ids = calloc((size_t)(n ? n : 1), sizeof(*ids));
        for (int k = 0; k < n; ++k) ids[k] = b->rows[k]->id;
    }
    if ((b->sel_flags & 2) && op != 3 && n > 1) n = 1;
    for (int k = 0; k < m; ++k) changed |= unpick(b, old[k].id, (b->sel_flags & 0x40) && (op == 3 || !n));
    for (int k = 0; k < n && (op != 3 || items); ++k) {
        struct dbitem *it = db_find(b, ids[k]);
        if (op == 3 || (op == 2 && it && it->selected)) changed |= unpick(b, ids[k], (b->sel_flags & 0x40) != 0);
        else changed |= pick(b, ids[k]);
    }
    free(ids);
    free(old);
    if (changed) db_notify(b, 0, N_SELECTION_SET);
    db_changed(b);
    return noErr;
}

int32_t db_select_all(struct dbrowser *b) { return select_items(b, 0, 0, 0); }

void db_retarget(struct dbrowser *b, uint32_t t)
{
    if (t == b->root.id) return;
    uint32_t old = b->root.id;
    int any = 0;
    if (old) db_notify(b, old, N_CLOSING);
    remove_kids(b, &b->root, 1, &any);
    if (old) db_notify(b, old, N_CLOSED);
    if (any) db_notify(b, 0, N_SELECTION_SET);
    b->target = b->root.id = t;
    b->path[0] = t;
    b->npath = 1;
    if (t) db_notify(b, t, N_OPENED);
    db_notify(b, t, N_TARGET);
}

static int32_t set_target(struct dbrowser *b, uint32_t t)
{
    if (b->style == DB_COLUMN) return db_column_target(b, t);
    uint32_t add = 0;
    if (t && !ask_container(b, t)) {
        struct dbvalue v;
        db_request(b, NULL, t, P_PARENT, 0, &v);
        add = t;
        t = (v.mask & V_ITEM) ? v.item : 0;
        db_value_clear(&v);
    }
    db_retarget(b, t);
    if (add && !db_find(b, add)) {
        db_new_item(b, &b->root, add);
        db_notify(b, add, N_ADDED);
    }
    db_changed(b);
    return noErr;
}

int32_t db_set_target(struct dbrowser *b, uint32_t t) { return set_target(b, t); }

static uint32_t *listed_ids(struct dbrowser *b, struct dbitem *c, int recurse, uint32_t state, int *n)
{
    struct dbitem **queue = malloc(sizeof(*queue) * (size_t)(b->count + 1));
    uint32_t *out = malloc(sizeof(*out) * (size_t)(b->count + 1));
    int head = 0, tail = 0;
    *n = 0;
    queue[tail++] = c;
    while (head < tail) {
        struct dbitem *p = queue[head++];
        for (int k = p->nkids - 1; k >= 0; --k) {
            struct dbitem *it = p->kids[k];
            if (state == 0 || state == 0xFFFFFFFFu || (db_item_state(b, it) & state) == state) out[(*n)++] = it->id;
            if (recurse && it->nkids) queue[tail++] = it;
        }
    }
    free(queue);
    return out;
}

static void init_browser(struct hiobject *v)
{
    struct dbrowser *b = calloc(1, sizeof(*b));
    b->v = v;
    b->style = DB_LIST;
    b->sel_flags = 9;
    b->active_items = 1;
    b->has_h = b->has_v = 1;
    b->var_width = 1;
    b->brdr = 1;
    b->row_height = 19;
    b->column_width = 80;
    b->column_view_width = 150;
    b->display_type = T_ICON_TEXT;
    b->header_height = 17;
    for (int k = 1; k <= 5; ++k) {
        b->metrics[k] = default_metrics[k];
        b->metric_default[k] = 1;
    }
    b->root.open = 1;
    b->root.is_container = 1;
    b->path = calloc(1, sizeof(uint32_t));
    b->npath = 1;
    ctl_view(v)->kd = b;
    b->next = browsers;
    browsers = b;
}

static void dispose_browser(struct hiobject *v)
{
    struct cview *cv = ctl_view(v);
    struct dbrowser *b = cv ? cv->kd : NULL;
    if (!b) return;
    db_end_edit(b, 0);
    remove_kids(b, &b->root, 0, NULL);
    for (int k = 0; k < b->ncols; ++k) {
        if (b->cols[k].title) CFRelease(b->cols[k].title);
        int16_t type;
        uint32_t ref;
        memcpy(&type, b->cols[k].content, 2);
        memcpy(&ref, b->cols[k].content + 2, 4);
        if (type == 132) icon_release(ref);
    }
    free(b->cols);
    free(b->hash);
    free(b->rows);
    free(b->path);
    if (b->type_select) CFRelease(b->type_select);
    for (struct dbrowser **p = &browsers; *p; p = &(*p)->next) {
        if (*p == b) {
            *p = b->next;
            break;
        }
    }
    free(b);
    cv->kd = NULL;
}

static int16_t browser_hit(struct hiobject *v, CGPoint p) { return CGRectContainsPoint(ctl_bounds(v), p) ? 24 : 0; }

static int16_t browser_focus(struct hiobject *v, int16_t part, int everything)
{
    struct dbrowser *b = ctl_view(v)->kd;
    int16_t now = part == 0 || (part < 0 && b && b->focused) ? 0 : 24;
    if (b) {
        int was = b->focused;
        b->focused = now != 0;
        if (was && !b->focused && b->edit.item && !db_editing_focus()) db_end_edit(b, 1);
        if (was != b->focused) ctl_changed(v, 0);
    }
    return now;
}

static int32_t browser_data(struct hiobject *v, struct ctl_data_req *r)
{
    struct dbrowser *b = ctl_view(v)->kd;
    if (!b) return eventNotHandledErr;
    switch (r->tag) {
    case 'brdr': {
        int flag = b->brdr;
        int32_t e = ctl_data_bool(r, &flag);
        if (!r->get) {
            b->brdr = flag != 0;
            db_changed(b);
        }
        return e;
    }
    case 'fltr': return ctl_data_u32(r, &b->key_filter);
    case 'vali': return ctl_data_u32(r, &b->validation);
    }
    return eventNotHandledErr;
}

static int32_t browser_handle(struct hiobject *v, uint32_t event, uint32_t kind)
{
    struct dbrowser *b = ctl_view(v)->kd;
    if (!b) return eventNotHandledErr;
    uint32_t cls = carbon_event_class(event);
    if (cls == 'cntl' && kind == 51) return db_track(b, event);
    if (cls == 'cntl' && kind >= 18 && kind <= 21) return db_drag(b, event, kind);
    if (cls == 'cntl' && kind == 154) {
        db_changed(b);
        return eventNotHandledErr;
    }
    if (cls == 'text' && kind == 2) {
        UniChar u[8];
        if (!carbon_event_get_param(event, 'tstx', 'utxt', sizeof(u), u)) return eventNotHandledErr;
        uint32_t key = 0, mods = 0;
        carbon_event_get_param(event, 'tske', 'evnt', 4, &key);
        if (key) carbon_event_get_param(key, 'kmod', 'magn', 4, &mods);
        return db_key(b, u[0], mods);
    }
    if (kind == KIND_HANDLE_KEY && cls == 'keyb') {
        uint8_t ch = 0;
        uint32_t mods = 0;
        carbon_event_get_param(event, 'kchr', 'TEXT', 1, &ch);
        carbon_event_get_param(event, 'kmod', 'magn', 4, &mods);
        return db_key(b, ch, mods);
    }
    return eventNotHandledErr;
}

static void browser_changed(struct hiobject *v, int what)
{
    struct dbrowser *b = ctl_view(v)->kd;
    if (b && what == CHANGE_FRAME) db_rows_invalidate(b);
}

static const struct ctl_kind browser_kind = {
    .code = 'datb',
    .class_id = "com.apple.HIDataBrowser",
    .features = F_FOCUS | F_DATA | F_FOCUS_ON_CLICK | F_ACTIVATE | F_DRAG_DROP,
    .text_input = 1,
    .init = init_browser,
    .dispose = dispose_browser,
    .draw = db_draw,
    .hit = browser_hit,
    .data = browser_data,
    .focus = browser_focus,
    .changed = browser_changed,
    .handle = browser_handle,
};

#define BROWSER(var)                                                                                                   \
    struct dbrowser *var = db_of(A(c, 0));                                                                             \
    if (!var) {                                                                                                        \
        R32(c, (uint32_t)paramErr);                                                                                    \
        return;                                                                                                        \
    }

#define NEED(arg)                                                                                                      \
    if (!A(c, arg)) {                                                                                                  \
        R32(c, (uint32_t)paramErr);                                                                                    \
        return;                                                                                                        \
    }

BRIDGE(b_CreateDataBrowserControl)
{
    if (A(c, 3)) gw32(A(c, 3), 0);
    uint32_t style = A(c, 2);
    if (!A(c, 3) || (A(c, 0) && !carbon_window(A(c, 0)))) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    struct hiobject *v = NULL;
    int32_t status = ctl_create_and_place(A(c, 0), A(c, 1), &browser_kind, NULL, &v);
    if (v) {
        struct dbrowser *b = ctl_view(v)->kd;
        if (b && style == DB_COLUMN) b->style = style;
        ctl_view(v)->proc_id = 464;
        ctl_create_finish(v, A(c, 0));
        gw32(A(c, 3), v->ref);
    }
    R32(c, (uint32_t)status);
}

BRIDGE(b_GetDataBrowserViewStyle)
{
    BROWSER(b);
    NEED(1);
    gw32(A(c, 1), b->style);
    R32(c, noErr);
}

BRIDGE(b_SetDataBrowserViewStyle)
{
    BROWSER(b);
    uint32_t style = A(c, 1);
    if (style != DB_LIST && style != DB_COLUMN) {
        R32(c, (uint32_t)DB_BAD_VIEW_STYLE);
        return;
    }
    if (style != b->style) {
        db_end_edit(b, 1);
        remove_kids(b, &b->root, 1, NULL);
        if (style == DB_COLUMN) {
            for (int k = 0; k < b->ncols; ++k)
                if (b->cols[k].title) CFRelease(b->cols[k].title);
            b->ncols = 0;
            b->disclosure = 0;
        }
        b->path[0] = b->root.id;
        b->npath = 1;
        b->target = b->root.id;
        b->style = style;
        b->scroll_top = b->scroll_left = 0;
        db_changed(b);
    }
    R32(c, noErr);
}

BRIDGE(b_DataBrowserChangeAttributes)
{
    BROWSER(b);
    b->attributes = (b->attributes | A(c, 1)) & ~A(c, 2);
    db_changed(b);
    R32(c, noErr);
}

BRIDGE(b_DataBrowserGetAttributes)
{
    BROWSER(b);
    NEED(1);
    gw32(A(c, 1), b->attributes);
    R32(c, noErr);
}

BRIDGE(b_DataBrowserSetMetric)
{
    BROWSER(b);
    uint32_t m = A(c, 1);
    if (m < 1 || m > 5) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if ((uint8_t)A(c, 2)) {
        b->metrics[m] = default_metrics[m];
        b->metric_default[m] = 1;
    } else {
        b->metrics[m] = AF(c, 3);
        b->metric_default[m] = 0;
    }
    db_changed(b);
    R32(c, noErr);
}

BRIDGE(b_DataBrowserGetMetric)
{
    BROWSER(b);
    uint32_t m = A(c, 1);
    if (m < 1 || m > 5) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (A(c, 2)) gw8(A(c, 2), (uint8_t)b->metric_default[m]);
    if (A(c, 3)) {
        float f = (float)b->metrics[m];
        memcpy(g2h(A(c, 3)), &f, 4);
    }
    R32(c, noErr);
}

BRIDGE(b_AddDataBrowserItems)
{
    BROWSER(b);
    R32(c, (uint32_t)add_items(b, A(c, 1), A(c, 2), A(c, 3), A(c, 4)));
}

BRIDGE(b_RemoveDataBrowserItems)
{
    BROWSER(b);
    R32(c, (uint32_t)remove_items(b, A(c, 1), A(c, 2), A(c, 3)));
}

static void stale(struct dbitem *it, uint32_t property)
{
    for (int k = 0; k < it->ncells; ++k) {
        if (!property || it->cells[k].property == property) it->cells[k].known = 0;
    }
}

BRIDGE(b_UpdateDataBrowserItems)
{
    BROWSER(b);
    struct dbitem *ct;
    int32_t e = container_for(b, A(c, 1), &ct);
    if (e) {
        R32(c, (uint32_t)e);
        return;
    }
    uint32_t n = A(c, 2), items = A(c, 3), presorted = A(c, 4), property = A(c, 5);
    int all = !items, any = 0, sorted = 0;
    CGRect dirty = CGRectNull, area = db_row_area(b);
    for (uint32_t k = 0; !all && k < n; ++k) all = gr32(items + 4 * k) == 0;
    for (int k = 0; all && k < ct->nkids; ++k) {
        stale(ct->kids[k], property);
        any = 1;
    }
    for (uint32_t k = 0; !all && k < n; ++k) {
        struct dbitem *it = db_find(b, gr32(items + 4 * k));
        if (!it) e = DB_ITEM_NOT_FOUND;
        if (!it) continue;
        any = 1;
        stale(it, property);
        int row = db_row_of(b, it);
        if (row >= 0) dirty = CGRectUnion(dirty, CGRectMake(area.origin.x, db_row_top(b, row), area.size.width, db_row_height(b, it) - 1));
    }
    if (any && (!property || property == b->sort_property) && (!presorted || presorted != b->sort_property)) {
        sorted = b->cb[1] && ct->nkids > 1;
        db_sort(b, ct);
    }
    dirty = CGRectIntersection(dirty, area);
    if (all || sorted || b->tracking || b->style != DB_LIST) db_changed(b);
    else if (!CGRectIsEmpty(dirty)) ctl_changed_later(b->v, &dirty);
    R32(c, (uint32_t)e);
}

BRIDGE(b_GetDataBrowserSelectionAnchor)
{
    BROWSER(b);
    db_rows(b);
    uint32_t first = 0, last = 0;
    for (int k = 0; k < b->nrows; ++k) {
        if (!b->rows[k]->selected) continue;
        if (!first) first = b->rows[k]->id;
        last = b->rows[k]->id;
    }
    if (A(c, 1)) gw32(A(c, 1), first);
    if (A(c, 2)) gw32(A(c, 2), last);
    R32(c, noErr);
}

BRIDGE(b_MoveDataBrowserSelectionAnchor)
{
    BROWSER(b);
    static const UniChar keys[] = {0x1E, 0x1F, 0x1C, 0x1D};
    if (A(c, 1) > 3) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    db_key(b, keys[A(c, 1)], (uint8_t)A(c, 2) ? 0x200 : 0);
    R32(c, noErr);
}

BRIDGE(b_OpenDataBrowserContainer)
{
    BROWSER(b);
    struct dbitem *it;
    int32_t e = container_for(b, A(c, 1), &it);
    R32(c, (uint32_t)(e || it == &b->root ? e : db_open(b, it)));
}

BRIDGE(b_CloseDataBrowserContainer)
{
    BROWSER(b);
    struct dbitem *it;
    int32_t e = container_for(b, A(c, 1), &it);
    R32(c, (uint32_t)(e || it == &b->root ? e : db_close(b, it, 0)));
}

BRIDGE(b_SortDataBrowserContainer)
{
    BROWSER(b);
    struct dbitem *it;
    int32_t e = container_for(b, A(c, 1), &it);
    if (!e) {
        sort_tree(b, it, (uint8_t)A(c, 2) != 0);
        db_changed(b);
    }
    R32(c, (uint32_t)e);
}

static int32_t gather(struct dbrowser *b, struct gcall *c, uint32_t **ids, int *n)
{
    struct dbitem *ct;
    *ids = NULL;
    *n = 0;
    int32_t e = noErr;
    struct dbitem *it = db_find(b, A(c, 1));
    if (it && it->open) ct = it;
    else e = container_for(b, A(c, 1), &ct);
    if (!e) *ids = listed_ids(b, ct, (uint8_t)A(c, 2) != 0, A(c, 3), n);
    return e;
}

BRIDGE(b_GetDataBrowserItems)
{
    BROWSER(b);
    NEED(4);
    uint32_t *ids;
    int n;
    int32_t e = gather(b, c, &ids, &n);
    if (!e) {
        s32_handle_resize(A(c, 4), 4u * (uint32_t)n);
        if (n) memcpy(g2h(gr32(A(c, 4))), ids, 4u * (uint32_t)n);
    }
    free(ids);
    R32(c, (uint32_t)e);
}

BRIDGE(b_GetDataBrowserItemCount)
{
    BROWSER(b);
    uint32_t *ids;
    int n;
    int32_t e = gather(b, c, &ids, &n);
    free(ids);
    if (!e && A(c, 4)) gw32(A(c, 4), (uint32_t)n);
    R32(c, (uint32_t)e);
}

BRIDGE(b_ForEachDataBrowserItem)
{
    BROWSER(b);
    uint32_t *ids;
    int n;
    int32_t e = gather(b, c, &ids, &n);
    for (int k = 0; !e && A(c, 4) && k < n; ++k) {
        struct dbitem *it = db_find(b, ids[k]);
        if (!it) continue;
        uint32_t args[3] = {ids[k], db_item_state(b, it), A(c, 5)};
        cpu_call(A(c, 4), args, 3);
        if (!db_of(A(c, 0))) break;
    }
    free(ids);
    R32(c, (uint32_t)e);
}

BRIDGE(b_IsDataBrowserItemSelected)
{
    struct dbrowser *b = db_of(A(c, 0));
    struct dbitem *it = b ? db_find(b, A(c, 1)) : NULL;
    R32(c, it && it->selected);
}

BRIDGE(b_GetDataBrowserItemState)
{
    BROWSER(b);
    struct dbitem *it = db_find(b, A(c, 1));
    if (!it) {
        R32(c, (uint32_t)DB_ITEM_NOT_FOUND);
        return;
    }
    if (A(c, 2)) gw32(A(c, 2), db_item_state(b, it));
    R32(c, noErr);
}

BRIDGE(b_RevealDataBrowserItem)
{
    BROWSER(b);
    struct dbitem *it = db_find(b, A(c, 1));
    int row = it ? db_row_of(b, it) : -1;
    if (row < 0) {
        R32(c, (uint32_t)DB_ITEM_NOT_FOUND);
        return;
    }
    CGRect area = db_row_area(b);
    int top = db_row_top(b, row) + (int)b->scroll_top - (int)area.origin.y, h = db_row_height(b, it);
    int ah = (int)area.size.height;
    int64_t st = b->scroll_top;
    if (A(c, 3) & 1) st = top + h / 2 - ah / 2;
    else if (top < st) st = top;
    else if (top + h > st + ah) st = top + h - ah;
    if (st < 0) st = 0;
    b->scroll_top = (uint32_t)st;
    int index = 0;
    struct dbcolumn *col = A(c, 2) ? db_column(b, A(c, 2), &index) : NULL;
    if (col) {
        int left = db_column_left(b, index) + (int)b->scroll_left - (int)area.origin.x, w = col->width;
        int aw = (int)area.size.width;
        int64_t sl = b->scroll_left;
        if (A(c, 3) & 1) sl = left + w / 2 - aw / 2;
        else if (left < sl) sl = left;
        else if (left + w > sl + aw) sl = left + w - aw;
        if (sl < 0) sl = 0;
        b->scroll_left = (uint32_t)sl;
    }
    db_clamp_scroll(b);
    if (!(A(c, 3) & 2)) {
        uint32_t id = it->id;
        db_select(b, 1, &id, 1);
    }
    db_changed(b);
    R32(c, noErr);
}

BRIDGE(b_SetDataBrowserSelectedItems)
{
    BROWSER(b);
    R32(c, (uint32_t)select_items(b, A(c, 1), A(c, 2), A(c, 3)));
}

BRIDGE(b_SetDataBrowserActiveItems)
{
    BROWSER(b);
    b->active_items = (uint8_t)A(c, 1) != 0;
    db_changed(b);
    R32(c, noErr);
}

BRIDGE(b_GetDataBrowserActiveItems)
{
    BROWSER(b);
    NEED(1);
    gw8(A(c, 1), (uint8_t)b->active_items);
    R32(c, noErr);
}

BRIDGE(b_SetDataBrowserScrollBarInset)
{
    BROWSER(b);
    NEED(1);
    memcpy(b->inset, g2h(A(c, 1)), 8);
    db_changed(b);
    R32(c, noErr);
}

BRIDGE(b_GetDataBrowserScrollBarInset)
{
    BROWSER(b);
    NEED(1);
    memcpy(g2h(A(c, 1)), b->inset, 8);
    R32(c, noErr);
}

BRIDGE(b_SetDataBrowserTarget)
{
    BROWSER(b);
    R32(c, (uint32_t)set_target(b, A(c, 1)));
}

BRIDGE(b_GetDataBrowserTarget)
{
    BROWSER(b);
    NEED(1);
    gw32(A(c, 1), b->target);
    R32(c, noErr);
}

BRIDGE(b_SetDataBrowserSortOrder)
{
    BROWSER(b);
    struct dbcolumn *col = db_column(b, b->sort_property, NULL);
    if (col) {
        col->order = (uint16_t)((A(c, 1) & 0xFFFF) == 2 ? 2 : 1);
        db_changed(b);
    }
    R32(c, noErr);
}

BRIDGE(b_GetDataBrowserSortOrder)
{
    BROWSER(b);
    NEED(1);
    gw16(A(c, 1), (uint16_t)sort_order(b));
    R32(c, noErr);
}

BRIDGE(b_SetDataBrowserScrollPosition)
{
    BROWSER(b);
    b->scroll_top = A(c, 1);
    b->scroll_left = A(c, 2);
    if ((int32_t)b->scroll_top < 0) b->scroll_top = 0;
    if ((int32_t)b->scroll_left < 0) b->scroll_left = 0;
    db_changed(b);
    R32(c, noErr);
}

BRIDGE(b_GetDataBrowserScrollPosition)
{
    BROWSER(b);
    if (A(c, 1)) gw32(A(c, 1), b->scroll_top);
    if (A(c, 2)) gw32(A(c, 2), b->scroll_left);
    R32(c, noErr);
}

BRIDGE(b_SetDataBrowserHasScrollBars)
{
    BROWSER(b);
    b->has_h = (uint8_t)A(c, 1) != 0;
    b->has_v = (uint8_t)A(c, 2) != 0;
    db_changed(b);
    R32(c, noErr);
}

BRIDGE(b_GetDataBrowserHasScrollBars)
{
    BROWSER(b);
    if (A(c, 1)) gw8(A(c, 1), (uint8_t)b->has_h);
    if (A(c, 2)) gw8(A(c, 2), (uint8_t)b->has_v);
    R32(c, noErr);
}

BRIDGE(b_SetDataBrowserSortProperty)
{
    BROWSER(b);
    uint32_t p = A(c, 1);
    if (p != b->sort_property) {
        b->sort_property = p;
        db_notify(b, 0, N_SORT_PROPERTY);
        sort_tree(b, &b->root, 1);
        db_changed(b);
    }
    R32(c, noErr);
}

BRIDGE(b_GetDataBrowserSortProperty)
{
    BROWSER(b);
    NEED(1);
    gw32(A(c, 1), b->sort_property);
    R32(c, noErr);
}

BRIDGE(b_SetDataBrowserSelectionFlags)
{
    BROWSER(b);
    b->sel_flags = A(c, 1);
    R32(c, noErr);
}

BRIDGE(b_GetDataBrowserSelectionFlags)
{
    BROWSER(b);
    NEED(1);
    gw32(A(c, 1), b->sel_flags);
    R32(c, noErr);
}

BRIDGE(b_SetDataBrowserPropertyFlags)
{
    BROWSER(b);
    struct dbcolumn *col = db_column(b, A(c, 1), NULL);
    if (!col) {
        R32(c, (uint32_t)DB_PROPERTY_NOT_FOUND);
        return;
    }
    col->flags = A(c, 2);
    db_changed(b);
    R32(c, noErr);
}

BRIDGE(b_GetDataBrowserPropertyFlags)
{
    BROWSER(b);
    struct dbcolumn *col = db_column(b, A(c, 1), NULL);
    if (!col) {
        R32(c, (uint32_t)DB_PROPERTY_NOT_FOUND);
        return;
    }
    if (A(c, 2)) gw32(A(c, 2), col->flags);
    R32(c, noErr);
}

BRIDGE(b_GetDataBrowserItemPartBounds)
{
    BROWSER(b);
    NEED(4);
    struct dbitem *it = db_find(b, A(c, 1));
    if (!it) {
        R32(c, (uint32_t)DB_ITEM_NOT_FOUND);
        return;
    }
    CGRect r;
    int32_t e = db_part_rect(b, it, A(c, 2), A(c, 3), &r);
    if (!e) {
        CGRect frame = ctl_window_rect(b->v), bounds = ctl_bounds(b->v);
        struct cwindow *w = ctl_window(b->v);
        CGPoint origin = w ? ctl_window_to_port(w, frame.origin) : frame.origin;
        r = CGRectOffset(r, origin.x - bounds.origin.x, origin.y - bounds.origin.y);
        int16_t q[4] = {(int16_t)floor(r.origin.y), (int16_t)floor(r.origin.x), (int16_t)floor(CGRectGetMaxY(r)),
                        (int16_t)floor(CGRectGetMaxX(r))};
        memcpy(g2h(A(c, 4)), q, 8);
    }
    R32(c, (uint32_t)e);
}

static struct dbreq *req_arg(struct gcall *c, uint32_t field)
{
    struct dbreq *r = req_of(A(c, 0));
    if (r && (r->accepts & field) == field) return r;
    R32(c, (uint32_t)DB_BAD_DATA_REF);
    return NULL;
}

#define REQ(var, field)                                                                                                \
    struct dbreq *var = req_arg(c, field);                                                                                  \
    if (!var) return;

BRIDGE(b_SetDataBrowserItemDataText)
{
    REQ(r, V_TEXT);
    CFTypeRef s = A(c, 1) ? s32_cf_from_guest(A(c, 1)) : NULL;
    if (r->v.text) CFRelease(r->v.text);
    r->v.text = s && CFGetTypeID(s) == CFStringGetTypeID() ? CFStringCreateCopy(NULL, s) : NULL;
    r->v.mask |= V_TEXT;
    R32(c, noErr);
}

BRIDGE(b_GetDataBrowserItemDataText)
{
    REQ(r, V_TEXT);
    NEED(1);
    gw32(A(c, 1), r->v.text ? s32_cf_to_guest(CFStringCreateCopy(NULL, r->v.text)) : 0);
    R32(c, noErr);
}

BRIDGE(b_SetDataBrowserItemDataIcon)
{
    REQ(r, V_ICON);
    icon_retain(A(c, 1));
    if (r->v.mask & V_ICON) icon_release(r->v.icon);
    r->v.icon = A(c, 1);
    r->v.mask |= V_ICON;
    R32(c, noErr);
}

BRIDGE(b_GetDataBrowserItemDataIcon)
{
    REQ(r, V_ICON);
    NEED(1);
    gw32(A(c, 1), (r->v.mask & V_ICON) ? r->v.icon : 0);
    R32(c, noErr);
}

#define SCALAR_ACCESSORS(Name, field, bit)                                                                             \
    BRIDGE(b_SetDataBrowserItemData##Name)                                                                             \
    {                                                                                                                  \
        REQ(r, bit);                                                                                                   \
        r->v.field = (typeof(r->v.field))A(c, 1);                                                                      \
        r->v.mask |= bit;                                                                                              \
        R32(c, noErr);                                                                                                 \
    }                                                                                                                  \
    BRIDGE(b_GetDataBrowserItemData##Name)                                                                             \
    {                                                                                                                  \
        REQ(r, bit);                                                                                                   \
        NEED(1);                                                                                                       \
        gw32(A(c, 1), (uint32_t)r->v.field);                                                   \
        R32(c, noErr);                                                                                                 \
    }

SCALAR_ACCESSORS(Value, value, V_VALUE)
SCALAR_ACCESSORS(Minimum, minimum, V_MIN)
SCALAR_ACCESSORS(Maximum, maximum, V_MAX)
SCALAR_ACCESSORS(ItemID, item, V_ITEM)

BRIDGE(b_SetDataBrowserItemDataDrawState)
{
    if (A(c, 1) > kThemeStateActive) {
        R32(c, (uint32_t)errDataNotSupported);
        return;
    }
    REQ(r, V_DRAW_STATE);
    r->v.draw_state = A(c, 1);
    r->v.mask |= V_DRAW_STATE;
    R32(c, noErr);
}

BRIDGE(b_GetDataBrowserItemDataDrawState)
{
    REQ(r, V_DRAW_STATE);
    NEED(1);
    gw32(A(c, 1), r->v.draw_state);
    R32(c, noErr);
}

BRIDGE(b_SetDataBrowserItemDataButtonValue)
{
    REQ(r, V_BUTTON);
    r->v.button = (uint16_t)A(c, 1);
    r->v.boolean = r->v.button != 0;
    r->v.mask |= V_BUTTON | V_BOOL;
    R32(c, noErr);
}

BRIDGE(b_GetDataBrowserItemDataButtonValue)
{
    REQ(r, V_BUTTON);
    NEED(1);
    gw16(A(c, 1), (uint16_t)r->v.button);
    R32(c, noErr);
}

BRIDGE(b_SetDataBrowserItemDataIconTransform)
{
    REQ(r, V_TRANSFORM);
    r->v.transform = (uint16_t)A(c, 1);
    r->v.mask |= V_TRANSFORM;
    R32(c, noErr);
}

BRIDGE(b_GetDataBrowserItemDataIconTransform)
{
    REQ(r, V_TRANSFORM);
    NEED(1);
    gw16(A(c, 1), (r->v.mask & V_TRANSFORM) ? (uint16_t)r->v.transform : 0);
    R32(c, noErr);
}

BRIDGE(b_SetDataBrowserItemDataBooleanValue)
{
    REQ(r, V_BOOL);
    r->v.boolean = (uint8_t)A(c, 1) != 0;
    r->v.button = r->v.boolean;
    r->v.mask |= V_BOOL | (r->accepts & V_BUTTON);
    R32(c, noErr);
}

BRIDGE(b_GetDataBrowserItemDataBooleanValue)
{
    REQ(r, V_BOOL);
    NEED(1);
    gw8(A(c, 1), r->v.boolean);
    R32(c, noErr);
}

BRIDGE(b_SetDataBrowserItemDataMenuRef)
{
    REQ(r, V_MENU);
    if (A(c, 1)) ctl_menu_retain(A(c, 1));
    if ((r->v.mask & V_MENU) && r->v.menu) ctl_menu_release(r->v.menu);
    r->v.menu = A(c, 1);
    r->v.mask |= V_MENU;
    R32(c, noErr);
}

BRIDGE(b_GetDataBrowserItemDataMenuRef)
{
    REQ(r, V_MENU);
    NEED(1);
    uint32_t menu = (r->v.mask & V_MENU) ? r->v.menu : 0;
    if (menu) ctl_menu_retain(menu);
    gw32(A(c, 1), menu);
    R32(c, noErr);
}

BRIDGE(b_SetDataBrowserItemDataDateTime)
{
    REQ(r, V_DATE);
    r->v.date = (int64_t)(uint32_t)A(c, 1);
    r->v.mask |= V_DATE;
    R32(c, noErr);
}

BRIDGE(b_GetDataBrowserItemDataDateTime)
{
    REQ(r, V_DATE);
    NEED(1);
    gw32(A(c, 1), (r->v.mask & V_DATE) ? (uint32_t)r->v.date : 0);
    R32(c, noErr);
}

BRIDGE(b_SetDataBrowserItemDataLongDateTime)
{
    REQ(r, V_DATE);
    NEED(1);
    r->v.date = (int64_t)gr64(A(c, 1));
    r->v.mask |= V_DATE;
    R32(c, noErr);
}

BRIDGE(b_GetDataBrowserItemDataLongDateTime)
{
    REQ(r, V_DATE);
    NEED(1);
    gw64(A(c, 1), (r->v.mask & V_DATE) ? (uint64_t)r->v.date : 0);
    R32(c, noErr);
}

BRIDGE(b_GetDataBrowserItemDataProperty)
{
    REQ(r, 0);
    NEED(1);
    if (!r->column) {
        R32(c, (uint32_t)DB_BAD_DATA_REF);
        return;
    }
    gw32(A(c, 1), r->column);
    R32(c, noErr);
}

BRIDGE(b_DataBrowserRGBColor)
{
    R32(c, (uint32_t)DB_BAD_DATA_REF);
}

BRIDGE(b_InitDataBrowserCallbacks)
{
    NEED(0);
    if (gr32(A(c, 0)) != 0) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    memset(g2h(A(c, 0) + 4), 0, 40);
    R32(c, noErr);
}

BRIDGE(b_SetDataBrowserCallbacks)
{
    BROWSER(b);
    if (!A(c, 1) || gr32(A(c, 1)) != 0) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    memcpy(b->cb, g2h(A(c, 1) + 4), 40);
    R32(c, noErr);
}

BRIDGE(b_GetDataBrowserCallbacks)
{
    BROWSER(b);
    if (!A(c, 1) || gr32(A(c, 1)) != 0) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    memcpy(g2h(A(c, 1) + 4), b->cb, 40);
    R32(c, noErr);
}

static void content_retain(const uint8_t content[6])
{
    int16_t type;
    uint32_t ref;
    memcpy(&type, content, 2);
    memcpy(&ref, content + 2, 4);
    if (type == 132) icon_retain(ref);
}

static uint16_t middle_width(const struct dbcolumn *col)
{
    return (uint16_t)((col->minimum + (col->maximum > col->minimum ? col->maximum : col->minimum)) / 2);
}

static CFTypeRef guest_title(uint32_t ref)
{
    CFTypeRef s = ref ? s32_cf_from_guest(ref) : NULL;
    return s && CFGetTypeID(s) == CFStringGetTypeID() ? s : NULL;
}

static void read_header(struct dbcolumn *col, uint32_t d)
{
    col->minimum = gr16(d + 4);
    col->maximum = gr16(d + 6);
    col->title_offset = (int16_t)gr16(d + 8);
    CFTypeRef title = guest_title(gr32(d + 10));
    if (col->title) CFRelease(col->title);
    col->title = title ? CFStringCreateCopy(NULL, title) : NULL;
    col->initial_order = gr16(d + 14);
    memcpy(col->font_style, g2h(d + 16), 24);
    int16_t type;
    uint32_t ref;
    memcpy(&type, col->content, 2);
    memcpy(&ref, col->content + 2, 4);
    if (type == 132) icon_release(ref);
    memcpy(col->content, g2h(d + 40), 6);
    content_retain(col->content);
}

static void insert_column(struct dbrowser *b, struct dbcolumn col, uint32_t position)
{
    col.order = col.initial_order == 2 ? 2 : 1;
    col.width = middle_width(&col);
    if (position > (uint32_t)b->ncols) position = (uint32_t)b->ncols;
    b->cols = realloc(b->cols, sizeof(*b->cols) * (size_t)(b->ncols + 1));
    memmove(&b->cols[position + 1], &b->cols[position], sizeof(*b->cols) * (size_t)(b->ncols - (int)position));
    b->cols[position] = col;
    ++b->ncols;
    db_changed(b);
}

void db_nib_configure(struct hiobject *v, const struct ctl_nib *n)
{
    struct dbrowser *b = ctl_view(v)->kd;
    if (n->hilite >= 0) b->hilite = n->hilite != 0;
    if (n->selection >= 0) b->sel_flags = (uint32_t)n->selection;
    if (n->column_width > 0) b->column_width = (uint16_t)n->column_width;
    if (n->fixed_widths) b->var_width = 0;
    for (int k = 0; k < n->ncolumns; ++k) {
        const struct ctl_nib_column *from = &n->columns[k];
        struct dbcolumn col = {.property = from->property, .type = from->type, .flags = from->flags, .minimum = from->minimum,
                               .maximum = from->maximum, .initial_order = from->order};
        if (from->title) col.title = CFStringCreateCopy(NULL, from->title);
        insert_column(b, col, UINT32_MAX);
    }
}

BRIDGE(b_AddDataBrowserListViewColumn)
{
    BROWSER(b);
    uint32_t d = A(c, 1);
    if (!d || b->style != DB_LIST || gr32(d + 12) != 0) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    uint32_t property = gr32(d), type = gr32(d + 4);
    struct dbcolumn col;
    memset(&col, 0, sizeof(col));
    col.property = property;
    col.type = type;
    col.flags = gr32(d + 8);
    read_header(&col, d + 12);
    insert_column(b, col, A(c, 2));
    R32(c, noErr);
}

BRIDGE(b_RemoveDataBrowserTableViewColumn)
{
    BROWSER(b);
    int index = 0;
    struct dbcolumn *col = db_column(b, A(c, 1), &index);
    if (!col) {
        R32(c, (uint32_t)DB_PROPERTY_NOT_FOUND);
        return;
    }
    if (b->edit.property == col->property) db_end_edit(b, 0);
    if (col->title) CFRelease(col->title);
    int16_t type;
    uint32_t ref;
    memcpy(&type, col->content, 2);
    memcpy(&ref, col->content + 2, 4);
    if (type == 132) icon_release(ref);
    if (b->sort_property == col->property) b->sort_property = 0;
    if (b->disclosure == col->property) b->disclosure = 0;
    memmove(&b->cols[index], &b->cols[index + 1], sizeof(*b->cols) * (size_t)(b->ncols - index - 1));
    --b->ncols;
    db_changed(b);
    R32(c, noErr);
}

BRIDGE(b_GetDataBrowserTableViewColumnCount)
{
    BROWSER(b);
    NEED(1);
    gw32(A(c, 1), (uint32_t)(b->style == DB_COLUMN ? b->npath : b->ncols));
    R32(c, noErr);
}

BRIDGE(b_GetDataBrowserTableViewColumnProperty)
{
    BROWSER(b);
    NEED(2);
    if (b->style == DB_COLUMN && A(c, 1) < (uint32_t)b->npath) {
        gw32(A(c, 2), b->path[A(c, 1)]);
        R32(c, noErr);
        return;
    }
    if (A(c, 1) >= (uint32_t)b->ncols) {
        R32(c, (uint32_t)DB_PROPERTY_NOT_FOUND);
        return;
    }
    gw32(A(c, 2), b->cols[A(c, 1)].property);
    R32(c, noErr);
}

BRIDGE(b_SetDataBrowserTableViewColumnPosition)
{
    BROWSER(b);
    int index = 0;
    struct dbcolumn *col = db_column(b, A(c, 1), &index);
    if (!col) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    struct dbcolumn keep = *col;
    memmove(&b->cols[index], &b->cols[index + 1], sizeof(*b->cols) * (size_t)(b->ncols - index - 1));
    uint32_t position = A(c, 2);
    if (position > (uint32_t)b->ncols - 1) position = (uint32_t)b->ncols - 1;
    memmove(&b->cols[position + 1], &b->cols[position], sizeof(*b->cols) * (size_t)(b->ncols - 1 - (int)position));
    b->cols[position] = keep;
    db_changed(b);
    R32(c, noErr);
}

BRIDGE(b_GetDataBrowserTableViewColumnPosition)
{
    BROWSER(b);
    int index = 0;
    if (!db_column(b, A(c, 1), &index)) {
        R32(c, (uint32_t)DB_PROPERTY_NOT_FOUND);
        return;
    }
    if (A(c, 2)) gw32(A(c, 2), (uint32_t)index);
    R32(c, noErr);
}

BRIDGE(b_SetDataBrowserTableViewNamedColumnWidth)
{
    BROWSER(b);
    struct dbcolumn *col = db_column(b, A(c, 1), NULL);
    if (col) {
        col->width = (uint16_t)A(c, 2);
        db_changed(b);
    }
    R32(c, noErr);
}

BRIDGE(b_GetDataBrowserTableViewNamedColumnWidth)
{
    BROWSER(b);
    struct dbcolumn *col = db_column(b, A(c, 1), NULL);
    if (!col && b->style != DB_COLUMN) {
        R32(c, (uint32_t)DB_PROPERTY_NOT_FOUND);
        return;
    }
    if (A(c, 2)) gw16(A(c, 2), col ? col->width : b->column_view_width);
    R32(c, noErr);
}

BRIDGE(b_GetDataBrowserListViewHeaderDesc)
{
    BROWSER(b);
    uint32_t d = A(c, 2);
    struct dbcolumn *col = db_column(b, A(c, 1), NULL);
    if (!col) {
        R32(c, (uint32_t)DB_PROPERTY_NOT_FOUND);
        return;
    }
    if (!d || gr32(d) != 0) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    gw16(d + 4, col->minimum);
    gw16(d + 6, col->maximum);
    gw16(d + 8, (uint16_t)col->title_offset);
    gw32(d + 10, col->title ? s32_cf_to_guest(CFRetain(col->title)) : 0);
    gw16(d + 14, col->initial_order);
    memcpy(g2h(d + 16), col->font_style, 24);
    memcpy(g2h(d + 40), col->content, 6);
    content_retain(col->content);
    R32(c, noErr);
}

BRIDGE(b_SetDataBrowserListViewHeaderDesc)
{
    BROWSER(b);
    uint32_t d = A(c, 2);
    struct dbcolumn *col = db_column(b, A(c, 1), NULL);
    if (!col) {
        R32(c, (uint32_t)DB_PROPERTY_NOT_FOUND);
        return;
    }
    if (!d || gr32(d) != 0) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    read_header(col, d);
    if (col->maximum && col->width > col->maximum) col->width = col->maximum;
    if (col->width < col->minimum) col->width = col->minimum;
    db_changed(b);
    R32(c, noErr);
}

#define U16_PAIR(Name, field)                                                                                          \
    BRIDGE(b_Set##Name)                                                                                                \
    {                                                                                                                  \
        BROWSER(b);                                                                                                    \
        b->field = (uint16_t)A(c, 1);                                                                                  \
        db_changed(b);                                                                                                 \
        R32(c, noErr);                                                                                                 \
    }                                                                                                                  \
    BRIDGE(b_Get##Name)                                                                                                \
    {                                                                                                                  \
        BROWSER(b);                                                                                                    \
        NEED(1);                                                                                                       \
        gw16(A(c, 1), b->field);                                                                                       \
        R32(c, noErr);                                                                                                 \
    }

U16_PAIR(DataBrowserTableViewRowHeight, row_height)
U16_PAIR(DataBrowserTableViewColumnWidth, column_width)
U16_PAIR(DataBrowserListViewHeaderBtnHeight, header_height)

BRIDGE(b_SetDataBrowserTableViewHiliteStyle)
{
    BROWSER(b);
    if (A(c, 1) > 1) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    b->hilite = (int)A(c, 1);
    db_changed(b);
    R32(c, noErr);
}

BRIDGE(b_GetDataBrowserTableViewHiliteStyle)
{
    BROWSER(b);
    NEED(1);
    gw32(A(c, 1), (uint32_t)b->hilite);
    R32(c, noErr);
}

BRIDGE(b_SetDataBrowserTableViewItemRowHeight)
{
    BROWSER(b);
    struct dbitem *it = db_find(b, A(c, 1));
    if (!it) {
        R32(c, (uint32_t)DB_ITEM_NOT_FOUND);
        return;
    }
    it->row_height = (uint16_t)A(c, 2);
    it->has_row_height = 1;
    db_changed(b);
    R32(c, noErr);
}

BRIDGE(b_GetDataBrowserTableViewItemRowHeight)
{
    BROWSER(b);
    struct dbitem *it = db_find(b, A(c, 1));
    if (!it) {
        R32(c, (uint32_t)DB_ITEM_NOT_FOUND);
        return;
    }
    if (A(c, 2)) gw16(A(c, 2), (uint16_t)db_row_height(b, it));
    R32(c, noErr);
}

BRIDGE(b_SetDataBrowserTableViewGeometry)
{
    BROWSER(b);
    b->var_width = (uint8_t)A(c, 1) != 0;
    b->var_height = (uint8_t)A(c, 2) != 0;
    db_changed(b);
    R32(c, noErr);
}

BRIDGE(b_GetDataBrowserTableViewGeometry)
{
    BROWSER(b);
    if (A(c, 1)) gw8(A(c, 1), (uint8_t)b->var_width);
    if (A(c, 2)) gw8(A(c, 2), (uint8_t)b->var_height);
    R32(c, noErr);
}

BRIDGE(b_GetDataBrowserTableViewItemID)
{
    BROWSER(b);
    db_rows(b);
    if (A(c, 1) >= (uint32_t)b->nrows) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (A(c, 2)) gw32(A(c, 2), b->rows[A(c, 1)]->id);
    R32(c, noErr);
}

BRIDGE(b_GetDataBrowserTableViewItemRow)
{
    BROWSER(b);
    struct dbitem *it = db_find(b, A(c, 1));
    int row = it ? db_row_of(b, it) : -1;
    if (row < 0) {
        R32(c, (uint32_t)DB_ITEM_NOT_FOUND);
        return;
    }
    if (A(c, 2)) gw32(A(c, 2), (uint32_t)row);
    R32(c, noErr);
}

BRIDGE(b_SetDataBrowserTableViewItemRow)
{
    BROWSER(b);
    struct dbitem *it = db_find(b, A(c, 1));
    if (!it || db_row_of(b, it) < 0) {
        R32(c, (uint32_t)DB_ITEM_NOT_FOUND);
        return;
    }
    struct dbitem *p = it->parent;
    int want = (int)A(c, 2), at = 0;
    if (b->cb[1]) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    detach_kid(p, it);
    int above = 0;
    for (int k = 0; k < p->nkids; ++k) above += db_row_of(b, p->kids[k]) < want;
    at = sort_order(b) == 2 ? p->nkids - above : above;
    db_rows_invalidate(b);
    add_kid(p, it);
    memmove(&p->kids[at + 1], &p->kids[at], sizeof(*p->kids) * (size_t)(p->nkids - 1 - at));
    p->kids[at] = it;
    db_changed(b);
    R32(c, noErr);
}

BRIDGE(b_AutoSizeDataBrowserListViewColumns)
{
    BROWSER(b);
    if (!b->has_h && b->ncols) {
        int avail = (int)db_content(b).size.width, total = db_total_width(b);
        if (total < avail) {
            int extra = avail - total;
            for (int k = 0; k < b->ncols && extra > 0; ++k) {
                int room = b->cols[k].maximum - b->cols[k].width;
                int give = room < extra ? room : extra;
                if (give > 0) {
                    b->cols[k].width = (uint16_t)(b->cols[k].width + give);
                    extra -= give;
                }
            }
        } else if (total > avail) {
            int missing = total - avail;
            for (int k = b->ncols - 1; k >= 0 && missing > 0; --k) {
                int room = b->cols[k].width - b->cols[k].minimum;
                int take = room < missing ? room : missing;
                if (take > 0) {
                    b->cols[k].width = (uint16_t)(b->cols[k].width - take);
                    missing -= take;
                }
            }
        }
        db_changed(b);
    }
    R32(c, noErr);
}

BRIDGE(b_SetDataBrowserListViewUsePlainBackground)
{
    BROWSER(b);
    b->plain = (uint8_t)A(c, 1) != 0;
    db_changed(b);
    R32(c, noErr);
}

BRIDGE(b_GetDataBrowserListViewUsePlainBackground)
{
    BROWSER(b);
    NEED(1);
    gw8(A(c, 1), (uint8_t)b->plain);
    R32(c, noErr);
}

BRIDGE(b_SetDataBrowserListViewDisclosureColumn)
{
    BROWSER(b);
    b->disclosure = db_column(b, A(c, 1), NULL) ? A(c, 1) : 0;
    b->expandable = (uint8_t)A(c, 2) != 0;
    db_changed(b);
    R32(c, noErr);
}

BRIDGE(b_GetDataBrowserListViewDisclosureColumn)
{
    BROWSER(b);
    if (A(c, 1)) gw32(A(c, 1), b->disclosure);
    if (A(c, 2)) gw8(A(c, 2), (uint8_t)b->expandable);
    R32(c, noErr);
}

static const struct bridge_def defs[] = {
    BFN("_NewDataBrowserItemUPP", bridge_upp_new),
    BFN("_NewDataBrowserItemDataUPP", bridge_upp_new),
    BFN("_NewDataBrowserItemCompareUPP", bridge_upp_new),
    BFN("_NewDataBrowserItemNotificationUPP", bridge_upp_new),
    BFN("_NewDataBrowserItemNotificationWithItemUPP", bridge_upp_new),
    BFN("_DisposeDataBrowserItemUPP", bridge_upp_dispose),
    BFN("_DisposeDataBrowserItemDataUPP", bridge_upp_dispose),
    BFN("_DisposeDataBrowserItemCompareUPP", bridge_upp_dispose),
    BFN("_DisposeDataBrowserItemNotificationUPP", bridge_upp_dispose),
    BFN("_DisposeDataBrowserItemNotificationWithItemUPP", bridge_upp_dispose),
    BFN("_InvokeDataBrowserItemUPP", bridge_upp_invoke3),
    BFN("_InvokeDataBrowserItemDataUPP", bridge_upp_invoke5),
    BFN("_InvokeDataBrowserItemCompareUPP", bridge_upp_invoke4),
    BFN("_InvokeDataBrowserItemNotificationUPP", bridge_upp_invoke3),
    BFN("_InvokeDataBrowserItemNotificationWithItemUPP", bridge_upp_invoke4),
    BFN("_InitDataBrowserCallbacks", b_InitDataBrowserCallbacks),
    BFN("_CreateDataBrowserControl", b_CreateDataBrowserControl),
    BFN("_GetDataBrowserViewStyle", b_GetDataBrowserViewStyle),
    BFN("_SetDataBrowserViewStyle", b_SetDataBrowserViewStyle),
    BFN("_DataBrowserChangeAttributes", b_DataBrowserChangeAttributes),
    BFN("_DataBrowserGetAttributes", b_DataBrowserGetAttributes),
    BFN("_DataBrowserSetMetric", b_DataBrowserSetMetric),
    BFN("_DataBrowserGetMetric", b_DataBrowserGetMetric),
    BFN("_AddDataBrowserItems", b_AddDataBrowserItems),
    BFN("_RemoveDataBrowserItems", b_RemoveDataBrowserItems),
    BFN("_UpdateDataBrowserItems", b_UpdateDataBrowserItems),
    BFN("_GetDataBrowserSelectionAnchor", b_GetDataBrowserSelectionAnchor),
    BFN("_MoveDataBrowserSelectionAnchor", b_MoveDataBrowserSelectionAnchor),
    BFN("_OpenDataBrowserContainer", b_OpenDataBrowserContainer),
    BFN("_CloseDataBrowserContainer", b_CloseDataBrowserContainer),
    BFN("_SortDataBrowserContainer", b_SortDataBrowserContainer),
    BFN("_GetDataBrowserItems", b_GetDataBrowserItems),
    BFN("_GetDataBrowserItemCount", b_GetDataBrowserItemCount),
    BFN("_ForEachDataBrowserItem", b_ForEachDataBrowserItem),
    BFN("_IsDataBrowserItemSelected", b_IsDataBrowserItemSelected),
    BFN("_GetDataBrowserItemState", b_GetDataBrowserItemState),
    BFN("_RevealDataBrowserItem", b_RevealDataBrowserItem),
    BFN("_SetDataBrowserSelectedItems", b_SetDataBrowserSelectedItems),
    BFN("_SetDataBrowserActiveItems", b_SetDataBrowserActiveItems),
    BFN("_GetDataBrowserActiveItems", b_GetDataBrowserActiveItems),
    BFN("_SetDataBrowserScrollBarInset", b_SetDataBrowserScrollBarInset),
    BFN("_GetDataBrowserScrollBarInset", b_GetDataBrowserScrollBarInset),
    BFN("_SetDataBrowserTarget", b_SetDataBrowserTarget),
    BFN("_GetDataBrowserTarget", b_GetDataBrowserTarget),
    BFN("_SetDataBrowserSortOrder", b_SetDataBrowserSortOrder),
    BFN("_GetDataBrowserSortOrder", b_GetDataBrowserSortOrder),
    BFN("_SetDataBrowserScrollPosition", b_SetDataBrowserScrollPosition),
    BFN("_GetDataBrowserScrollPosition", b_GetDataBrowserScrollPosition),
    BFN("_SetDataBrowserHasScrollBars", b_SetDataBrowserHasScrollBars),
    BFN("_GetDataBrowserHasScrollBars", b_GetDataBrowserHasScrollBars),
    BFN("_SetDataBrowserSortProperty", b_SetDataBrowserSortProperty),
    BFN("_GetDataBrowserSortProperty", b_GetDataBrowserSortProperty),
    BFN("_SetDataBrowserSelectionFlags", b_SetDataBrowserSelectionFlags),
    BFN("_GetDataBrowserSelectionFlags", b_GetDataBrowserSelectionFlags),
    BFN("_SetDataBrowserPropertyFlags", b_SetDataBrowserPropertyFlags),
    BFN("_GetDataBrowserPropertyFlags", b_GetDataBrowserPropertyFlags),
    BFN("_GetDataBrowserItemPartBounds", b_GetDataBrowserItemPartBounds),
    BFN("_SetDataBrowserItemDataIcon", b_SetDataBrowserItemDataIcon),
    BFN("_GetDataBrowserItemDataIcon", b_GetDataBrowserItemDataIcon),
    BFN("_SetDataBrowserItemDataText", b_SetDataBrowserItemDataText),
    BFN("_GetDataBrowserItemDataText", b_GetDataBrowserItemDataText),
    BFN("_SetDataBrowserItemDataValue", b_SetDataBrowserItemDataValue),
    BFN("_GetDataBrowserItemDataValue", b_GetDataBrowserItemDataValue),
    BFN("_SetDataBrowserItemDataMinimum", b_SetDataBrowserItemDataMinimum),
    BFN("_GetDataBrowserItemDataMinimum", b_GetDataBrowserItemDataMinimum),
    BFN("_SetDataBrowserItemDataMaximum", b_SetDataBrowserItemDataMaximum),
    BFN("_GetDataBrowserItemDataMaximum", b_GetDataBrowserItemDataMaximum),
    BFN("_SetDataBrowserItemDataBooleanValue", b_SetDataBrowserItemDataBooleanValue),
    BFN("_GetDataBrowserItemDataBooleanValue", b_GetDataBrowserItemDataBooleanValue),
    BFN("_SetDataBrowserItemDataMenuRef", b_SetDataBrowserItemDataMenuRef),
    BFN("_GetDataBrowserItemDataMenuRef", b_GetDataBrowserItemDataMenuRef),
    BFN("_SetDataBrowserItemDataRGBColor", b_DataBrowserRGBColor),
    BFN("_GetDataBrowserItemDataRGBColor", b_DataBrowserRGBColor),
    BFN("_SetDataBrowserItemDataDrawState", b_SetDataBrowserItemDataDrawState),
    BFN("_GetDataBrowserItemDataDrawState", b_GetDataBrowserItemDataDrawState),
    BFN("_SetDataBrowserItemDataButtonValue", b_SetDataBrowserItemDataButtonValue),
    BFN("_GetDataBrowserItemDataButtonValue", b_GetDataBrowserItemDataButtonValue),
    BFN("_SetDataBrowserItemDataIconTransform", b_SetDataBrowserItemDataIconTransform),
    BFN("_GetDataBrowserItemDataIconTransform", b_GetDataBrowserItemDataIconTransform),
    BFN("_SetDataBrowserItemDataDateTime", b_SetDataBrowserItemDataDateTime),
    BFN("_GetDataBrowserItemDataDateTime", b_GetDataBrowserItemDataDateTime),
    BFN("_SetDataBrowserItemDataLongDateTime", b_SetDataBrowserItemDataLongDateTime),
    BFN("_GetDataBrowserItemDataLongDateTime", b_GetDataBrowserItemDataLongDateTime),
    BFN("_SetDataBrowserItemDataItemID", b_SetDataBrowserItemDataItemID),
    BFN("_GetDataBrowserItemDataItemID", b_GetDataBrowserItemDataItemID),
    BFN("_GetDataBrowserItemDataProperty", b_GetDataBrowserItemDataProperty),
    BFN("_GetDataBrowserCallbacks", b_GetDataBrowserCallbacks),
    BFN("_SetDataBrowserCallbacks", b_SetDataBrowserCallbacks),
    BFN("_RemoveDataBrowserTableViewColumn", b_RemoveDataBrowserTableViewColumn),
    BFN("_GetDataBrowserTableViewColumnCount", b_GetDataBrowserTableViewColumnCount),
    BFN("_SetDataBrowserTableViewHiliteStyle", b_SetDataBrowserTableViewHiliteStyle),
    BFN("_GetDataBrowserTableViewHiliteStyle", b_GetDataBrowserTableViewHiliteStyle),
    BFN("_SetDataBrowserTableViewRowHeight", b_SetDataBrowserTableViewRowHeight),
    BFN("_GetDataBrowserTableViewRowHeight", b_GetDataBrowserTableViewRowHeight),
    BFN("_SetDataBrowserTableViewColumnWidth", b_SetDataBrowserTableViewColumnWidth),
    BFN("_GetDataBrowserTableViewColumnWidth", b_GetDataBrowserTableViewColumnWidth),
    BFN("_SetDataBrowserTableViewItemRowHeight", b_SetDataBrowserTableViewItemRowHeight),
    BFN("_GetDataBrowserTableViewItemRowHeight", b_GetDataBrowserTableViewItemRowHeight),
    BFN("_SetDataBrowserTableViewNamedColumnWidth", b_SetDataBrowserTableViewNamedColumnWidth),
    BFN("_GetDataBrowserTableViewNamedColumnWidth", b_GetDataBrowserTableViewNamedColumnWidth),
    BFN("_SetDataBrowserTableViewGeometry", b_SetDataBrowserTableViewGeometry),
    BFN("_GetDataBrowserTableViewGeometry", b_GetDataBrowserTableViewGeometry),
    BFN("_GetDataBrowserTableViewItemID", b_GetDataBrowserTableViewItemID),
    BFN("_SetDataBrowserTableViewItemRow", b_SetDataBrowserTableViewItemRow),
    BFN("_GetDataBrowserTableViewItemRow", b_GetDataBrowserTableViewItemRow),
    BFN("_SetDataBrowserTableViewColumnPosition", b_SetDataBrowserTableViewColumnPosition),
    BFN("_GetDataBrowserTableViewColumnPosition", b_GetDataBrowserTableViewColumnPosition),
    BFN("_GetDataBrowserTableViewColumnProperty", b_GetDataBrowserTableViewColumnProperty),
    BFN("_AutoSizeDataBrowserListViewColumns", b_AutoSizeDataBrowserListViewColumns),
    BFN("_AddDataBrowserListViewColumn", b_AddDataBrowserListViewColumn),
    BFN("_GetDataBrowserListViewHeaderDesc", b_GetDataBrowserListViewHeaderDesc),
    BFN("_SetDataBrowserListViewHeaderDesc", b_SetDataBrowserListViewHeaderDesc),
    BFN("_SetDataBrowserListViewHeaderBtnHeight", b_SetDataBrowserListViewHeaderBtnHeight),
    BFN("_GetDataBrowserListViewHeaderBtnHeight", b_GetDataBrowserListViewHeaderBtnHeight),
    BFN("_SetDataBrowserListViewUsePlainBackground", b_SetDataBrowserListViewUsePlainBackground),
    BFN("_GetDataBrowserListViewUsePlainBackground", b_GetDataBrowserListViewUsePlainBackground),
    BFN("_SetDataBrowserListViewDisclosureColumn", b_SetDataBrowserListViewDisclosureColumn),
    BFN("_GetDataBrowserListViewDisclosureColumn", b_GetDataBrowserListViewDisclosureColumn),
};

void bridge_data_browser_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
    db_phase4_register();
}
